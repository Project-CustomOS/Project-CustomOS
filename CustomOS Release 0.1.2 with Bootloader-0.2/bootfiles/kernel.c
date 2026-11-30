#include "efi.h"

static char fileContent[4096];

// --- Command History Tracker Storage Memory ---
static unsigned short historyBuffer[256];
static int historyLength = 0;

void *memset(void *dest, int c, unsigned long long n) {
    unsigned char *p = (unsigned char *)dest;
    while (n--) *p++ = (unsigned char)c;
    return dest;
}

void scprint(EFI_SYSTEM_TABLE *SystemTable, unsigned short *String, unsigned long long Color) {
    SystemTable->ConOut->SetAttribute(SystemTable->ConOut, Color);
    SystemTable->ConOut->OutputString(SystemTable->ConOut, String);
}

int scstrcmp(const unsigned short *s1, const unsigned short *s2) {
    while (*s1 && (*s1 == *s2)) { s1++; s2++; }
    return *s1 - *s2;
}

int scstrncmp(const unsigned short *s1, const unsigned short *s2, unsigned long long n) {
    while (n && *s1 && (*s1 == *s2)) { s1++; s2++; n--; }
    if (n == 0) return 0;
    return *s1 - *s2;
}

void scitoa(unsigned long long num, unsigned short *str) {
    int i = 0;
    if (num == 0) { str[i++] = L'0'; str[i] = 0; return; }
    while (num > 0) { str[i++] = L'0' + (num % 10); num /= 10; }
    str[i] = 0;
    for (int j = 0; j < i / 2; j++) {
        unsigned short temp = str[j]; str[j] = str[i - j - 1]; str[i - j - 1] = temp;
    }
}

void strip_whitespace(unsigned short *str) {
    int len = 0;
    while (str[len]) len++;
    while (len > 0 && (str[len - 1] == L' ' || str[len - 1] == L'\r' || str[len - 1] == L'\n')) {
        str[len - 1] = 0;
        len--;
    }
}

void render_live_directory(EFI_SYSTEM_TABLE *SystemTable, OS_FILE_ENTRY *fileList, int fileCount, unsigned long long currentTextColor) {
    scprint(SystemTable, L"\r\nDirectory listing of OS root:\r\n\r\n", currentTextColor);
    unsigned short sizeStr[32];
    memset(sizeStr, 0, sizeof(sizeStr));

    if (fileCount == 0) {
        scprint(SystemTable, L"  (No files detected on partition device)\r\n", currentTextColor);
        return;
    }

    for (int idx = 0; idx < fileCount; idx++) {
        scprint(SystemTable, fileList[idx].FileName, currentTextColor);
        
        int nameLen = 0;
        while (fileList[idx].FileName[nameLen]) nameLen++;
        for (int i = nameLen; i < 20; i++) scprint(SystemTable, L" ", currentTextColor);

        if (fileList[idx].IsFolder) {
            scprint(SystemTable, L"Folder          ", currentTextColor); 
        } else {
            scprint(SystemTable, L"File            ", currentTextColor); 
        }

        scitoa(fileList[idx].FileSize, sizeStr);
        scprint(SystemTable, sizeStr, currentTextColor); 
        scprint(SystemTable, L"    bytes\r\n", currentTextColor);
    }
}

void read_file_directly(EFI_HANDLE DeviceHandle, EFI_SYSTEM_TABLE *SystemTable, const unsigned short *FileName, unsigned long long currentTextColor) {
    EFI_GUID fsGuid = EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_GUID;
    EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *fileSystem = 0;
    if (SystemTable->BootServices->HandleProtocol(DeviceHandle, &fsGuid, (void**)&fileSystem) != EFI_SUCCESS) {
        scprint(SystemTable, L"\r\n[X] Hardware Access Fault.\r\n", 0x0C);
        return;
    }

    EFI_FILE_PROTOCOL *rootDrive = 0;
    if (fileSystem->OpenVolume(fileSystem, &rootDrive) != EFI_SUCCESS) return;

    EFI_FILE_PROTOCOL *targetFile = 0;
    unsigned short cleanFileName[256];
    int fnLen = 0;
    while (FileName[fnLen] && fnLen < 255) {
        cleanFileName[fnLen] = FileName[fnLen];
        fnLen++;
    }
    cleanFileName[fnLen] = 0;
    strip_whitespace(cleanFileName);

    if (rootDrive->Open(rootDrive, &targetFile, cleanFileName, EFI_FILE_MODE_READ, 0) != EFI_SUCCESS) {
        scprint(SystemTable, L"\r\n[X] File Not Found: Check spelling or extension.\r\n", 0x0C);
        rootDrive->Close(rootDrive);
        return;
    }

    unsigned long long readSize = 4095;
    memset(fileContent, 0, sizeof(fileContent));

    if (targetFile->Read(targetFile, &readSize, fileContent) == EFI_SUCCESS) {
        scprint(SystemTable, L"\r\n--- File Content ---\r\n", 0x0B); 
        unsigned short wideLine[2] = {0, 0};
        int charIdx = 0;
        while (fileContent[charIdx] != 0 && charIdx < 4096) {
            if (fileContent[charIdx] == '\n') {
                scprint(SystemTable, L"\r\n", currentTextColor);
            } else if (fileContent[charIdx] != '\r') {
                wideLine[0] = (unsigned short)fileContent[charIdx];
                scprint(SystemTable, wideLine, currentTextColor);
            }
            charIdx++;
        }
        scprint(SystemTable, L"\r\n--------------------\r\n", 0x0B);
    }

    targetFile->Close(targetFile);
    rootDrive->Close(rootDrive);
}

void execute_command(EFI_HANDLE DeviceHandle, EFI_SYSTEM_TABLE *SystemTable, unsigned short *cmdBuffer, OS_FILE_ENTRY *fileList, int fileCount, unsigned long long *currentTextColor) {
    strip_whitespace(cmdBuffer);

    if (scstrcmp(cmdBuffer, L"list") == 0) {
        render_live_directory(SystemTable, fileList, fileCount, *currentTextColor);
    } 
    else if (scstrncmp(cmdBuffer, L"type ", 5) == 0) {
        const unsigned short *reqFile = cmdBuffer + 5;
        read_file_directly(DeviceHandle, SystemTable, reqFile, *currentTextColor);
    }
    else if (scstrcmp(cmdBuffer, L"clear") == 0) {
        SystemTable->ConOut->ClearScreen(SystemTable->ConOut);
    } 
    else if (scstrncmp(cmdBuffer, L"color ", 6) == 0) {
        const unsigned short *colorArg = cmdBuffer + 6;
        if (scstrcmp(colorArg, L"green") == 0) {
            *currentTextColor = 0x0A; 
            scprint(SystemTable, L"\r\nTheme updated to Neon Green.\r\n", *currentTextColor);
        } else if (scstrcmp(colorArg, L"cyan") == 0) {
            *currentTextColor = 0x0B; 
            scprint(SystemTable, L"\r\nTheme updated to Bright Cyan.\r\n", *currentTextColor);
        } else if (scstrcmp(colorArg, L"red") == 0) {
            *currentTextColor = 0x0C; 
            scprint(SystemTable, L"\r\nTheme updated to Warning Red.\r\n", *currentTextColor);
        } else if (scstrcmp(colorArg, L"white") == 0) {
            *currentTextColor = 0x0F; 
            scprint(SystemTable, L"\r\nTheme updated to Standard White.\r\n", *currentTextColor);
        } else {
            scprint(SystemTable, L"\r\n[X] Unknown color theme. Try: green, cyan, red, white\r\n", *currentTextColor);
        }
    }
    else if (scstrcmp(cmdBuffer, L"reboot") == 0) {
        scprint(SystemTable, L"\r\n[!] Restarting system hardware canvas channels...", 0x0E); 
        __asm__ __volatile__ (
            "movb $0xFE, %%al\n\t"
            "outb %%al, $0x64"
            : : : "al"
        );
    }
    else if (scstrcmp(cmdBuffer, L"help") == 0) {
        scprint(SystemTable, L"\r\nAvailable Commands: list, type [filename], color [theme], clear, reboot, help\r\n", *currentTextColor);
    }
    else if (cmdBuffer[0] != 0) {
        scprint(SystemTable, L"\r\n[X] Bad Command. Type 'help' for guidance.\r\n", *currentTextColor);
    }
}

void kernel_main(EFI_HANDLE DeviceHandle, EFI_SYSTEM_TABLE *SystemTable, OS_FILE_ENTRY *fileList, int fileCount) {
    SystemTable->ConOut->ClearScreen(SystemTable->ConOut);
    SystemTable->ConOut->EnableCursor(SystemTable->ConOut, TRUE);
    
    unsigned long long activeColor = 0x0F; 
    scprint(SystemTable, L"CustomOS (Version 0.1.2) Command Line\r\n\r\n", activeColor);

    unsigned short cmdBuffer[256];
    memset(cmdBuffer, 0, sizeof(cmdBuffer));
    int cmdLength = 0;
    
    EFI_INPUT_KEY key;
    unsigned short echoBuffer[2];
    memset(echoBuffer, 0, sizeof(echoBuffer));

    scprint(SystemTable, L"CustomOS:\\> ", activeColor);

    while (1) {
        if (SystemTable->ConIn->ReadKeyStroke(SystemTable->ConIn, &key) == EFI_SUCCESS) {
            // 1. Process Enter (Execute Command & Cache History)
            if (key.UnicodeChar == L'\r' || key.UnicodeChar == L'\n') {
                cmdBuffer[cmdLength] = 0;
                
                // Cache command to history memory if it's not empty
                if (cmdLength > 0) {
                    int hIdx = 0;
                    while (cmdBuffer[hIdx]) {
                        historyBuffer[hIdx] = cmdBuffer[hIdx];
                        hIdx++;
                    }
                    historyBuffer[hIdx] = 0;
                    historyLength = cmdLength;
                }

                execute_command(DeviceHandle, SystemTable, cmdBuffer, fileList, fileCount, &activeColor);
                
                int wasClear = (scstrcmp(cmdBuffer, L"clear") == 0);
                cmdLength = 0;
                memset(cmdBuffer, 0, sizeof(cmdBuffer));
                
                if (!wasClear) scprint(SystemTable, L"\r\nCustomOS:\\> ", activeColor);
                else scprint(SystemTable, L"CustomOS:\\> ", activeColor);
            } 
            // 2. Process Backspace
            else if (key.UnicodeChar == 8) {
                if (cmdLength > 0) {
                    cmdLength--;
                    cmdBuffer[cmdLength] = 0;
                    scprint(SystemTable, L"\b \b", activeColor);
                }
            } 
            // 3. Process Up Arrow Key (Recall Last Command)
            else if (key.ScanCode == SCAN_UP) {
                // Only recall if current input is empty and history has a recorded command
                if (cmdLength == 0 && historyLength > 0) {
                    int hIdx = 0;
                    while (historyBuffer[hIdx]) {
                        cmdBuffer[hIdx] = historyBuffer[hIdx];
                        hIdx++;
                    }
                    cmdBuffer[hIdx] = 0;
                    cmdLength = historyLength;
                    
                    // Visually print the recalled command right to the prompt row line
                    scprint(SystemTable, cmdBuffer, activeColor);
                }
            }
            // 4. Process Printable Characters
            else if (key.UnicodeChar >= 32 && key.UnicodeChar <= 126) {if (cmdLength < 255) {cmdBuffer[cmdLength] = key.UnicodeChar;
cmdLength++; cmdBuffer[cmdLength] = 0; echoBuffer[0] = key.UnicodeChar; scprint(SystemTable, echoBuffer, activeColor);
}
}
}
}
}
