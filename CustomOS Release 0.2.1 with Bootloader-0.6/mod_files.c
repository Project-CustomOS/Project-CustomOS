// ============================================================================
// mod_files.c - kernel module "files": files and folders: list, copy, search and edit
//
// Built as a flat binary (\System\Kernel\files.mod) linked at a fixed
// address by module.ld. The core loads it at start-up and adds its commands.
// ============================================================================

#include "lib.h"

static char fileContent[4096];

// ============================================================================
// PROTECTED SYSTEM FILES AND CONFIRMATION PROMPTS
// ============================================================================


// Anything at or below one of these paths is a protected system item.
static const CHAR16 *const PROTECTED_PATHS[] = {
    L"\\EFI",
    L"\\kernel.bin",
    L"\\System",
    L"\\NvVars"
};
#define PROTECTED_COUNT (sizeof(PROTECTED_PATHS) / sizeof(PROTECTED_PATHS[0]))

static BOOLEAN is_protected(const CHAR16 *path) {
    for (UINTN i = 0; i < PROTECTED_COUNT; i++) {
        if (path_within(path, PROTECTED_PATHS[i])) return TRUE;
    }
    return FALSE;
}

// Waits for a single Y or N key press (any other key is ignored, so a stray
// Enter can never answer the question).
static BOOLEAN ask_yes_no(SHELL *sh, const CHAR16 *question, unsigned long long color) {
    EFI_SIMPLE_TEXT_INPUT_PROTOCOL *ConIn = sh->st->ConIn;
    EFI_INPUT_KEY key;
    UINTN index;

    scprint(sh->st, L"\r\n", *sh->color);
    scprint(sh->st, question, color);
    scprint(sh->st, L" ", color);

    // Throw away anything typed ahead so it cannot answer for the user.
    while (ConIn->ReadKeyStroke(ConIn, &key) == EFI_SUCCESS) { }

    for (;;) {
        while (ConIn->ReadKeyStroke(ConIn, &key) != EFI_SUCCESS) {
            sh->st->BootServices->WaitForEvent(1, &ConIn->WaitForKey, &index);
        }

        CHAR16 answer[2];
        answer[1] = 0;
        if (key.UnicodeChar == L'y' || key.UnicodeChar == L'Y') {
            answer[0] = key.UnicodeChar;
            scprint(sh->st, answer, color);
            scprint(sh->st, L"\r\n", *sh->color);
            return TRUE;
        }
        if (key.UnicodeChar == L'n' || key.UnicodeChar == L'N') {
            answer[0] = key.UnicodeChar;
            scprint(sh->st, answer, color);
            scprint(sh->st, L"\r\n", *sh->color);
            return FALSE;
        }
    }
}

// "This is a protected system file! Modifying it may cause your system to break.
//  Are you sure you want to <phrase> this file? [Y] or [N]:"
static BOOLEAN protected_prompt(SHELL *sh, BOOLEAN isFolder, const CHAR16 *phrase) {
    CHAR16 question[400];
    const CHAR16 *kind = isFolder ? L"folder" : L"file";

    question[0] = 0;
    str_cat(question, 400, L"This is a protected system ");
    str_cat(question, 400, kind);
    str_cat(question, 400, L"! Modifying it may cause your system to break. Are you sure you want to ");
    str_cat(question, 400, phrase);
    str_cat(question, 400, L" this ");
    str_cat(question, 400, kind);
    str_cat(question, 400, L"? [Y] or [N]:");
    return ask_yes_no(sh, question, 0x0C);
}

static void put_cancelled(SHELL *sh) {
    put(sh, L"\r\nOperation cancelled. Nothing was changed.\r\n");
}


// If the user typed one (possibly quoted) argument use it, otherwise use the raw
// text so folder and file names containing spaces keep working without quotes.
static const CHAR16 *pick_arg(int argc, CHAR16 **argv, const CHAR16 *rest) {
    return (argc == 2) ? argv[1] : rest;
}

void kernel_list_directory(EFI_HANDLE DeviceHandle, EFI_SYSTEM_TABLE *SystemTable, unsigned long long currentTextColor, const CHAR16 *currentDir) {
    scprint(SystemTable, L"\r\nDirectory listing of ", currentTextColor);
    scprint(SystemTable, currentDir, currentTextColor);
    scprint(SystemTable, L":\r\n\r\n", currentTextColor);

    EFI_FILE_PROTOCOL *rootDrive = 0;
    if (!open_volume(DeviceHandle, SystemTable, &rootDrive)) {
        scprint(SystemTable, L"  [X] Error: Could not open root volume.\r\n", 0x0C);
        return;
    }

    EFI_FILE_PROTOCOL *targetDir = 0;
    EFI_FILE_PROTOCOL *dirToRead = rootDrive;

    if (currentDir[0] != L'\\' || currentDir[1] != 0) {
        if (rootDrive->Open(rootDrive, &targetDir, (CHAR16*)currentDir, EFI_FILE_MODE_READ, 0) != EFI_SUCCESS) {
            scprint(SystemTable, L"  [X] Error: Could not open current directory.\r\n", 0x0C);
            rootDrive->Close(rootDrive);
            return;
        }
        dirToRead = targetDir;
    }

    UINT64 infoBuffer[128];                 // 1 KB, 8-byte aligned
    UINTN readSize = sizeof(infoBuffer);
    UINTN fileCount = 0;
    unsigned short sizeStr[32];

    while (dirToRead->Read(dirToRead, &readSize, infoBuffer) == EFI_SUCCESS && readSize > 0) {
        EFI_FILE_INFO *fileInfo = (EFI_FILE_INFO*)infoBuffer;
        unsigned short *srcName = fileInfo->FileName;

        if (srcName[0] == 0) {
            readSize = sizeof(infoBuffer);
            continue;
        }

        unsigned short safeName[256];
        int nIdx = 0;
        while (srcName[nIdx] && nIdx < 255) {
            safeName[nIdx] = srcName[nIdx];
            nIdx++;
        }
        safeName[nIdx] = 0;

        scprint(SystemTable, safeName, currentTextColor);

        for (int i = nIdx; i < 20; i++) scprint(SystemTable, L" ", currentTextColor);

        if (fileInfo->Attribute & EFI_FILE_DIRECTORY) {
            scprint(SystemTable, L"Folder          ", currentTextColor);
        } else {
            scprint(SystemTable, L"File            ", currentTextColor);
        }

        scitoa(fileInfo->FileSize, sizeStr);
        scprint(SystemTable, sizeStr, currentTextColor);
        scprint(SystemTable, L"    bytes\r\n", currentTextColor);

        fileCount++;
        readSize = sizeof(infoBuffer);
    }

    if (fileCount == 0) {
        scprint(SystemTable, L"  (No files detected in directory)\r\n", currentTextColor);
    }

    if (targetDir) {
        targetDir->Close(targetDir);
    }
    rootDrive->Close(rootDrive);
}

// Prints a text file. `FileName` is resolved against the current directory.
void read_file_directly(EFI_HANDLE DeviceHandle, EFI_SYSTEM_TABLE *SystemTable, const CHAR16 *currentDir, const unsigned short *FileName, unsigned long long currentTextColor) {
    unsigned short cleanFileName[256];
    int fnLen = 0;
    while (FileName[fnLen] && fnLen < 255) {
        cleanFileName[fnLen] = FileName[fnLen];
        fnLen++;
    }
    cleanFileName[fnLen] = 0;
    strip_whitespace(cleanFileName);

    CHAR16 fullPath[256];
    ITEM_INFO info;

    if (!normalize_path(currentDir, cleanFileName, fullPath, 256) ||
        !query_item(DeviceHandle, SystemTable, fullPath, &info)) {
        scprint(SystemTable, L"\r\n[X] File Not Found: Check spelling or extension.\r\n", 0x0C);
        return;
    }
    if (info.isDir) {
        scprint(SystemTable, L"\r\n[X] That is a folder. Use the cd command to open it.\r\n", 0x0C);
        return;
    }

    EFI_FILE_PROTOCOL *rootDrive = 0;
    EFI_FILE_PROTOCOL *targetFile = 0;

    if (!open_volume(DeviceHandle, SystemTable, &rootDrive)) {
        scprint(SystemTable, L"\r\n[X] Hardware Access Fault.\r\n", 0x0C);
        return;
    }

    if (rootDrive->Open(rootDrive, &targetFile, fullPath, EFI_FILE_MODE_READ, 0) != EFI_SUCCESS) {
        scprint(SystemTable, L"\r\n[X] File Not Found: Check spelling or extension.\r\n", 0x0C);
        rootDrive->Close(rootDrive);
        return;
    }

    UINTN readSize = sizeof(fileContent) - 1;
    memset(fileContent, 0, sizeof(fileContent));

    if (targetFile->Read(targetFile, &readSize, fileContent) == EFI_SUCCESS) {
        scprint(SystemTable, L"\r\n--- File Content ---\r\n", 0x0B);

        unsigned short chunk[65];
        int n = 0;
        for (UINTN i = 0; i < readSize; i++) {
            unsigned char c = (unsigned char)fileContent[i];   // unsigned: bytes above 127 must not sign-extend

            if (c == '\n') {
                chunk[n] = 0; scprint(SystemTable, chunk, currentTextColor); n = 0;
                scprint(SystemTable, L"\r\n", currentTextColor);
            } else if (c != '\r') {
                if (c < 32 && c != '\t') c = '.';              // keep control bytes from confusing the console
                chunk[n++] = c;
                if (n == 64) {
                    chunk[n] = 0; scprint(SystemTable, chunk, currentTextColor); n = 0;
                }
            }
        }
        if (n > 0) {
            chunk[n] = 0; scprint(SystemTable, chunk, currentTextColor);
        }
        scprint(SystemTable, L"\r\n--------------------\r\n", 0x0B);

        if (info.size > readSize) {
            scprint(SystemTable, L"[!] File is larger than 4095 bytes; only the beginning is shown.\r\n", 0x0E);
        }
    }

    targetFile->Close(targetFile);
    rootDrive->Close(rootDrive);
}

static void cmd_list(SHELL *sh, int argc, CHAR16 **argv, const CHAR16 *rest) {
    (void)argc; (void)argv; (void)rest;
    kernel_list_directory(sh->device, sh->st, *sh->color, sh->cwd);
}


static void cmd_cd(SHELL *sh, int argc, CHAR16 **argv, const CHAR16 *rest) {
    const CHAR16 *targetPath = pick_arg(argc, argv, rest);

    if (*targetPath == 0) {
        put(sh, L"\r\n");
        put(sh, sh->cwd);
        put(sh, L"\r\n");
        return;
    }

    CHAR16 newPath[256];
    if (!normalize_path(sh->cwd, targetPath, newPath, 256)) {
        put_err(sh, L"\r\n[X] That path is too long.\r\n");
        return;
    }

    // Anything other than the root must exist and must be a folder.
    if (!is_root_path(newPath)) {
        ITEM_INFO info;
        if (!query_item(sh->device, sh->st, newPath, &info)) {
            put_err(sh, L"\r\n[X] Folder not found: ");
            put(sh, targetPath);
            put(sh, L"\r\n");
            return;
        }
        if (!info.isDir) {
            put_err(sh, L"\r\n[X] Not a folder: ");
            put(sh, targetPath);
            put(sh, L"\r\n");
            return;
        }

        // FAT is case-insensitive: swap the last component for the name as
        // stored on disk so the prompt always shows the real capitalisation.
        int lastSlash = 0;
        for (int idx = 0; newPath[idx]; idx++) {
            if (newPath[idx] == L'\\') lastSlash = idx;
        }
        int nameLen = str_len(info.name);
        if (nameLen > 0 && lastSlash + 1 + nameLen < 256) {
            for (int k = 0; k < nameLen; k++) newPath[lastSlash + 1 + k] = info.name[k];
            newPath[lastSlash + 1 + nameLen] = 0;
        }
    }

    int cIdx = 0;
    while (newPath[cIdx]) {
        sh->cwd[cIdx] = newPath[cIdx];
        cIdx++;
    }
    sh->cwd[cIdx] = 0;
    put(sh, L"\r\n");
}

static void cmd_type(SHELL *sh, int argc, CHAR16 **argv, const CHAR16 *rest) {
    read_file_directly(sh->device, sh->st, sh->cwd, pick_arg(argc, argv, rest), *sh->color);
}


static void put_inside_folder(SHELL *sh) {
    put_err(sh, L"\r\n[X] You are inside that folder (or one of its subfolders). Use cd to leave it first.\r\n");
}


// ---- File operations: del, mkdir, copy, move, rename -----------------------

static void cmd_del(SHELL *sh, int argc, CHAR16 **argv, const CHAR16 *rest) {
    (void)argc; (void)rest;
    CHAR16 path[256];
    ITEM_INFO info;
    EFI_FILE_PROTOCOL *root = 0;

    if (!normalize_path(sh->cwd, argv[1], path, 256)) {
        put_err(sh, L"\r\n[X] That path is too long.\r\n");
        return;
    }
    if (!open_volume(sh->device, sh->st, &root)) {
        put_err(sh, L"\r\n[X] Could not open the file system.\r\n");
        return;
    }

    if (!fs_stat(root, path, &info)) {
        put_not_found(sh, argv[1]);
        goto done;
    }
    if (is_root_path(path)) {
        put_err(sh, L"\r\n[X] The root folder cannot be deleted.\r\n");
        goto done;
    }
    if (path_within(sh->cwd, path)) {
        put_inside_folder(sh);
        goto done;
    }

    if (is_protected(path)) {
        if (!protected_prompt(sh, info.isDir, L"delete")) {
            put_cancelled(sh);
            goto done;
        }
    } else if (info.isDir) {
        UINT64 items = count_items(root, path, 0);
        if (items > 0) {
            CHAR16 question[200];
            CHAR16 num[32];
            scitoa(items, num);
            question[0] = 0;
            str_cat(question, 200, L"This folder contains ");
            str_cat(question, 200, num);
            str_cat(question, 200, items == 1 ? L" item. Delete all of it? [Y] or [N]:" : L" items. Delete all of it? [Y] or [N]:");
            if (!ask_yes_no(sh, question, *sh->color)) {
                put_cancelled(sh);
                goto done;
            }
        }
    }

    {
        XFER_STATS stats = { 0, 0, FALSE };
        if (!delete_tree(root, path, info.isDir, &stats, 0)) {
            put_err(sh, stats.tooDeep ? L"\r\n[X] That folder structure is too deeply nested to delete.\r\n"
                                      : L"\r\n[X] Could not delete everything. Some items may be in use or read-only.\r\n");
            if (stats.files + stats.dirs > 0) {
                put(sh, L"    Removed before the error: ");
                put_count(sh, stats.files, L"file", L"files");
                put(sh, L", ");
                put_count(sh, stats.dirs, L"folder", L"folders");
                put(sh, L"\r\n");
            }
            goto done;
        }

        put(sh, L"\r\nDeleted: ");
        put(sh, path);
        if (info.isDir) {
            put(sh, L" (");
            put_count(sh, stats.files, L"file", L"files");
            put(sh, L", ");
            put_count(sh, stats.dirs, L"folder", L"folders");
            put(sh, L" removed)");
        }
        put(sh, L"\r\n");
    }

done:
    root->Close(root);
}

static void cmd_mkdir(SHELL *sh, int argc, CHAR16 **argv, const CHAR16 *rest) {
    const CHAR16 *arg = pick_arg(argc, argv, rest);
    CHAR16 path[256];
    CHAR16 parent[256];
    ITEM_INFO info;
    EFI_FILE_PROTOCOL *root = 0;

    if (!normalize_path(sh->cwd, arg, path, 256)) {
        put_err(sh, L"\r\n[X] That path is too long.\r\n");
        return;
    }
    if (!open_volume(sh->device, sh->st, &root)) {
        put_err(sh, L"\r\n[X] Could not open the file system.\r\n");
        return;
    }

    if (fs_stat(root, path, &info)) {
        put_err(sh, L"\r\n[X] Already exists: ");
        put(sh, path);
        put(sh, L"\r\n");
        goto done;
    }

    path_parent(path, parent);
    if (!fs_stat(root, parent, &info) || !info.isDir) {
        put_err(sh, L"\r\n[X] The parent folder does not exist: ");
        put(sh, parent);
        put(sh, L"\r\n");
        goto done;
    }

    if (is_protected(path)) {
        if (!protected_prompt(sh, TRUE, L"add to")) {
            put_cancelled(sh);
            goto done;
        }
    }

    if (fs_make_dir(root, path) != EFI_SUCCESS) {
        put_err(sh, L"\r\n[X] Could not create the folder. The name may contain characters that are not allowed.\r\n");
        goto done;
    }
    put(sh, L"\r\nCreated folder: ");
    put(sh, path);
    put(sh, L"\r\n");

done:
    root->Close(root);
}

#define XFER_COPY    0
#define XFER_MOVE    1
#define XFER_RENAME  2

// Shared engine for copy, move and rename: copies `src` to `final`, and for
// move/rename removes the original afterwards (only if the copy fully worked).
static void transfer(SHELL *sh, EFI_FILE_PROTOCOL *root, const CHAR16 *src, const ITEM_INFO *srcInfo,
                     const CHAR16 *final, int mode) {
    ITEM_INFO fin;
    BOOLEAN finExists;
    const CHAR16 *verb  = (mode == XFER_COPY) ? L"copy"   : (mode == XFER_MOVE) ? L"move"   : L"rename";
    const CHAR16 *past  = (mode == XFER_COPY) ? L"copied" : (mode == XFER_MOVE) ? L"moved"  : L"renamed";

    if (is_root_path(src)) {
        put_err(sh, L"\r\n[X] The root folder cannot be ");
        put_err(sh, past);
        put_err(sh, L".\r\n");
        return;
    }
    if (path_eq(src, final)) {
        put_err(sh, L"\r\n[X] The source and the destination are the same.\r\n");
        return;
    }
    if (srcInfo->isDir && path_within(final, src)) {
        put_err(sh, L"\r\n[X] A folder cannot be placed inside itself.\r\n");
        return;
    }
    if (mode != XFER_COPY && path_within(sh->cwd, src)) {
        put_inside_folder(sh);
        return;
    }

    finExists = fs_stat(root, final, &fin);

    if (finExists && srcInfo->isDir != fin.isDir) {
        put_err(sh, srcInfo->isDir ? L"\r\n[X] A file with that name already exists in the destination.\r\n"
                                   : L"\r\n[X] A folder with that name already exists in the destination.\r\n");
        return;
    }
    if (finExists && mode == XFER_RENAME) {
        put_err(sh, L"\r\n[X] Something with that name already exists.\r\n");
        return;
    }

    // --- Confirmations -------------------------------------------------------
    BOOLEAN destCovered = FALSE;   // TRUE once the user already agreed to touch the destination

    if (is_protected(src)) {
        if (!protected_prompt(sh, srcInfo->isDir, verb)) { put_cancelled(sh); return; }
    } else if (is_protected(final)) {
        const CHAR16 *phrase;
        BOOLEAN kindIsFolder;
        if (finExists) {
            kindIsFolder = fin.isDir;
            phrase = fin.isDir ? L"merge into" : L"overwrite";
        } else {
            kindIsFolder = TRUE;
            phrase = (mode == XFER_COPY) ? L"copy into" : L"move into";
        }
        if (!protected_prompt(sh, kindIsFolder, phrase)) { put_cancelled(sh); return; }
        destCovered = TRUE;
    }

    if (finExists && !destCovered) {
        if (fin.isDir) {
            if (!ask_yes_no(sh, L"A folder with that name already exists in the destination. Merge into it and overwrite files with the same name? [Y] or [N]:", *sh->color)) {
                put_cancelled(sh);
                return;
            }
        } else {
            if (!ask_yes_no(sh, L"A file with that name already exists in the destination. Overwrite it? [Y] or [N]:", *sh->color)) {
                put_cancelled(sh);
                return;
            }
        }
    }

    // --- Do the work ---------------------------------------------------------
    UINT8 *buf = 0;
    if (sh->st->BootServices->AllocatePool(EfiLoaderData, COPY_BUF_SIZE, (VOID**)&buf) != EFI_SUCCESS || !buf) {
        put_err(sh, L"\r\n[X] Not enough memory to copy.\r\n");
        return;
    }

    XFER_STATS stats = { 0, 0, FALSE };
    BOOLEAN ok = copy_tree(root, src, final, srcInfo->isDir, &stats, 0, buf, COPY_BUF_SIZE);
    sh->st->BootServices->FreePool(buf);

    if (!ok) {
        put_err(sh, stats.tooDeep ? L"\r\n[X] That folder structure is too deeply nested to copy.\r\n"
                                  : L"\r\n[X] The copy failed (disk full, read-only, or an invalid name).\r\n");
        if (mode != XFER_COPY) put(sh, L"    The original was left untouched.\r\n");
        return;
    }

    if (mode != XFER_COPY) {
        XFER_STATS removed = { 0, 0, FALSE };
        if (!delete_tree(root, src, srcInfo->isDir, &removed, 0)) {
            scprint(sh->st, L"\r\n[!] Copied to ", 0x0E);
            scprint(sh->st, final, 0x0E);
            scprint(sh->st, L", but the original could not be fully removed.\r\n", 0x0E);
            return;
        }
    }

    if (mode == XFER_RENAME) {
        put(sh, L"\r\nRenamed: ");
        put(sh, src);
        put(sh, L" -> ");
        put(sh, path_base(final));
        put(sh, L"\r\n");
        return;
    }

    put(sh, mode == XFER_COPY ? L"\r\nCopied " : L"\r\nMoved ");
    put_count(sh, stats.files, L"file", L"files");
    if (srcInfo->isDir) {
        put(sh, L" and ");
        put_count(sh, stats.dirs, L"folder", L"folders");
    }
    put(sh, L" to ");
    put(sh, final);
    put(sh, L"\r\n");
}

// copy / move: <source> <destination folder>
static void cmd_copy_move(SHELL *sh, CHAR16 **argv, int mode) {
    CHAR16 srcPath[256];
    CHAR16 dstPath[256];
    CHAR16 finalPath[256];
    CHAR16 parent[256];
    ITEM_INFO srcInfo;
    ITEM_INFO dstInfo;
    EFI_FILE_PROTOCOL *root = 0;

    if (!normalize_path(sh->cwd, argv[1], srcPath, 256) || !normalize_path(sh->cwd, argv[2], dstPath, 256)) {
        put_err(sh, L"\r\n[X] That path is too long.\r\n");
        return;
    }
    if (!open_volume(sh->device, sh->st, &root)) {
        put_err(sh, L"\r\n[X] Could not open the file system.\r\n");
        return;
    }

    if (!fs_stat(root, srcPath, &srcInfo)) {
        put_not_found(sh, argv[1]);
        goto done;
    }
    if (is_root_path(srcPath)) {
        put_err(sh, mode == XFER_COPY ? L"\r\n[X] The root folder cannot be copied.\r\n"
                                      : L"\r\n[X] The root folder cannot be moved.\r\n");
        goto done;
    }

    if (fs_stat(root, dstPath, &dstInfo)) {
        if (dstInfo.isDir) {
            // Into an existing folder, keeping the original name.
            if (!path_join(dstPath, path_base(srcPath), finalPath, 256)) {
                put_err(sh, L"\r\n[X] That path is too long.\r\n");
                goto done;
            }
        } else {
            if (srcInfo.isDir) {
                put_err(sh, L"\r\n[X] A folder cannot be copied onto a file.\r\n");
                goto done;
            }
            // An existing file: it becomes the target to overwrite.
            str_set(finalPath, 256, dstPath);
        }
    } else {
        // Not there yet: the last part is the new name, its folder must exist.
        path_parent(dstPath, parent);
        if (!fs_stat(root, parent, &dstInfo) || !dstInfo.isDir) {
            put_err(sh, L"\r\n[X] Destination folder not found: ");
            put(sh, parent);
            put(sh, L"\r\n");
            goto done;
        }
        str_set(finalPath, 256, dstPath);
    }

    transfer(sh, root, srcPath, &srcInfo, finalPath, mode);

done:
    root->Close(root);
}

static void cmd_copy(SHELL *sh, int argc, CHAR16 **argv, const CHAR16 *rest) {
    (void)argc; (void)rest;
    cmd_copy_move(sh, argv, XFER_COPY);
}

static void cmd_move(SHELL *sh, int argc, CHAR16 **argv, const CHAR16 *rest) {
    (void)argc; (void)rest;
    cmd_copy_move(sh, argv, XFER_MOVE);
}

// rename: <file or folder> <new name>   (the new name stays in the same folder)
static void cmd_rename(SHELL *sh, int argc, CHAR16 **argv, const CHAR16 *rest) {
    (void)argc; (void)rest;
    CHAR16 srcPath[256];
    CHAR16 parent[256];
    CHAR16 finalPath[256];
    ITEM_INFO srcInfo;
    EFI_FILE_PROTOCOL *root = 0;
    const CHAR16 *newName = argv[2];

    for (int i = 0; newName[i]; i++) {
        if (newName[i] == L'\\' || newName[i] == L'/') {
            put_err(sh, L"\r\n[X] The new name cannot contain a folder path. Use move to put it somewhere else.\r\n");
            return;
        }
    }
    if (newName[0] == 0 || is_dot_name(newName)) {
        put_err(sh, L"\r\n[X] That is not a valid name.\r\n");
        return;
    }
    if (!normalize_path(sh->cwd, argv[1], srcPath, 256)) {
        put_err(sh, L"\r\n[X] That path is too long.\r\n");
        return;
    }
    if (!open_volume(sh->device, sh->st, &root)) {
        put_err(sh, L"\r\n[X] Could not open the file system.\r\n");
        return;
    }

    if (!fs_stat(root, srcPath, &srcInfo)) {
        put_not_found(sh, argv[1]);
        goto done;
    }
    if (is_root_path(srcPath)) {
        put_err(sh, L"\r\n[X] The root folder cannot be renamed.\r\n");
        goto done;
    }

    path_parent(srcPath, parent);
    if (!path_join(parent, newName, finalPath, 256)) {
        put_err(sh, L"\r\n[X] That name is too long.\r\n");
        goto done;
    }

    transfer(sh, root, srcPath, &srcInfo, finalPath, XFER_RENAME);

done:
    root->Close(root);
}

// ============================================================================
// FILE AND TEXT COMMANDS
// ============================================================================


// ---- touch -----------------------------------------------------------------

static void cmd_touch(SHELL *sh, int argc, CHAR16 **argv, const CHAR16 *rest) {
    (void)rest;
    EFI_FILE_PROTOCOL *root = 0;
    if (!open_volume(sh->device, sh->st, &root)) {
        put_err(sh, L"\r\n[X] Could not open the file system.\r\n");
        return;
    }
    put(sh, L"\r\n");
    for (int i = 1; i < argc; i++) {
        CHAR16 path[256], parent[256];
        ITEM_INFO info;
        if (!normalize_path(sh->cwd, argv[i], path, 256)) {
            put_err(sh, L"[X] That path is too long.\r\n");
            continue;
        }
        if (fs_stat(root, path, &info)) {
            put(sh, L"Already exists, left unchanged: ");
            put(sh, path);
            put(sh, L"\r\n");
            continue;
        }
        path_parent(path, parent);
        if (!fs_stat(root, parent, &info) || !info.isDir) {
            put_err(sh, L"[X] The parent folder does not exist: ");
            put(sh, parent);
            put(sh, L"\r\n");
            continue;
        }
        if (is_protected(path) && !protected_prompt(sh, FALSE, L"create")) {
            put(sh, L"Skipped: ");
            put(sh, path);
            put(sh, L"\r\n");
            continue;
        }
        EFI_FILE_PROTOCOL *f = 0;
        if (root->Open(root, &f, path, EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE | EFI_FILE_MODE_CREATE, 0) != EFI_SUCCESS) {
            put_err(sh, L"[X] Could not create the file. The name may contain characters that are not allowed.\r\n");
            continue;
        }
        f->Close(f);
        put(sh, L"Created file: ");
        put(sh, path);
        put(sh, L"\r\n");
    }
    root->Close(root);
}

// ---- more, head, tail ------------------------------------------------------

static void cmd_more(SHELL *sh, int argc, CHAR16 **argv, const CHAR16 *rest) {
    UINT8 *data; UINTN size;
    if (!load_file(sh, pick_arg(argc, argv, rest), &data, &size)) return;
    PAGER pg;
    pager_init(&pg, sh);
    put(sh, L"\r\n");
    const UINT8 *cur = data, *end = data + size;
    CHAR16 line[512];
    if (size == 0) put(sh, L"(the file is empty)\r\n");
    while (text_line(&cur, end, line, 512)) {
        if (!pager_line(&pg, line)) break;
    }
    free_file(sh, data);
}

static void head_tail(SHELL *sh, int argc, CHAR16 **argv, BOOLEAN tail) {
    UINT64 n = 10;
    if (argc == 3 && (!parse_u64(argv[2], &n) || n == 0)) {
        put_err(sh, L"\r\n[X] The number of lines must be a number greater than zero.\r\n");
        return;
    }
    UINT8 *data; UINTN size;
    if (!load_file(sh, argv[1], &data, &size)) return;

    const UINT8 *cur = data, *end = data + size;
    if (tail) {
        UINT64 total = count_lines(data, size);
        UINT64 skip = (total > n) ? total - n : 0;
        while (skip > 0 && cur < end) {
            if (*cur++ == '\n') skip--;
        }
    }
    PAGER pg;
    pager_init(&pg, sh);
    put(sh, L"\r\n");
    CHAR16 line[512];
    UINT64 shown = 0;
    if (size == 0) put(sh, L"(the file is empty)\r\n");
    while ((tail || shown < n) && text_line(&cur, end, line, 512)) {
        if (!pager_line(&pg, line)) break;
        shown++;
    }
    free_file(sh, data);
}

static void cmd_head(SHELL *sh, int argc, CHAR16 **argv, const CHAR16 *rest) { (void)rest; head_tail(sh, argc, argv, FALSE); }
static void cmd_tail(SHELL *sh, int argc, CHAR16 **argv, const CHAR16 *rest) { (void)rest; head_tail(sh, argc, argv, TRUE); }

// ---- count -----------------------------------------------------------------

static void cmd_count(SHELL *sh, int argc, CHAR16 **argv, const CHAR16 *rest) {
    UINT8 *data; UINTN size;
    if (!load_file(sh, pick_arg(argc, argv, rest), &data, &size)) return;
    UINT64 words = 0;
    BOOLEAN inWord = FALSE;
    for (UINTN i = 0; i < size; i++) {
        UINT8 c = data[i];
        BOOLEAN space = (c == ' ' || c == '\t' || c == '\r' || c == '\n');
        if (!space && !inWord) words++;
        inWord = !space;
    }
    put(sh, L"\r\n  Lines: "); put_num(sh, count_lines(data, size));
    put(sh, L"\r\n  Words: "); put_num(sh, words);
    put(sh, L"\r\n  Bytes: "); put_num(sh, size);
    put(sh, L"\r\n");
    free_file(sh, data);
}

// ---- sort ------------------------------------------------------------------

typedef struct { const UINT8 *p; UINT32 len; } LINE_REF;

static int line_cmp(const LINE_REF *a, const LINE_REF *b) {
    UINT32 n = a->len < b->len ? a->len : b->len;
    for (UINT32 i = 0; i < n; i++) {
        CHAR16 x = fold_case(a->p[i]), y = fold_case(b->p[i]);
        if (x != y) return (int)x - (int)y;
    }
    if (a->len != b->len) return a->len < b->len ? -1 : 1;
    return 0;
}

static void cmd_sort(SHELL *sh, int argc, CHAR16 **argv, const CHAR16 *rest) {
    (void)rest;
    BOOLEAN reverse = FALSE;
    if (argc == 3) {
        if (str_cmp_nocase(argv[2], L"reverse") != 0) {
            put_err(sh, L"\r\n[X] The only option is: reverse\r\n");
            return;
        }
        reverse = TRUE;
    }
    UINT8 *data; UINTN size;
    if (!load_file(sh, argv[1], &data, &size)) return;

    UINT64 n = count_lines(data, size);
    if (n == 0) { put(sh, L"\r\n(the file is empty)\r\n"); free_file(sh, data); return; }
    if (n > 100000) {
        put_err(sh, L"\r\n[X] Too many lines to sort (limit 100000).\r\n");
        free_file(sh, data);
        return;
    }
    LINE_REF *lines = 0;
    if (sh->st->BootServices->AllocatePool(EfiLoaderData, (UINTN)n * sizeof(LINE_REF), (void **)&lines) != EFI_SUCCESS) {
        put_err(sh, L"\r\n[X] Not enough memory to sort that file.\r\n");
        free_file(sh, data);
        return;
    }
    UINTN count = 0, start = 0;
    for (UINTN i = 0; i <= size && count < n; i++) {
        if (i == size || data[i] == '\n') {
            if (i == size && start == size) break;
            UINTN len = i - start;
            if (len > 0 && data[start + len - 1] == '\r') len--;
            lines[count].p = data + start;
            lines[count].len = (UINT32)len;
            count++;
            start = i + 1;
        }
    }
    // Shell sort: no recursion, no extra memory.
    for (UINTN gap = count / 2; gap > 0; gap /= 2) {
        for (UINTN i = gap; i < count; i++) {
            LINE_REF t = lines[i];
            UINTN j = i;
            while (j >= gap && line_cmp(&lines[j - gap], &t) > 0) { lines[j] = lines[j - gap]; j -= gap; }
            lines[j] = t;
        }
    }
    PAGER pg;
    pager_init(&pg, sh);
    put(sh, L"\r\n");
    for (UINTN k = 0; k < count; k++) {
        const LINE_REF *r = &lines[reverse ? count - 1 - k : k];
        const UINT8 *cur = r->p, *end = r->p + r->len;
        CHAR16 line[512];
        BOOLEAN any = FALSE;
        while (text_line(&cur, end, line, 512)) { any = TRUE; if (!pager_line(&pg, line)) goto out; }
        if (!any && !pager_line(&pg, L"")) break;
    }
out:
    sh->st->BootServices->FreePool(lines);
    free_file(sh, data);
}

// ---- compare ---------------------------------------------------------------

static void cmd_compare(SHELL *sh, int argc, CHAR16 **argv, const CHAR16 *rest) {
    (void)argc; (void)rest;
    UINT8 *a, *b; UINTN sa, sb;
    if (!load_file(sh, argv[1], &a, &sa)) return;
    if (!load_file(sh, argv[2], &b, &sb)) { free_file(sh, a); return; }

    UINTN common = sa < sb ? sa : sb, first = common;
    UINT64 diffs = 0;
    for (UINTN i = 0; i < common; i++) {
        if (a[i] != b[i]) { if (diffs == 0) first = i; diffs++; }
    }
    if (diffs == 0 && sa == sb) {
        put(sh, L"\r\nThe files are identical (");
        put_num(sh, sa);
        put(sh, L" bytes).\r\n");
    } else {
        put(sh, L"\r\nThe files are different.\r\n");
        put(sh, L"  Sizes: "); put_num(sh, sa); put(sh, L" and "); put_num(sh, sb); put(sh, L" bytes\r\n");
        if (diffs > 0) {
            put(sh, L"  First difference at byte "); put_num(sh, first);
            put(sh, L" (0x"); put_hex(sh, first, 8); put(sh, L"): 0x");
            put_hex(sh, a[first], 2); put(sh, L" and 0x"); put_hex(sh, b[first], 2);
            put(sh, L"\r\n  Differing bytes in the shared part: "); put_num(sh, diffs);
            put(sh, L"\r\n");
        } else {
            put(sh, L"  The shorter file matches the start of the longer one.\r\n");
        }
    }
    free_file(sh, a);
    free_file(sh, b);
}

// ---- checksum --------------------------------------------------------------

static void cmd_checksum(SHELL *sh, int argc, CHAR16 **argv, const CHAR16 *rest) {
    UINT8 *data; UINTN size;
    const CHAR16 *arg = pick_arg(argc, argv, rest);
    if (!load_file(sh, arg, &data, &size)) return;
    put(sh, L"\r\nCRC-32: ");
    put_hex(sh, crc32_bytes(data, size), 8);
    put(sh, L"   ("); put_num(sh, size); put(sh, L" bytes)  "); put(sh, arg);
    put(sh, L"\r\n");
    free_file(sh, data);
}

// ---- hexdump ---------------------------------------------------------------

static void cmd_hexdump(SHELL *sh, int argc, CHAR16 **argv, const CHAR16 *rest) {
    (void)rest;
    UINT64 offset = 0, length = 0xFFFFFFFFFFFFFFFFULL;
    if (argc >= 3 && !parse_u64(argv[2], &offset)) {
        put_err(sh, L"\r\n[X] The offset must be a number (decimal, or hex such as 0x100).\r\n");
        return;
    }
    if (argc >= 4 && !parse_u64(argv[3], &length)) {
        put_err(sh, L"\r\n[X] The length must be a number (decimal, or hex such as 0x100).\r\n");
        return;
    }
    UINT8 *data; UINTN size;
    if (!load_file(sh, argv[1], &data, &size)) return;
    if (size == 0) { put(sh, L"\r\n(the file is empty)\r\n"); free_file(sh, data); return; }
    if (offset >= size) {
        put_err(sh, L"\r\n[X] The offset is past the end of the file (");
        put_num(sh, size);
        put(sh, L" bytes).\r\n");
        free_file(sh, data);
        return;
    }
    UINT64 end = (length > size - offset) ? size : offset + length;

    PAGER pg;
    pager_init(&pg, sh);
    put(sh, L"\r\n");
    for (UINT64 pos = offset; pos < end; pos += 16) {
        CHAR16 line[96];
        int n = 0;
        CHAR16 tmp[12];
        hex_str(pos, 8, tmp);
        for (int i = 0; i < 8; i++) line[n++] = tmp[i];
        line[n++] = L' '; line[n++] = L' ';
        for (int i = 0; i < 16; i++) {
            if (pos + i < end) {
                hex_str(data[pos + i], 2, tmp);
                line[n++] = tmp[0]; line[n++] = tmp[1];
            } else {
                line[n++] = L' '; line[n++] = L' ';
            }
            line[n++] = L' ';
            if (i == 7) line[n++] = L' ';
        }
        line[n++] = L'|';
        for (int i = 0; i < 16 && pos + i < end; i++) {
            UINT8 c = data[pos + i];
            line[n++] = (c >= 32 && c < 127) ? c : L'.';
        }
        line[n++] = L'|';
        line[n] = 0;
        if (!pager_line(&pg, line)) break;
    }
    free_file(sh, data);
}

// ---- find ------------------------------------------------------------------

typedef struct {
    PAGER   pg;
    const CHAR16 *pattern;   // already has wildcards
    UINT64  found;
} FIND_CTX;

static void find_walk(EFI_FILE_PROTOCOL *root, const CHAR16 *dirPath, FIND_CTX *c, int depth) {
    EFI_FILE_PROTOCOL *dir = 0;
    UINT64 buf[128];
    if (root->Open(root, &dir, (CHAR16 *)dirPath, EFI_FILE_MODE_READ, 0) != EFI_SUCCESS) return;
    EFI_FILE_INFO *fi;
    while (!c->pg.quit && (fi = dir_next(dir, buf, sizeof buf)) != 0) {
        CHAR16 child[256];
        BOOLEAN isDir = (fi->Attribute & EFI_FILE_DIRECTORY) ? TRUE : FALSE;
        if (!path_join(dirPath, fi->FileName, child, 256)) continue;
        if (wild_match(c->pattern, fi->FileName)) {
            CHAR16 shown[260];
            str_set(shown, 260, child);
            if (isDir) str_cat(shown, 260, L"\\");
            c->found++;
            if (!pager_line(&c->pg, shown)) break;
        }
        if (isDir && depth < MAX_TREE_DEPTH) find_walk(root, child, c, depth + 1);
    }
    dir->Close(dir);
}

static void cmd_find(SHELL *sh, int argc, CHAR16 **argv, const CHAR16 *rest) {
    (void)rest;
    CHAR16 pattern[260], start[256];
    ITEM_INFO info;
    EFI_FILE_PROTOCOL *root = 0;

    if (has_wildcard(argv[1])) str_set(pattern, 260, argv[1]);
    else { str_set(pattern, 260, L"*"); str_cat(pattern, 260, argv[1]); str_cat(pattern, 260, L"*"); }

    if (argc == 3) {
        if (!normalize_path(sh->cwd, argv[2], start, 256)) { put_err(sh, L"\r\n[X] That path is too long.\r\n"); return; }
    } else {
        str_set(start, 256, sh->cwd);
    }
    if (!open_volume(sh->device, sh->st, &root)) { put_err(sh, L"\r\n[X] Could not open the file system.\r\n"); return; }
    if (!fs_stat(root, start, &info) || !info.isDir) {
        put_err(sh, L"\r\n[X] Not a folder: ");
        put(sh, start);
        put(sh, L"\r\n");
        root->Close(root);
        return;
    }
    FIND_CTX ctx;
    ctx.pattern = pattern;
    ctx.found = 0;
    pager_init(&ctx.pg, sh);
    put(sh, L"\r\n");
    find_walk(root, start, &ctx, 0);
    root->Close(root);
    if (!ctx.pg.quit) {
        if (ctx.found == 0) put(sh, L"Nothing found.\r\n");
        else { put_count(sh, ctx.found, L"match", L"matches"); put(sh, L"\r\n"); }
    }
}

// ---- tree ------------------------------------------------------------------

typedef struct {
    PAGER   pg;
    UINT64  files;
    UINT64  dirs;
} TREE_CTX;

static void tree_walk(EFI_FILE_PROTOCOL *root, const CHAR16 *dirPath, CHAR16 *prefix, TREE_CTX *c, int depth) {
    EFI_FILE_PROTOCOL *dir = 0;
    UINT64 buf[128];
    CHAR16 curName[256], nextName[256];
    BOOLEAN curDir = FALSE, nextDir = FALSE;
    if (root->Open(root, &dir, (CHAR16 *)dirPath, EFI_FILE_MODE_READ, 0) != EFI_SUCCESS) return;

    EFI_FILE_INFO *fi = dir_next(dir, buf, sizeof buf);
    BOOLEAN have = FALSE;
    if (fi) { str_set(curName, 256, fi->FileName); curDir = (fi->Attribute & EFI_FILE_DIRECTORY) ? TRUE : FALSE; have = TRUE; }

    while (have && !c->pg.quit) {
        BOOLEAN haveNext = FALSE;
        fi = dir_next(dir, buf, sizeof buf);
        if (fi) { str_set(nextName, 256, fi->FileName); nextDir = (fi->Attribute & EFI_FILE_DIRECTORY) ? TRUE : FALSE; haveNext = TRUE; }

        CHAR16 line[300];
        str_set(line, 300, prefix);
        str_cat(line, 300, haveNext ? L"|-- " : L"\\-- ");
        str_cat(line, 300, curName);
        if (curDir) str_cat(line, 300, L"\\");
        if (curDir) c->dirs++; else c->files++;
        if (!pager_line(&c->pg, line)) break;

        if (curDir) {
            if (depth >= MAX_TREE_DEPTH) {
                CHAR16 more[120];
                str_set(more, 120, prefix);
                str_cat(more, 120, haveNext ? L"|   ..." : L"    ...");
                if (!pager_line(&c->pg, more)) break;
            } else {
                CHAR16 child[256], sub[100];
                if (path_join(dirPath, curName, child, 256)) {
                    str_set(sub, 100, prefix);
                    str_cat(sub, 100, haveNext ? L"|   " : L"    ");
                    tree_walk(root, child, sub, c, depth + 1);
                }
            }
        }
        if (haveNext) { str_set(curName, 256, nextName); curDir = nextDir; }
        have = haveNext;
    }
    dir->Close(dir);
}

static void cmd_tree(SHELL *sh, int argc, CHAR16 **argv, const CHAR16 *rest) {
    CHAR16 start[256];
    ITEM_INFO info;
    EFI_FILE_PROTOCOL *root = 0;
    const CHAR16 *arg = pick_arg(argc, argv, rest);

    if (argc == 1) str_set(start, 256, sh->cwd);
    else if (!normalize_path(sh->cwd, arg, start, 256)) { put_err(sh, L"\r\n[X] That path is too long.\r\n"); return; }

    if (!open_volume(sh->device, sh->st, &root)) { put_err(sh, L"\r\n[X] Could not open the file system.\r\n"); return; }
    if (!fs_stat(root, start, &info) || !info.isDir) {
        put_err(sh, L"\r\n[X] Not a folder: ");
        put(sh, start);
        put(sh, L"\r\n");
        root->Close(root);
        return;
    }
    TREE_CTX ctx;
    ctx.files = ctx.dirs = 0;
    pager_init(&ctx.pg, sh);
    put(sh, L"\r\n");
    if (!pager_line(&ctx.pg, start)) { root->Close(root); return; }
    CHAR16 prefix[100];
    prefix[0] = 0;
    tree_walk(root, start, prefix, &ctx, 0);
    root->Close(root);
    if (!ctx.pg.quit) {
        put(sh, L"\r\n");
        put_count(sh, ctx.dirs, L"folder", L"folders");
        put(sh, L", ");
        put_count(sh, ctx.files, L"file", L"files");
        put(sh, L"\r\n");
    }
}

// ---- search (text inside files) --------------------------------------------

typedef struct {
    PAGER   pg;
    const CHAR16 *needle;
    UINT64  hits;
} SEARCH_CTX;

// Returns FALSE when the user quit the pager.
static BOOLEAN search_one(SHELL *sh, SEARCH_CTX *c, const CHAR16 *shownName, const CHAR16 *arg, BOOLEAN prefixName) {
    UINT8 *data; UINTN size;
    if (!load_file(sh, arg, &data, &size)) return TRUE;
    const UINT8 *cur = data, *end = data + size;
    CHAR16 line[512], out[800];
    UINT64 lineNo = 0;
    BOOLEAN keepGoing = TRUE;
    for (;;) {
        BOOLEAN continued = (cur > data && cur[-1] != '\n');      // the rest of a line that was too long for one piece
        if (!text_line(&cur, end, line, 512)) break;
        if (!continued) lineNo++;
        if (!contains_nocase(line, c->needle)) continue;
        c->hits++;
        CHAR16 num[32];
        scitoa(lineNo, num);
        out[0] = 0;
        if (prefixName) { str_cat(out, 800, shownName); str_cat(out, 800, L":"); }
        str_cat(out, 800, num);
        str_cat(out, 800, L": ");
        str_cat(out, 800, line);
        if (!pager_line(&c->pg, out)) { keepGoing = FALSE; break; }
    }
    free_file(sh, data);
    return keepGoing;
}

static void cmd_search(SHELL *sh, int argc, CHAR16 **argv, const CHAR16 *rest) {
    (void)rest;
    SEARCH_CTX ctx;
    ctx.needle = argv[1];
    ctx.hits = 0;

    if (argc == 3) {
        CHAR16 path[256];
        ITEM_INFO info;
        if (!resolve_item(sh, argv[2], path, &info, TRUE)) return;
        pager_init(&ctx.pg, sh);
        put(sh, L"\r\n");
        search_one(sh, &ctx, argv[2], argv[2], FALSE);
    } else {
        // No file given: look in every file of the current folder.
        EFI_FILE_PROTOCOL *root = 0, *dir = 0;
        UINT64 buf[128];
        if (!open_volume(sh->device, sh->st, &root)) { put_err(sh, L"\r\n[X] Could not open the file system.\r\n"); return; }
        if (root->Open(root, &dir, sh->cwd, EFI_FILE_MODE_READ, 0) != EFI_SUCCESS) { root->Close(root); put_err(sh, L"\r\n[X] Could not open the current folder.\r\n"); return; }
        pager_init(&ctx.pg, sh);
        put(sh, L"\r\n");
        EFI_FILE_INFO *fi;
        while ((fi = dir_next(dir, buf, sizeof buf)) != 0) {
            if (fi->Attribute & EFI_FILE_DIRECTORY) continue;
            CHAR16 name[256];
            str_set(name, 256, fi->FileName);
            if (!search_one(sh, &ctx, name, name, TRUE)) break;
        }
        dir->Close(dir);
        root->Close(root);
    }
    if (!ctx.pg.quit) {
        if (ctx.hits == 0) put(sh, L"No matching lines.\r\n");
        else { put_count(sh, ctx.hits, L"matching line", L"matching lines"); put(sh, L"\r\n"); }
    }
}

// ---- write and append ------------------------------------------------------

// Checks the target of write/append and asks for confirmation where needed.
// Returns FALSE (after printing why) if nothing should be written.
static BOOLEAN prepare_write(SHELL *sh, const CHAR16 *arg, CHAR16 *path, BOOLEAN append) {
    CHAR16 parent[256];
    ITEM_INFO info;
    EFI_FILE_PROTOCOL *root = 0;
    BOOLEAN exists, ok = FALSE;

    if (!normalize_path(sh->cwd, arg, path, 256)) { put_err(sh, L"\r\n[X] That path is too long.\r\n"); return FALSE; }
    if (!open_volume(sh->device, sh->st, &root)) { put_err(sh, L"\r\n[X] Could not open the file system.\r\n"); return FALSE; }

    exists = fs_stat(root, path, &info);
    if (exists && info.isDir) {
        put_err(sh, L"\r\n[X] That is a folder, not a file: ");
        put(sh, arg);
        put(sh, L"\r\n");
        goto done;
    }
    path_parent(path, parent);
    if (!fs_stat(root, parent, &info) || !info.isDir) {
        put_err(sh, L"\r\n[X] The parent folder does not exist: ");
        put(sh, parent);
        put(sh, L"\r\n");
        goto done;
    }
    if (is_protected(path)) {
        if (!protected_prompt(sh, FALSE, append ? L"add to" : L"overwrite")) { put_cancelled(sh); goto done; }
    } else if (exists && !append) {
        if (!ask_yes_no(sh, L"That file already exists. Replace its contents? [Y] or [N]:", 0x0E)) { put_cancelled(sh); goto done; }
    }
    ok = TRUE;
done:
    root->Close(root);
    return ok;
}

// Writes `text` plus a line break. append=FALSE replaces the file.
static BOOLEAN write_text(SHELL *sh, const CHAR16 *path, const CHAR16 *text, BOOLEAN append) {
    EFI_FILE_PROTOCOL *root = 0, *f = 0;
    ITEM_INFO info;
    UINTN len = (UINTN)str_len(text);
    UINT8 *buf = 0;
    BOOLEAN ok = FALSE;

    if (sh->st->BootServices->AllocatePool(EfiLoaderData, len + 2, (void **)&buf) != EFI_SUCCESS) return FALSE;
    for (UINTN i = 0; i < len; i++) buf[i] = (text[i] < 256) ? (UINT8)text[i] : (UINT8)'?';
    buf[len] = '\r';
    buf[len + 1] = '\n';

    if (open_volume(sh->device, sh->st, &root)) {
        BOOLEAN exists = fs_stat(root, path, &info);
        BOOLEAN proceed = TRUE;
        if (exists && !append) proceed = (fs_delete(root, path) == EFI_SUCCESS);   // CREATE does not truncate
        if (proceed && root->Open(root, &f, (CHAR16 *)path, EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE | EFI_FILE_MODE_CREATE, 0) == EFI_SUCCESS) {
            UINTN n = len + 2;
            ok = TRUE;
            if (append && exists && f->SetPosition(f, info.size) != EFI_SUCCESS) ok = FALSE;
            if (ok && (f->Write(f, &n, buf) != EFI_SUCCESS || n != len + 2)) ok = FALSE;
            f->Close(f);
        }
        root->Close(root);
    }
    sh->st->BootServices->FreePool(buf);
    return ok;
}

static void write_or_append(SHELL *sh, const CHAR16 *rest, BOOLEAN append, const CHAR16 *fileArg) {
    CHAR16 path[256];
    const CHAR16 *text = skip_word(rest);
    if (!prepare_write(sh, fileArg, path, append)) return;
    if (!write_text(sh, path, text, append)) {
        put_err(sh, L"\r\n[X] Could not write to the file.\r\n");
        return;
    }
    put(sh, append ? L"\r\nAdded a line to: " : L"\r\nWrote: ");
    put(sh, path);
    put(sh, L"\r\n");
}

static void cmd_write(SHELL *sh, int argc, CHAR16 **argv, const CHAR16 *rest) { (void)argc; write_or_append(sh, rest, FALSE, argv[1]); }
static void cmd_append(SHELL *sh, int argc, CHAR16 **argv, const CHAR16 *rest) { (void)argc; write_or_append(sh, rest, TRUE, argv[1]); }

// ---- attributes ------------------------------------------------------------

static void put_yes_no(SHELL *sh, const CHAR16 *label, BOOLEAN v) {
    put(sh, label);
    put(sh, v ? L"yes\r\n" : L"no\r\n");
}

static void cmd_attributes(SHELL *sh, int argc, CHAR16 **argv, const CHAR16 *rest) {
    (void)rest;
    CHAR16 path[256];
    ITEM_INFO info;
    UINT64 add = 0, remove = 0;
    EFI_GUID infoGuid = EFI_FILE_INFO_GUID;

    for (int i = 2; i < argc; i++) {
        const CHAR16 *a = argv[i];
        UINT64 bit = 0;
        if ((a[0] == L'+' || a[0] == L'-') && a[1] && !a[2]) {
            switch (fold_case(a[1])) {
                case L'R': bit = EFI_FILE_READ_ONLY; break;
                case L'H': bit = EFI_FILE_HIDDEN;    break;
                case L'S': bit = EFI_FILE_SYSTEM;    break;
                case L'A': bit = EFI_FILE_ARCHIVE;   break;
            }
        }
        if (!bit) {
            put_err(sh, L"\r\n[X] Not understood: ");
            put(sh, a);
            put(sh, L"\r\n    Use +r/-r (read-only), +h/-h (hidden), +s/-s (system), +a/-a (archive).\r\n");
            return;
        }
        if (a[0] == L'+') add |= bit; else remove |= bit;
    }
    if (!resolve_item(sh, argv[1], path, &info, FALSE)) return;

    EFI_FILE_PROTOCOL *root = 0, *f = 0;
    UINT64 buf[128];
    UINTN size;
    BOOLEAN changing = (add | remove) != 0;
    if (!open_volume(sh->device, sh->st, &root)) { put_err(sh, L"\r\n[X] Could not open the file system.\r\n"); return; }

    if (changing && is_protected(path) && !protected_prompt(sh, info.isDir, L"change the attributes of")) {
        put_cancelled(sh);
        root->Close(root);
        return;
    }
    UINT64 mode = EFI_FILE_MODE_READ | (changing ? EFI_FILE_MODE_WRITE : 0);
    if (root->Open(root, &f, path, mode, 0) != EFI_SUCCESS) {
        put_err(sh, L"\r\n[X] Could not open it for changing (the disk may be read-only).\r\n");
        root->Close(root);
        return;
    }
    size = sizeof buf;
    if (f->GetInfo(f, &infoGuid, &size, buf) != EFI_SUCCESS) {
        put_err(sh, L"\r\n[X] Could not read the attributes.\r\n");
        goto done;
    }
    EFI_FILE_INFO *fi = (EFI_FILE_INFO *)buf;
    if (changing) {
        fi->Attribute = (fi->Attribute & ~remove) | add;
        if (f->SetInfo(f, &infoGuid, (UINTN)fi->Size, fi) != EFI_SUCCESS) {
            put_err(sh, L"\r\n[X] The attributes could not be changed.\r\n");
            goto done;
        }
        size = sizeof buf;
        if (f->GetInfo(f, &infoGuid, &size, buf) != EFI_SUCCESS) goto done;
    }
    put(sh, L"\r\nAttributes of ");
    put(sh, path);
    put(sh, L":\r\n");
    put_yes_no(sh, L"  Read-only: ", (fi->Attribute & EFI_FILE_READ_ONLY) != 0);
    put_yes_no(sh, L"  Hidden:    ", (fi->Attribute & EFI_FILE_HIDDEN) != 0);
    put_yes_no(sh, L"  System:    ", (fi->Attribute & EFI_FILE_SYSTEM) != 0);
    put_yes_no(sh, L"  Archive:   ", (fi->Attribute & EFI_FILE_ARCHIVE) != 0);
    put_yes_no(sh, L"  Folder:    ", (fi->Attribute & EFI_FILE_DIRECTORY) != 0);
done:
    f->Close(f);
    root->Close(root);
}


// ============================================================================
// COMMAND TABLE AND MODULE HEADER
//    To add a command: write a cmd_xxx function above and add one line here.
//    `label` is what a wrong call prints as Usage. The first line of `details`
//    is the one-line summary that "help <group>" shows.
//    minArgs/maxArgs count the arguments after the command name (-1 = no limit).
// ============================================================================

static const CMD commands[] = {
    { L"cd",         L"cd [folder, dir, or ..]", CAT_FILES,
      L"Changes the current folder. Use .. to go up, or a full path such as \\EFI\\BOOT.\r\nWith no folder it shows the current one.",
      cmd_cd, 0, -1 },
    { L"list",       L"list", CAT_FILES,
      L"Lists the files and folders in the current folder.",
      cmd_list, 0, 0 },
    { L"type",       L"type [filename]", CAT_FILES,
      L"Shows the contents of a text file (the first 4095 bytes).",
      cmd_type, 1, -1 },
    { L"copy",       L"copy [source] [destination]", CAT_FILES,
      L"Copies a file or folder into the destination folder, keeping its name.\r\nIf the destination does not exist yet, it becomes the new name.\r\nExample: copy \\kernel.bin \\EFI",
      cmd_copy, 2, 2 },
    { L"move",       L"move [source] [destination]", CAT_FILES,
      L"Moves a file or folder into the destination folder.\r\nExample: move \\EFI\\kernel.bin \\",
      cmd_move, 2, 2 },
    { L"del",        L"del [file or folder]", CAT_FILES,
      L"Deletes a file, or a folder and everything inside it.\r\nExamples: del testing.txt   or   del \\EFI\\BOOT\\bootx64.efi",
      cmd_del, 1, 1 },
    { L"mkdir",      L"mkdir [folder]", CAT_FILES,
      L"Creates a new folder. The folder that will contain it must already exist.",
      cmd_mkdir, 1, -1 },
    { L"rename",     L"rename [item] [new name]", CAT_FILES,
      L"Gives a file or folder a new name, keeping it in the same folder.\r\nExample: rename old.txt new.txt",
      cmd_rename, 2, 2 },
    { L"touch",      L"touch [file] ...", CAT_FILES,
      L"Creates empty files. Files that already exist are left alone.",
      cmd_touch, 1, -1 },
    { L"more",       L"more [file]", CAT_FILES,
      L"Shows a whole text file one screen at a time.",
      cmd_more, 1, -1 },
    { L"head",       L"head [file] [lines]", CAT_FILES,
      L"Shows the first lines of a text file (10 unless you give a number).",
      cmd_head, 1, 2 },
    { L"tail",       L"tail [file] [lines]", CAT_FILES,
      L"Shows the last lines of a text file (10 unless you give a number).",
      cmd_tail, 1, 2 },
    { L"count",      L"count [file]", CAT_FILES,
      L"Counts the lines, words and bytes in a file.",
      cmd_count, 1, -1 },
    { L"sort",       L"sort [file] [reverse]", CAT_FILES,
      L"Shows the lines of a text file in alphabetical order (add reverse for Z to A).\r\nThe file itself is not changed.",
      cmd_sort, 1, 2 },
    { L"compare",    L"compare [file1] [file2]", CAT_FILES,
      L"Tells you whether two files are identical, and where they first differ.",
      cmd_compare, 2, 2 },
    { L"checksum",   L"checksum [file]", CAT_FILES,
      L"Shows the CRC-32 checksum of a file, to check a copy is intact.",
      cmd_checksum, 1, -1 },
    { L"hexdump",    L"hexdump [file] [offset] [length]", CAT_FILES,
      L"Shows the bytes of a file in hex and as text, 16 per line.\r\nOffset and length are decimal or hex (0x100). Example: hexdump \\kernel.bin 0 256",
      cmd_hexdump, 1, 3 },
    { L"find",       L"find [name] [folder]", CAT_FILES,
      L"Finds files and folders by name in a folder and everything below it.\r\nUse * and ? as wildcards; without them it matches names containing the text.\r\nExamples: find boot   or   find *.efi \\EFI",
      cmd_find, 1, 2 },
    { L"search",     L"search [text] [file]", CAT_FILES,
      L"Shows the lines that contain the text, with their line numbers (case is ignored).\r\nWithout a file it searches every file in the current folder.",
      cmd_search, 1, 2 },
    { L"tree",       L"tree [folder]", CAT_FILES,
      L"Draws the folders and files below a folder as a tree.",
      cmd_tree, 0, -1 },
    { L"write",      L"write [file] [text]", CAT_FILES,
      L"Writes the text as the only line of a file, replacing what was there.\r\nExample: write notes.txt Buy milk",
      cmd_write, 2, -1 },
    { L"append",     L"append [file] [text]", CAT_FILES,
      L"Adds the text as a new line at the end of a file (creating it if needed).",
      cmd_append, 2, -1 },
    { L"attributes", L"attributes [item] [+r -r +h -h +s -s +a -a]", CAT_FILES,
      L"Shows a file's attributes, or changes them: r read-only, h hidden, s system, a archive.\r\nExample: attributes notes.txt +r",
      cmd_attributes, 1, 5 },
    // ---- Shell ----
};

// module.ld defines these two symbols at the first and last byte of the image.
extern char __module_base[];
extern char __module_end[];

// Must be the very first thing in the file: the core reads it before loading.
__attribute__((section(".modhdr"), used))
const MODULE_HEADER module_header = {
    MODULE_MAGIC, MODULE_ABI, sizeof(CMD), sizeof(SHELL),
    __module_base, __module_end,
    L"files", OS_VERSION,
    commands, sizeof(commands) / sizeof(commands[0]), 0
};
