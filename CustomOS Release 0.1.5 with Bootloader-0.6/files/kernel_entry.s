.global _start
.text
_start:
    # Ensure 16-byte stack alignment for the x64 ABI
    andq $-16, %rsp

    # Save incoming UEFI boot parameters (%rcx = DeviceHandle, %rdx = SystemTable)
    pushq %rcx
    pushq %rdx

    # Zero-initialize the .bss section so all uninitialized variables start at 0
    leaq __bss_start(%rip), %rdi
    leaq __bss_end(%rip), %rcx
    subq %rdi, %rcx          # Calculate .bss size in bytes
    jz .L_skip_bss

    xorq %rax, %rax          # Value to write (0)
    cld                      # Ensure string direction is forward
    rep stosb                # Zero-fill memory byte by byte

.L_skip_bss:
    # Restore UEFI parameters into the correct Microsoft x64 ABI registers
    popq %rdx                # Restores SystemTable into %rdx
    popq %rcx                # Restores DeviceHandle into %rcx

    # Jump into your C kernel main function
    call kernel_main

    # If kernel_main ever returns, halt safely
    cli
.L_halt:
    hlt
    jmp .L_halt
