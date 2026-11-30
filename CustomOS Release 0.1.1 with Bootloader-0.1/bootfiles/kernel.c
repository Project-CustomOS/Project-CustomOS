#include "efi.h"

static char fileContent[4096];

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

void render_live_directory(EFI_SYSTEM_TABLE *SystemTable, OS_FILE_ENTRY *fileList, int fileCount) {
    scprint(SystemTable, L"\r\nDirectory listing of OS root:\r\n\r\n", 0x0F);
    unsigned short sizeStr[32];
    memset(sizeStr, 0, sizeof(sizeStr));

    for (int idx = 0; idx < fileCount; idx++) {
        scprint(SystemTable, fileList[idx].FileName, 0x0F);
        
        int nameLen = 0;
        while (fileList[idx].FileName[nameLen]) nameLen++;
        for (int i = nameLen; i < 20; i++) scprint(SystemTable, L" ", 0x0F);

        if (fileList[idx].IsFolder) {
            scprint(SystemTable, L"Folder          ", 0x0F); 
        } else {
            scprint(SystemTable, L"File            ", 0x0F); 
        }

        scitoa(fileList[idx].FileSize, sizeStr);
        scprint(SystemTable, sizeStr, 0x0F); 
        scprint(SystemTable, L"    bytes\r\n", 0x0F);
    }
}

void read_file_directly(EFI_HANDLE DeviceHandle, EFI_SYSTEM_TABLE *SystemTable, const unsigned short *FileName) {
    EFI_GUID fsGuid = EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_GUID;
    EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *fileSystem = 0;
    if (SystemTable->BootServices->HandleProtocol(DeviceHandle, &fsGuid, (void**)&fileSystem) != EFI_SUCCESS) {
        scprint(SystemTable, L"\r\n[X] Hardware Access Fault.\r\n", 0x0C);
        return;
    }

    EFI_FILE_PROTOCOL *rootDrive = 0;
    if (fileSystem->OpenVolume(fileSystem, &rootDrive) != EFI_SUCCESS) return;

    EFI_FILE_PROTOCOL *targetFile = 0;
    if (rootDrive->Open(rootDrive, &targetFile, (unsigned short*)FileName, EFI_FILE_MODE_READ, 0) != EFI_SUCCESS) {
        scprint(SystemTable, L"\r\n[X] File Not Found.\r\n", 0x0C);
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
                scprint(SystemTable, L"\r\n", 0x0F);
            } else if (fileContent[charIdx] != '\r') {
                wideLine[0] = (unsigned short)fileContent[charIdx];
                scprint(SystemTable, wideLine, 0x0F);
            }
            charIdx++;
        }
        scprint(SystemTable, L"\r\n--------------------\r\n", 0x0B);
    }

    targetFile->Close(targetFile);
    rootDrive->Close(rootDrive);
}

void execute_command(EFI_HANDLE DeviceHandle, EFI_SYSTEM_TABLE *SystemTable, const unsigned short *cmdBuffer, OS_FILE_ENTRY *fileList, int fileCount) {
    if (scstrcmp(cmdBuffer, L"list") == 0) {
        render_live_directory(SystemTable, fileList, fileCount);
    } 
    else if (scstrncmp(cmdBuffer, L"type ", 5) == 0) {
        const unsigned short *reqFile = cmdBuffer + 5;
        read_file_directly(DeviceHandle, SystemTable, reqFile);
    }
    else if (scstrcmp(cmdBuffer, L"clear") == 0) {
        SystemTable->ConOut->ClearScreen(SystemTable->ConOut);
    } 
    else if (scstrcmp(cmdBuffer, L"reboot") == 0) {
        scprint(SystemTable, L"\r\n[!] Restarting system hardware canvas channels...", 0x0E); // Yellow info
        
        // Low-level hardware pulse: Send pulse 0xFE to PS/2 Keyboard Controller Port 0x64 to assert CPU Reset Line
        __asm__ __volatile__ (
            "movb $0xFE, %%al\n\t"
            "outb %%al, $0x64"
            : : : "al"
        );
    }
    else if (scstrcmp(cmdBuffer, L"help") == 0) {
        scprint(SystemTable, L"\r\nAvailable Commands: list, type [filename], clear, reboot, help\r\n", 0x0F);
    }
    else if (cmdBuffer != 0) {
        scprint(SystemTable, L"\r\n[X] Bad Command. Type 'help' for guidance.\r\n", 0x0F);
    }
}

void kernel_main(EFI_HANDLE DeviceHandle, EFI_SYSTEM_TABLE *SystemTable, OS_FILE_ENTRY *fileList, int fileCount) {
    SystemTable->ConOut->ClearScreen(SystemTable->ConOut);
    scprint(SystemTable, L"CustomOS (Version 0.1.1) Command Line\r\n\r\n", 0x0F);

    unsigned short cmdBuffer[256];
    memset(cmdBuffer, 0, sizeof(cmdBuffer));
    int cmdLength = 0;
    
    EFI_INPUT_KEY key;
    unsigned short echoBuffer[2];
    memset(echoBuffer, 0, sizeof(echoBuffer));

    scprint(SystemTable, L"CustomOS:\\> ", 0x0F);

    while (1) {
        if (SystemTable->ConIn->ReadKeyStroke(SystemTable->ConIn, &key) == EFI_SUCCESS) {
            if (key.UnicodeChar == L'\r' || key.UnicodeChar == L'\n') {
                cmdBuffer[cmdLength] = 0;
                execute_command(DeviceHandle, SystemTable, cmdBuffer, fileList, fileCount);
                
                int wasClear = (scstrcmp(cmdBuffer, L"clear") == 0);
                cmdLength = 0;
                memset(cmdBuffer, 0, sizeof(cmdBuffer));
                
                if (!wasClear) scprint(SystemTable, L"\r\nCustomOS:\\> ", 0x0F);
                else scprint(SystemTable, L"CustomOS:\\> ", 0x0F);
            } 
            else if (key.UnicodeChar == 8) {
                if (cmdLength > 0) {
                    cmdLength--;
                    cmdBuffer[cmdLength] = 0;
                    scprint(SystemTable, L"\b \b", 0x0F);
                }
            } 
            else if (key.UnicodeChar >= 32 && key.UnicodeChar <= 126) {
                if (cmdLength < 255) {
                    cmdBuffer[cmdLength] = key.UnicodeChar;
                    cmdLength++;
                    cmdBuffer[cmdLength] = 0;
                    echoBuffer[0] = key.UnicodeChar;
                    scprint(SystemTable, echoBuffer, 0x0F);
                }
            }
        }
    }
}
