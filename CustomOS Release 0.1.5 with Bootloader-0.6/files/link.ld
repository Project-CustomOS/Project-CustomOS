SECTIONS
{
    . = 0x0000;
    
    .text : ALIGN(16) {
        kernel_entry.o(.text)
        *(.text*)
    }
    
    .rodata : ALIGN(16) {
        *(.rodata*)
    }

    .data : ALIGN(16) {
        *(.data*)
    }

    .bss : ALIGN(16) {
        __bss_start = .;
        *(COMMON)
        *(.bss*)
        __bss_end = .;
    }
}