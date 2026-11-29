@echo off
title CustomOS Automated Compiler
setlocal
echo ===================================================
echo       CustomOS Automated Compilation System
echo ===================================================
echo.

set "SOURCE_DIR=%~dp0files"
set "EFI_OUTPUT_DIR=%~dp0UefiDisk\EFI\BOOT"
set "DISK_ROOT=%~dp0UefiDisk"
set "KERNEL_DIR=%~dp0UefiDisk\System\Kernel"
set "CFLAGS=-ffreestanding -nostdlib -mno-red-zone -fno-asynchronous-unwind-tables -fno-exceptions -fno-stack-protector -fno-tree-loop-distribute-patterns"

echo [1/6] Initializing build environment and paths...
if not exist "%SOURCE_DIR%" (
    echo [X] Error: 'files' directory not found!
    goto :FAIL
)

cd /d "%SOURCE_DIR%"

REM CustomOS is a 64-bit UEFI system and needs the x86_64 MinGW-w64 compiler. Your normal PATH may
REM have a 32-bit MinGW first (for other projects); this script fixes its own PATH and leaves yours alone.
REM If the automatic search below fails, put your x86_64 MinGW-w64 bin folder here, e.g. C:\mingw64\bin
set "MINGW64_BIN="
if defined MINGW64_BIN set "PATH=%MINGW64_BIN%;%PATH%"

gcc -dumpmachine 2>nul | findstr /C:"x86_64" >nul
if %ERRORLEVEL% EQU 0 goto :TOOLCHAIN_OK

REM The first gcc is not 64-bit: look for the prefixed x86_64 compiler elsewhere in PATH.
set "GCC64DIR="
for /f "delims=" %%G in ('where x86_64-w64-mingw32-gcc 2^>nul') do if not defined GCC64DIR set "GCC64DIR=%%~dpG"
REM (No parenthesised blocks around PATH on purpose: PATH often contains "Program Files (x86)".)
if not defined GCC64DIR goto :NO_GCC64
set "PATH=%GCC64DIR%;%PATH%"
gcc -dumpmachine 2>nul | findstr /C:"x86_64" >nul
if errorlevel 1 goto :NO_GCC64
echo       - Using the 64-bit compiler in %GCC64DIR%
goto :TOOLCHAIN_OK

:NO_GCC64
echo [X] Error: no 64-bit gcc found. The first gcc in PATH reports:
gcc -dumpmachine
echo     Install the x86_64 MinGW-w64, or set MINGW64_BIN at the top of this file to its bin folder.
goto :FAIL

:TOOLCHAIN_OK
echo [2/6] Verifying core source code dependencies...
for %%F in (bootloader.c kernel.c lib.h shell.h link.ld module.ld mod_files.c mod_shell.c mod_system.c mod_tools.c) do (
    if not exist "%%F" (
        echo [X] Error: Missing %%F!
        goto :FAIL
    )
)
if exist "commands.c" (
    echo [!] Note: commands.c is no longer used since 0.2.1 - you can delete it.
)
echo       - Detected the bootloader, the core and all four modules.
echo.

echo [3/6] Compiling standalone UEFI bootloader (bootx64.efi)...
gcc -shared -nostdlib -mno-red-zone -fno-builtin -Wl,-e,efi_main -Wl,--subsystem,10 -mabi=ms -D__X86_64__ -o "bootx64.efi" bootloader.c
if %ERRORLEVEL% NEQ 0 goto :FAIL
echo       - Bootloader compilation completed.
echo.

echo [4/6] Compiling the core (kernel.bin) and the modules (*.mod)...
as kernel_entry.s -o kernel_entry.o
if %ERRORLEVEL% NEQ 0 goto :FAIL
gcc %CFLAGS% -c kernel.c -o kernel.o
if %ERRORLEVEL% NEQ 0 goto :FAIL
ld -T link.ld -e _start --image-base 0 -Map kernel.map -o kernel.pe kernel_entry.o kernel.o
if %ERRORLEVEL% NEQ 0 goto :FAIL
nm kernel.pe | findstr /C:"0000000000100000 T _start" >nul
if %ERRORLEVEL% NEQ 0 (
    echo [X] Error: kernel entry _start is not linked at 0x100000. Check link.ld and the ld flags.
    goto :FAIL
)
objcopy -O binary kernel.pe kernel.bin
if %ERRORLEVEL% NEQ 0 goto :FAIL
for %%F in (kernel.bin) do echo       - kernel.bin  is %%~zF bytes.

call :BUILD_MODULE files 0x200000 0000000000200000
if %ERRORLEVEL% NEQ 0 goto :FAIL
call :BUILD_MODULE shell 0x280000 0000000000280000
if %ERRORLEVEL% NEQ 0 goto :FAIL
call :BUILD_MODULE system 0x300000 0000000000300000
if %ERRORLEVEL% NEQ 0 goto :FAIL
call :BUILD_MODULE tools 0x380000 0000000000380000
if %ERRORLEVEL% NEQ 0 goto :FAIL
echo       - Kernel and module generation completed.
echo.

echo [5/6] Deploying to the UefiDisk folder layout...
if not exist "%EFI_OUTPUT_DIR%"            mkdir "%EFI_OUTPUT_DIR%"
if not exist "%KERNEL_DIR%"                mkdir "%KERNEL_DIR%"
if not exist "%DISK_ROOT%\System\System Programs" mkdir "%DISK_ROOT%\System\System Programs"
if not exist "%DISK_ROOT%\System\Fonts"    mkdir "%DISK_ROOT%\System\Fonts"
if not exist "%DISK_ROOT%\System\Settings" mkdir "%DISK_ROOT%\System\Settings"
if not exist "%DISK_ROOT%\Programs"        mkdir "%DISK_ROOT%\Programs"
copy /Y "bootx64.efi" "%EFI_OUTPUT_DIR%\bootx64.efi" >nul
copy /Y "kernel.bin"  "%KERNEL_DIR%\kernel.bin" >nul
if %ERRORLEVEL% NEQ 0 goto :FAIL
copy /Y "files.mod"   "%KERNEL_DIR%\files.mod" >nul
copy /Y "shell.mod"   "%KERNEL_DIR%\shell.mod" >nul
copy /Y "system.mod"  "%KERNEL_DIR%\system.mod" >nul
copy /Y "tools.mod"   "%KERNEL_DIR%\tools.mod" >nul
if %ERRORLEVEL% NEQ 0 goto :FAIL
REM An old kernel.bin in the root would be a stale copy: the bootloader prefers System\Kernel.
if exist "%DISK_ROOT%\kernel.bin" del "%DISK_ROOT%\kernel.bin" >nul 2>nul
echo       - Placed bootx64.efi, kernel.bin and the modules in \System\Kernel.
echo.

echo [6/6] Cleaning up local build workspace artifacts...
del "bootx64.efi" "kernel.o" "kernel_entry.o" "kernel.pe" "kernel.map" "kernel.elf" "kernel.bin" >nul 2>nul
del "files.o" "shell.o" "system.o" "tools.o" "files.pe" "shell.pe" "system.pe" "tools.pe" "files.mod" "shell.mod" "system.mod" "tools.mod" >nul 2>nul
echo       - Local staging area sanitized.
echo.

echo ===================================================
echo  SUCCESS: System fully compiled and deployed!
echo ===================================================
pause
exit /b 0

REM ---- %1 = module name, %2 = the address it is linked for (see shell.h), %3 = the same as nm prints it ----
:BUILD_MODULE
gcc %CFLAGS% -c mod_%1.c -o %1.o
if %ERRORLEVEL% NEQ 0 exit /b 1
ld -T module.ld --defsym MODULE_BASE=%2 -e module_header --image-base 0 -o %1.pe %1.o
if %ERRORLEVEL% NEQ 0 exit /b 1
nm %1.pe | findstr /R /C:"%3 . module_header" >nul
if %ERRORLEVEL% NEQ 0 (
    echo [X] Error: module %1 is not linked at %2. Check module.ld and the ld flags.
    exit /b 1
)
objcopy -O binary %1.pe %1.mod
if %ERRORLEVEL% NEQ 0 exit /b 1
for %%F in (%1.mod) do echo       - %1.mod is %%~zF bytes at %2.
exit /b 0

:FAIL
echo.
echo [X] Error occurred during compile! Check and fix code.
pause
exit /b 1
