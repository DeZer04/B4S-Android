#!/usr/bin/env python3
"""tools/ndraw/test: a discrete-event model of BB_EARLY_LABEL (runtime/gpu/shim/bbport_frame_memory.h) against
the game's frame protocol (docs/research/ndraw-native-feasibility.md §12), with random timings.

- Game main thread, frame F: the frame begin (after it has seen the label of F - 2: present of F - 1 waited
  for it) writes cDraw's block and the dynamic VB/IB of F % 3 (depth 3); CPU work; the render threads write
  the command buffers of F % 2 (depth 2); present waits for the frame label of F - 1, then submits F.
- Renderer: the GPU command thread decodes F, issuing host copies; the recording thread runs them later, in
  order, each taking time. End-of-pipe writes: a timestamp at the start of F, a timestamp and the frame label
  at its end, then the flip (the frame boundary).
- Rules: "wait" (every copy before an end-of-pipe write: today), "early" (BB_EARLY_LABEL=strict: the frame
  label waits for the copies before the last flip and every copy of fixed memory; other end-of-pipe writes
  for those before the flip before that) and "hybrid" (BB_EARLY_LABEL=1: as "early", but copies of fixed
  memory are taken when the draw is decoded, so they are never pending).

A copy is wrong if the game rewrote its source with a later frame's data before the copy ran. Expected: no
wrong copy with any rule while the command buffers count as fixed memory; wrong copies with "early" when
the command buffers (depth 2) are wrongly taken as rotating, which shows the model can see the race. With
half the copies from fixed memory, "early" waits at every frame label and "hybrid" never does.
"""
import bisect
import random
import sys


def simulate(rule, sources, dcb_rotating=False, frames=300, seed=1):
    """sources: 'mixed' (copies alternate between depth-3 memory and the command buffers) or 'rotating'."""
    rnd = random.Random(seed)
    writes = {}              # region -> ([frame], [time]) in frame order
    copies = []              # (region, frame, time it ran)
    done_at = [0.0]          # done_at[seq]: when copy seq ran (seq from 1)
    recorder_free = 0.0
    label = {}
    t_game = t_gpu = 0.0
    boundary = boundary_prev = fixed_seq = 0
    early = waited = 0

    def write(region, frame, time):
        fs, ts = writes.setdefault(region, ([], []))
        fs.append(frame)
        ts.append(time)

    for f in range(frames):
        begin = max(t_game, label.get(f - 2, 0.0))
        write(('slot', f % 3), f, begin)
        cpu = rnd.uniform(8, 20)
        write(('dcb', f % 2), f, begin + 0.7 * cpu)
        submit = max(begin + cpu, label.get(f - 1, 0.0))
        t_game = submit
        t = max(t_gpu, submit)
        decode = rnd.uniform(10, 25)

        def eop(now, frame_label):
            nonlocal early, waited
            seq = len(done_at) - 1
            if rule == 'wait':
                target = seq
            else:
                target = min(seq, max(fixed_seq, boundary if frame_label else boundary_prev))
                if frame_label:
                    early += target < seq
                    waited += target >= seq
            return max(now, done_at[target])

        t = eop(t, False)
        for i in range(40):
            t += decode / 40
            region = ('slot', f % 3) if sources == 'rotating' or i % 2 == 0 else ('dcb', f % 2)
            fixed = region[0] == 'dcb' and not dcb_rotating
            if rule == 'hybrid' and fixed:
                copies.append((region, f, t))  # snapshot at decode: nothing left pending
                continue
            run = max(recorder_free, t) + rnd.uniform(0.2, 0.8)
            recorder_free = run
            done_at.append(run)
            if fixed:
                fixed_seq = len(done_at) - 1
            copies.append((region, f, run))
        t = eop(t, False)
        t = eop(t, True)
        label[f] = t
        boundary_prev, boundary = boundary, len(done_at) - 1  # the flip
        t_gpu = t
    wrong = 0
    for region, f, run in copies:
        fs, ts = writes[region]
        i = bisect.bisect_right(fs, f)  # the first later frame's write of this region
        wrong += i < len(fs) and ts[i] < run
    return wrong, early, waited, frames / (t_gpu / 1000.0)


def main():
    bad = 0
    cases = (('wait', 'mixed', False, False), ('early', 'mixed', False, False), ('early', 'mixed', True, True),
             ('hybrid', 'mixed', False, False), ('wait', 'rotating', False, False), ('early', 'rotating', False, False))
    for rule, sources, dcb_rotating, expect_wrong in cases:
        wrong = early = waited = 0
        fps = []
        for seed in range(20):
            w, e, wt, f = simulate(rule, sources, dcb_rotating, seed=seed)
            wrong, early, waited = wrong + w, early + e, waited + wt
            fps.append(f)
        ok = (wrong > 0) == expect_wrong
        bad += not ok
        what = 'all copies from depth-3 memory' if sources == 'rotating' else (
            'command buffers taken as rotating (wrong)' if dcb_rotating else 'half the copies from command buffers')
        print(f'{"ok  " if ok else "FAIL"} {rule:6s} {what}: {wrong} wrong copies in 20 runs, frame labels '
              f'{early} early / {waited} waited, {sum(fps) / len(fps):.1f} fps')
    print('early-label model: ' + ('FAILED' if bad else 'passed'))
    sys.exit(1 if bad else 0)


if __name__ == '__main__':
    main()
