/* tools/recomp/bridge_test/fex: the guest image of the FEX harness (x86-64, assembled with the build machine's
 * GNU as and loaded at B4S_RECOMP_IMAGE_BASE). Offsets matter: fex_module.c lifts some of these functions by
 * hand, and the bridge patches their entries. */
    .intel_syntax noprefix
    .text

    .org 0x1000
f_add:                      /* recompiled (g_1000): rax = rdi + rsi */
    lea rax, [rdi + rsi]
    ret

    .org 0x1100
f_escape:                   /* recompiled (g_1100): rax = rdi * 2, then escapes at 0x1180 */
    lea rax, [rdi + rdi]
    jmp f_escape_rest
    .org 0x1180
f_escape_rest:              /* where the native version escapes to: FEX runs this */
    add rax, 1000
    ret

    .org 0x2000
fex_loop:                   /* FEX code: calls f_add rdi times (FEX -> native crossings) */
    push rbx
    mov rbx, rdi
    xor eax, eax
    test rbx, rbx
    jz 2f
1:  mov rdi, rax
    mov esi, 1
    call f_add
    dec rbx
    jnz 1b
2:  pop rbx
    ret

    .org 0x2100
fex_loop_guest:             /* FEX code: calls guest g_inc rdi times (no crossing; the FEX baseline) */
    push rbx
    mov rbx, rdi
    xor eax, eax
    test rbx, rbx
    jz 2f
1:  mov rdi, rax
    call g_inc
    dec rbx
    jnz 1b
2:  pop rbx
    ret

    .org 0x3000
g_inc:                      /* guest only: rax = rdi + 1 */
    lea rax, [rdi + 1]
    ret

    .org 0x3100
x87_caller:                 /* fld1 ; call 0x4400 (native: reads st0, makes it 2.0) ; fstp qword [rdi] ; ret */
    fld1
    push rdi
    call native_x87
    pop rdi
    fstp qword ptr [rdi]
    ret

    .org 0x3200
vector_caller:              /* ymm3 = [rdi], mxcsr = [rdi+32] ; call 0x4600 ; [rdi+64] = ymm4 ; [rdi+96] = mxcsr */
    push rbx
    mov rbx, rdi
    vmovdqu ymm3, [rbx]
    ldmxcsr [rbx + 32]
    call native_vector
    vmovdqu [rbx + 64], ymm4
    stmxcsr [rbx + 96]
    pop rbx
    ret

    /* entries of the native-only test functions (fex_module.c), called from FEX through their patched entries */
    .org 0x4000
native_to_fex_loop: nop; nop; nop; nop; nop; nop; nop; ret
    .org 0x4100
native_hle_loop: nop; nop; nop; nop; nop; nop; nop; ret
    .org 0x4200
native_dispatch_loop: nop; nop; nop; nop; nop; nop; nop; ret
    .org 0x4300
native_direct_loop: nop; nop; nop; nop; nop; nop; nop; ret
    .org 0x4400
native_x87: nop; nop; nop; nop; nop; nop; nop; ret
    .org 0x4500
native_escape_caller: nop; nop; nop; nop; nop; nop; nop; ret
    .org 0x4600
native_vector: nop; nop; nop; nop; nop; nop; nop; ret

    /* B4S, 2026-12-06 (docs/research/crash-evm014.md): the shape of krixsan's font canary in the text parser
     * 0xc328e0. cave_fn is recompiled the way the lifter lifts a patched variant (g_5000): its patched bytes
     * jump into a code cave outside every function, and the cave jumps back into its middle. cave_loop (FEX
     * code) calls it rdi times. The harness reports both pieces as patch writes (runtime_patch_writes) in the
     * "cave" scenario, not in "cave-old" (the bridge before the fix). */
    .org 0x5000
cave_fn:                    /* rax = rdi + 101: +100 in the cave, +1 in f_add */
    push rbp
    mov rbp, rsp
    sub rsp, 32
    mov rax, rdi
cave_hook:                  /* 0x500b, the patch: out of the function (5 bytes) */
    jmp cave
cave_back:
    mov rdi, rax
    mov esi, 1
    call f_add              /* native, entered from the FEX run after the cave: as 0xc332e0 from 0xc328e0 */
    leave
    ret

    .org 0x5100
cave_loop:                  /* FEX code: rax = 0, then rax = cave_fn(rax) rdi times */
    push rbx
    mov rbx, rdi
    xor eax, eax
    test rbx, rbx
    jz 2f
1:  mov rdi, rax
    call cave_fn
    dec rbx
    jnz 1b
2:  pop rbx
    ret

    .org 0x5400
cave:                       /* the code cave (0x5400, 9 bytes): patch bytes outside every function */
    add rax, 100
    jmp cave_back

    /* B4S, 2026-12-08 (docs/research/crash-decodeproc-2026-12-08.md): the shape of the GUI parser 0xd84090 that
     * decodeProc runs for every GUI file. jt_fn keeps a frame pointer and dispatches through a jump table the
     * lifter did not resolve, so its lift (g_6000) takes the in-body jmp rax for a tail call through
     * b4s_recomp_call while the frame is still on the stack. jt_loop (FEX code) calls it rdi times. The bridge
     * takes the jump for one inside jt_fn because rbp - rsp is the prologue's frame (8 + 24 bytes). */
    .org 0x6000
jt_fn:                      /* rax = rdi + 10 * ((rdi & 3) + 1) + 1: +10..40 in the case, +1 in f_add */
    push rbp
    mov rbp, rsp
    push rbx
    sub rsp, 24
    mov qword ptr [rsp], 0  /* a local at [rsp], as in 0xd84090: CallGuest's marker lands on it */
    mov rbx, rdi
    lea rsi, [rip + jt_table]
    mov eax, edi
    and eax, 3
    movsxd rax, dword ptr [rsi + rax*4]
    add rax, rsi
    jmp rax                 /* the dispatch the lift takes for a tail call */
jt_case0:
    mov eax, 10
    jmp jt_join
jt_case1:
    mov eax, 20
    jmp jt_join
jt_case2:
    mov eax, 30
    jmp jt_join
jt_case3:
    mov eax, 40
jt_join:
    lea rdi, [rbx + rax]
    mov esi, 1
    call f_add              /* native, entered from the FEX run of the rest of jt_fn */
    add rsp, 24
    pop rbx
    pop rbp
    ret
    .org 0x60c0
jt_table:                   /* inside jt_fn's bytes, as clang places them; g_6000 reads it at this offset */
    .long jt_case0 - jt_table, jt_case1 - jt_table, jt_case2 - jt_table, jt_case3 - jt_table

    .org 0x6200
jt_loop:                    /* FEX code: rax = 0, then rax = jt_fn(rax) rdi times */
    push rbx
    mov rbx, rdi
    xor eax, eax
    test rbx, rbx
    jz 2f
1:  mov rdi, rax
    call jt_fn
    dec rbx
    jnz 1b
2:  pop rbx
    ret
    .org 0x6300
    .byte 0
