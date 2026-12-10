// tools/ndraw/test: runtime/gpu/shim/bbport_ndraw_gate.h (docs/research/native-engine-2026-12-10.md §10-11): the native
// modes of B4S_NDRAW_NATIVE stay off on an Arm Mali GPU unless B4S_NDRAW_MALI=1 (round 3), and where the
// draw-preparation workers are off unless B4S_NDRAW_NO_WORKERS=1 (round 4); every other vendor, a vendor not known
// yet, and any worker count above 0 as before. The worker count is DrawPreparation's own (one function for both).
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
    using BbNdrawGate::Check;
    using BbNdrawGate::Gate;
    using BbNdrawGate::NativeAllowed;
    using BbNdrawGate::PrepWorkers;
    constexpr unsigned kQualcomm = 0x5143, kSamsung = 0x144D, kArm = 0x13B5, kMesaSoft = 0x10005;
    static_assert(BbNdrawGate::kVendorArm == kArm);

    // Round 3: the vendor.
    CHECK(!NativeAllowed(kArm, false)); // a Mali: off by default
    CHECK(NativeAllowed(kArm, true));   // B4S_NDRAW_MALI=1: on for a test
    for (unsigned vendor : {kQualcomm, kSamsung, kMesaSoft, 0u}) { // Adreno, Xclipse, lavapipe, not known yet
        CHECK(NativeAllowed(vendor, false));
        CHECK(NativeAllowed(vendor, true));
    }

    // Round 4: the worker count, as DrawPreparation takes it (DefaultWorkerCount).
    CHECK(PrepWorkers(nullptr, 8) == 4);   // unset: half the hardware threads
    CHECK(PrepWorkers(nullptr, 2) == 1);   // at least one
    CHECK(PrepWorkers(nullptr, 1) == 1);
    CHECK(PrepWorkers(nullptr, 32) == 8);  // at most eight
    CHECK(PrepWorkers("0", 8) == 0);       // the light presets, by hand
    CHECK(PrepWorkers("4", 8) == 4);
    CHECK(PrepWorkers("2", 2) == 2);       // the 2-fast-core rule's pools (CPUs/2 of 8 unpinned) are not 0
    CHECK(PrepWorkers("99", 8) == 16);     // clamped as before
    CHECK(PrepWorkers("-3", 8) == 0);
    CHECK(PrepWorkers("", 8) == 0);        // set but empty: atoi gives 0, as DrawPreparation took it
    CHECK(PrepWorkers("abc", 8) == 0);

    // The whole rule: the Mali reason first, then the workers; each override lifts its own reason only.
    for (unsigned vendor : {kQualcomm, kSamsung, 0u}) {
        CHECK(Check(vendor, false, 4, false) == Gate::Allowed);      // a phone with workers: unchanged
        CHECK(Check(vendor, false, 1, false) == Gate::Allowed);
        CHECK(Check(vendor, false, 0, false) == Gate::NoWorkers);    // the POCO X3 NFC case
        CHECK(Check(vendor, false, 0, true) == Gate::Allowed);       // B4S_NDRAW_NO_WORKERS=1
        CHECK(Check(vendor, true, 0, false) == Gate::NoWorkers);     // the Mali override does not lift it
    }
    CHECK(Check(kArm, false, 4, false) == Gate::Mali);
    CHECK(Check(kArm, false, 0, false) == Gate::Mali);              // both: the Mali line
    CHECK(Check(kArm, false, 0, true) == Gate::Mali);               // the workers override does not lift the Mali one
    CHECK(Check(kArm, true, 4, false) == Gate::Allowed);
    CHECK(Check(kArm, true, 0, false) == Gate::NoWorkers);          // the G99 with B4S_NDRAW_MALI=1 alone
    CHECK(Check(kArm, true, 0, true) == Gate::Allowed);             // both overrides: on for a test

    std::printf("%s: %d checks, %d failures (B4S_NDRAW_NATIVE on Arm Mali and without draw-preparation workers)\n",
                failures ? "FAILED" : "passed", checks, failures);
    return failures ? 1 : 0;
}
