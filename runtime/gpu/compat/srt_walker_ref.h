// SPDX-License-Identifier: GPL-2.0-or-later
// B4S-Android: what the rest of the renderer sees of the arm64 SRT walker (see srt_vm.h).
// shader_recompiler/ir/passes/srt.h uses SrtWalkerRef as PFN_SrtWalker on arm64.
#pragma once

#include <cstddef>
#include <cstdint>

namespace Shader {

// Interprets a recorded walker: user_data is the shader's 16 user-data dwords, flat_dst the
// flattened buffer (already holding them in its first 16 dwords).
void RunSrtWalker(const uint8_t* code, const uint32_t* user_data, uint32_t* flat_dst);

// B4S: a walker translated once into a compact op list (srt_vm.cpp): table entries, runs of
// dword copies and stack ops run directly, anything else as the recorded instruction.
struct SrtProgram;
void RunSrtProgram(const SrtProgram* program, const uint32_t* user_data, uint32_t* flat_dst);
// The compact form of the walker at `code` (up to `size` bytes, ending at its ret), or null:
// translation off (B4S_SRT_FAST=0) or a walker it cannot translate. Never freed, like the arena.
const SrtProgram* CompileSrtWalker(const uint8_t* code, size_t size);
// B4S, 2026-12-07: the same with the switches given (the test, tools/bench/srt_vm_test.cpp).
// B4S_SRT_FAST: Ops = the op list (unset or any other value: the default), Off = the interpreter
// ("0"), Pure = 8-byte ops for b4s_srt_run_pure where the walker allows it, else the op list
// ("pure"; the default in dev45 only). verify (B4S_SRT_VERIFY=1): each run is checked against the interpreter; a difference
// stops the process.
enum class SrtFastMode : uint8_t { Off, Ops, Pure };
const SrtProgram* CompileSrtWalker(const uint8_t* code, size_t size, SrtFastMode mode, bool verify);
bool IsPureSrtProgram(const SrtProgram* program);

// arm64 stand-in for the walker function pointer: points at bytecode, callable like the x86 one.
class SrtWalkerRef {
public:
    constexpr SrtWalkerRef() = default;
    constexpr SrtWalkerRef(std::nullptr_t) {}
    explicit SrtWalkerRef(const uint8_t* code_) : code(code_) {}
    SrtWalkerRef(const uint8_t* code_, const SrtProgram* program_) : code(code_), program(program_) {}
    explicit operator bool() const { return code != nullptr; }
    void operator()(const uint32_t* user_data, uint32_t* flat_dst) const {
        if (program) {
            RunSrtProgram(program, user_data, flat_dst);
        } else {
            RunSrtWalker(code, user_data, flat_dst);
        }
    }
    const uint8_t* Code() const { return code; }

private:
    const uint8_t* code = nullptr;
    const SrtProgram* program = nullptr; // B4S: the compact form, when translated
};

// Installs the fault handler that makes faulting guest loads in the walker return 0.
void RegisterSrtWalkerFaultHandler();
// The handler itself (context: the signal's ucontext_t); the test's arm64 build calls it from its
// own SIGSEGV handler.
bool SrtWalkerFaultHandler(void* context, void* fault_address);

} // namespace Shader
