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

// B4S, 2026-12-07 (B4S_SRT_FAST=pure): void b4s_srt_run_pure(const SrtPureOp* ops, const uint32_t*
// user_data, uint32_t* flat_dst) runs a pure walker (srt_vm.cpp, BuildPureOps) to its Ret: no
// calls, caller-saved registers only. x7 is the op (kind [7:0], count [31:16], src_dw [47:32], dst_dw
// [63:48]), x4 the current table, x5 the stack of the outer ones (128 bytes on sp, 15 at most:
// user_data is not pushed). A copy takes two dwords with one 64-bit load where the source is 8-byte
// aligned: both are in one page, so they fault together, as the two 32-bit loads would. Faulting
// loads, none with write-back: b4s_srt_pure_load64_insn (the handler sets x4 = 0, then the mask),
// b4s_srt_pure_copy64_insn and b4s_srt_pure_copy32_insn (x3 = 0, then stored); each resumes at the
// next instruction.
    .p2align 4
    .globl b4s_srt_run_pure
    .globl b4s_srt_pure_load64_insn
    .globl b4s_srt_pure_copy64_insn
    .globl b4s_srt_pure_copy32_insn
    .type b4s_srt_run_pure, %function
b4s_srt_run_pure:
    .cfi_startproc
    sub sp, sp, #128
    .cfi_def_cfa_offset 128
    mov x4, x1
    mov x5, sp
.Lpure_next:
    ldr x7, [x0], #8
    ands w8, w7, #0xff
    b.eq .Lpure_copy            // 0 CopyRun
    cmp w8, #2
    b.lo .Lpure_ret             // 1 Ret
    b.eq .Lpure_enter_root      // 2 EnterRoot
    cmp w8, #3
    b.eq .Lpure_enter           // 3 Enter
    ldr x4, [x5, #-8]!          // 4 Pop
    b .Lpure_next
.Lpure_enter:
    str x4, [x5], #8
    ubfx x10, x7, #32, #16
    add x10, x4, x10, lsl #2
    b .Lpure_load
.Lpure_enter_root:
    ubfx x10, x7, #32, #16
    add x10, x1, x10, lsl #2
.Lpure_load:
b4s_srt_pure_load64_insn:
    ldr x4, [x10]
    and x4, x4, #0xffffffffffff
    b .Lpure_next
.Lpure_copy:
    ubfx x9, x7, #16, #16       // dwords
    ubfx x10, x7, #32, #16
    lsr x11, x7, #48
    add x10, x4, x10, lsl #2    // source
    add x11, x2, x11, lsl #2    // destination
.Lpure_copy_next:
    tst x10, #7
    b.ne .Lpure_copy32
    cmp x9, #2
    b.lo .Lpure_copy32
.Lpure_copy64:
b4s_srt_pure_copy64_insn:
    ldr x3, [x10]
    add x10, x10, #8
    str x3, [x11], #8
    sub x9, x9, #2
    cmp x9, #2
    b.hs .Lpure_copy64
    cbz x9, .Lpure_next
.Lpure_copy32:
b4s_srt_pure_copy32_insn:
    ldr w3, [x10]
    add x10, x10, #4
    str w3, [x11], #4
    subs x9, x9, #1
    b.ne .Lpure_copy_next       // a source 4 bytes off 8 pairs up from the next dword
    b .Lpure_next
.Lpure_ret:
    add sp, sp, #128
    .cfi_def_cfa_offset 0
    ret
    .cfi_endproc
    .size b4s_srt_run_pure, . - b4s_srt_run_pure
    .section .note.GNU-stack, "", %progbits
