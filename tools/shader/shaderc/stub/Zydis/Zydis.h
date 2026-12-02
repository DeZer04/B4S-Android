// Minimal Zydis stand-in for tools/shader/shaderc: only the types and constants the shader recompiler's
// SRT walker dump / fault patch name (flatten_extended_userdata_pass.cpp). Nothing here decodes.
#pragma once
#include <cstdint>

using ZyanStatus = std::uint32_t;
#define ZYAN_STATUS_SUCCESS 0u
#define ZYAN_SUCCESS(s) ((s) == 0u)
#define ZYDIS_MAX_OPERAND_COUNT 10

enum ZydisMnemonic { ZYDIS_MNEMONIC_INVALID, ZYDIS_MNEMONIC_MOV };
enum ZydisOperandType { ZYDIS_OPERAND_TYPE_UNUSED, ZYDIS_OPERAND_TYPE_REGISTER, ZYDIS_OPERAND_TYPE_MEMORY };
enum ZydisRegister { ZYDIS_REGISTER_NONE, ZYDIS_REGISTER_RDI, ZYDIS_REGISTER_R10D };

struct ZydisDecodedInstruction {
    ZydisMnemonic mnemonic;
    std::uint8_t length;
};
struct ZydisDecodedOperand {
    ZydisOperandType type;
    struct {
        ZydisRegister value;
    } reg;
};
struct ZydisDecoder {};
struct ZydisFormatter {};
