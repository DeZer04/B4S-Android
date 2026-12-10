/* B4S-Android: host test of B4S_FPS_AUTO's controller, "Otomatis (paling rata)" (runtime/b4s/perf_android.c
 * fps_auto_*; docs/research/fps-rata-2026-12-10.md), on a Linux PC. perf_android.c is compiled into the test (PERF_C);
 * the renderer's hooks it calls (the frame cap, the draw counter, the display refresh, the surface rate) are faked here.
 *
 * Input: a trace from tools/bench/fps_rata_trace.py (one line a second of a real game.log: the log's cap and refresh, the
 * frames, the game's mode, draws a frame, a thermal governor step, the CPU time a frame, and each battle frame's work
 * time). Each battle second is replayed at the cap and refresh the simulation is at: the frames take their work times in
 * turn until the second is full, each shown for whole refresh periods (at least the cap's), and the presenter's interval
 * bins and frame count go to fps_auto_tick as on the phone. Non-battle seconds pass their frames and draws as logged
 * (loading screens, menus, the 29.97 fps scenes). The log's governor steps are replayed with the real gov_down/gov_up at
 * the simulated refresh, never above the controller's rung.
 *
 *   fps_rata_sim <trace> auto [follow|60]     the controller with the launcher's start (B4S_FRAME_RATE: the ladder's
 *                                             mode); the panel follows the surface's requests, or stays at 60 Hz
 *   fps_rata_sim <trace> fixed <cap> <hz>     a fixed lock at a fixed refresh, for comparison
 *   env: SIM_CEILING (default 30), SIM_REQUEST (the start's B4S_FRAME_RATE, from FpsLock.autoSurfaceRate)
 *
 * Prints the controller's "fps auto:" lines with the simulated time, then the battle seconds' numbers: mean fps, the
 * share of frames late (shown a refresh or more over the cap's period), the share of seconds whose frames all lasted the
 * same, and the time at each cap. Built and run by fps_rata_sim.sh. */
#define _GNU_SOURCE
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include PERF_C

void b4s_thread_placement_tick(void) {}
void b4s_mem_tick(unsigned tick) { (void)tick; }

static unsigned sim_t; /* the simulated second */
static unsigned gov_steps, auto_steps; /* "frame cap A -> B" lines of each */
void log_write(LogLevel level, const char *sub, const char *fmt, ...) {
    (void)level;
    if (strcmp(sub, "perf") != 0) return;
    char text[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(text, sizeof text, fmt, ap);
    va_end(ap);
    if (strncmp(text, "fps auto:", 9) != 0 && strncmp(text, "governor:", 9) != 0) return;
    if (strstr(text, "frame cap ") && strstr(text, " -> ")) ++*(text[0] == 'g' ? &gov_steps : &auto_steps);
    printf("  %5u s  %s\n", sim_t, text);
}

/* The renderer, faked. */
static unsigned sim_cap;
static double sim_hz = 60.0;
static double sim_modes[8];
static int sim_mode_count, sim_follow = 1;
static unsigned long long sim_draws;
unsigned bbgpu_frame_cap(void) { return sim_cap; }
void bbgpu_set_frame_cap(unsigned fps) { sim_cap = fps; }
unsigned long long bbgpu_draws_total(void) { return sim_draws; }
uint64_t bbgpu_display_refresh_ns(void) { return (uint64_t)(1e9 / sim_hz); }
/* Android picks the lowest mode the requested rate divides (a whole multiple of it). */
void bbgpu_set_surface_frame_rate(float fps) {
    if (!sim_follow || fps <= 0.0f) return;
    for (int i = 0; i < sim_mode_count; ++i) {
        const double q = sim_modes[i] / fps;
        if (q >= 0.99 && fabs(q - (int)(q + 0.5)) < 0.02) {
            sim_hz = sim_modes[i];
            return;
        }
    }
}

/* One battle second at sim_cap / sim_hz: frames take works[] in turn (from *next) until the second is full. */
static unsigned replay(const double *works, int count, int *next, uint32_t *bins, unsigned *late, int *even) {
    const double T = 1000.0 / sim_hz, period = sim_cap ? 1000.0 / sim_cap : T;
    const unsigned m = whole_periods(sim_hz, sim_cap);
    double used = 0.0, first = -1.0;
    unsigned n = 0;
    *late = 0;
    *even = 1;
    while (used < 1000.0 - 0.5 * period) {
        const double w = works[(*next)++ % count];
        double shown;
        if (m) { /* paced on whole periods: at least m, else the period it is ready in */
            unsigned k = (unsigned)(w / T - 1e-9) + 1;
            if (k < m) k = m;
            shown = k * T;
        } else { /* 1/fps pacing, then the next refresh */
            const double ready = w > period ? w : period;
            shown = ((unsigned)(ready / T - 1e-9) + 1) * T;
        }
        used += shown;
        ++n;
        const unsigned ms = (unsigned)shown;
        ++bins[ms < AUTO_BINS ? ms : AUTO_BINS - 1];
        if (shown > period + T / 2.0) ++*late;
        if (first < 0.0) first = shown;
        else if (fabs(shown - first) > 0.5) *even = 0;
    }
    return n;
}

/* fps_rata_sim ladder <modes> <ceiling>: the ladder auto_build makes (FpsLock.autoLadder must agree). */
static int ladder_only(const char *modes, unsigned ceiling) {
    setenv("B4S_PANEL_MODES", modes, 1);
    unsetenv("B4S_FPS_AUTO");
    fps_auto_init(ceiling);
    auto_build(ceiling);
    char text[128];
    auto_ladder_text(text, sizeof text);
    printf("%-22s max %2u: %s\n", modes, ceiling, fps_auto.rungs ? text : "(none)");
    return 0;
}

int main(int argc, char **argv) {
    if (argc == 4 && !strcmp(argv[1], "ladder")) return ladder_only(argv[2], (unsigned)atoi(argv[3]));
    if (argc < 3) {
        fprintf(stderr, "usage: fps_rata_sim <trace> auto [follow|60] | fixed <cap> <hz>\n");
        return 2;
    }
    FILE *f = fopen(argv[1], "r");
    if (!f) {
        perror(argv[1]);
        return 2;
    }
    const int automatic = !strcmp(argv[2], "auto");
    unsigned fixed_cap = 30;
    if (automatic) {
        sim_follow = !(argc > 3 && !strcmp(argv[3], "60"));
    } else {
        fixed_cap = argc > 3 ? (unsigned)atoi(argv[3]) : 30;
        sim_hz = argc > 4 ? atof(argv[4]) : 60.0;
    }
    static char line[1 << 16];
    static double works[512];
    unsigned ceiling = getenv("SIM_CEILING") ? (unsigned)atoi(getenv("SIM_CEILING")) : 30;
    int started = 0, next = 0, sim_gov = 0, sim_a6xx = 0;
    double gov_hot = 0.85, gov_cool = 0.70;
    unsigned tick = 0, battle_s = 0, frames = 0, late = 0, even_s = 0, at_cap[121] = {0};
    unsigned cap_seconds_first = 0;
    double fps_sum = 0.0;
    while (fgets(line, sizeof line, f)) {
        if (line[0] == 'M') {
            char *p = line + 2;
            while (*p && sim_mode_count < 8) {
                const double hz = strtod(p, &p);
                if (hz > 0.0) sim_modes[sim_mode_count++] = hz;
                if (*p == ',') ++p;
                else break;
            }
            char env[96] = "";
            size_t used = 0;
            for (int i = 0; i < sim_mode_count; ++i)
                used += (size_t)snprintf(env + used, sizeof env - used, "%s%.0f", i ? "," : "", sim_modes[i]);
            setenv("B4S_PANEL_MODES", env, 1);
            continue;
        }
        if (line[0] == 'G') { /* the log's thermal governor: on, its marks, an Adreno 6xx */
            sscanf(line, "G %d %lf %lf %d", &sim_gov, &gov_hot, &gov_cool, &sim_a6xx);
            continue;
        }
        if (line[0] != 'S') continue;
        if (!started) {
            started = 1;
            if (automatic) {
                /* The launcher's start (GameActivity, FpsLock.autoSurfaceRate): the cap at the ceiling, the surface
                 * asked for the ladder's mode (the ceiling itself when the system's own pick for it is that mode). */
                sim_cap = ceiling;
                fps_auto_init(ceiling); /* B4S_FPS_AUTO unset: the modes and the floor only */
                auto_build(ceiling);
                double lowest = 0.0;
                for (int i = 0; i < fps_auto.mode_count && lowest == 0.0; ++i)
                    if (whole_periods(fps_auto.modes[i], ceiling)) lowest = fps_auto.modes[i];
                const float request = fabs(lowest - fps_auto.home) < 0.5 ? (float)ceiling : (float)fps_auto.home;
                bbgpu_set_surface_frame_rate(request);
                fps_auto_start(ceiling, request, "B4S_FPS_AUTO=1");
            } else {
                sim_cap = fixed_cap;
            }
            /* B4S, 2026-12-10: the real governor (gov_tick) on the log's clock limits, forecasts and status, with
             * B4S_GOV_STEADY from the environment (0: the 1.1.1 rules), when the log's governor was on. */
            gov_init(sim_a6xx, gov_hot, gov_cool, 30, 20, 1600000, 2000000);
            printf("  start: cap %u, display %.0f Hz (%s); thermal governor %s\n", sim_cap, sim_hz,
                   automatic ? (sim_follow ? "the panel follows the surface" : "the panel stays at 60 Hz")
                             : "fixed lock and refresh",
                   sim_gov ? (gov.steady ? "on, steady rules" : "on, the 1.1.1 rules (B4S_GOV_STEADY=0)") : "off");
        }
        unsigned log_cap, n, mode60, draws;
        double log_hz, cpu;
        char log_gov, headroom_text[16];
        long limit_mhz;
        int status, off = 0;
        if (sscanf(line, "S %u %lf %u %u %u %c %lf %ld %15s %d%n", &log_cap, &log_hz, &n, &mode60, &draws, &log_gov, &cpu,
                   &limit_mhz, headroom_text, &status, &off) < 10)
            continue;
        const double headroom = strtod(headroom_text, NULL); /* "nan" too */
        int count = 0;
        for (char *p = line + off; count < 512;) {
            char *end;
            const double w = strtod(p, &end);
            if (end == p) break;
            works[count++] = w;
            p = end;
        }
        ++tick;
        sim_t = tick;
        if (sim_gov) {
            const unsigned top = automatic && fps_auto.on ? fps_auto.rung[fps_auto.at].fps : (automatic ? ceiling : fixed_cap);
            gov_tick(tick, top, headroom, tick % 5 == 0, status, limit_mhz > 0 ? limit_mhz * 1000 : -1);
        }
        uint32_t bins[AUTO_BINS] = {0};
        unsigned sec_late = 0;
        int even = 0;
        if (count && mode60) n = replay(works, count, &next, bins, &sec_late, &even);
        if (count && mode60 && draws >= AUTO_BATTLE_DRAWS) {
            ++battle_s;
            frames += n;
            late += sec_late;
            even_s += even;
            fps_sum += n;
            ++at_cap[sim_cap <= 120 ? sim_cap : 120];
            if (!cap_seconds_first) cap_seconds_first = tick;
        }
        sim_draws += (unsigned long long)draws * n;
        if (automatic) {
            for (int b = 0; b < AUTO_BINS; ++b) atomic_store(&auto_bins[b], bins[b]);
            if (cpu >= 0.0 && n) {
                atomic_store(&auto_cpu_ns, (uint64_t)(cpu * 1e6) * n);
                atomic_store(&auto_cpu_frames, n);
            }
            fps_auto_tick(tick, n, (int)mode60, -1.0);
        }
    }
    fclose(f);
    if (!battle_s) {
        printf("  no battle seconds\n");
        return 0;
    }
    printf("  battle %u s: mean %.1f fps; %.1f %% of frames late (a refresh or more over the cap's period); %.0f %% of "
           "seconds even (every frame the same length); time at", battle_s, fps_sum / battle_s,
           100.0 * late / (frames ? frames : 1), 100.0 * even_s / battle_s);
    for (int c = 120; c >= 1; --c)
        if (at_cap[c]) printf(" %d: %.0f %%", c, 100.0 * at_cap[c] / battle_s);
    printf("; display %.0f Hz at the end; steps: governor %u, fps auto %u\n", sim_hz, gov_steps, auto_steps);
    return 0;
}
