// uint64_t b4s_host_call(const void *fn, const uint64_t gpr[8], const void *vec /* 8 x 16 B */,
//                        const uint64_t *stack, uint64_t nstack, void *vret /* 16 B */)
//
// Calls the native (AAPCS64) function `fn` with x0-x7 = gpr[0..7], q0-q7 = vec[0..7] and
// `nstack` 8-byte words copied from `stack` onto the native stack. Returns x0; q0 is
// stored to *vret. cpu_fex.cpp fills these from the guest's SysV registers.
    .text
    .globl b4s_host_call
    .type b4s_host_call, %function
    .p2align 2
b4s_host_call:
    stp x29, x30, [sp, #-48]!
    mov x29, sp
    stp x19, x20, [sp, #16]
    mov x19, x5                 // vret
    mov x16, x0                 // fn
    mov x9, x1                  // gpr

    add x10, x4, #1             // stack bytes = round_up(nstack, 2) * 8 (keeps sp 16-aligned)
    and x10, x10, #~1
    lsl x10, x10, #3
    sub sp, sp, x10
    mov x20, x10
    mov x11, #0
1:  cmp x11, x4
    b.hs 2f
    ldr x12, [x3, x11, lsl #3]
    str x12, [sp, x11, lsl #3]
    add x11, x11, #1
    b 1b
2:
    ldp q0, q1, [x2]
    ldp q2, q3, [x2, #32]
    ldp q4, q5, [x2, #64]
    ldp q6, q7, [x2, #96]
    ldp x0, x1, [x9]
    ldp x2, x3, [x9, #16]
    ldp x4, x5, [x9, #32]
    ldp x6, x7, [x9, #48]
    blr x16

    add sp, sp, x20
    str q0, [x19]
    ldp x19, x20, [sp, #16]
    ldp x29, x30, [sp], #48
    ret
    .size b4s_host_call, . - b4s_host_call
    .section .note.GNU-stack, "", %progbits
