/*
 * trampoline64.S
 *
 * Bidirectional 64-bit Long Mode -> 32-bit IA32 UEFI -> 64-bit Long Mode
 * call bridge. Must be loaded < 2 GiB in 1:1 identity-mapped memory.
 *
 * Assembled with: clang -target x86_64-unknown-windows -c trampoline64.S
 * C prototype: uint32_t thunk_call32_asm(THUNK_CONTEXT *ctx);  (RCX = ctx)
 */

    .text
    .globl thunk_call32_asm
    .code64
thunk_call32_asm:
    /* Save RFLAGS and disable interrupts immediately */
    pushfq
    popq    %rax
    cli

    /* Push x64 callee-saved GPRs on caller's stack */
    pushq   %rbx
    pushq   %rbp
    pushq   %rdi
    pushq   %rsi
    pushq   %r12
    pushq   %r13
    pushq   %r14
    pushq   %r15

    movq    %rcx, %rbx              /* rbx = THUNK_CONTEXT *ctx (< 2 GiB) */
    movq    %rax, 0xF8(%rbx)        /* Caller64Rflags */
    movq    %rsp, 0xF0(%rbx)        /* Caller64Rsp */

    /* Save caller's CR0, CR3, CR4, GDTR, IDTR, segments, EFER, FS_BASE, GS_BASE */
    movq    %cr0, %rax
    movq    %rax, 0x100(%rbx)       /* Caller64Cr0 */
    movq    %cr3, %rax
    movq    %rax, 0x108(%rbx)       /* Caller64Cr3 */
    movq    %cr4, %rax
    movq    %rax, 0x110(%rbx)       /* Caller64Cr4 */

    sgdt    0x130(%rbx)             /* Caller64Gdtr */
    sidt    0x13A(%rbx)             /* Caller64Idtr */

    movw    %cs, 0x144(%rbx)        /* Caller64Cs */
    movw    %ds, 0x146(%rbx)        /* Caller64Ds */
    movw    %es, 0x148(%rbx)        /* Caller64Es */
    movw    %ss, 0x14A(%rbx)        /* Caller64Ss */

    movl    $0xC0000080, %ecx       /* IA32_EFER */
    rdmsr
    shlq    $32, %rdx
    orq     %rdx, %rax
    movq    %rax, 0x118(%rbx)       /* Caller64Efer */

    movl    $0xC0000100, %ecx       /* IA32_FS_BASE */
    rdmsr
    shlq    $32, %rdx
    orq     %rdx, %rax
    movq    %rax, 0x120(%rbx)       /* Caller64FsBase */

    movl    $0xC0000101, %ecx       /* IA32_GS_BASE */
    rdmsr
    shlq    $32, %rdx
    orq     %rdx, %rax
    movq    %rax, 0x128(%rbx)       /* Caller64GsBase */

    /* Switch to our < 4 GiB 1:1 identity PML4, mixed GDT, and low scratch stack */
    movl    0x10(%rbx), %eax        /* Pml4Phys */
    movq    %rax, %cr3
    lgdt    0x152(%rbx)             /* ThunkGdtr64 */

    movl    0x30(%rbx), %esp        /* Low < 4 GiB stack for far return */

    /* Far return to CS32 (0x08) compatibility mode */
    leaq    .Lcompat32(%rip), %rax
    pushq   $0x08                   /* Cs32Selector */
    pushq   %rax
    lretq

    .code32
.Lcompat32:
    movw    $0x10, %ax              /* Ds32Selector */
    movw    %ax, %ds
    movw    %ax, %es
    movw    %ax, %ss

    /* Disable 64-bit paging (drops LMA -> 0) */
    movl    %cr0, %eax
    andl    $0x7FFEFFFF, %eax       /* Clear PG and WP */
    movl    %eax, %cr0

    /* Restore 32-bit firmware EFER (clearing LME/LMA, preserving firmware NXE!) */
    movl    $0xC0000080, %ecx
    movl    0xEC(%ebx), %eax        /* Fw32Efer */
    xorl    %edx, %edx
    andl    $0xFFFFFAFF, %eax       /* Clear LME(8) and LMA(10), keep NXE(11) if fw had it! */
    wrmsr

    /* Restore 32-bit firmware CR3, CR4, CR0, GDTR, IDTR */
    movl    0x28(%ebx), %eax        /* Fw32Cr3 */
    movl    %eax, %cr3
    movl    0x2C(%ebx), %eax        /* Fw32Cr4 */
    movl    %eax, %cr4
    movl    0x24(%ebx), %eax        /* Fw32Cr0 */
    movl    %eax, %cr0

    lgdt    0x44(%ebx)              /* Fw32Gdtr */
    lidt    0x4A(%ebx)              /* Fw32Idtr */

    /* Restore 32-bit firmware segment selectors & stack */
    movw    0x3E(%ebx), %ax         /* Fw32Ss */
    movw    %ax, %ss
    movl    0x30(%ebx), %esp        /* Fw32Esp */
    movw    0x3A(%ebx), %ax         /* Fw32Ds */
    movw    %ax, %ds
    movw    0x3C(%ebx), %ax         /* Fw32Es */
    movw    %ax, %es
    movw    0x40(%ebx), %ax         /* Fw32Fs */
    movw    %ax, %fs
    movw    0x42(%ebx), %ax         /* Fw32Gs */
    movw    %ax, %gs

    /* Reload firmware's exact 32-bit CS via lretl */
    movzwl  0x38(%ebx), %eax        /* Fw32Cs */
    call    1f
1:
    popl    %edx
    addl    $(.Lfw32_cs_ready - 1b), %edx
    pushl   %eax
    pushl   %edx
    lretl

.Lfw32_cs_ready:
    /* Maintain 16-byte stack alignment for cdecl call */
    movl    0x94(%ebx), %ecx        /* Call32ArgCount */
    movl    %ecx, %eax
    shll    $2, %eax
    movl    %esp, %esi              /* Save esp before align+args */
    subl    %eax, %esp
    andl    $0xFFFFFFF0, %esp
    addl    %eax, %esp

    /* Push arguments in reverse order: Call32Args[ecx-1 .. 0] */
    testl   %ecx, %ecx
    jz      .Largs_done
.Lpush_loop:
    decl    %ecx
    pushl   0x98(%ebx, %ecx, 4)
    testl   %ecx, %ecx
    jnz     .Lpush_loop
.Largs_done:

    /* Re-enable 32-bit firmware interrupts during call if allowed and originally IF=1 */
    cmpl    $2, 0xDC(%ebx)          /* Call32NoSti == 2 => 32-bit ISR iretl call */
    je      .Ldo_isr32
    cmpl    $0, 0xDC(%ebx)          /* Call32NoSti */
    jne     .Ldo_call32
    testl   $0x200, 0x34(%ebx)      /* Fw32Eflags & IF */
    jz      .Ldo_call32
    sti

.Ldo_call32:
    movl    0x90(%ebx), %eax        /* Call32TargetFn */
    cld
    calll   *%eax
    cli
    jmp     .Lcall32_done

.Ldo_isr32:
    movl    0x90(%ebx), %eax        /* 32-bit IDT ISR entry point */
    pushfl
    andl    $0xFFFFFDFF, (%esp)     /* Keep IF=0 on simulated interrupt frame */
    movzwl  0x38(%ebx), %edx        /* Fw32Cs */
    pushl   %edx
    cld
    calll   *%eax                   /* 32-bit ISR returns here via iretl! */
    cli
    xorl    %eax, %eax

.Lcall32_done:

    movl    %esi, %esp              /* Restore esp */
    movl    %eax, 0xD8(%ebx)        /* Call32RetVal */

    /* Transition back to 64-bit Long Mode:
     * 1. Disable 32-bit paging first */
    movl    %cr0, %eax
    andl    $0x7FFEFFF3, %eax
    orl     $0x00000022, %eax
    movl    %eax, %cr0

    /* 2. Load our mixed GDT & flat 32-bit segments */
    lgdt    0x14C(%ebx)             /* ThunkGdtr32 */
    call    2f
2:
    popl    %edx
    addl    $(.Lthunk_cs32 - 2b), %edx
    pushl   $0x08
    pushl   %edx
    lretl
.Lthunk_cs32:
    movw    $0x10, %ax
    movw    %ax, %ds
    movw    %ax, %es
    movw    %ax, %ss

    /* 3. Enable PAE + SSE, load our 1:1 PML4, restore EFER (with LME=1), set CR0.PG=1 */
    movl    %cr4, %eax
    orl     $0x00000620, %eax
    movl    %eax, %cr4

    movl    0x10(%ebx), %eax        /* Pml4Phys */
    movl    %eax, %cr3

    movl    $0xC0000080, %ecx
    movl    0x118(%ebx), %eax       /* Low 32 bits of Caller64Efer */
    movl    0x11C(%ebx), %edx       /* High 32 bits of Caller64Efer */
    orl     $0x00000100, %eax       /* Ensure LME=1 */
    andl    $0xFFFFFBFF, %eax       /* Clear LMA bit 10 (read-only/reserved on wrmsr!) */
    wrmsr

    movl    %cr0, %eax
    orl     $0x80000001, %eax
    movl    %eax, %cr0

    /* 4. Far return into 64-bit Long Mode CS64 (0x18) */
    call    3f
3:
    popl    %edx
    addl    $(.Lback64 - 3b), %edx
    pushl   $0x18
    pushl   %edx
    lretl

    .code64
.Lback64:
    movw    $0x20, %ax
    movw    %ax, %ds
    movw    %ax, %es
    movw    %ax, %ss

    /* Restore caller's CR4 and CR3 (restores caller's virtual address space) */
    movq    0x110(%rbx), %rax       /* Caller64Cr4 */
    orq     $0x00000620, %rax
    movq    %rax, %cr4
    movq    0x108(%rbx), %rax       /* Caller64Cr3 */
    movq    %rax, %cr3

    /* Restore caller's GDTR and IDTR */
    lgdt    0x130(%rbx)             /* Caller64Gdtr */
    lidt    0x13A(%rbx)             /* Caller64Idtr */

    /* Restore caller's SS, DS, ES, and CS (if CS != 0x18, reload via lretq on caller stack) */
    movw    0x14A(%rbx), %ax        /* Caller64Ss */
    movw    %ax, %ss
    movq    0xF0(%rbx), %rsp        /* Caller64Rsp */
    movw    0x146(%rbx), %ax        /* Caller64Ds */
    movw    %ax, %ds
    movw    0x148(%rbx), %ax        /* Caller64Es */
    movw    %ax, %es

    movzwq  0x144(%rbx), %rax       /* Caller64Cs */
    cmpq    $0x18, %rax
    je      .Lcs64_ok
    leaq    .Lcs64_ok(%rip), %rdx
    pushq   %rax
    pushq   %rdx
    lretq
.Lcs64_ok:

    /* Restore caller's FS_BASE and GS_BASE MSRs (critical for winload.efi!) */
    movl    $0xC0000100, %ecx
    movl    0x120(%rbx), %eax
    movl    0x124(%rbx), %edx
    wrmsr

    movl    $0xC0000101, %ecx
    movl    0x128(%rbx), %eax
    movl    0x12C(%rbx), %edx
    wrmsr

    /* Restore caller's CR0 (including WP bit if caller had CR0.WP=1) */
    movq    0x100(%rbx), %rax
    movq    %rax, %cr0

    /* Fetch 32-bit return value, pop callee-saved GPRs, restore RFLAGS, return */
    movl    0xD8(%rbx), %eax        /* Call32RetVal */
    movq    0xF8(%rbx), %rcx        /* Caller64Rflags */

    popq    %r15
    popq    %r14
    popq    %r13
    popq    %r12
    popq    %rsi
    popq    %rdi
    popq    %rbp
    popq    %rbx

    pushq   %rcx
    popfq
    retq

/* =========================================================================
 * 64-Bit Debug Exception Stubs (Vectors 0..31) -> void exc64_handler_c(uint64_t *frame)
 * Stack frame passed in RCX:
 *   [0..4] = rax, rcx, rdx, r8, r9
 *   [5]    = vector
 *   [6]    = error_code (0 if CPU did not push one)
 *   [7]    = RIP, [8] = CS, [9] = RFLAGS, [10] = RSP, [11] = SS
 * ========================================================================= */
    .extern exc64_handler_c
    .extern irq64_handler_c
    .globl exc64_isr_table
    .globl irq64_stub0
    .globl irq64_stub1

.macro ISR_NOERR vec
    .p2align 4
.Lisr_\vec:
    pushq   $0
    pushq   $\vec
    jmp     .Lisr_common
.endm

.macro ISR_ERR vec
    .p2align 4
.Lisr_\vec:
    pushq   $\vec
    jmp     .Lisr_common
.endm

ISR_NOERR 0
ISR_NOERR 1
ISR_NOERR 2
ISR_NOERR 3
ISR_NOERR 4
ISR_NOERR 5
ISR_NOERR 6
ISR_NOERR 7
ISR_ERR   8
ISR_NOERR 9
ISR_ERR   10
ISR_ERR   11
ISR_ERR   12
ISR_ERR   13
ISR_ERR   14
ISR_NOERR 15
ISR_NOERR 16
ISR_ERR   17
ISR_NOERR 18
ISR_NOERR 19
ISR_NOERR 20
ISR_ERR   21
ISR_NOERR 22
ISR_NOERR 23
ISR_NOERR 24
ISR_NOERR 25
ISR_NOERR 26
ISR_NOERR 27
ISR_NOERR 28
ISR_NOERR 29
ISR_ERR   30
ISR_NOERR 31

.Lisr_common:
    pushq   %r9
    pushq   %r8
    pushq   %rdx
    pushq   %rcx
    pushq   %rax
    movq    %rsp, %rcx
    andq    $-16, %rsp
    subq    $32, %rsp
    callq   exc64_handler_c
1:  cli
    hlt
    jmp     1b

/* 224 equally-spaced 16-byte hardware IRQ stubs for vectors 32..255 */
    .p2align 4
irq64_stub0:
    pushq   $32
    jmp     .Lirq_common
    .p2align 4
irq64_stub1:
    pushq   $33
    jmp     .Lirq_common

.set vec_num, 34
.rept 222
    .p2align 4
    pushq   $vec_num
    jmp     .Lirq_common
    .set vec_num, vec_num + 1
.endr

.Lirq_common:
    pushq   %rax
    pushq   %rcx
    pushq   %rdx
    pushq   %rbx
    pushq   %rbp
    pushq   %rsi
    pushq   %rdi
    pushq   %r8
    pushq   %r9
    pushq   %r10
    pushq   %r11
    pushq   %r12
    pushq   %r13
    pushq   %r14
    pushq   %r15

    movq    %rsp, %rbp
    movq    120(%rbp), %rcx         /* rcx = vector (32..255) */

    subq    $544, %rsp
    andq    $-16, %rsp
    fxsave64 (%rsp)

    subq    $32, %rsp
    callq   irq64_handler_c
    addq    $32, %rsp

    fxrstor64 (%rsp)
    movq    %rbp, %rsp

    popq    %r15
    popq    %r14
    popq    %r13
    popq    %r12
    popq    %r11
    popq    %r10
    popq    %r9
    popq    %r8
    popq    %rdi
    popq    %rsi
    popq    %rbp
    popq    %rbx
    popq    %rdx
    popq    %rcx
    popq    %rax
    addq    $8, %rsp
    iretq

    .section .rdata,"dr"
    .p2align 3
exc64_isr_table:
    .quad .Lisr_0,  .Lisr_1,  .Lisr_2,  .Lisr_3,  .Lisr_4,  .Lisr_5,  .Lisr_6,  .Lisr_7
    .quad .Lisr_8,  .Lisr_9,  .Lisr_10, .Lisr_11, .Lisr_12, .Lisr_13, .Lisr_14, .Lisr_15
    .quad .Lisr_16, .Lisr_17, .Lisr_18, .Lisr_19, .Lisr_20, .Lisr_21, .Lisr_22, .Lisr_23
    .quad .Lisr_24, .Lisr_25, .Lisr_26, .Lisr_27, .Lisr_28, .Lisr_29, .Lisr_30, .Lisr_31
