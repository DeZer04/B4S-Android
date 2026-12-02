#!/usr/bin/env python3
"""tools/ndraw/test: a discrete-event model of BB_EARLY_LABEL (runtime/gpu/shim/bbport_frame_memory.h) against
the game's frame protocol (docs/research/ndraw-native-feasibility.md §12.3 and §12.9), with random timings.

The game's main loop, iteration k (verified in the disassembly, §12.9):
- frame begin 0xdbfb90: frame number = k, then it wakes the render threads, which build the command buffer
  D(k-1) from the lists of frame k-1. Its frame end writes the label with the frame number, k.
- the systems' update, then sRender::render 0xdc2590, which writes frame k's lists, constants and dynamic
  vertices into slot k % 3 (cDraw block, dynamic VB/IB);
- present 0xdbfdf0: waits for the render threads, then for the label of the last command buffer submitted
  (D(k-2), label k-1), then submits D(k-1).
So D(j) reads slot j % 3 and carries label j+1. Slot j % 3 is written again by render(j+3), which follows
present(j+2), which waited for label j+1: D(j)'s own label. The command buffers (GfxContexts by parity) are
likewise rebuilt one label after their own.

Renderer: the GPU command thread decodes D(j), issuing host copies; the recording thread runs them later, in
order, each taking time. At the end of D(j) its frame label, then the flip (the frame boundary).

Rules:
- "wait": every copy before the label (today).
- "own": the first BB_EARLY_LABEL=1 rule. Copies of the lists' slot are deferred; the label waits only for
  the copies issued before the previous flip; other copies are taken at decode.
- "safe": the current rule. Only the slot after the lists' one ((L + 1) % 3, L the last label) is deferred,
  which D(j) never reads, so everything is taken at decode and nothing is pending at the label.

A copy is wrong if the game rewrote its source before the copy ran. Expected: none with "wait" and "safe",
many with "own" (as the phone showed on 2026-12-02: corrupted frames).
"""
import bisect
import random
import sys


def simulate(rule, frames=300, seed=1):
    rnd = random.Random(seed)
    writes = {}            # slot -> ([list frame], [time written])
    copies = []            # (slot, list frame, time the copy ran)
    done_at = [0.0]        # done_at[seq]: when deferred copy seq ran (seq from 1)
    recorder_free = 0.0
    label_time = {}        # label value -> when written
    t_main = t_gpu = 0.0
    boundary = boundary_prev = 0
    early = deferred = 0
    last_submitted = None  # the label value of the last command buffer submitted

    def write(slot, frame, time):
        fs, ts = writes.setdefault(slot, ([], []))
        fs.append(frame)
        ts.append(time)

    for k in range(1, frames + 1):
        begin = t_main
        built = begin + rnd.uniform(3, 10)                 # render threads: D(k-1)
        render = begin + rnd.uniform(4, 12)                # update, then sRender::render(k)
        write(k % 3, k, render)
        render_end = render + rnd.uniform(2, 6)
        wait_label = label_time.get(last_submitted, 0.0) if last_submitted is not None else 0.0
        present = max(render_end, built, wait_label)
        t_main = present
        if k == 1:
            last_submitted = k  # D(0) is empty
            continue
        # the GPU command thread decodes D(k-1): lists of frame k-1, slot (k-1) % 3, label k
        j = k - 1
        last_label = j  # the label decoded before D(j)
        t = max(t_gpu, present)
        decode = rnd.uniform(10, 25)
        for i in range(40):
            t += decode / 40
            slot = j % 3
            defer = rule == 'wait' or (rule == 'own') or (rule == 'safe' and slot == (last_label + 1) % 3)
            if not defer:
                copies.append((slot, j, t))  # taken at decode
                continue
            deferred += 1
            run = max(recorder_free, t) + rnd.uniform(0.2, 0.8)
            recorder_free = run
            done_at.append(run)
            copies.append((slot, j, run))
        seq = len(done_at) - 1
        target = seq if rule == 'wait' else min(seq, boundary)
        early += target < seq
        t = max(t, done_at[target])
        label_time[k] = t
        last_submitted = k
        boundary_prev, boundary = boundary, seq  # the flip
        t_gpu = t
    wrong = 0
    for slot, frame, run in copies:
        fs, ts = writes[slot]
        i = bisect.bisect_right(fs, frame)  # the next write of this slot
        wrong += i < len(fs) and ts[i] < run
    return wrong, early, deferred, frames / (t_gpu / 1000.0)


def main():
    bad = 0
    for rule, expect_wrong in (('wait', False), ('own', True), ('safe', False)):
        wrong = early = deferred = 0
        fps = []
        for seed in range(20):
            w, e, d, f = simulate(rule, seed=seed)
            wrong, early, deferred = wrong + w, early + e, deferred + d
            fps.append(f)
        ok = (wrong > 0) == expect_wrong
        bad += not ok
        what = {'wait': 'every copy before the label (today)',
                'own': "the lists' slot deferred (the first BB_EARLY_LABEL=1 rule)",
                'safe': 'only the slot after it deferred (the current rule)'}[rule]
        print(f'{"ok  " if ok else "FAIL"} {rule:4s} {what}: {wrong} wrong copies in 20 runs, {deferred} deferred, '
              f'{early} labels early, {sum(fps) / len(fps):.1f} fps')
    print('early-label model: ' + ('FAILED' if bad else 'passed'))
    sys.exit(1 if bad else 0)


if __name__ == '__main__':
    main()
