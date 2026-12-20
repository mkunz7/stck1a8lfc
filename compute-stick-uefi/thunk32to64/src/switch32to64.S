/*
 * switch32to64.S
 *
 * 32-bit IA32 UEFI -> 64-bit X64 Long Mode initial transition.
 * Assembled with: clang -target i686-unknown-windows -c switch32to64.S
 *
 * C prototype: void __cdecl enter_long_mode32(THUNK_CONTEXT *ctx);
 */

    .text
    .globl _enter_long_mode32
    .code32
_enter_long_mode32:
    pushl   %ebp
    movl    %esp, %ebp
    pushl   %ebx
    pushl   %esi
    pushl   %edi

    movl    8(%ebp), %ebx           /* ebx = THUNK_CONTEXT *ctx (< 2 GiB) */

    /* Capture 32-bit firmware EFLAGS (including IF) before CLI */
    pushfl
    popl    %eax
    movl    %eax, 0x34(%ebx)        /* Fw32Eflags */
    cli

    /* Save 32-bit firmware GDTR, IDTR, CR0, CR3, CR4, ESP, segment selectors */
    sgdt    0x44(%ebx)              /* Fw32Gdtr */
    sidt    0x4A(%ebx)              /* Fw32Idtr */

    movl    %cr0, %eax
    movl    %eax, 0x24(%ebx)        /* Fw32Cr0 */
    movl    %cr3, %eax
    movl    %eax, 0x28(%ebx)        /* Fw32Cr3 */
    movl    %cr4, %eax
    movl    %eax, 0x2C(%ebx)        /* Fw32Cr4 */

    /* Use current 32-bit firmware stack frame (aligned down) for future 64->32 calls */
    movl    %esp, %eax
    subl    $64, %eax
    andl    $0xFFFFFFF0, %eax
    movl    %eax, 0x30(%ebx)        /* Fw32Esp */

    movw    %cs, 0x38(%ebx)         /* Fw32Cs */
    movw    %ds, 0x3A(%ebx)         /* Fw32Ds */
    movw    %es, 0x3C(%ebx)         /* Fw32Es */
    movw    %ss, 0x3E(%ebx)         /* Fw32Ss */
    movw    %fs, 0x40(%ebx)         /* Fw32Fs */
    movw    %gs, 0x42(%ebx)         /* Fw32Gs */

    /* 1. Disable 32-bit paging first (in case OVMF IA32 enabled CR0.PG) */
    movl    %cr0, %eax
    andl    $0x7FFEFFF3, %eax       /* Clear PG(31), WP(16), TS(3), EM(2) */
    orl     $0x00000022, %eax       /* Set NE(5), MP(1) */
    movl    %eax, %cr0

    /* 2. Load our mixed 32/64-bit GDT */
    lgdt    0x14C(%ebx)             /* ThunkGdtr32 */

    /* 3. Enable PAE (bit 5) + OSFXSR (bit 9) + OSXMMEXCPT (bit 10) for x64 SSE */
    movl    %cr4, %eax
    orl     $0x00000620, %eax
    movl    %eax, %cr4

    /* 4. Load 64-bit identity PML4 into CR3 */
    movl    0x10(%ebx), %eax        /* Pml4Phys */
    movl    %eax, %cr3

    /* 5. Save 32-bit firmware IA32_EFER (preserves OVMF IA32 PAE NXE!) and enable LME+NXE */
    movl    $0xC0000080, %ecx
    cmpl    $0, 0xE8(%ebx)          /* Note: all x64 CPUs have EFER MSR */
    rdmsr
    movl    %eax, 0xEC(%ebx)        /* Fw32Efer */
    orl     $0x00000100, %eax       /* LME */
    cmpl    $0, 0xE8(%ebx)          /* NxSupported */
    je      1f
    orl     $0x00000800, %eax       /* NXE */
1:
    wrmsr

    /* 6. Enable Paging (CR0.PG=1, PE=1) to activate Long Mode (LMA=1) */
    movl    %cr0, %eax
    orl     $0x80000001, %eax
    movl    %eax, %cr0

    /* 7. Far jump to CS64 (0x18) via stack lretl (position-independent!) */
    call    2f
2:
    popl    %eax
    addl    $(.Llong_entry - 2b), %eax
    pushl   $0x18                   /* Cs64Selector */
    pushl   %eax
    lretl

    .code64
.Llong_entry:
    movw    $0x20, %ax              /* Ds64Selector */
    movw    %ax, %ds
    movw    %ax, %es
    movw    %ax, %ss
    xorl    %eax, %eax
    movw    %ax, %fs
    movw    %ax, %gs

    /* Switch to 64-bit stack (16-byte aligned) with 32-byte ms_abi shadow space */
    movl    %ebx, %ecx              /* Zero-extend ebx -> rcx (arg1: THUNK_CONTEXT*) */
    movq    0x88(%rcx), %rsp        /* Core64StackTop */
    andq    $-16, %rsp
    subq    $32, %rsp

    movq    0x80(%rcx), %rax        /* Core64Entry */
    callq   *%rax

.Lhalt64:
    cli
    hlt
    jmp     .Lhalt64
