/*
 * jump64.S
 *
 * Thunk-less 32-bit IA32 Protected Mode -> 64-bit Long Mode transition
 * directly into 64-bit Windows ntoskrnl.exe!KiSystemStartup (post-ExitBootServices).
 */
    .text
    .code32
    .globl _quibble_enter_win64
    .p2align 4
_quibble_enter_win64:
    cli
    movl    4(%esp), %ebx           /* %ebx = physical pointer to quib_32to64_handoff */

    /* 1. Disable 32-bit paging (CR0.PG) if 32-bit UEFI firmware had it enabled */
    movl    %cr0, %eax
    andl    $0x7FFFFFFF, %eax
    movl    %eax, %cr0

    /* 2. Enable PAE (bit 5), PGE (bit 7), OSFXSR (bit 9), OSXMMEXCPT (bit 10) in CR4 */
    movl    %cr4, %eax
    orl     $0x000006A0, %eax
    movl    %eax, %cr4

    /* 3. Load 64-bit 4-level PML4 into CR3 */
    movl    0x00(%ebx), %eax        /* handoff->pml4_pa */
    movl    %eax, %cr3

    /* 4. Enable Long Mode (LME), SYSCALL (SCE), and NXE (if supported) in IA32_EFER */
    movl    $0xC0000080, %ecx
    rdmsr
    orl     0x04(%ebx), %eax        /* handoff->efer_or_mask */
    wrmsr

    /* 5. Enable 64-bit Paging + WP + AM + NE + ET + PE (clear CD/NW/TS/EM/MP) in CR0 */
    movl    %cr0, %eax
    andl    $0x9FFFFFF1, %eax
    orl     $0x80050031, %eax
    movl    %eax, %cr0

    /* 6. Load temporary mixed GDT (0x10 = 64-bit CS, 0x18 = flat DS/SS) */
    lgdt    0x08(%ebx)

    /* 7. Position-independent far transition into 64-bit Long Mode (CS = 0x10) */
    call    0f
0:
    popl    %eax
    addl    $(.Llong_mode_64 - 0b), %eax
    pushl   $0x10
    pushl   %eax
    lretl

    .code64
    .p2align 4
.Llong_mode_64:
    /* Zero-extend %ebx to 64-bit %rbx (handoff struct is < 4 GiB and 1:1 mapped) */
    movl    %ebx, %ebx

    /* 8. Load flat 64-bit data/stack selectors (0x18 = KGDT_R0_DATA) */
    movw    $0x18, %ax
    movw    %ax, %ds
    movw    %ax, %es
    movw    %ax, %ss
    xorw    %ax, %ax
    movw    %ax, %fs
    movw    %ax, %gs

    /* 9. Switch to Windows 64-bit kernel stack (16-byte aligned, with shadow space) */
    movq    0x80(%rbx), %rsp        /* handoff->kernel_rsp0 */
    andq    $-16, %rsp
    subq    $0x40, %rsp

    /* 10. Load Windows x64 GDT, Task Register (KGDT_TSS = 0x40), and Windows x64 IDT */
    lgdt    0x30(%rbx)              /* handoff->win_gdtr_limit/base */
    movw    $0x40, %ax
    ltr     %ax
    lidt    0x40(%rbx)              /* handoff->win_idtr_limit/base */

    /* 11. Initialize 64-bit rt64 Runtime Services: rt64_entry(rt64_data_pa) */
    movq    0x58(%rbx), %rcx        /* arg1: RT64_SHARED_DATA* */
    movq    0x50(%rbx), %rax        /* rt64_entry */
    testq   %rax, %rax
    jz      .Lskip_rt64
    call    *%rax

    /* 12. Call rt64->SetVirtualAddressMap(map_size, desc_size, 1, map_pa) */
    movq    0x70(%rbx), %rcx        /* arg1: MemoryMapSize */
    testq   %rcx, %rcx
    jz      .Lskip_rt64
    movq    0x78(%rbx), %rdx        /* arg2: DescriptorSize */
    movl    $1, %r8d                /* arg3: EFI_MEMORY_DESCRIPTOR_VERSION */
    movq    0x68(%rbx), %r9         /* arg4: VirtualMap (physical, 1:1 mapped) */
    movq    0x60(%rbx), %rax        /* &rt_data->RuntimeServicesTable[0] */
    call    *56(%rax)               /* offset +56 = SetVirtualAddressMap */

.Lskip_rt64:
    /* 13. Re-enable IDE controller interrupts (matches native Quibble handoff) */
    xorl    %eax, %eax
    movw    $0x3F6, %dx
    outb    %al, %dx
    movw    $0x376, %dx
    outb    %al, %dx

    /* 14. Optional QEMU debugcon milestone (port 0xE9) */
    movw    $0xE9, %dx
    inb     %dx, %al
    cmpb    $0xE9, %al
    jne     .Lcall_kernel
    movb    $'6', %al
    outb    %al, %dx
    movb    $'4', %al
    outb    %al, %dx
    movb    $'!', %al
    outb    %al, %dx
    movb    $'\n', %al
    outb    %al, %dx

.Lcall_kernel:
    /* 15. Enter 64-bit ntoskrnl.exe!KiSystemStartup(LOADER_PARAMETER_BLOCK*) */
    movq    0x80(%rbx), %rsp        /* handoff->kernel_rsp0 (page-aligned -> %16 == 0) */
    subq    $0x20, %rsp             /* 32-byte MS x64 home space inside mapped stack */
    movq    0x88(%rbx), %rcx        /* arg1: LOADER_PARAMETER_BLOCK* VA */
    movq    0x90(%rbx), %rax        /* KiSystemStartup VA */
    call    *%rax

.Lhang:
    hlt
    jmp     .Lhang
