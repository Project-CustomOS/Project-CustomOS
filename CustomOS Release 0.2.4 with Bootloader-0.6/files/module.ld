/*
 * CustomOS kernel module layout.
 *
 * A module is a flat binary that the core loads (without any relocation) at
 * the fixed address it was linked for, so MODULE_BASE must match the
 * MODULE_*_BASE value in shell.h. Compile.cmd passes it with --defsym, for
 * example:  ld -T module.ld --defsym MODULE_BASE=0x200000 ...
 *
 * module_header (see mod_*.c) is placed first; the core reads it from the first
 * 64 bytes of the file. Like the kernel, a module is linked as a PE file with
 * --image-base 0, so the addresses written here are the final ones.
 */
MODULE_WINDOW_SIZE = 0x80000;     /* 512 KB per module, includes .bss */

SECTIONS
{
    . = MODULE_BASE;

    .text : ALIGN(16) {
        __module_base = .;
        *(.modhdr)
        *(.text*)
    }

    /* MinGW puts read-only data (every L"..." string) in .rdata, ELF in .rodata */
    .rodata : ALIGN(16) {
        *(.rodata*)
        *(.rdata*)
    }

    .data : ALIGN(16) {
        *(.data*)
    }

    .bss : ALIGN(16) {
        *(COMMON)
        *(.bss*)
    }

    /* Defined outside .bss on purpose: a module without any .bss (the linker
       drops an empty section) must still end at the right address. */
    . = ALIGN(16);
    __module_end = .;

    /DISCARD/ : {
        *(.eh_frame*)
        *(.pdata*)
        *(.xdata*)
        *(.comment)
        *(.note*)
    }
}

ASSERT(module_header == MODULE_BASE, "module_header must be the first byte of the module")
ASSERT(__module_end - MODULE_BASE <= MODULE_WINDOW_SIZE, "module image including .bss is larger than its 512 KB window")
