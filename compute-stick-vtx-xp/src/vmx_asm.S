/*
 * vmx_asm.S
 *
 * Low-level x86_64 Intel VT-x (VMX) primitives and Guest<->Host world switch.
 * Assembled with: clang -target x86_64-unknown-windows -c vmx_asm.S (ms_abi)
 */

    .text

/* int vmx_on(uint64_t *phys_addr_ptr);  (RCX = &vmxon_phys) -> 0=OK, 1=CF, 2=ZF */
    .globl vmx_on
vmx_on:
    vmxon   (%rcx)
    jc      .Lfail_cf
    jz      .Lfail_zf
    xorl    %eax, %eax
    retq

/* int vmx_off(void); */
    .globl vmx_off
vmx_off:
    vmxoff
    jc      .Lfail_cf
    jz      .Lfail_zf
    xorl    %eax, %eax
    retq

/* int vmx_clear(uint64_t *phys_addr_ptr); */
    .globl vmx_clear
vmx_clear:
    vmclear (%rcx)
    jc      .Lfail_cf
    jz      .Lfail_zf
    xorl    %eax, %eax
    retq

/* int vmx_ptrld(uint64_t *phys_addr_ptr); */
    .globl vmx_ptrld
vmx_ptrld:
    vmptrld (%rcx)
    jc      .Lfail_cf
    jz      .Lfail_zf
    xorl    %eax, %eax
    retq

/* int vmx_write(uint64_t field, uint64_t val); (RCX=field, RDX=val) */
    .globl vmx_write
vmx_write:
    vmwrite %rdx, %rcx
    jc      .Lfail_cf
    jz      .Lfail_zf
    xorl    %eax, %eax
    retq

/* uint64_t vmx_read(uint64_t field); (RCX=field) -> RAX=val */
    .globl vmx_read
vmx_read:
    xorl    %eax, %eax
    vmread  %rcx, %rax
    retq

/* int vmx_invept(uint64_t type, void *desc128); (RCX=type, RDX=&eptp_desc) */
    .globl vmx_invept
vmx_invept:
    invept  (%rdx), %rcx
    jc      .Lfail_cf
    jz      .Lfail_zf
    xorl    %eax, %eax
    retq

.Lfail_cf:
    movl    $1, %eax
    retq
.Lfail_zf:
    movl    $2, %eax
    retq

/* Host descriptor helpers */
    .globl asm_sgdt
asm_sgdt:
    sgdt    (%rcx)
    retq

    .globl asm_lgdt
asm_lgdt:
    lgdt    (%rcx)
    retq

    .globl asm_sidt
asm_sidt:
    sidt    (%rcx)
    retq

    .globl asm_str
asm_str:
    xorl    %eax, %eax
    str     %ax
    retq

    .globl asm_ltr
asm_ltr:
    ltr     %cx
    retq

    .globl asm_pulse_interrupts
asm_pulse_interrupts:
    sti
    nop
    nop
    cli
    retq

/* =========================================================================
 * int vmx_run_guest(GUEST_GPRS *g, int launched, void *host_fx, void *guest_fx)
 *   RCX = GUEST_GPRS *g:
 *     0x00: rax, 0x08: rcx, 0x10: rdx, 0x18: rbx
 *     0x20: rsp_unused, 0x28: rbp, 0x30: rsi, 0x38: rdi
 *     0x40..0x78: r8..r15
 *     0x80: cr2
 *   RDX = launched (0 -> VMLAUNCH, 1 -> VMRESUME)
 *   R8  = 16-byte aligned 512B host_fx buffer
 *   R9  = 16-byte aligned 512B guest_fx buffer
 * Returns:
 *   0 = Normal VM-Exit
 *   1 = VMFailInvalid (CF=1)
 *   2 = VMFailValid   (ZF=1, inspect VM_INSTRUCTION_ERROR 0x4400)
 * ========================================================================= */
    .globl vmx_run_guest
vmx_run_guest:
    pushq   %rbx
    pushq   %rbp
    pushq   %rdi
    pushq   %rsi
    pushq   %r12
    pushq   %r13
    pushq   %r14
    pushq   %r15

    /* Save arguments on host stack (24 bytes -> keeps stack aligned cleanly) */
    pushq   %r9                     /* [rsp + 16] = guest_fx */
    pushq   %r8                     /* [rsp + 8]  = host_fx */
    pushq   %rcx                    /* [rsp + 0]  = GUEST_GPRS *g */

    /* Write live HOST_RSP (0x6C14) and HOST_RIP (0x6C16) into active VMCS */
    movl    $0x6C14, %eax
    movq    %rsp, %rbx
    vmwrite %rbx, %rax

    movl    $0x6C16, %eax
    leaq    .Lvm_exit_entry(%rip), %rbx
    vmwrite %rbx, %rax

    /* Save Host FPU/MMX/SSE & restore Guest FPU/MMX/SSE */
    fxsave64  (%r8)
    fxrstor64 (%r9)

    /* Restore Guest CR2 */
    movq    0x80(%rcx), %rax
    movq    %rax, %cr2

    /* Test launched flag BEFORE overwriting RDX/RCX */
    testl   %edx, %edx

    /* Load Guest GPRs (RCX loaded last) */
    movq    0x00(%rcx), %rax
    movq    0x10(%rcx), %rdx
    movq    0x18(%rcx), %rbx
    movq    0x28(%rcx), %rbp
    movq    0x30(%rcx), %rsi
    movq    0x38(%rcx), %rdi
    movq    0x40(%rcx), %r8
    movq    0x48(%rcx), %r9
    movq    0x50(%rcx), %r10
    movq    0x58(%rcx), %r11
    movq    0x60(%rcx), %r12
    movq    0x68(%rcx), %r13
    movq    0x70(%rcx), %r14
    movq    0x78(%rcx), %r15
    movq    0x08(%rcx), %rcx

    jnz     .Ldo_resume
    vmlaunch
    jmp     .Llaunch_failed

.Ldo_resume:
    vmresume

.Llaunch_failed:
    /* Restore Host FPU/SSE before returning error */
    movq    8(%rsp), %r8
    fxrstor64 (%r8)
    jc      .Lrun_cf
    movl    $2, %eax
    jmp     .Lrun_epilogue
.Lrun_cf:
    movl    $1, %eax
    jmp     .Lrun_epilogue

    .p2align 4
.Lvm_exit_entry:
    /* CPU restored RSP to [rsp+0] == GUEST_GPRS *g */
    pushq   %rcx                    /* Temporarily save guest RCX */
    movq    8(%rsp), %rcx           /* Load GUEST_GPRS *g */

    movq    %rax, 0x00(%rcx)
    popq    %rax                    /* Pop guest RCX into RAX */
    movq    %rax, 0x08(%rcx)
    movq    %rdx, 0x10(%rcx)
    movq    %rbx, 0x18(%rcx)
    movq    %rbp, 0x28(%rcx)
    movq    %rsi, 0x30(%rcx)
    movq    %rdi, 0x38(%rcx)
    movq    %r8,  0x40(%rcx)
    movq    %r9,  0x48(%rcx)
    movq    %r10, 0x50(%rcx)
    movq    %r11, 0x58(%rcx)
    movq    %r12, 0x60(%rcx)
    movq    %r13, 0x68(%rcx)
    movq    %r14, 0x70(%rcx)
    movq    %r15, 0x78(%rcx)

    movq    %cr2, %rax
    movq    %rax, 0x80(%rcx)

    /* Save Guest FPU/MMX/SSE & restore Host FPU/MMX/SSE */
    movq    16(%rsp), %r9
    movq    8(%rsp),  %r8
    fxsave64  (%r9)
    fxrstor64 (%r8)

    xorl    %eax, %eax              /* 0 = clean VM-Exit */

.Lrun_epilogue:
    addq    $24, %rsp
    popq    %r15
    popq    %r14
    popq    %r13
    popq    %r12
    popq    %rsi
    popq    %rdi
    popq    %rbp
    popq    %rbx
    retq
