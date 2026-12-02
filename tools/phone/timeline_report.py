#!/usr/bin/env python3
"""Where the GPU waits for work: a report on a BB_TIMELINE file (runtime/gpu/shim/bbport_timeline.h).

Usage: timeline_report.py timeline.txt [--frames N]

The file has one "ns event arg arg2" line per event. The report gives, per guest frame (between two
sceGnmSubmitDone calls), medians of:
- decoding: time the GPU command thread spent decoding the frame's submissions, and idle;
- submissions: requested (Rasterizer::Flush, BB_EARLY_SUBMIT) and actually sent (vkQueueSubmit on the
  recording thread), the delay between the two, the queue lock waits and vkQueueSubmit times;
- GPU starved: from the GPU reaching the last submitted tick (GpuDone; the signal thread's wake-up
  included) to the next submission going out; and what the other threads did meanwhile (decoder idle,
  recording thread idle, guest waiting for the previous frame).
GpuDone is only noted when a CPU-side signal waits for the GPU (frame retirement, at least once a
frame), so the starved time is a lower bound; the GPU profile's "between submissions" line is the
GPU-side figure.
"""
import argparse
import statistics
import sys

EVENTS = [
    "GuestSubmit", "GuestSubmitDone", "GuestWaitBegin", "GuestWaitEnd", "DecodeBegin", "DecodeEnd",
    "PipeTask", "VulkanSubmit", "GpuDone", "FrameRetired", "DecoderIdleBegin", "DecoderIdleEnd",
    "QueueSubmitBegin", "QueueSubmitEnd", "RecorderIdleBegin", "RecorderIdleEnd", "EarlySubmit",
]
E = {name: i for i, name in enumerate(EVENTS)}


def load(path):
    events = []
    with open(path, errors="replace") as f:
        for line in f:
            parts = line.split()
            if len(parts) != 4:
                continue
            ns, event, arg, arg2 = (int(p) for p in parts)
            if ns == 0:
                continue  # the unused part of the buffer
            events.append((ns, event, arg, arg2))
    events.sort()
    return events


def spans(events, begin, end, key=None):
    """[start, stop) intervals between matching begin/end events (by arg when key is set)."""
    open_at = {}
    out = []
    for ns, event, arg, _ in events:
        k = arg if key else 0
        if event == begin:
            open_at[k] = ns
        elif event == end and k in open_at:
            out.append((open_at.pop(k), ns))
    return out


def overlap(intervals, lo, hi):
    total = 0
    for a, b in intervals:
        if b > lo and a < hi:
            total += min(b, hi) - max(a, lo)
    return total


def med(values):
    return statistics.median(values) if values else 0.0


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("timeline")
    parser.add_argument("--frames", type=int, default=0, help="only the last N frames")
    args = parser.parse_args()
    events = load(args.timeline)
    if not events:
        sys.exit("no events")
    ms = 1e-6

    frame_ends = [ns for ns, e, _, _ in events if e == E["GuestSubmitDone"]]
    if len(frame_ends) < 3:
        sys.exit("fewer than 3 frames in the timeline")
    if args.frames:
        frame_ends = frame_ends[-(args.frames + 1):]

    decode = spans(events, E["DecodeBegin"], E["DecodeEnd"])
    decoder_idle = spans(events, E["DecoderIdleBegin"], E["DecoderIdleEnd"])
    guest_wait = spans(events, E["GuestWaitBegin"], E["GuestWaitEnd"])
    recorder_idle = spans(events, E["RecorderIdleBegin"], E["RecorderIdleEnd"], key=True)
    requested = {}  # tick -> ns of Rasterizer::Flush / EarlySubmit
    early = []
    submit_begin = {}
    submit_end = {}
    lock_wait = {}
    submit_time = {}
    gpu_done = []  # (ns, tick reached)
    for ns, e, arg, arg2 in events:
        if e == E["VulkanSubmit"]:
            requested.setdefault(arg, ns)
        elif e == E["EarlySubmit"]:
            early.append((ns, arg, arg2))
        elif e == E["QueueSubmitBegin"]:
            submit_begin[arg] = ns
            lock_wait[arg] = arg2
        elif e == E["QueueSubmitEnd"]:
            submit_end[arg] = ns
            submit_time[arg] = arg2
        elif e == E["GpuDone"]:
            gpu_done.append((ns, arg))
    if not submit_end:
        print("no QueueSubmitBegin/End events: a build before 2026-12-02 evening (agent GPU), or "
              "BB_ASYNC_SUBMIT=0")

    # GPU starved: after the GPU reached tick k, until the next submission (tick > k) went out.
    sent = sorted((ns, tick) for tick, ns in submit_end.items())
    starved = []
    for done_ns, tick in gpu_done:
        later = [s for s in sent if s[1] > tick]
        if not later:
            continue
        nxt_ns, nxt_tick = later[0]
        if nxt_ns > done_ns:
            starved.append((done_ns, nxt_ns, nxt_tick))

    rows = []
    for lo, hi in zip(frame_ends, frame_ends[1:]):
        frame = hi - lo
        ticks = [t for t, ns in submit_end.items() if lo <= ns < hi]
        req_delay = [submit_end[t] - requested[t] for t in ticks if t in requested]
        starve = [(a, b) for a, b, _ in starved if lo <= b < hi]
        st_total = sum(b - a for a, b in starve)
        rows.append({
            "frame": frame * ms,
            "decode": overlap(decode, lo, hi) * ms,
            "decoder_idle": overlap(decoder_idle, lo, hi) * ms,
            "guest_wait": overlap(guest_wait, lo, hi) * ms,
            "recorder_idle": overlap(recorder_idle, lo, hi) * ms,
            "submits": len(ticks),
            "early": sum(1 for ns, _, _ in early if lo <= ns < hi),
            "request_to_sent": max(req_delay) * ms if req_delay else 0.0,
            "lock": sum(lock_wait[t] for t in ticks) * ms,
            "vkQueueSubmit": sum(submit_time[t] for t in ticks) * ms,
            "starved": st_total * ms,
            "starved_decoder_idle": sum(overlap(decoder_idle, a, b) for a, b in starve) * ms,
            "starved_recorder_idle": sum(overlap(recorder_idle, a, b) for a, b in starve) * ms,
            "starved_guest_wait": sum(overlap(guest_wait, a, b) for a, b in starve) * ms,
            "starved_decoding": sum(overlap(decode, a, b) for a, b in starve) * ms,
        })

    print(f"{len(rows)} frames, {len(events)} events")
    print("median per frame (ms unless noted):")
    for key in rows[0]:
        values = [r[key] for r in rows]
        print(f"  {key:22s} {med(values):8.2f}   (p90 {sorted(values)[int(0.9 * (len(values) - 1))]:.2f})")
    print("While the GPU was starved, the share of that time:")
    st = sum(r["starved"] for r in rows) or 1.0
    for key in ("starved_decoding", "starved_decoder_idle", "starved_recorder_idle",
                "starved_guest_wait"):
        print(f"  {key[8:]:16s} {100 * sum(r[key] for r in rows) / st:5.1f} %")
    print("Reading it:")
    print("- starved while decoding: the GPU waits for the decode/record of the frame it gets next "
          "(BB_EARLY_SUBMIT helps);")
    print("- starved with the decoder idle and the guest waiting: the guest waits for a label (the "
          "end-of-frame chain);")
    print("- request_to_sent large: the recording thread is behind (recording or vkQueueSubmit/lock).")


if __name__ == "__main__":
    main()
