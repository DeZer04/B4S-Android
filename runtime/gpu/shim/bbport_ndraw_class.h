// B4S nDraw native front end: which top-level command-list entries are drawn natively (B4S_NDRAW_NATIVE=1/m2/mesh;
// docs/research/ndraw-native-design.md §15.5, §18). Header-only and free of renderer types: the guest side
// (b4s/ndraw_stats.cpp NativeEligible, on the game's render threads, before the executor 0xdbf170 would run) and
// the walk (bbport_ndraw_walk.h) share it. Command and object layouts: docs/research/ndraw-native-feasibility.md
// §11.2-11.3 (verified in the disassembly).
#pragma once

#include <cstdint>
#include <cstring>

namespace BbNdraw {

template <typename T>
T Rd(std::uint64_t address) {
    T v;
    std::memcpy(&v, reinterpret_cast<const void*>(address), sizeof v);
    return v;
}

/// The classes the native front end draws (design doc §15.5, §18, §20.3), decided from a top-level list entry's
/// command before the executor runs (b4s/ndraw_stats.cpp NativeEligible, =mesh only). All need an RT set, a state
/// set and a binding whose pass has a VS object without an ES (GS pipelines are not modelled) and a PS object:
///   Post  an auto draw (type 0) of at most 6 vertices without an index buffer (M1);
///   Mesh  an indexed draw (type 1) or an instanced indexed draw (type 3) with a geometry, its index buffer and the
///         pass's InputLayout (§18);
///   Auto  an auto draw of more than 6 vertices (type 0) or an instanced auto draw (type 2), without an index
///         buffer (§20.3: the walk models both as the executor writes them; tools/ndraw/test/test_walk.cpp checks
///         them against it).
enum class NativeClass : std::uint8_t { None = 0, Post = 1, Mesh = 2, Auto = 3 };
inline NativeClass ClassOf(std::uint64_t cmd) {
    if (!cmd) {
        return NativeClass::None;
    }
    const std::uint32_t type = (Rd<std::uint32_t>(cmd) >> 16) & 0xf;
    if (type > 3) {
        return NativeClass::None;
    }
    const std::uint64_t binding = Rd<std::uint64_t>(cmd + 0x18), geometry = Rd<std::uint64_t>(cmd + 0x20);
    if (!Rd<std::uint64_t>(cmd + 8) || !Rd<std::uint64_t>(cmd + 0x10) || !binding) {
        return NativeClass::None;
    }
    const std::uint64_t ib = geometry ? Rd<std::uint64_t>(geometry + 0x38) : 0;
    const bool indexed = type == 1 || type == 3;
    if (!indexed && ib) {
        return NativeClass::None;
    }
    const std::uint64_t pass = Rd<std::uint64_t>(binding + 8);
    const std::uint64_t vso = pass ? Rd<std::uint64_t>(pass + 0x28) : 0;
    if (!vso || Rd<std::uint64_t>(vso + 0x20) || !Rd<std::uint64_t>(pass + 0x30)) {
        return NativeClass::None;
    }
    if (!indexed) {
        return type == 0 && Rd<std::uint32_t>(cmd + 0x28) <= 6 ? NativeClass::Post : NativeClass::Auto;
    }
    return ib && Rd<std::uint64_t>(pass + 0x58) ? NativeClass::Mesh : NativeClass::None;
}

/// Whether a binding sets a sampler with border colour type 3 (S# dword 3 >> 30, 0xeeba40): the executor then puts
/// the colour into its command buffer and points TA_BC_BASE_ADDR at it (0xdc1060 → 0xee8f30, 0xee8b30), which the
/// native runs do not model. Such draws stay with the executor.
inline bool UsesBorderColorTable(std::uint64_t binding) {
    const std::uint64_t pass = Rd<std::uint64_t>(binding + 8);
    if (!pass) {
        return false;
    }
    const std::uint64_t list = Rd<std::uint64_t>(pass + 8);
    const std::uint32_t g[3] = {Rd<std::uint32_t>(pass + 0x10), Rd<std::uint32_t>(pass + 0x14),
                                Rd<std::uint32_t>(pass + 0x18)};
    std::uint32_t k = 0;
    for (int s = 0; s < 3; ++s) {
        const std::uint32_t ns = (g[s] >> 8) & 0xff, nt = (g[s] >> 16) & 0xff, nc = g[s] >> 24;
        for (std::uint32_t i = 0; i < ns; ++i) {
            const std::uint32_t w = Rd<std::uint32_t>(list + 4ull * k++);
            const std::uint64_t smp = Rd<std::uint64_t>(binding + 0x10 + 8ull * ((w >> 6) & 0x3ff));
            if (smp && (Rd<std::uint32_t>(smp + 0x50 + 0xc) >> 30) == 3) {
                return true;
            }
        }
        k += nt + nc;
    }
    return false;
}

} // namespace BbNdraw
