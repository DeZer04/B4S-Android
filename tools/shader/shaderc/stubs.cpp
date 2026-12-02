// What the runtime provides around the shader recompiler, for the host tool (tools/shader/shaderc).
#include <csetjmp>
#include <cstdint>
#include <cstdlib>
#include <string>

#include "common/decoder.h"

// runtime/pcport/runtime_memory.c (bbport_toggles.h): no optimization switched off, no fault recovery.
extern "C" std::uint64_t runtime_disabled_optimizations = 0;
extern "C" __thread sigjmp_buf* runtime_fault_recover = nullptr;

namespace AmdGpu {
// shim/bbport_settings.cpp: MSAA off (the launcher's default on the phone; B4S_SHADERC_MSAA=1 keeps it).
bool BbNoMsaa() {
    const char* v = std::getenv("B4S_SHADERC_MSAA");
    return !(v && v[0] == '1');
}
} // namespace AmdGpu

// common/decoder.cpp needs Zydis; the SRT walker's disassembly dump and x86 fault patching are not used
// offline (a replay never runs the walker).
namespace Common {
DecoderImpl::DecoderImpl() = default;
DecoderImpl::~DecoderImpl() = default;
std::string DecoderImpl::disassembleInst(ZydisDecodedInstruction&, ZydisDecodedOperand*, u64) {
    return {};
}
ZyanStatus DecoderImpl::decodeInstruction(ZydisDecodedInstruction&, ZydisDecodedOperand*, void*, u64) {
    return 1;   // failure
}
} // namespace Common
