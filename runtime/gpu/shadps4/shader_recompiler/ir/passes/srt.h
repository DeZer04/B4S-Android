// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <boost/container/set.hpp>
#include <boost/container/small_vector.hpp>
#include "common/types.h"
#if defined(__aarch64__)
#include "srt_walker_ref.h" // B4S
#endif

namespace Serialization {
struct Archive;
}

namespace Shader {

#if defined(__aarch64__)
// B4S: on arm64 the walker is bytecode run by an interpreter (compat/srt_vm.h), not x86 code.
using PFN_SrtWalker = SrtWalkerRef;
inline const u8* SrtWalkerCode(PFN_SrtWalker f) {
    return f.Code();
}
#else
using PFN_SrtWalker = void PS4_SYSV_ABI (*)(const u32* /*user_data*/, u32* /*flat_dst*/);
inline const u8* SrtWalkerCode(PFN_SrtWalker f) {
    return reinterpret_cast<const u8*>(f);
}
#endif
PFN_SrtWalker RegisterWalkerCode(const u8* ptr, size_t size);

struct PersistentSrtInfo {
    // Special case when fetch shader uses step rates.
    struct SrtSharpReservation {
        u32 sgpr_base;
        u32 dword_offset;
        u32 num_dwords;
    };

    PFN_SrtWalker walker_func{};
    size_t walker_func_size{};
    u32 flattened_bufsize_dw = 16; // NumUserDataRegs

    void Serialize(Serialization::Archive& ar) const;
    bool Deserialize(Serialization::Archive& ar);
};

} // namespace Shader
