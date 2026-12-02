/* B4S static recompilation, differential tests (tools/recomp/difftest/README.md): the native trampoline.
 *
 * dt_native_call() runs guest x86-64 code natively with the full register state from dt_in and captures the
 * state after it returns into dt_out:
 *   - saves the host's callee-saved registers, MXCSR and stack pointer, and loads the x87 state from the
 *     FXSAVE image dt_fx_in (difftest.c builds it from the input's x87 state: fninit's state for a test
 *     run, the generated code's state for a callee run natively or an escape continuation);
 *   - loads ymm0-15, MXCSR, RFLAGS (popfq on the host stack) and then all 16 GPRs including rsp (plain movs,
 *     which leave the flags alone), all RIP-relative so no register is needed as a base;
 *   - jumps to dt_target. The caller has already stored the return address (dt_native_landing) at [rsp], as
 *     a `call` would have, so the guest's `ret` lands below with rsp = input rsp + 8;
 *   - dt_native_landing stores all GPRs (RIP-relative), switches back to the host stack (a mov: flags kept),
 *     then saves RFLAGS, ymm0-15, MXCSR and the x87 state (FXSAVE to dt_fx_out), resets the x87 unit
 *     (fninit) and returns to the C caller.
 * Faults inside the guest code are handled by difftest.c's signal handler (sigaltstack + siglongjmp).
 * Layout of DtState: gpr[16] at 0, rflags at 128, mxcsr at 136, ymm[16] (32 bytes each) at 160.
 */
#define GPR(i) (8 * (i))
#define RFLAGS 128
#define MXCSR 136
#define YMM(i) (160 + 32 * (i))

    .text
    .globl dt_native_call
    .type dt_native_call, @function
dt_native_call:
    push %rbx
    push %rbp
    push %r12
    push %r13
    push %r14
    push %r15
    sub $8, %rsp
    stmxcsr (%rsp)
    mov %rsp, dt_host_rsp(%rip)
    fxrstor dt_fx_in(%rip)

    vmovdqu dt_in+YMM(0)(%rip), %ymm0
    vmovdqu dt_in+YMM(1)(%rip), %ymm1
    vmovdqu dt_in+YMM(2)(%rip), %ymm2
    vmovdqu dt_in+YMM(3)(%rip), %ymm3
    vmovdqu dt_in+YMM(4)(%rip), %ymm4
    vmovdqu dt_in+YMM(5)(%rip), %ymm5
    vmovdqu dt_in+YMM(6)(%rip), %ymm6
    vmovdqu dt_in+YMM(7)(%rip), %ymm7
    vmovdqu dt_in+YMM(8)(%rip), %ymm8
    vmovdqu dt_in+YMM(9)(%rip), %ymm9
    vmovdqu dt_in+YMM(10)(%rip), %ymm10
    vmovdqu dt_in+YMM(11)(%rip), %ymm11
    vmovdqu dt_in+YMM(12)(%rip), %ymm12
    vmovdqu dt_in+YMM(13)(%rip), %ymm13
    vmovdqu dt_in+YMM(14)(%rip), %ymm14
    vmovdqu dt_in+YMM(15)(%rip), %ymm15
    ldmxcsr dt_in+MXCSR(%rip)
    pushq dt_in+RFLAGS(%rip)
    popfq
    mov dt_in+GPR(0)(%rip), %rax
    mov dt_in+GPR(1)(%rip), %rcx
    mov dt_in+GPR(2)(%rip), %rdx
    mov dt_in+GPR(3)(%rip), %rbx
    mov dt_in+GPR(5)(%rip), %rbp
    mov dt_in+GPR(6)(%rip), %rsi
    mov dt_in+GPR(7)(%rip), %rdi
    mov dt_in+GPR(8)(%rip), %r8
    mov dt_in+GPR(9)(%rip), %r9
    mov dt_in+GPR(10)(%rip), %r10
    mov dt_in+GPR(11)(%rip), %r11
    mov dt_in+GPR(12)(%rip), %r12
    mov dt_in+GPR(13)(%rip), %r13
    mov dt_in+GPR(14)(%rip), %r14
    mov dt_in+GPR(15)(%rip), %r15
    mov dt_in+GPR(4)(%rip), %rsp
    jmp *dt_target(%rip)

    .globl dt_native_landing
    .type dt_native_landing, @function
dt_native_landing:
    mov %rax, dt_out+GPR(0)(%rip)
    mov %rcx, dt_out+GPR(1)(%rip)
    mov %rdx, dt_out+GPR(2)(%rip)
    mov %rbx, dt_out+GPR(3)(%rip)
    mov %rsp, dt_out+GPR(4)(%rip)
    mov %rbp, dt_out+GPR(5)(%rip)
    mov %rsi, dt_out+GPR(6)(%rip)
    mov %rdi, dt_out+GPR(7)(%rip)
    mov %r8, dt_out+GPR(8)(%rip)
    mov %r9, dt_out+GPR(9)(%rip)
    mov %r10, dt_out+GPR(10)(%rip)
    mov %r11, dt_out+GPR(11)(%rip)
    mov %r12, dt_out+GPR(12)(%rip)
    mov %r13, dt_out+GPR(13)(%rip)
    mov %r14, dt_out+GPR(14)(%rip)
    mov %r15, dt_out+GPR(15)(%rip)
    mov dt_host_rsp(%rip), %rsp
    pushfq
    popq dt_out+RFLAGS(%rip)
    cld
    vmovdqu %ymm0, dt_out+YMM(0)(%rip)
    vmovdqu %ymm1, dt_out+YMM(1)(%rip)
    vmovdqu %ymm2, dt_out+YMM(2)(%rip)
    vmovdqu %ymm3, dt_out+YMM(3)(%rip)
    vmovdqu %ymm4, dt_out+YMM(4)(%rip)
    vmovdqu %ymm5, dt_out+YMM(5)(%rip)
    vmovdqu %ymm6, dt_out+YMM(6)(%rip)
    vmovdqu %ymm7, dt_out+YMM(7)(%rip)
    vmovdqu %ymm8, dt_out+YMM(8)(%rip)
    vmovdqu %ymm9, dt_out+YMM(9)(%rip)
    vmovdqu %ymm10, dt_out+YMM(10)(%rip)
    vmovdqu %ymm11, dt_out+YMM(11)(%rip)
    vmovdqu %ymm12, dt_out+YMM(12)(%rip)
    vmovdqu %ymm13, dt_out+YMM(13)(%rip)
    vmovdqu %ymm14, dt_out+YMM(14)(%rip)
    vmovdqu %ymm15, dt_out+YMM(15)(%rip)
    stmxcsr dt_out+MXCSR(%rip)
    fxsave dt_fx_out(%rip)
    fninit
    ldmxcsr (%rsp)
    add $8, %rsp
    pop %r15
    pop %r14
    pop %r13
    pop %r12
    pop %rbp
    pop %rbx
    vzeroupper
    ret

    .section .note.GNU-stack, "", @progbits
