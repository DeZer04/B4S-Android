/* B4S-Android (GPL-2.0-or-later): input -> screen latency, measured per frame, and B4S_INPUT_JIT
 * (input_latency.c; docs/research/input-latency-2026-12-10.md).
 *
 * B4S, 2026-12-10 (agent INPUTLAT). Every frame the game makes gets a number when its SubmitAndFlip registers the
 * flip (1, 2, ...); each stage notes its time against that number from its own thread with atomics, and the read
 * that the frame carries is tied to it: the game reads the pad in pass i of its main loop (0x13f0, the pad system's
 * move), draws in the same pass, its rendering thread builds the command buffers during pass i+1 and the pass submits
 * them at its end (0xdbfdf0). So the read's frame is the second SubmitAndFlip after the read (the first one, in the
 * same pass, carries the previous pass's read). */
#ifndef B4S_INPUT_LATENCY_H
#define B4S_INPUT_LATENCY_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* CLOCK_MONOTONIC in ns (the clock of MotionEvent/KeyEvent event times, the Choreographer and display timing). */
int64_t b4s_lat_now(void);

/* The game's SubmitAndFlip registered its end-of-pipe flip (video_out.cpp sceVideoOutSubmitEopFlip, on the game's
 * thread): the frame's number. */
uint32_t b4s_lat_note_submit(void);
/* The flip interrupt's handler runs the flip on the thread that signals it: the frame number in between
 * (set before driver->SubmitFlip, taken in SubmitFlipInternal; 0: not a game frame's flip). */
void b4s_lat_set_flip(uint32_t seq);
uint32_t b4s_lat_take_flip(void);
/* GPU path (SubmitFlipInternal): frame `seq` prepared (`ready_ns`, after PrepareFrame) and queued for the cap
 * (`queued_ns`, after the B4S_LOW_LATENCY hold). */
void b4s_lat_note_flip(uint32_t seq, int64_t ready_ns, int64_t queued_ns);
/* B4S, 2026-12-11 (b): frame `seq` prepared, noted at once (before the hold: the JIT's lead needs it when the GPU watch,
 * handed the frame here, sees its work done during the hold). */
void b4s_lat_note_ready(uint32_t seq, int64_t ready_ns);
/* B4S, 2026-12-11 (b): a guest thread waited `ns` for the GPU queue (gnmdriver.cpp WaitPreviousFrame and WaitGpuIdle,
 * label_wait.c): taken out of the JIT's lead where it fell between a pass's read and its SubmitAndFlip. */
void b4s_lat_note_guest_wait(int64_t ns);
/* VideoOut PresentThread: frame `seq` released at `release_ns`; `late`: it was queued after its slot. */
void b4s_lat_note_release(uint32_t seq, int64_t release_ns, int late);
/* VideoOut PresentThread: the cap's next release slot and its period (0: no cap). */
void b4s_lat_note_slot(int64_t next_slot_ns, int64_t period_ns);
/* Present (swap) thread: frame `seq`'s Presenter::Present call. */
void b4s_lat_note_present(uint32_t seq, int64_t start_ns, int64_t end_ns);
/* B4S_INPUT_JIT's GPU watch: frame `seq`'s GPU work (the presenter's ready tick) finished at `ns`. */
void b4s_lat_note_gpu_done(uint32_t seq, int64_t ns);
/* VK_GOOGLE_display_timing (b4s_pacing.cpp bbgpu_pace_note_shown): the present that returned at `returned_ns`
 * was on screen at `shown_ns`. */
void b4s_lat_note_shown(int64_t returned_ns, int64_t shown_ns);

/* The game's read of user 1 (runtime_pad.c pad_read_state), on its main thread, before the pad is sampled: waits as
 * B4S_INPUT_JIT decides (outside every lock) and returns the read's time. */
int64_t b4s_lat_read_begin(void);
/* After the sample: the presses this read reported first, each with its event time (when it happened: the app's
 * MotionEvent/KeyEvent time, else when it reached the runtime). */
void b4s_lat_note_read(int64_t read_ns, const int64_t *press_event_ns, int presses);
/* The app's input event time (ns, CLOCK_MONOTONIC) for the change the runtime is told about next on this thread. */
void b4s_lat_set_event_time(int64_t event_ns);
/* That event time when it was set less than 100 ms before `now_ns` (and clears it), else `now_ns`. */
int64_t b4s_lat_take_event_time(int64_t now_ns);

/* VideoOut PresentThread, every 5 s: the "Input latency:" line (frames went through). */
void b4s_lat_report(double seconds);
/* B4S_INPUT_JIT in force (B4S, 2026-12-11: by default with low latency mode; never with frame generation). */
int b4s_lat_jit_enabled(void);
/* B4S, 2026-12-11: the GPU watch is wanted now: the JIT is in force, the cap binds and the guard has not turned it off
 * (b4s_pacing.cpp WatchGpu). */
int b4s_lat_jit_watch_gpu(void);
/* The runtime's exit report. */
void b4s_lat_exit_report(void);

#ifdef __cplusplus
}
#endif

#endif
