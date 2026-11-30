#include "efi.h"

#define STATE_MAIN_MENU 0
#define STATE_SETTINGS  1

static OS_FILE_ENTRY globalFileList[32];
static int globalFileCount = 0;

extern void kernel_main(EFI_HANDLE DeviceHandle, EFI_SYSTEM_TABLE *SystemTable, OS_FILE_ENTRY *fileList, int fileCount);

void print(EFI_SYSTEM_TABLE *SystemTable, unsigned short *String, unsigned long long Color) {
    SystemTable->ConOut->SetAttribute(SystemTable->ConOut, Color);
    SystemTable->ConOut->OutputString(SystemTable->ConOut, String);
}

void boot_mem_clear(void *dest, unsigned long long bytes) {
    unsigned char *p = (unsigned char *)dest;
    while (bytes--) *p++ = 0;
}

void scan_root_directory(EFI_HANDLE ImageHandle, EFI_SYSTEM_TABLE *SystemTable) {
    globalFileCount = 0;
    
    EFI_GUID loadedImageGuid = EFI_LOADED_IMAGE_PROTOCOL_GUID;
    EFI_LOADED_IMAGE_PROTOCOL *loadedImage = 0;
    if (SystemTable->BootServices->HandleProtocol(ImageHandle, &loadedImageGuid, (void**)&loadedImage) != EFI_SUCCESS) return;

    EFI_GUID fsGuid = EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_GUID;
    EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *fileSystem = 0;
    if (SystemTable->BootServices->HandleProtocol(loadedImage->DeviceHandle, &fsGuid, (void**)&fileSystem) != EFI_SUCCESS) return;

    EFI_FILE_PROTOCOL *rootDrive = 0;
    if (fileSystem->OpenVolume(fileSystem, &rootDrive) != EFI_SUCCESS) return;

    char infoBuffer[1024];
    unsigned long long readSize = 1024;

    while (rootDrive->Read(rootDrive, &readSize, infoBuffer) == EFI_SUCCESS && readSize > 0 && globalFileCount < 32) {
        EFI_FILE_INFO *fileInfo = (EFI_FILE_INFO*)infoBuffer;
        unsigned short *srcName = (unsigned short*)(infoBuffer + 80);
        
        int nameLen = 0;
        while (srcName[nameLen] && nameLen < 255) {
            globalFileList[globalFileCount].FileName[nameLen] = srcName[nameLen];
            nameLen++;
        }
        globalFileList[globalFileCount].FileName[nameLen] = 0;
        
        if (nameLen == 0) {
            readSize = 1024;
            continue;
        }

        globalFileList[globalFileCount].FileSize = fileInfo->FileSize;
        globalFileList[globalFileCount].IsFolder = (fileInfo->Attribute & 0x0000000000000010ULL) ? 1 : 0;
        
        globalFileCount++;
        readSize = 1024;
    }
    rootDrive->Close(rootDrive);
}

EFI_STATUS efi_main(EFI_HANDLE ImageHandle, EFI_SYSTEM_TABLE *SystemTable) {
    SystemTable->ConOut->Reset(SystemTable->ConOut, FALSE);
    int currentEngineState = STATE_MAIN_MENU;
    int selectedIndex = 0; 
    EFI_INPUT_KEY key;

    while (1) {
        SystemTable->ConOut->ClearScreen(SystemTable->ConOut);
        
        if (currentEngineState == STATE_MAIN_MENU) {
            print(SystemTable, L"===============================================\r\n", 0x0B); 
            print(SystemTable, L"            CustomOS Bootloader v0.1           \r\n", 0x0B);
            print(SystemTable, L"===============================================\r\n\r\n", 0x0B);
            
            if (selectedIndex == 0) print(SystemTable, L" > [ Boot OS ]\r\n", 0x0A);
            else print(SystemTable, L"   - Boot OS\r\n", 0x07);
            
            if (selectedIndex == 1) print(SystemTable, L" > [ Settings ]\r\n", 0x0A);
            else print(SystemTable, L"   - Settings\r\n", 0x07);
            
        } else if (currentEngineState == STATE_SETTINGS) {
            print(SystemTable, L"===============================================\r\n", 0x0E); 
            print(SystemTable, L"       CustomOS Bootloader v0.1 - SETTINGS     \r\n", 0x0E);
            print(SystemTable, L"===============================================\r\n\r\n", 0x0E);
            
            if (selectedIndex == 0) print(SystemTable, L" > [ Video Output: Safe Text Mode ]\r\n", 0x0B);
            else print(SystemTable, L"   - Video Output: Safe Text Mode\r\n", 0x07);
            
            if (selectedIndex == 1) print(SystemTable, L" > [ Boot Delay: 0 Seconds ]\r\n", 0x0B);
            else print(SystemTable, L"   - Boot Delay: 0 Seconds\r\n", 0x07);
        }
        
        while (SystemTable->ConIn->ReadKeyStroke(SystemTable->ConIn, &key) != EFI_SUCCESS) {}
        
        if (key.ScanCode == SCAN_UP) {
            selectedIndex--;
            if (selectedIndex < 0) selectedIndex = 1; 
        }
        else if (key.ScanCode == SCAN_DOWN) {
            selectedIndex++;
            if (selectedIndex > 1) selectedIndex = 0; 
        }
        else if (key.UnicodeChar == L'\r' || key.UnicodeChar == L'\n') {
            if (currentEngineState == STATE_MAIN_MENU) {
                if (selectedIndex == 0) {
                    scan_root_directory(ImageHandle, SystemTable);
                    
                    EFI_GUID loadedImageGuid = EFI_LOADED_IMAGE_PROTOCOL_GUID;
                    EFI_LOADED_IMAGE_PROTOCOL *loadedImage = 0;
                    SystemTable->BootServices->HandleProtocol(ImageHandle, &loadedImageGuid, (void**)&loadedImage);
                    
                    kernel_main(loadedImage->DeviceHandle, SystemTable, globalFileList, globalFileCount);
                } else if (selectedIndex == 1) {
                    currentEngineState = STATE_SETTINGS;
                    selectedIndex = 0; 
                }
            }
        }
        else if (currentEngineState == STATE_SETTINGS && (key.UnicodeChar == L'b' || key.UnicodeChar == L'B' || key.UnicodeChar == 8)) {
            currentEngineState = STATE_MAIN_MENU;
            selectedIndex = 1; 
        }
    }
    return EFI_SUCCESS;
}
