// Fault-tolerant guest loads for the SRT walker interpreter (srt_vm.cpp). If the load at
// b4s_srt_load*_insn faults, SrtWalkerFaultHandler sets x0 = 0 and resumes at the `ret`.
    .text
    .p2align 2
    .globl b4s_srt_load64
    .globl b4s_srt_load64_insn
    .type b4s_srt_load64, %function
b4s_srt_load64:
b4s_srt_load64_insn:
    ldr x0, [x0]
    ret
    .size b4s_srt_load64, . - b4s_srt_load64

    .p2align 2
    .globl b4s_srt_load32
    .globl b4s_srt_load32_insn
    .type b4s_srt_load32, %function
b4s_srt_load32:
b4s_srt_load32_insn:
    ldr w0, [x0]
    ret
    .size b4s_srt_load32, . - b4s_srt_load32

// B4S: uint32_t b4s_srt_copy32(const void* source, void* dest, size_t count), count >= 1: copies
// count dwords and returns the last one. If the load at b4s_srt_copy32_insn faults, the handler
// sets w3 = 0 and resumes at the next instruction (no write-back addressing, so the loop goes on).
    .p2align 2
    .globl b4s_srt_copy32
    .globl b4s_srt_copy32_insn
    .type b4s_srt_copy32, %function
b4s_srt_copy32:
1:
b4s_srt_copy32_insn:
    ldr w3, [x0]
    add x0, x0, #4
    str w3, [x1], #4
    subs x2, x2, #1
    b.ne 1b
    mov w0, w3
    ret
    .size b4s_srt_copy32, . - b4s_srt_copy32
    .section .note.GNU-stack, "", %progbits
