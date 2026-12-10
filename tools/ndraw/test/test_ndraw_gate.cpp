// tools/ndraw/test: runtime/gpu/shim/bbport_ndraw_gate.h (round 3, docs/research/native-engine-2026-12-10.md §10): the
// native modes of B4S_NDRAW_NATIVE stay off on an Arm Mali GPU unless B4S_NDRAW_MALI=1; every other vendor, and a
// vendor not known yet, as before.
#include "bbport_ndraw_gate.h"

#include <cstdio>
#include <initializer_list>

namespace {
int failures, checks;
#define CHECK(cond)                                                                                                    \
    do {                                                                                                               \
        ++checks;                                                                                                      \
        if (!(cond)) {                                                                                                 \
            ++failures;                                                                                                \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                                                \
        }                                                                                                              \
    } while (0)
} // namespace

int main() {
    using BbNdrawGate::NativeAllowed;
    constexpr unsigned kQualcomm = 0x5143, kSamsung = 0x144D, kArm = 0x13B5, kMesaSoft = 0x10005;
    static_assert(BbNdrawGate::kVendorArm == kArm);
    CHECK(!NativeAllowed(kArm, false)); // a Mali: off by default
    CHECK(NativeAllowed(kArm, true));   // B4S_NDRAW_MALI=1: on for a test
    for (unsigned vendor : {kQualcomm, kSamsung, kMesaSoft, 0u}) { // Adreno, Xclipse, lavapipe, not known yet
        CHECK(NativeAllowed(vendor, false));
        CHECK(NativeAllowed(vendor, true));
    }
    std::printf("%s: %d checks, %d failures (B4S_NDRAW_NATIVE on Arm Mali)\n", failures ? "FAILED" : "passed", checks,
                failures);
    return failures ? 1 : 0;
}
