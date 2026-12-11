// B4S-Android: host test for B4S_INPUT_JIT (runtime/b4s/input_jit.h; docs/research/input-latency-2026-12-10.md).
//
// A discrete-time model of one frame's way from the game's pad read to the screen, as the code and the v1.02 eboot
// have it (verified by disassembly, see the doc), driven by the runtime's own decision code:
//  - the game's main loop (0x13f0), one pass per frame: kick the rendering thread for the previous pass's draw lists
//    (0xdbfb90), the systems' moves with the pad read (scePadReadState, 0xdb3ad3), the draw, wait for the rendering
//    thread, sceGnmSubmitAndFlip of the previous pass's command buffers (0xdbfdf0), sceGnmSubmitDone. The read of
//    pass i is in the command buffers submitted at the end of pass i+1;
//  - sceGnmSubmitDone of pass i waits until the frame submitted in pass i-1 is retired (gnmdriver.cpp
//    WaitPreviousFrame; retired = recorded, its flip past the B4S_LOW_LATENCY hold, and its GPU work done);
//  - the GPU path (GPU command thread + recorder) one frame at a time: decode/record, the BB_FRAMES_AHEAD wait for the
//    GPU (PrepareFrame), the B4S_LOW_LATENCY hold until the previous flip was presented, a display buffer's label
//    (the game draws into buffer j mod 3 once flip j-2 was released);
//  - the GPU, one frame at a time; the cap (videoout/driver.cpp PresentThread, NextFlipSlot, B4S_PACE_VSYNC's vsync
//    grid); the present; the display (the first refresh after the present and the GPU, plus one for composition).
// Each scenario runs with the JIT off and on (same random durations) and checks: the same frame rate (within 2 %),
// lower read -> shown latency where the cap binds, no wait where it does not, a read gap never over
// period x (1 + stretch), few hitches added. Exit status 1 when a check fails.
//
//   bash tools/bench/input_jit_sim.sh   (Linux/WSL; ~1 s)
#include "input_jit.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <string>
#include <vector>

namespace {

constexpr double MS = 1e6;

struct Dur {
    double mean_ms, jitter; // uniform +-jitter x mean
    double spike_p = 0, spike_ms = 0;
};

struct Scenario {
    const char* name;
    double cap_fps;     // 0: no cap
    double refresh_hz;
    bool pace_vsync;
    bool hold;          // B4S_LOW_LATENCY's flip hold
    int frames_ahead;   // BB_FRAMES_AHEAD
    Dur m1, m2, render, decode, gpu, present;
    bool expect_gain;   // the cap binds: the JIT must cut latency
    // B4S, 2026-12-11: harder cases. Every `burst_every` frames, `burst_len` frames take `burst_x` times their pass and
    // GPU work (a heavy effect, a crowd); every `kick_every` frames one pass `kick_ms` longer (a stream-in, a GC); the
    // runtime's lead measured `lead_bias_ms` off (negative: a GPU watch that misses work). expect_off: the guard must
    // turn the JIT off for the session.
    int burst_every = 0, burst_len = 0;
    double burst_x = 1.0;
    int kick_every = 0;
    double kick_ms = 0, lead_bias_ms = 0;
    bool expect_off = false;
    // B4S, 2026-12-11 (b, docs/research/input-latency-2026-12-11b.md): BB_SUBMIT_LOCK=frame as the runtime has it: the
    // pass's third submission and later ones wait for the frame submitted in the pass before to retire (its flip past the
    // hold, its GPU work done), `gate_after_read_ms` after the pad read (-1: only sceGnmSubmitDone at the pass start, the
    // 2026-12-10 model). The phone traces need it: their read -> SubmitAndFlip held ~25 ms of this wait.
    double gate_after_read_ms = -1;
};

struct Rng {
    std::mt19937_64 g;
    explicit Rng(uint64_t seed) : g(seed) {}
    double u() { return std::uniform_real_distribution<double>(-1.0, 1.0)(g); }
    double p() { return std::uniform_real_distribution<double>(0.0, 1.0)(g); }
    int64_t take(const Dur& d) {
        double v = d.mean_ms * (1.0 + d.jitter * u());
        if (d.spike_p > 0 && p() < d.spike_p) v += d.spike_ms;
        return int64_t(std::max(0.0, v) * MS);
    }
};

struct Frame { // one guest frame (command buffers CB_j)
    int64_t saf = 0, start = 0, rec_end = 0, ready = 0, queued = 0, gpu_done = 0, release = 0, next_after = 0;
    int64_t present = 0, shown = 0;
    int64_t present_start = 0; // B4S, 2026-12-11 (b): the swap thread starts its present (1.1.1-dev17's watch hand-off)
    bool late = false, lead_noted = false, release_noted = false, gpu_noted = false;
};

struct Result {
    double latency_ms = 0, latency_p95 = 0, fps = 0, hitches_per_min = 0, wait_ms = 0, max_gap_ratio = 0;
    double flip_to_cap = 0, held = 0, gate_wait = 0, late_pct = 0;
    int trips = 0, off = 0; // B4S, 2026-12-11: the guard
    double lead_ms = 0, ahead = 0, blocked_ms = 0; // B4S, 2026-12-11 (b): the lead at the reads, frames ahead, the in-pass wait
};

struct Durations { // drawn once per scenario so the off and on runs see the same work
    std::vector<int64_t> m1, m2, render, decode, gpu, present;
};

Durations Draw(const Scenario& s, int n, uint64_t seed) {
    Rng r(seed);
    Durations d;
    for (int i = 0; i < n; ++i) {
        d.m1.push_back(r.take(s.m1));
        d.m2.push_back(r.take(s.m2));
        d.render.push_back(r.take(s.render));
        d.decode.push_back(r.take(s.decode));
        d.gpu.push_back(r.take(s.gpu));
        d.present.push_back(r.take(s.present));
        // B4S, 2026-12-11: bursts and kicks, the same in the off and on runs
        if (s.burst_every && i % s.burst_every < s.burst_len) {
            d.m2.back() = int64_t(double(d.m2.back()) * s.burst_x);
            d.gpu.back() = int64_t(double(d.gpu.back()) * s.burst_x);
            d.decode.back() = int64_t(double(d.decode.back()) * s.burst_x);
        }
        if (s.kick_every && i % s.kick_every == s.kick_every / 2) d.m2.back() += int64_t(s.kick_ms * MS);
    }
    return d;
}

// legacy: 1.1.1-dev17's lead (read -> SubmitAndFlip whole, the hold in, the GPU watch handed the frame at its present);
// else the runtime's now (input_jit.h b4s_jit_lead, the watch from PrepareFrame).
Result Run(const Scenario& s, const Durations& d, bool jit, int n, bool legacy = false) {
    const int64_t period = s.cap_fps > 0 ? int64_t(1e9 / s.cap_fps) : 0;
    const int64_t refresh = int64_t(1e9 / s.refresh_hz);
    const int64_t phase = int64_t(0.5 * MS);
    const bool whole = period && std::llabs(period - refresh * std::llround(double(period) / refresh)) < period / 60;
    const int64_t cap_period = whole && s.pace_vsync ? refresh * std::llround(double(period) / refresh) : period;
    auto snap = [&](int64_t t) {
        if (!(whole && s.pace_vsync)) return t;
        const int64_t k = (t - phase + refresh / 2) / refresh;
        return phase + k * refresh;
    };
    std::vector<Frame> f(n + 2);
    std::vector<int64_t> A(n + 2, 0), R(n + 2, 0), B(n + 2, 0), BL(n + 2, 0), waits;
    double lead_sum = 0, ahead_sum = 0, blocked_sum = 0;
    int lead_cnt = 0, blocked_cnt = 0, ahead_cnt = 0;
    int64_t next = 0; // the PresentThread's next slot (0: none yet)
    B4sJitMargin margin{b4s_jit_margin_floor(cap_period), 0};
    B4sJitBinding binding{};
    B4sJitWindow lead{};
    // B4S, 2026-12-11: the guard on 5 s windows of the reads' time, as the runtime's report line
    B4sJitGuard guard{};
    bool watching = false;
    int64_t win_end = int64_t(5000 * MS), win_wait = 0;
    uint32_t win_frames = 0, win_late = 0, win_reads = 0;
    int trips = 0;
    double gate_wait = 0, held = 0, flip_to_cap = 0;
    int gate_n = 0, held_n = 0, ftc_n = 0, late_n = 0, rel_n = 0;
    int jit_from_frame = 0; // decisions on the frames already in the model
    for (int i = 0; i < n; ++i) {
        // Pass i starts once sceGnmSubmitDone of pass i-1 returned: frame i-2 (CB_{i-3}) retired. (Its own submissions'
        // wait for CB_{i-2}: gate_after_read_ms, below.)
        int64_t b = i ? A[i - 1] + int64_t(0.05 * MS) : 0;
        if (i >= 3) {
            const Frame& r = f[i - 3];
            const int64_t retired = std::max(r.queued, r.gpu_done);
            if (retired > b) {
                gate_wait += double(retired - b);
                ++gate_n;
                b = retired;
            }
        }
        B[i] = b;
        const int64_t t0 = b + d.m1[i];
        int64_t wait = 0;
        if (jit && period) {
            // What the runtime knows at this moment: releases, flips waiting, and the leads of frames ready by now.
            int released = 0, pending = -1;
            int64_t next_now = 0;
            for (int j = 0; j <= i - 2; ++j) {
                if (f[j].release <= t0) {
                    ++released;
                    next_now = f[j].next_after;
                    if (!f[j].release_noted) {
                        f[j].release_noted = true;
                        b4s_jit_binding_note(&binding, f[j].late);
                    }
                } else if (pending < 0 && f[j].queued <= t0) {
                    pending = j;
                }
            }
            // B4S, 2026-12-11: the GPU watch runs only while the cap binds (and the guard has not turned the JIT off);
            // each time it starts again the leads are measured afresh (input_latency.c jit_watching).
            const bool bind_now = b4s_jit_binding(&binding) && !guard.off;
            if (bind_now && !watching) lead = B4sJitWindow{};
            watching = bind_now;
            for (int j = 0; j <= i - 2; ++j) {
                // The runtime's GPU watch: the frame's GPU work seen done (and its release known): the lead and the margin.
                // B4S, 2026-12-11 (b): it sees the work done when it waits for it: from the frame's present on in
                // 1.1.1-dev17 (after the cap released it), from PrepareFrame on now; plus its wake-up.
                const int64_t seen = std::max(f[j].gpu_done, legacy ? f[j].present_start : f[j].ready) +
                                     int64_t(0.2 * MS);
                if (!f[j].gpu_noted && seen <= t0 && f[j].release <= t0 && j + 1 < n) {
                    f[j].gpu_noted = true;
                    if (!watching) continue; // not watched: never measured
                    const int64_t prev_free = j ? f[j - 1].queued : 0;
                    int64_t one;
                    if (legacy) {
                        const int64_t w1 = A[j + 1] - R[j + 1];
                        const int64_t w2 = std::max(f[j].queued, seen) - std::max(A[j + 1], prev_free);
                        one = w1 + std::max<int64_t>(0, w2);
                    } else {
                        one = b4s_jit_lead(R[j + 1], A[j + 1], BL[j + 1], prev_free, f[j].ready, seen);
                    }
                    b4s_jit_window_add(&lead, std::max<int64_t>(0, one + int64_t(s.lead_bias_ms * MS)));
                    const bool late = f[j].late || seen > f[j].release + int64_t(0.5 * MS);
                    b4s_jit_margin_note(&margin, late, cap_period);
                }
            }
            if (pending >= 0 && !f[pending].late) next_now = f[pending].release;
            B4sJitIn in{};
            in.now = t0;
            in.prev_read = i ? R[i - 1] : 0;
            in.next_slot = next_now;
            in.period = cap_period;
            in.ahead = (i - 1) - released;
            in.lead = b4s_jit_window_max(&lead);
            in.margin = margin.margin;
            in.binding = b4s_jit_binding(&binding);
            in.stretch_pm = 60;
            in.max_wait = std::min<int64_t>(2 * cap_period, int64_t(50 * MS));
            if (i >= jit_from_frame && in.lead > 0 && lead.n >= 16 && b4s_jit_guard_allows(&guard, t0))
                wait = b4s_jit_wait_ns(&in);
            if (i >= 300 && in.lead > 0) {
                lead_sum += double(in.lead) / MS;
                ++lead_cnt;
            }
            if (t0 >= win_end) { // a report window closed: the guard looks at it
                const int r = b4s_jit_guard_window(&guard, t0, win_frames, win_late,
                                                   win_reads ? win_wait / win_reads : 0);
                trips += r != 0;
                win_end += int64_t(5000 * MS);
                win_frames = win_late = win_reads = 0;
                win_wait = 0;
            }
            win_wait += wait;
            ++win_reads;
        }
        waits.push_back(wait);
        R[i] = t0 + wait;
        if (i >= 300) { // frames submitted and not presented at the read (the line's "at a read")
            int queued_n = 0;
            for (int j = std::max(0, i - 8); j <= i - 2; ++j) queued_n += f[j].present > R[i];
            ahead_sum += queued_n;
            ++ahead_cnt;
        }
        if (s.gate_after_read_ms >= 0 && i >= 2) {
            // B4S, 2026-12-11 (b): the pass's later submissions wait for CB_{i-2} to retire (gnmdriver.cpp
            // WaitPreviousFrameAtSubmit); the runtime counts that wait (b4s_lat_note_guest_wait) and takes it out.
            const int64_t at = R[i] + int64_t(s.gate_after_read_ms * MS);
            const int64_t retired = std::max(f[i - 2].queued, f[i - 2].gpu_done);
            BL[i] = std::max<int64_t>(0, retired - at);
            A[i] = std::max(R[i] + d.m2[i] + BL[i], b + d.render[i]);
            if (i >= 300) {
                blocked_sum += double(BL[i]) / MS;
                ++blocked_cnt;
            }
        } else {
            A[i] = std::max(R[i] + d.m2[i], b + d.render[i]);
        }
        if (i == 0) continue;
        // CB_{j} with j = i - 1, submitted now.
        const int j = i - 1;
        Frame& c = f[j];
        c.saf = A[i];
        int64_t free_at = j ? f[j - 1].queued : 0;
        if (j >= 2) free_at = std::max(free_at, f[j - 2].release); // its display buffer, freed by flip j-2
        c.start = std::max(c.saf, free_at);
        c.rec_end = c.start + d.decode[j];
        c.gpu_done = std::max(c.rec_end, j ? f[j - 1].gpu_done : 0) + d.gpu[j];
        c.ready = c.rec_end;
        if (s.frames_ahead > 0 && j >= s.frames_ahead) c.ready = std::max(c.ready, f[j - s.frames_ahead].gpu_done);
        c.queued = c.ready;
        if (s.hold && j) {
            const int64_t until = std::min(f[j - 1].present, c.ready + int64_t(100 * MS));
            if (until > c.ready) {
                held += double(until - c.ready);
                c.queued = until;
            }
            ++held_n;
        }
        // The cap: one flip per slot, a late one at once (NextFlipSlot).
        const int64_t prev_release = j ? f[j - 1].release : 0;
        if (!period) {
            c.release = std::max(c.queued, prev_release);
            c.late = false;
        } else {
            if (!next) next = snap(c.queued);
            const int64_t earliest = std::max(c.queued, prev_release);
            if (earliest <= next) {
                c.release = next;
                c.late = false;
            } else {
                c.release = earliest;
                c.late = earliest > next + int64_t(1 * MS);
            }
            next = snap(std::max(next + cap_period, c.release - cap_period));
            if (next <= c.release) next = snap(c.release + cap_period);
        }
        c.next_after = next;
        ++win_frames;
        // late, and the read of the pass that submitted it waited (its wait made the frame late, not the work alone)
        win_late += (c.late || c.gpu_done > c.release + int64_t(0.5 * MS)) && waits[i] > int64_t(0.5 * MS);
        flip_to_cap += double(c.release - c.queued);
        ++ftc_n;
        late_n += c.late;
        ++rel_n;
        c.present_start = std::max(c.release, j ? f[j - 1].present : 0);
        c.present = c.present_start + d.present[j];
        const int64_t visible = std::max(c.present, c.gpu_done) + int64_t(0.5 * MS);
        int64_t v = ((visible + refresh - 1) / refresh) * refresh + refresh;
        if (j && v < f[j - 1].shown + refresh) v = f[j - 1].shown + refresh;
        c.shown = v;
    }
    // Frames 300..n-10 (warm-up and the tail left out).
    Result out;
    std::vector<double> lat;
    int hitches = 0;
    int64_t first = 0, last = 0;
    double wait_sum = 0, gap_ratio = 0;
    for (int j = 300; j < n - 10; ++j) {
        lat.push_back(double(f[j].shown - R[j]) / MS);
        if (f[j].shown - f[j - 1].shown > (period ? cap_period : 0) + refresh / 2 + refresh / 4) ++hitches;
        if (!first) first = f[j].shown;
        last = f[j].shown;
        wait_sum += double(waits[j]) / MS;
        if (period) gap_ratio = std::max(gap_ratio, double(R[j] - R[j - 1]) / double(cap_period));
    }
    std::sort(lat.begin(), lat.end());
    double sum = 0;
    for (double x : lat) sum += x;
    const double secs = double(last - first) / 1e9;
    out.latency_ms = sum / lat.size();
    out.latency_p95 = lat[lat.size() * 95 / 100];
    out.fps = (lat.size() - 1) / secs;
    out.hitches_per_min = hitches / secs * 60.0;
    out.wait_ms = wait_sum / lat.size();
    out.max_gap_ratio = gap_ratio;
    out.flip_to_cap = ftc_n ? flip_to_cap / ftc_n / MS : 0;
    out.held = held_n ? held / held_n / MS : 0;
    out.gate_wait = gate_n ? gate_wait / n / MS : 0;
    out.late_pct = rel_n ? 100.0 * late_n / rel_n : 0;
    out.trips = trips;
    out.off = guard.off;
    out.lead_ms = lead_cnt ? lead_sum / lead_cnt : 0;
    out.ahead = ahead_cnt ? ahead_sum / ahead_cnt : 0;
    out.blocked_ms = blocked_cnt ? blocked_sum / blocked_cnt : 0;
    return out;
}

void Print(const char* label, const Result& r) {
    std::printf("  %-4s read->shown %6.1f ms (p95 %6.1f)  %5.1f fps  hitches %5.1f/min  jit wait %5.1f ms  "
                "max read gap %.2fx  flip->cap %5.1f  held %5.1f  SubmitDone wait %5.1f  late %4.1f%%  guard %d%s\n",
                label, r.latency_ms, r.latency_p95, r.fps, r.hitches_per_min, r.wait_ms, r.max_gap_ratio, r.flip_to_cap,
                r.held, r.gate_wait, r.late_pct, r.trips, r.off ? " (off)" : "");
}

} // namespace

int main() {
    // Durations in ms: {mean, jitter, spike probability, spike}. m1: the pass before the read; m2: after it.
    const Scenario scenarios[] = {
        // Adreno 8xx/7xx in menus: the cap binds with lots of room (830 logs: SubmitDone wait 29 ms, hold 30 ms).
        {"fast phone, menus, cap 30 @ 60 Hz", 30, 60, true, true, 1,
         {1.0, .3}, {3.0, .3}, {2.0, .3}, {3.0, .3}, {4.0, .3}, {1.0, .3}, true},
        {"fast phone, menus, cap 30 @ 120 Hz", 30, 120, true, true, 1,
         {1.0, .3}, {3.0, .3}, {2.0, .3}, {3.0, .3}, {4.0, .3}, {1.0, .3}, true},
        // Poco X6 class battle at a 30 lock with room: pass ~18 ms, GPU path ~12 ms, GPU ~20 ms, spikes.
        {"mid phone, battle, cap 30 @ 120 Hz, spikes", 30, 120, true, true, 1,
         {2.0, .3}, {14.0, .3, .05, 10}, {8.0, .3}, {12.0, .3, .05, 8}, {20.0, .2}, {1.5, .3}, true},
        // The same at 60 Hz (slots of 16.7 ms: a miss costs a whole refresh).
        {"mid phone, battle, cap 30 @ 60 Hz, spikes", 30, 60, true, true, 1,
         {2.0, .3}, {14.0, .3, .05, 10}, {8.0, .3}, {12.0, .3, .05, 8}, {20.0, .2}, {1.5, .3}, true},
        // Near the cap: pass ~30 ms (the JIT has almost nothing to take; it must not cost frames).
        {"near the cap, battle, cap 30 @ 120 Hz", 30, 120, true, true, 1,
         {2.0, .2}, {26.0, .2, .05, 10}, {10.0, .3}, {20.0, .2}, {24.0, .2}, {1.5, .3}, false},
        // GPU-bound Mali (G57 class): 15-20 fps under a 30 cap; no wait.
        {"GPU-bound, cap 30 @ 60 Hz", 30, 60, true, false, 2,
         {3.0, .2}, {25.0, .2}, {10.0, .3}, {30.0, .3}, {55.0, .2}, {2.0, .3}, false},
        // A 60 cap at 120 Hz on a fast phone.
        {"fast phone, cap 60 @ 120 Hz", 60, 120, true, true, 1,
         {1.0, .3}, {3.0, .3}, {2.0, .3}, {3.0, .3}, {4.0, .3}, {1.0, .3}, true},
        // A 40 cap at 120 Hz (3 refreshes), mid phone.
        {"mid phone, cap 40 @ 120 Hz", 40, 120, true, true, 1,
         {1.5, .3}, {10.0, .3, .03, 6}, {6.0, .3}, {8.0, .3}, {12.0, .2}, {1.0, .3}, true},
        // No cap (the game at ~80 fps on a 120 Hz panel): the JIT stays out.
        {"no cap, 120 Hz", 0, 120, false, true, 1,
         {1.0, .3}, {11.0, .3}, {4.0, .3}, {5.0, .3}, {10.0, .3}, {1.0, .3}, false},
        // B4S, 2026-12-11 (docs/research/input-latency-2026-12-11.md): the harder cases behind the default.
        // The Poco X6 at its 30 cap with Ringan (dev14 log: GPU path 17.6 ms, hold 12.9, cap release 28.9, 30.0 fps).
        {"Poco X6 class, battle, cap 30 @ 60 Hz", 30, 60, true, true, 1,
         {2.0, .3}, {16.0, .3, .05, 10}, {9.0, .3}, {14.0, .3, .05, 8}, {22.0, .2}, {3.0, .3}, true},
        // The thermal governor's 20 on a 60 Hz panel (Poco X3 NFC, Adreno 6xx: 50 ms slots, the deepest queue).
        {"mid phone, governor's cap 20 @ 60 Hz", 20, 60, true, true, 1,
         {2.0, .3}, {14.0, .3, .05, 10}, {8.0, .3}, {12.0, .3, .05, 8}, {20.0, .2}, {1.5, .3}, true},
        // Bursts: 3 s of 1.6x the pass and GPU work every 20 s (an effect, a crowd), through the cap and back.
        {"mid phone, bursts of 1.6x for 3 s every 20 s, cap 30 @ 60 Hz", 30, 60, true, true, 1,
         {2.0, .3}, {14.0, .3}, {8.0, .3}, {12.0, .3}, {20.0, .2}, {1.5, .3}, true, 600, 90, 1.6},
        // A pass 40 ms longer every 2 s (a stream-in, a collection): too rare for the lead's window to remember.
        {"mid phone, a 40 ms pass every 2 s, cap 30 @ 60 Hz", 30, 60, true, true, 1,
         {2.0, .3}, {14.0, .3}, {8.0, .3}, {12.0, .3}, {20.0, .2}, {1.5, .3}, false, 0, 0, 1.0, 60, 40.0},
        // A GPU watch that misses 25 ms of each frame's work (a driver's timeline signalled early): frames late
        // whatever the margin; the guard must turn the JIT off and the session continue as without it.
        {"fast phone, lead 25 ms short (a broken GPU watch), cap 30 @ 60 Hz", 30, 60, true, true, 1,
         {1.0, .3}, {3.0, .3}, {2.0, .3}, {3.0, .3}, {30.0, .1}, {1.0, .3}, false, 0, 0, 1.0, 0, 0.0, -25.0, true},
        // A 60 cap at its limit (Xclipse 960 logs: read -> submit 18-29 ms, hold 0, 58-60 fps).
        {"at the limit, cap 60 @ 120 Hz", 60, 120, true, true, 1,
         {1.0, .3}, {12.0, .3, .05, 6}, {5.0, .3}, {5.0, .3}, {13.0, .2}, {1.3, .3}, false},
    };
    const int n = 6000;
    int failed = 0, checks = 0;
    uint64_t seed = 1;
    for (const Scenario& s : scenarios) {
        const Durations d = Draw(s, n + 2, seed++);
        const Result off = Run(s, d, false, n), on = Run(s, d, true, n);
        std::printf("%s\n", s.name);
        Print("off", off);
        Print("on", on);
        auto check = [&](bool ok, const char* what) {
            ++checks;
            if (!ok) {
                ++failed;
                std::printf("  FAILED: %s\n", what);
            }
        };
        check(on.fps >= off.fps * 0.98, "the frame rate stays within 2 %");
        if (s.cap_fps > 0)
            check(on.max_gap_ratio <= 1.06 + 0.01 || off.max_gap_ratio > 1.07, "a wait stretches a read gap by 6 % at most");
        if (s.expect_gain) check(on.latency_ms < off.latency_ms - 0.5 * (1000.0 / s.cap_fps), "latency down by half a period or more");
        else check(on.latency_ms <= off.latency_ms + 2.0, "no latency added");
        check(on.hitches_per_min <= off.hitches_per_min + 6.0, "at most 6 hitches a minute more");
        if (s.cap_fps == 0) check(on.wait_ms == 0.0, "no cap: no wait");
        // B4S, 2026-12-11: the guard turns off a JIT that keeps frames late, and only that one
        if (s.expect_off) check(on.off == 1, "the guard turns the JIT off for the session");
        else check(on.off == 0, "the guard leaves a JIT that works on");
        check(off.trips == 0, "no trip without the JIT");
    }
    // B4S, 2026-12-11 (b, docs/research/input-latency-2026-12-11b.md): the phone traces of 1.1.1-dev17. Each scenario is
    // fitted to a tester log's "Input latency:" / "Latency:" / JIT lines (stage means over its windows at the cap); the
    // model runs three times: without the JIT, with 1.1.1-dev17's JIT ("legacy": its lead held the queue, so on these
    // phones it never waited) and with the runtime's own code now (input_jit.h b4s_jit_lead). The legacy run must
    // reproduce the log (the regression: today's code waited 0 ms with a lead of ~100 ms); the current one must wait and
    // drain the queue where the cap binds, and stay out where it does not.
    struct Trace {
        Scenario s;
        const char* log;
        double read_shown, lead_lo, lead_hi; // the log's read -> shown (ms), its "lead" range
        bool binds;
    };
    std::vector<Trace> traces;
    {
        // POCO F4 (Adreno 650, TurnipZ, Tinggi 720p + wide, 30 cap at 121 Hz), b4s-log-1.1.1-dev17-20261211-154857.zip,
        // 211 windows at the cap: read -> submit 61.3, GPU path 11.3, hold 20.0, cap release 30.1, present 2.7, shown
        // 17.8, read -> shown 143.7 ms, 2.0 frames queued at a read; JIT "waited 0.0 ms" in 212 of 212, lead 96-114 ms.
        Trace tr{{"POCO F4 trace (dev17 log), battle at its 30 cap @ 121 Hz", 30, 121.03, true, true, 1,
                  {2.0, .3}, {5.0, .3, .03, 8}, {10.0, .3}, {9.0, .3, .05, 6}, {13.0, .2}, {2.7, .3}, true},
                 "b4s-log-1.1.1-dev17-20261211-154857.zip", 143.7, 96.0, 114.0, true};
        tr.s.gate_after_read_ms = 1.0;
        traces.push_back(tr);
        // POCO X3 NFC (Adreno 618, TurnipZ, 30 cap at 60 Hz), b4s-log-1.1.1-dev17-20261211-154921.zip: mostly under
        // its cap (23.8-24 fps: read -> submit 79.5, GPU path 20.7, hold 0, cap release 0.1, shown 38), lead 99-119 ms.
        Trace x3{{"POCO X3 NFC trace (dev17 log), below its 30 cap @ 60 Hz", 30, 60.0, true, true, 1,
                  {3.0, .2}, {6.0, .25, .05, 10}, {12.0, .3}, {10.0, .3}, {25.0, .15}, {2.7, .3}, false},
                 "b4s-log-1.1.1-dev17-20261211-154921.zip", 142.0, 99.0, 119.0, false};
        x3.s.gate_after_read_ms = 1.0;
        traces.push_back(x3);
    }
    for (const Trace& tr : traces) {
        const Scenario& s = tr.s;
        const Durations d = Draw(s, n + 2, seed++);
        const Result off = Run(s, d, false, n), legacy = Run(s, d, true, n, true), on = Run(s, d, true, n);
        std::printf("%s (%s: read -> shown %.0f ms, lead %.0f-%.0f ms, no wait)\n", s.name, tr.log, tr.read_shown,
                    tr.lead_lo, tr.lead_hi);
        Print("off", off);
        Print("dev17", legacy);
        Print("now", on);
        std::printf("       lead at the reads: dev17 %.1f ms, now %.1f ms; frames queued at a read: off %.2f, dev17 %.2f, "
                    "now %.2f; the game blocked in its pass %.1f ms (off) -> %.1f (now)\n",
                    legacy.lead_ms, on.lead_ms, off.ahead, legacy.ahead, on.ahead, off.blocked_ms, on.blocked_ms);
        auto check = [&](bool ok, const char* what) {
            ++checks;
            if (!ok) {
                ++failed;
                std::printf("  FAILED: %s\n", what);
            }
        };
        // The model against the log, with the code the log ran.
        check(std::fabs(off.latency_ms - tr.read_shown) <= 0.12 * tr.read_shown, "model: read -> shown within 12 % of the log");
        check(legacy.wait_ms < 0.5, "model: 1.1.1-dev17's JIT does not wait (as on the phone)");
        if (tr.binds) {
            check(legacy.lead_ms >= tr.lead_lo - 15 && legacy.lead_ms <= tr.lead_hi + 15,
                  "model: 1.1.1-dev17's lead as the log's (within 15 ms)");
            check(off.ahead >= 1.5, "model: two frames queued at a read, as the log");
            // The fix.
            check(on.wait_ms >= 10.0, "now: the reads wait where the cap binds");
            check(on.ahead <= 1.2, "now: the queue drains to a frame or less");
            check(on.latency_ms <= off.latency_ms - 25.0, "now: read -> shown 25 ms lower or more");
        } else {
            check(on.wait_ms < 0.5, "now: no wait below the cap");
            check(on.latency_ms <= off.latency_ms + 2.0, "now: no latency added below the cap");
        }
        check(on.fps >= off.fps * 0.98, "now: the frame rate stays within 2 %");
        check(on.hitches_per_min <= off.hitches_per_min + 6.0, "now: at most 6 hitches a minute more");
        check(on.off == 0, "now: the guard leaves it on");
    }
    // The decision function on its own.
    {
        B4sJitIn in{};
        in.now = 1000 * int64_t(MS);
        in.next_slot = in.now + 20 * int64_t(MS);
        in.period = 33 * int64_t(MS);
        in.ahead = 1;
        in.lead = 10 * int64_t(MS);
        in.margin = 3 * int64_t(MS);
        in.binding = 1;
        in.stretch_pm = 60;
        in.max_wait = 66 * int64_t(MS);
        auto check = [&](bool ok, const char* what) {
            ++checks;
            if (!ok) {
                ++failed;
                std::printf("FAILED (decision): %s\n", what);
            }
        };
        check(b4s_jit_wait_ns(&in) == 40 * int64_t(MS), "slot + 1 period - lead - margin");
        in.prev_read = in.now - 33 * int64_t(MS);
        check(b4s_jit_wait_ns(&in) == 33 * int64_t(MS) * 60 / 1000 + 33 * int64_t(MS) - 33 * int64_t(MS),
              "the stretch limit");
        in.prev_read = 0;
        in.binding = 0;
        check(b4s_jit_wait_ns(&in) == 0, "not binding: no wait");
        in.binding = 1;
        in.next_slot = in.now - 1;
        check(b4s_jit_wait_ns(&in) == 0, "a slot in the past: no wait");
        in.next_slot = in.now + 20 * int64_t(MS);
        in.period = 0;
        check(b4s_jit_wait_ns(&in) == 0, "no cap: no wait");
        B4sJitMargin m{0, 0};
        b4s_jit_margin_note(&m, 0, 33 * int64_t(MS));
        check(m.margin == 3300000, "margin floor: a tenth of the period");
        b4s_jit_margin_note(&m, 1, 33 * int64_t(MS));
        check(m.margin == 5300000, "late: +2 ms");
        for (int k = 0; k < 20; ++k) b4s_jit_margin_note(&m, 1, 33 * int64_t(MS));
        check(m.margin == 16500000, "at most half a period");
        B4sJitBinding bnd{};
        for (int k = 0; k < 20; ++k) b4s_jit_binding_note(&bnd, k % 10 == 0);
        check(b4s_jit_binding(&bnd), "2 late in 20: binding");
        for (int k = 0; k < 10; ++k) b4s_jit_binding_note(&bnd, 1);
        check(!b4s_jit_binding(&bnd), "12 late in 30: not binding");
    }
    std::printf("input_jit_sim: %d checks, %d failed\n", checks, failed);
    return failed ? 1 : 0;
}
