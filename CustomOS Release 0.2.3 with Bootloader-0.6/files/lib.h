// ============================================================================
// lib.h - helpers shared by the core (kernel.c) and every module (mod_*.c).
//
// Everything here is static, so each image only contains the helpers it really
// uses. The core and each module are separate programs, so each one carries its
// own copy of the few it needs; they never call each other directly.
// ============================================================================
#ifndef LIB_H
#define LIB_H

#include "shell.h"
#include "cpu_info.h"
#include "memory.h"
#include "path.h"

// ============================================================================
// 0. COMPILER HELPERS AND BASIC TEXT OUTPUT
// ============================================================================

// GCC may emit calls to these even in freestanding code. Build with
// -fno-tree-loop-distribute-patterns so the loops below are never turned back
// into calls to themselves. They are the only non-static functions here: the
// compiler needs the symbols in every image.
void *memset(void *dest, int c, unsigned long long n) {
    unsigned char *p = (unsigned char *)dest;
    while (n--) *p++ = (unsigned char)c;
    return dest;
}

void *memcpy(void *dest, const void *src, unsigned long long n) {
    unsigned char *d = (unsigned char *)dest;
    const unsigned char *s = (const unsigned char *)src;
    while (n--) *d++ = *s++;
    return dest;
}

static void scprint(EFI_SYSTEM_TABLE *SystemTable, const unsigned short *String, unsigned long long Color) {
    SystemTable->ConOut->SetAttribute(SystemTable->ConOut, Color);
    SystemTable->ConOut->OutputString(SystemTable->ConOut, (unsigned short*)String);
}

static int scstrcmp(const unsigned short *s1, const unsigned short *s2) {
    while (*s1 && (*s1 == *s2)) { s1++; s2++; }
    return *s1 - *s2;
}

static int scstrncmp(const unsigned short *s1, const unsigned short *s2, unsigned long long n) {
    while (n && *s1 && (*s1 == *s2)) { s1++; s2++; n--; }
    if (n == 0) return 0;
    return *s1 - *s2;
}

static void scitoa(unsigned long long num, unsigned short *str) {
    int i = 0;
    if (num == 0) { str[i++] = L'0'; str[i] = 0; return; }
    while (num > 0) { str[i++] = L'0' + (num % 10); num /= 10; }
    str[i] = 0;
    for (int j = 0; j < i / 2; j++) {
        unsigned short temp = str[j]; str[j] = str[i - j - 1]; str[i - j - 1] = temp;
    }
}

static void strip_whitespace(unsigned short *str) {
    int len = 0;
    while (str[len]) len++;
    while (len > 0 && (str[len - 1] == L' ' || str[len - 1] == L'\r' || str[len - 1] == L'\n')) {
        str[len - 1] = 0;
        len--;
    }
}



// ============================================================================
// 1. STRING HELPERS
// ============================================================================

static int str_len(const CHAR16 *s) {
    int n = 0;
    while (s[n]) n++;
    return n;
}

// Replaces dst with src (truncating if it does not fit).
static void str_set(CHAR16 *dst, int max, const CHAR16 *src) {
    int i = 0;
    while (src[i] && i < max - 1) { dst[i] = src[i]; i++; }
    dst[i] = 0;
}

// Appends src to dst without ever writing past dst[max - 1].
static void str_cat(CHAR16 *dst, int max, const CHAR16 *src) {
    int d = str_len(dst);
    int i = 0;
    while (src[i] && d < max - 1) dst[d++] = src[i++];
    dst[d] = 0;
}

static void put(SHELL *sh, const CHAR16 *s)      { scprint(sh->st, s, *sh->color); }
static void put_err(SHELL *sh, const CHAR16 *s)  { scprint(sh->st, s, 0x0C); }

static void put_num(SHELL *sh, UINT64 n) {
    CHAR16 b[32];
    scitoa(n, b);
    put(sh, b);
}

// "1 file" / "3 files"
static void put_count(SHELL *sh, UINT64 n, const CHAR16 *one, const CHAR16 *many) {
    put_num(sh, n);
    put(sh, L" ");
    put(sh, n == 1 ? one : many);
}


// ============================================================================
// 3. PATH HELPERS (normalize_path itself lives in path.h)
// ============================================================================

static CHAR16 fold_case(CHAR16 c) {
    return (c >= L'a' && c <= L'z') ? (CHAR16)(c - 32) : c;
}

// FAT is case-insensitive, so paths are compared that way too.
static BOOLEAN path_eq(const CHAR16 *a, const CHAR16 *b) {
    while (*a && *b) {
        if (fold_case(*a) != fold_case(*b)) return FALSE;
        a++; b++;
    }
    return *a == *b;
}

// TRUE if `path` is `dir` itself or lies anywhere inside it.
static BOOLEAN path_within(const CHAR16 *path, const CHAR16 *dir) {
    int dl = str_len(dir);
    if (dl == 1 && dir[0] == L'\\') return TRUE;         // everything is inside the root
    for (int i = 0; i < dl; i++) {
        if (fold_case(path[i]) != fold_case(dir[i])) return FALSE;
    }
    return path[dl] == 0 || path[dl] == L'\\';
}

static BOOLEAN is_root_path(const CHAR16 *path) {
    return path[0] == L'\\' && path[1] == 0;
}

// Last component: "\a\b.txt" -> "b.txt"
static const CHAR16 *path_base(const CHAR16 *path) {
    const CHAR16 *base = path;
    for (const CHAR16 *p = path; *p; p++) {
        if (*p == L'\\') base = p + 1;
    }
    return base;
}

// "\a\b" -> "\a", "\a" -> "\"
static void path_parent(const CHAR16 *path, CHAR16 *out) {
    int last = 0;
    int i = 0;
    while (path[i]) {
        if (path[i] == L'\\') last = i;
        i++;
    }
    if (last == 0) {
        out[0] = L'\\';
        out[1] = 0;
        return;
    }
    for (int k = 0; k < last; k++) out[k] = path[k];
    out[last] = 0;
}

// "\a" + "b" -> "\a\b"   "\" + "b" -> "\b"
static BOOLEAN path_join(const CHAR16 *dir, const CHAR16 *name, CHAR16 *out, int max) {
    int len = 0;
    for (int i = 0; dir[i]; i++) {
        if (len >= max - 1) return FALSE;
        out[len++] = dir[i];
    }
    if (!(len == 1 && out[0] == L'\\')) {
        if (len >= max - 1) return FALSE;
        out[len++] = L'\\';
    }
    for (int i = 0; name[i]; i++) {
        if (len >= max - 1) return FALSE;
        out[len++] = name[i];
    }
    out[len] = 0;
    return TRUE;
}

static BOOLEAN is_dot_name(const CHAR16 *name) {
    return name[0] == L'.' && (name[1] == 0 || (name[1] == L'.' && name[2] == 0));
}

// ============================================================================
// 4. FILE SYSTEM LAYER
//    Every file command goes through these, so none of them repeats the
//    open-volume / open-file / query-info boilerplate.
// ============================================================================

#define MAX_TREE_DEPTH  12            // deepest folder nesting copy/delete will follow
#define COPY_BUF_SIZE   (64 * 1024)   // chunk size used when copying file data

typedef struct {
    BOOLEAN isDir;
    UINT64  size;
    CHAR16  name[256];   // the name exactly as stored on disk (correct case)
} ITEM_INFO;

typedef struct {
    UINT64  files;
    UINT64  dirs;
    BOOLEAN tooDeep;
} XFER_STATS;

static BOOLEAN open_volume(EFI_HANDLE DeviceHandle, EFI_SYSTEM_TABLE *SystemTable, EFI_FILE_PROTOCOL **root) {
    EFI_GUID fsGuid = EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_GUID;
    EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *fileSystem = 0;

    if (SystemTable->BootServices->HandleProtocol(DeviceHandle, &fsGuid, (void**)&fileSystem) != EFI_SUCCESS) return FALSE;
    return fileSystem->OpenVolume(fileSystem, root) == EFI_SUCCESS;
}

// Looks up `path` (absolute, from normalize_path) on an already open volume and
// reports whether it is a folder, its size and its real on-disk name.
static BOOLEAN fs_stat(EFI_FILE_PROTOCOL *root, const CHAR16 *path, ITEM_INFO *info) {
    EFI_FILE_PROTOCOL *handle = 0;
    UINT64 infoBuf[128];                    // 1 KB, 8-byte aligned
    UINTN infoSize = sizeof(infoBuf);
    EFI_GUID infoGuid = EFI_FILE_INFO_GUID;
    BOOLEAN ok = FALSE;

    if (root->Open(root, &handle, (CHAR16*)path, EFI_FILE_MODE_READ, 0) != EFI_SUCCESS) return FALSE;

    if (handle->GetInfo(handle, &infoGuid, &infoSize, infoBuf) == EFI_SUCCESS) {
        EFI_FILE_INFO *fileInfo = (EFI_FILE_INFO*)infoBuf;
        int n = 0;
        info->isDir = (fileInfo->Attribute & EFI_FILE_DIRECTORY) ? TRUE : FALSE;
        info->size  = fileInfo->FileSize;
        while (fileInfo->FileName[n] && n < 255) {
            info->name[n] = fileInfo->FileName[n];
            n++;
        }
        info->name[n] = 0;
        ok = TRUE;
    }
    handle->Close(handle);
    return ok;
}

// Same as fs_stat, but opens and closes the volume itself.
static BOOLEAN query_item(EFI_HANDLE DeviceHandle, EFI_SYSTEM_TABLE *SystemTable, const CHAR16 *path, ITEM_INFO *info) {
    EFI_FILE_PROTOCOL *rootDrive = 0;
    BOOLEAN ok;

    if (!open_volume(DeviceHandle, SystemTable, &rootDrive)) return FALSE;
    ok = fs_stat(rootDrive, path, info);
    rootDrive->Close(rootDrive);
    return ok;
}

static EFI_STATUS fs_make_dir(EFI_FILE_PROTOCOL *root, const CHAR16 *path) {
    EFI_FILE_PROTOCOL *handle = 0;
    EFI_STATUS status = root->Open(root, &handle, (CHAR16*)path,
                                   EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE | EFI_FILE_MODE_CREATE,
                                   EFI_FILE_DIRECTORY);
    if (status == EFI_SUCCESS) handle->Close(handle);
    return status;
}

// Deletes one file or one EMPTY folder. Returns EFI_SUCCESS only if it is gone.
static EFI_STATUS fs_delete(EFI_FILE_PROTOCOL *root, const CHAR16 *path) {
    EFI_FILE_PROTOCOL *handle = 0;
    EFI_STATUS status = root->Open(root, &handle, (CHAR16*)path, EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE, 0);
    if (status != EFI_SUCCESS) return status;
    return handle->Delete(handle);   // also closes the handle; a warning code means "not deleted"
}

// Finds the first entry inside a folder (skipping "." and ".."). Used by the
// delete loop, which re-reads the folder after each removal.
static BOOLEAN fs_first_child(EFI_FILE_PROTOCOL *root, const CHAR16 *dirPath, CHAR16 *name, int nameMax, BOOLEAN *isDir) {
    EFI_FILE_PROTOCOL *dir = 0;
    UINT64 entryBuf[128];
    BOOLEAN found = FALSE;

    if (root->Open(root, &dir, (CHAR16*)dirPath, EFI_FILE_MODE_READ, 0) != EFI_SUCCESS) return FALSE;

    for (;;) {
        UINTN size = sizeof(entryBuf);
        if (dir->Read(dir, &size, entryBuf) != EFI_SUCCESS || size == 0) break;

        EFI_FILE_INFO *fi = (EFI_FILE_INFO*)entryBuf;
        if (is_dot_name(fi->FileName)) continue;

        int n = 0;
        while (fi->FileName[n] && n < nameMax - 1) {
            name[n] = fi->FileName[n];
            n++;
        }
        name[n] = 0;
        *isDir = (fi->Attribute & EFI_FILE_DIRECTORY) ? TRUE : FALSE;
        found = TRUE;
        break;
    }
    dir->Close(dir);
    return found;
}

// How many files and folders are inside `path` (not counting `path` itself).
static UINT64 count_items(EFI_FILE_PROTOCOL *root, const CHAR16 *path, int depth) {
    EFI_FILE_PROTOCOL *dir = 0;
    UINT64 entryBuf[128];
    UINT64 total = 0;

    if (depth > MAX_TREE_DEPTH) return 0;
    if (root->Open(root, &dir, (CHAR16*)path, EFI_FILE_MODE_READ, 0) != EFI_SUCCESS) return 0;

    for (;;) {
        UINTN size = sizeof(entryBuf);
        if (dir->Read(dir, &size, entryBuf) != EFI_SUCCESS || size == 0) break;

        EFI_FILE_INFO *fi = (EFI_FILE_INFO*)entryBuf;
        if (is_dot_name(fi->FileName)) continue;

        total++;
        if (fi->Attribute & EFI_FILE_DIRECTORY) {
            CHAR16 child[256];
            if (path_join(path, fi->FileName, child, 256)) {
                total += count_items(root, child, depth + 1);
            }
        }
    }
    dir->Close(dir);
    return total;
}

// Copies the data of one file. An existing destination file is replaced.
static BOOLEAN copy_file(EFI_FILE_PROTOCOL *root, const CHAR16 *src, const CHAR16 *dst, UINT8 *buf, UINTN bufSize) {
    EFI_FILE_PROTOCOL *in = 0;
    EFI_FILE_PROTOCOL *out = 0;
    ITEM_INFO existing;
    BOOLEAN ok = TRUE;

    if (root->Open(root, &in, (CHAR16*)src, EFI_FILE_MODE_READ, 0) != EFI_SUCCESS) return FALSE;

    // Opening with CREATE does not truncate, so remove an old file first.
    if (fs_stat(root, dst, &existing)) {
        if (existing.isDir || fs_delete(root, dst) != EFI_SUCCESS) {
            in->Close(in);
            return FALSE;
        }
    }

    if (root->Open(root, &out, (CHAR16*)dst, EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE | EFI_FILE_MODE_CREATE, 0) != EFI_SUCCESS) {
        in->Close(in);
        return FALSE;
    }

    for (;;) {
        UINTN got = bufSize;
        if (in->Read(in, &got, buf) != EFI_SUCCESS) { ok = FALSE; break; }
        if (got == 0) break;

        UINTN wrote = got;
        if (out->Write(out, &wrote, buf) != EFI_SUCCESS || wrote != got) { ok = FALSE; break; }
    }

    out->Close(out);   // closing flushes the data to disk
    in->Close(in);
    return ok;
}

// Copies a file or a whole folder tree. Existing folders are merged into.
static BOOLEAN copy_tree(EFI_FILE_PROTOCOL *root, const CHAR16 *src, const CHAR16 *dst, BOOLEAN srcIsDir,
                         XFER_STATS *stats, int depth, UINT8 *buf, UINTN bufSize) {
    if (!srcIsDir) {
        if (!copy_file(root, src, dst, buf, bufSize)) return FALSE;
        stats->files++;
        return TRUE;
    }

    if (depth > MAX_TREE_DEPTH) {
        stats->tooDeep = TRUE;
        return FALSE;
    }

    ITEM_INFO existing;
    if (fs_stat(root, dst, &existing)) {
        if (!existing.isDir) return FALSE;                  // a file is in the way
    } else if (fs_make_dir(root, dst) != EFI_SUCCESS) {
        return FALSE;
    }
    stats->dirs++;

    EFI_FILE_PROTOCOL *dir = 0;
    UINT64 entryBuf[128];
    BOOLEAN ok = TRUE;

    if (root->Open(root, &dir, (CHAR16*)src, EFI_FILE_MODE_READ, 0) != EFI_SUCCESS) return FALSE;

    for (;;) {
        UINTN size = sizeof(entryBuf);
        if (dir->Read(dir, &size, entryBuf) != EFI_SUCCESS || size == 0) break;

        EFI_FILE_INFO *fi = (EFI_FILE_INFO*)entryBuf;
        if (is_dot_name(fi->FileName)) continue;

        CHAR16 childSrc[256];
        CHAR16 childDst[256];
        if (!path_join(src, fi->FileName, childSrc, 256) || !path_join(dst, fi->FileName, childDst, 256)) {
            ok = FALSE;
            break;
        }
        if (!copy_tree(root, childSrc, childDst, (fi->Attribute & EFI_FILE_DIRECTORY) ? TRUE : FALSE,
                       stats, depth + 1, buf, bufSize)) {
            ok = FALSE;
            break;
        }
    }
    dir->Close(dir);
    return ok;
}

// Deletes a file, or a folder together with everything inside it.
static BOOLEAN delete_tree(EFI_FILE_PROTOCOL *root, const CHAR16 *path, BOOLEAN isDir, XFER_STATS *stats, int depth) {
    if (isDir) {
        if (depth > MAX_TREE_DEPTH) {
            stats->tooDeep = TRUE;
            return FALSE;
        }

        CHAR16 name[256];
        CHAR16 child[256];
        BOOLEAN childIsDir = FALSE;

        while (fs_first_child(root, path, name, 256, &childIsDir)) {
            if (!path_join(path, name, child, 256)) return FALSE;
            if (!delete_tree(root, child, childIsDir, stats, depth + 1)) return FALSE;
        }
    }

    if (fs_delete(root, path) != EFI_SUCCESS) return FALSE;
    if (isDir) stats->dirs++; else stats->files++;
    return TRUE;
}


static void put_not_found(SHELL *sh, const CHAR16 *what) {
    put_err(sh, L"\r\n[X] Not found: ");
    put(sh, what);
    put(sh, L"\r\n");
}


// ============================================================================
// 6b. SHARED HELPERS FOR THE NEWER COMMANDS
// ============================================================================

static void drain_keys(SHELL *sh) {
    EFI_INPUT_KEY k;
    while (sh->st->ConIn->ReadKeyStroke(sh->st->ConIn, &k) == EFI_SUCCESS) { }
}

// Blocks (sleeping, not spinning) until a key is pressed. The core does the
// waiting, so the clock in the top bar keeps running meanwhile.
static void wait_key(SHELL *sh, EFI_INPUT_KEY *key) {
    sh->svc->wait_key(key);
}

// Case-insensitive string compare (0 = equal).
static int str_cmp_nocase(const CHAR16 *a, const CHAR16 *b) {
    while (*a && fold_case(*a) == fold_case(*b)) { a++; b++; }
    return (int)fold_case(*a) - (int)fold_case(*b);
}

// ---- Pager: prints lines and pauses with "-- More --" at the bottom of the screen
typedef struct {
    SHELL  *sh;
    int     lines;    // screen rows used since the last pause
    int     page;     // rows per page
    int     cols;
    BOOLEAN quit;
} PAGER;

static void pager_init(PAGER *p, SHELL *sh) {
    int cols = 80, rows = 25;
    sh->svc->text_size(&cols, &rows);     // the area below the top bar
    p->sh = sh;
    p->lines = 0;
    p->quit = FALSE;
    p->cols = (cols >= 20) ? cols : 80;
    p->page = (rows > 6) ? rows - 2 : 4;
}

// Prints `text` and a line break. Returns FALSE once the user has quit; callers
// should stop producing output then. Lines longer than the screen are counted
// as the rows they really take.
static BOOLEAN pager_line(PAGER *p, const CHAR16 *text) {
    SHELL *sh = p->sh;
    if (p->quit) return FALSE;
    // Pause only when there really is another line to show.
    if (p->lines >= p->page) {
        EFI_INPUT_KEY key;
        put(sh, L"-- More -- (any key: next page, Q: quit)");
        drain_keys(sh);
        wait_key(sh, &key);
        put(sh, L"\r                                       \r");
        p->lines = 0;
        if (key.UnicodeChar == L'q' || key.UnicodeChar == L'Q' || key.ScanCode == SCAN_ESC) {
            p->quit = TRUE;
            return FALSE;
        }
    }
    int len = str_len(text);
    put(sh, text);
    put(sh, L"\r\n");
    p->lines += 1 + ((len > 0) ? (len - 1) / p->cols : 0);
    return TRUE;
}

// ---- Numbers and text formatting -------------------------------------------

// Decimal, or hexadecimal with a 0x prefix. Returns FALSE for anything else.
static BOOLEAN parse_u64(const CHAR16 *s, UINT64 *out) {
    UINT64 v = 0;
    int i = 0;
    if (!s[0]) return FALSE;
    if (s[0] == L'0' && (s[1] == L'x' || s[1] == L'X')) {
        i = 2;
        if (!s[i]) return FALSE;
        for (; s[i]; i++) {
            CHAR16 c = s[i];
            int d;
            if (c >= L'0' && c <= L'9') d = c - L'0';
            else if (c >= L'a' && c <= L'f') d = c - L'a' + 10;
            else if (c >= L'A' && c <= L'F') d = c - L'A' + 10;
            else return FALSE;
            if (v >> 60) return FALSE;
            v = (v << 4) | (UINT64)d;
        }
    } else {
        for (; s[i]; i++) {
            if (s[i] < L'0' || s[i] > L'9') return FALSE;
            UINT64 d = (UINT64)(s[i] - L'0');
            if (v > (0xFFFFFFFFFFFFFFFFULL - d) / 10) return FALSE;
            v = v * 10 + d;
        }
    }
    *out = v;
    return TRUE;
}

// Writes `digits` upper-case hex digits of v into out (NUL-terminated).
static void hex_str(UINT64 v, int digits, CHAR16 *out) {
    for (int i = digits - 1; i >= 0; i--) {
        int d = (int)(v & 0xF);
        out[i] = (CHAR16)(d < 10 ? L'0' + d : L'A' + d - 10);
        v >>= 4;
    }
    out[digits] = 0;
}

static void put_hex(SHELL *sh, UINT64 v, int digits) {
    CHAR16 b[20];
    if (digits > 16) digits = 16;
    hex_str(v, digits, b);
    put(sh, b);
}

// Right-aligns a number in `width` columns.
static void put_numr(SHELL *sh, UINT64 n, int width) {
    CHAR16 b[32];
    scitoa(n, b);
    for (int i = str_len(b); i < width; i++) put(sh, L" ");
    put(sh, b);
}

// ---- Wildcards -------------------------------------------------------------

static BOOLEAN has_wildcard(const CHAR16 *s) {
    for (; *s; s++) if (*s == L'*' || *s == L'?') return TRUE;
    return FALSE;
}

// Case-insensitive match where * is any run of characters and ? is any one.
static BOOLEAN wild_match(const CHAR16 *p, const CHAR16 *s) {
    const CHAR16 *star = 0, *mark = 0;
    while (*s) {
        if (*p == L'*') { star = p++; mark = s; }
        else if (*p == L'?' || fold_case(*p) == fold_case(*s)) { p++; s++; }
        else if (star) { p = star + 1; s = ++mark; }
        else return FALSE;
    }
    while (*p == L'*') p++;
    return *p == 0;
}

// Does `hay` contain `needle` (ignoring case)?
static BOOLEAN contains_nocase(const CHAR16 *hay, const CHAR16 *needle) {
    if (!*needle) return TRUE;
    for (; *hay; hay++) {
        const CHAR16 *h = hay, *n = needle;
        while (*h && *n && fold_case(*h) == fold_case(*n)) { h++; n++; }
        if (!*n) return TRUE;
    }
    return FALSE;
}

// Skips the first word of `s` (it may be quoted) and the spaces after it.
static const CHAR16 *skip_word(const CHAR16 *s) {
    BOOLEAN q = FALSE;
    while (*s == L' ') s++;
    while (*s && (q || *s != L' ')) { if (*s == L'"') q = !q; s++; }
    while (*s == L' ') s++;
    return s;
}

// ---- Folder walking --------------------------------------------------------

// Reads the next entry of an open folder, skipping "." and "..". NULL at the end.
static EFI_FILE_INFO *dir_next(EFI_FILE_PROTOCOL *dir, UINT64 *buf, UINTN bufBytes) {
    for (;;) {
        UINTN size = bufBytes;
        if (dir->Read(dir, &size, buf) != EFI_SUCCESS || size == 0) return 0;
        EFI_FILE_INFO *fi = (EFI_FILE_INFO *)buf;
        if (is_dot_name(fi->FileName)) continue;
        return fi;
    }
}

// ---- Whole-file access for the text and binary tools -----------------------

#define MAX_LOAD_SIZE  (16 * 1024 * 1024)

// Resolves `arg` against the current folder and checks it exists.
// wantFile: refuse folders. Prints the error and returns FALSE on failure.
static BOOLEAN resolve_item(SHELL *sh, const CHAR16 *arg, CHAR16 *path, ITEM_INFO *info, BOOLEAN wantFile) {
    if (!normalize_path(sh->cwd, arg, path, 256)) {
        put_err(sh, L"\r\n[X] That path is too long.\r\n");
        return FALSE;
    }
    if (!query_item(sh->device, sh->st, path, info)) {
        put_not_found(sh, arg);
        return FALSE;
    }
    if (wantFile && info->isDir) {
        put_err(sh, L"\r\n[X] That is a folder, not a file: ");
        put(sh, arg);
        put(sh, L"\r\n");
        return FALSE;
    }
    return TRUE;
}

// Reads a whole file into memory (NUL-terminated, so the bytes can also be
// treated as text). Release with free_file().
static BOOLEAN load_file(SHELL *sh, const CHAR16 *arg, UINT8 **data, UINTN *size) {
    CHAR16 path[256];
    ITEM_INFO info;
    EFI_FILE_PROTOCOL *root = 0, *f = 0;
    UINT8 *buf = 0;

    if (!resolve_item(sh, arg, path, &info, TRUE)) return FALSE;
    if (info.size > MAX_LOAD_SIZE) {
        put_err(sh, L"\r\n[X] That file is too large for this command (limit 16 MB).\r\n");
        return FALSE;
    }
    if (sh->st->BootServices->AllocatePool(EfiLoaderData, (UINTN)info.size + 2, (void **)&buf) != EFI_SUCCESS) {
        put_err(sh, L"\r\n[X] Not enough memory to read that file.\r\n");
        return FALSE;
    }
    UINTN got = (UINTN)info.size;
    BOOLEAN ok = FALSE;
    if (open_volume(sh->device, sh->st, &root)) {
        if (root->Open(root, &f, path, EFI_FILE_MODE_READ, 0) == EFI_SUCCESS) {
            UINTN total = 0;
            ok = TRUE;
            while (total < got) {
                UINTN chunk = got - total;
                if (chunk > COPY_BUF_SIZE) chunk = COPY_BUF_SIZE;
                if (f->Read(f, &chunk, buf + total) != EFI_SUCCESS) { ok = FALSE; break; }
                if (chunk == 0) break;
                total += chunk;
            }
            got = total;
            f->Close(f);
        }
        root->Close(root);
    }
    if (!ok) {
        sh->st->BootServices->FreePool(buf);
        put_err(sh, L"\r\n[X] The file could not be read.\r\n");
        return FALSE;
    }
    buf[got] = 0;
    buf[got + 1] = 0;
    *data = buf;
    *size = got;
    return TRUE;
}

static void free_file(SHELL *sh, UINT8 *data) {
    sh->st->BootServices->FreePool(data);
}

// Takes the next line of text out of `*cur` (bytes, Latin-1) as a CHAR16 string.
// Control characters become '.', tabs become spaces, a lone CR is dropped.
// A line longer than max-1 comes back in pieces. Returns FALSE at the end.
static BOOLEAN text_line(const UINT8 **cur, const UINT8 *end, CHAR16 *out, int max) {
    const UINT8 *p = *cur;
    int n = 0;
    if (p >= end) return FALSE;
    while (p < end && *p != '\n' && n < max - 1) {
        UINT8 c = *p++;
        if (c == '\r') continue;
        if (c == '\t') { out[n++] = L' '; continue; }
        out[n++] = (CHAR16)(c < 32 ? L'.' : c);
    }
    if (p < end && *p == '\n') p++;
    out[n] = 0;
    *cur = p;
    return TRUE;
}

// A buffer of text split into lines (offsets, so the lines can be sorted or counted).
static UINT64 count_lines(const UINT8 *d, UINTN size) {
    UINT64 n = 0;
    for (UINTN i = 0; i < size; i++) if (d[i] == '\n') n++;
    if (size > 0 && d[size - 1] != '\n') n++;
    return n;
}

static UINT32 crc32_bytes(const UINT8 *d, UINTN size) {
    UINT32 crc = 0xFFFFFFFFu;
    for (UINTN i = 0; i < size; i++) {
        crc ^= d[i];
        for (int k = 0; k < 8; k++) crc = (crc >> 1) ^ (0xEDB88320u & (UINT32)-(int)(crc & 1));
    }
    return ~crc;
}


// ---- column and size output ------------------------------------------------


// Pads `s` with spaces to `width` columns and prints it.
static void put_pad(SHELL *sh, const CHAR16 *s, int width) {
    put(sh, s);
    for (int i = str_len(s); i < width; i++) put(sh, L" ");
}

static void put_size(SHELL *sh, UINT64 bytes) {
    CHAR16 b[40];
    format_memory_size(bytes, b, 40);
    put(sh, b);
}

static void put_size_pad(SHELL *sh, UINT64 bytes, int width) {
    CHAR16 b[40];
    format_memory_size(bytes, b, 40);
    for (int i = str_len(b); i < width; i++) put(sh, L" ");
    put(sh, b);
}


// ============================================================================
// DATE AND TIME HELPERS
// ============================================================================

static void put_2d(SHELL *sh, UINT64 n) {
    if (n < 10) put(sh, L"0");
    put_num(sh, n);
}

// Days since 1970-01-01 for a calendar date (proleptic Gregorian).
static long long days_from_civil(int y, int m, int d) {
    y -= (m <= 2);
    long long era = (y >= 0 ? y : y - 399) / 400;
    int yoe = (int)(y - era * 400);
    int doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    int doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

static BOOLEAN is_leap_year(int y) { return (y % 4 == 0 && y % 100 != 0) || y % 400 == 0; }

static int days_in_month(int y, int m) {
    static const int dm[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    return (m == 2 && is_leap_year(y)) ? 29 : dm[m - 1];
}

// 0 = Sunday ... 6 = Saturday
static int weekday_of(int y, int m, int d) {
    long long z = days_from_civil(y, m, d);
    int w = (int)((z + 4) % 7);
    return w < 0 ? w + 7 : w;
}

static const CHAR16 *const day_names[7] = { L"Sunday", L"Monday", L"Tuesday", L"Wednesday", L"Thursday", L"Friday", L"Saturday" };
static const CHAR16 *const month_names[12] = { L"January", L"February", L"March", L"April", L"May", L"June",
                                               L"July", L"August", L"September", L"October", L"November", L"December" };

// Calendar date for a day count since 1970-01-01 (the reverse of days_from_civil).
static void civil_from_days(long long z, int *y, int *m, int *d) {
    z += 719468;
    long long era = (z >= 0 ? z : z - 146096) / 146097;
    int doe = (int)(z - era * 146097);
    int yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    int mp = (5 * doy + 2) / 153;
    *d = doy - (153 * mp + 2) / 5 + 1;
    *m = mp < 10 ? mp + 3 : mp - 9;
    *y = (int)(yoe + era * 400) + (*m <= 2);
}

// Moves a time forward (or back, when negative) by a number of minutes.
static void time_shift(EFI_TIME *t, int minutes) {
    long long secs = days_from_civil(t->Year, t->Month, t->Day) * 86400 + t->Hour * 3600 + t->Minute * 60 + t->Second
                     + (long long)minutes * 60;
    long long days = secs / 86400;
    int rem = (int)(secs % 86400);
    if (rem < 0) { rem += 86400; days--; }
    int y, mo, d;
    civil_from_days(days, &y, &mo, &d);
    t->Year = (UINT16)y; t->Month = (UINT8)mo; t->Day = (UINT8)d;
    t->Hour = (UINT8)(rem / 3600); t->Minute = (UINT8)(rem / 60 % 60); t->Second = (UINT8)(rem % 60);
}

// The firmware clock as UTC. (Needed for measuring time: uptime and similar.)
static BOOLEAN get_clock_utc(SHELL *sh, EFI_TIME *t) {
    if (sh->st->RuntimeServices->GetTime(t, NULL) != EFI_SUCCESS) {
        put_err(sh, L"\r\n[X] The clock is not available on this computer.\r\n");
        return FALSE;
    }
    return TRUE;
}

// The clock in the user's time zone (see the timezone command).
static BOOLEAN get_clock(SHELL *sh, EFI_TIME *t) {
    if (!get_clock_utc(sh, t)) return FALSE;
    if (sh->tzMinutes) time_shift(t, sh->tzMinutes);
    return TRUE;
}

// Writes a time given in the user's time zone to the firmware clock (which keeps UTC).
static BOOLEAN set_clock(SHELL *sh, EFI_TIME *t) {
    EFI_TIME u = *t;
    if (sh->tzMinutes) time_shift(&u, -sh->tzMinutes);
    return sh->st->RuntimeServices->SetTime(&u) == EFI_SUCCESS;
}

// Reads up to three numbers separated by - / or : from `s` ("2026-11-23", "14:30:05").
// Returns how many numbers were found, or -1 if the text is not of that form.
static int parse_parts(const CHAR16 *s, UINT64 *v, int maxParts) {
    int n = 0;
    while (*s) {
        if (n >= maxParts) return -1;
        if (*s < L'0' || *s > L'9') return -1;
        UINT64 x = 0;
        int digits = 0;
        while (*s >= L'0' && *s <= L'9') { x = x * 10 + (UINT64)(*s - L'0'); s++; if (++digits > 6) return -1; }
        v[n++] = x;
        if (*s == L'-' || *s == L'/' || *s == L':') { s++; if (!*s) return -1; }
        else if (*s) return -1;
    }
    return n;
}


#endif
