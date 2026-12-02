// void b4s_recomp_host_call(const void *fn, const uint64_t gpr[8], const void *vec /* 8 x 16 B */,
//                           const uint64_t *stack, uint64_t nstack, uint64_t ret[6])
//
// b4s/recomp_bridge.cpp: an HLE import called from recompiled native code. As host_call.S (x0-x7 = gpr,
// q0-q7 = vec, `nstack` words copied onto the native stack), but it also returns x1 and q1, which the
// bridge puts in rdx and xmm1 (a 16-byte integer pair or a second vector result):
// ret[0] = x0, ret[1] = x1, ret[2..3] = q0, ret[4..5] = q1.
#if defined(__aarch64__)
    .text
    .globl b4s_recomp_host_call
    .type b4s_recomp_host_call, %function
    .p2align 2
b4s_recomp_host_call:
    stp x29, x30, [sp, #-48]!
    mov x29, sp
    stp x19, x20, [sp, #16]
    mov x19, x5                 // ret
    mov x16, x0                 // fn
    mov x9, x1                  // gpr

    add x10, x4, #1             // stack bytes = round_up(nstack, 2) * 8 (keeps sp 16-aligned)
    and x10, x10, #~1
    lsl x10, x10, #3
    sub sp, sp, x10
    mov x20, x10
    cmp x4, #8                  // the bridge always passes 8 words: four pairs instead of the loop
    b.ne 0f
    ldp x11, x12, [x3]
    stp x11, x12, [sp]
    ldp x11, x12, [x3, #16]
    stp x11, x12, [sp, #16]
    ldp x11, x12, [x3, #32]
    stp x11, x12, [sp, #32]
    ldp x11, x12, [x3, #48]
    stp x11, x12, [sp, #48]
    b 2f
0:  mov x11, #0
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
    stp x0, x1, [x19]
    stp q0, q1, [x19, #16]
    ldp x19, x20, [sp, #16]
    ldp x29, x30, [sp], #48
    ret
    .size b4s_recomp_host_call, . - b4s_recomp_host_call
#endif
    .section .note.GNU-stack, "", %progbits
