/* B4S, 2026-12-07: the performance overlay's numbers (B4S_HUD=1, launcher "Overlay performa"), filled once a second
 * by b4s/perf_android.c and drawn by gpu/shim/bbport_overlay.cpp. A value below zero is unknown (not readable on this
 * phone, or not measured yet). */
#ifndef B4S_HUD_H
#define B4S_HUD_H

#include "b4s_fg_readout.h" /* B4S, 2026-12-09: frame generation's "30/60 FPS" */

#ifdef __cplusplus
extern "C" {
#endif

struct B4sHud {
    float fps;        /* presented frames a second */
    float frame_ms;   /* their mean time */
    float speed;      /* the game's speed in percent (100: real time) */
    float cpu_pct;    /* the process's CPU time, percent of every core */
    float cpu_ghz;    /* the big cores' clock */
    float gpu_pct;    /* the GPU's busy percent (kgsl and some Mali kernels) */
    float gpu_mhz;    /* the GPU's clock */
    float ram_gb;     /* the process's resident memory */
    float free_gb;    /* MemAvailable */
    float temp_c;     /* the battery's temperature */
    struct B4sFramegenReadout fg; /* frame generation's frames on screen, B4S_FRAMEGEN (mult 0: none shown) */
};

/* unsigned b4s_hud_values(struct B4sHud *out) (perf_android.c) copies the latest numbers and returns their sequence
 * number (0: the overlay is off or nothing measured yet). The overlay declares it weak itself (tools link the
 * renderer without the monitor), so it is not declared here. */

#ifdef __cplusplus
}
#endif

#endif
