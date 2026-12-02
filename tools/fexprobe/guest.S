// x86-64 guest functions for fexprobe (System V ABI). Assembled with the NDK's clang
// for x86_64 and copied as a raw blob into host memory, where FEXCore runs it.
// Only local labels are referenced internally, so the blob needs no relocations.
.intel_syntax noprefix
.text

// int64 g_add(int64 a, int64 b)
.globl g_add
g_add:
    lea rax, [rdi + rsi]
    ret

// uint64 g_loop(uint64 n): xorshift mix, n rounds (same as native_loop in fexprobe.cpp)
.globl g_loop
g_loop:
    movabs rax, 0x9E3779B97F4A7C15
    xor ecx, ecx
1:
    cmp rcx, rdi
    jae 2f
    mov rdx, rax
    shl rdx, 13
    xor rax, rdx
    mov rdx, rax
    shr rdx, 7
    xor rax, rdx
    mov rdx, rax
    shl rdx, 17
    xor rax, rdx
    add rax, rcx
    inc rcx
    jmp 1b
2:
    ret

// void g_sse(float out[4], const float a[4], const float b[4]): out = (a + b) * b
.globl g_sse
g_sse:
    movups xmm0, [rsi]
    movups xmm1, [rdx]
    addps xmm0, xmm1
    mulps xmm0, xmm1
    movups [rdi], xmm0
    ret

// void g_avx(float out[8], const float a[8], const float b[8]): out = (a + b) * b, 256-bit
.globl g_avx
g_avx:
    vmovups ymm0, [rsi]
    vmovups ymm1, [rdx]
    vaddps ymm0, ymm0, ymm1
    vmulps ymm0, ymm0, ymm1
    vmovups [rdi], ymm0
    vzeroupper
    ret

// void g_avx_loop(float buf[16], uint64 n): x = (x + y) * y, n rounds on 8 lanes
.globl g_avx_loop
g_avx_loop:
    vmovups ymm0, [rdi]
    vmovups ymm1, [rdi + 32]
    xor ecx, ecx
1:
    cmp rcx, rsi
    jae 2f
    vaddps ymm0, ymm0, ymm1
    vmulps ymm0, ymm0, ymm1
    inc rcx
    jmp 1b
2:
    vmovups [rdi], ymm0
    vzeroupper
    ret

// int64 g_hle(int64 a, int64 b) = host_mul(a, b) + 1, through the HLE trap
.globl g_hle
g_hle:
    sub rsp, 8
    call .Lstub_mul
    add rsp, 8
    add rax, 1
    ret

// HLE stub as the PS4 runtime will use it: index in eax, rcx saved to r10, syscall traps
// to the host handler, which writes rax and resumes after the syscall.
.Lstub_mul:
    mov eax, 1
    mov r10, rcx
    syscall
    ret

// uint64 g_hle_loop(uint64 n): n guest->host->guest round trips, returns the sum
.globl g_hle_loop
g_hle_loop:
    push rbx
    push r12
    sub rsp, 8
    mov rbx, rdi
    xor r12d, r12d
1:
    test rbx, rbx
    jz 2f
    mov rdi, rbx
    mov esi, 2
    call .Lstub_mul
    add r12, rax
    dec rbx
    jmp 1b
2:
    mov rax, r12
    add rsp, 8
    pop r12
    pop rbx
    ret

// uint64 g_tls(): PS4-style TLS read, tcb = fs:[0], then tcb[1]
.globl g_tls
g_tls:
    mov rax, qword ptr fs:[0]
    mov rax, [rax + 8]
    ret

// Callback-return marker (FEX CALLBACKRET, 0F 3E): HandleCallback returns to the host here.
.globl g_cbret
g_cbret:
    .byte 0x0f, 0x3e
    int3
    int3
