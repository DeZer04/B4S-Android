# GPU label waits: sleep instead of spin (B4S_LABEL_SLEEP)

2026-12-02. Code: `runtime/b4s/label_wait.c` (the wait and the wake), `runtime/b4s/loader.c`
`sleep_on_gpu_labels()` (the code patch), the renderer's hook call in
`runtime/gpu/shadps4/video_core/amdgpu/liverpool.cpp` `SignalEop` (already there, weak), and the same call
in the adb fake GPU `runtime/b4s/gpu_headless.c`. Default on; `B4S_LABEL_SLEEP=0` keeps the game's spins.

## Why

The game keeps one frame in flight. Before submitting frame N, the main thread (SDLThread) waits until
the GPU has written frame N-1's number to the frame label: `*[sRender+0x11008c8] == [sRender+0x11008d0]`.
The wait is a bare loop. With B4S_JIT_PROFILE in battle, 67 % of the main thread's CPU was in
0xdbec30, in that loop: a big core held at full clock, doing nothing. That heat comes off the budget the
real frame work then lacks. The label is written by an `EVENT_WRITE_EOP` packet at the end of the frame
(0xdbf800 → 0xee99f0, header 0xC0044700, 32-bit immediate data, the frame counter [+0x6789c]). Our
renderer writes it in `SignalEop`, which calls `b4s_label_written(address, num_bytes)` after each EOP
label write.

## The sites

A search of the whole image for short backward loops whose body only loads, compares, increments a
memory counter or does nothing finds 14. Ten are linked-list walks (`mov rax,[rax+0x20]; cmp [rax+8],rcx`)
and four are the frame-label spin. The label fields (disp32 0x11008c8 / 0x11008d0) have 8 / 7 references:
the init (0xdbc546, which allocates the label with 4 bytes, align 8, and writes 0xffffffff to it), the
four spins, the pacing loop below, the EOP write in 0xdbf800, and a debug view (0xdbe6be).

| Site (region) | Function | Counter | Region bytes | After the exit |
|---|---|---|---|---|
| 0xdbe3cc..0xdbe3e9 | 0xdbe380, sRender destructor | [rbp-0x34] | 29 | `mov rax,[r12+0x11008d8]` |
| 0xdbe9eb..0xdbea09 | 0xdbe990 (after `call 0xdbec30`) | [rbp-0x34] | 30 | `mov rdi,[rbx+0x1067940]` |
| 0xdbecc6..0xdbecd9 | 0xdbec30, the per-frame wait (from present 0xdbfdf0) | [rbp-0x24] | 19 | `mov rax,[rbx+0x11008d8]` |
| 0xdbed36..0xdbed4a | 0xdbed20, a leaf (called at 0xdd8c11, 0xdd8d64) | [rsp-4], red zone | 20 | `ret` |

The original bytes of each region:

```
0xdbe3cc c7 45 cc 00 00 00 00 eb 0e 66 66 2e 0f 1f 84 00 00 00 00 00 ff 45 cc 8b 10 39 ca 75 f7
0xdbe9eb c7 45 cc 00 00 00 00 eb 0f 66 66 66 2e 0f 1f 84 00 00 00 00 00 ff 45 cc 8b 10 39 ca 75 f7
0xdbecc6 c7 45 dc 00 00 00 00 eb 04 90 ff 45 dc 8b 10 39 ca 75 f7
0xdbed36 c7 44 24 fc 00 00 00 00 eb 04 ff 44 24 fc 8b 10 39 ca 75 f6
```

i.e. `mov dword [counter], 0; jmp L; <nop padding>; I: inc dword [counter]; L: mov edx, [rax];
cmp edx, ecx; jne I`, right after `mov rax, [base+0x11008c8]; mov ecx, [base+0x11008d0]`.

Not patched:
- **0xdbfdf0, the pacing loop** (0xdbfe30..0xdbfe67, active only with [sRender+0x16], +0x11 and +0x12
  set). Its body calls the timer update 0xefe450 and compares the elapsed time with 1/fps. While
  under the target time it spins until the label is written. Once past it, it either goes on (label
  written) or returns without presenting. That is a deadline wait whose deadline is guest float state,
  not a pure label wait. A sleep there would need the deadline passed in. It did not show in the
  profile.
- The `sceGnmSubmitDone` loops (0xa1ec50 and its callers): not label spins.

## The patch

Found by bytes, not by address. `sleep_on_gpu_labels()` looks for `8b 10 39 ca 75 xx` (the loop's
end), then `ff 45 d8` or `ff 44 24 d8` (the increment) right before it. Before that it needs the
counter's reset (`c7 45 d8 00000000` / `c7 44 24 d8 00000000`) and a `jmp short` to the load, within
40 bytes. Before the region come the two field offsets: disp32 0x11008d0 ending at the region and
0x11008c8 ending 6 or 8 bytes earlier. The whole region becomes:

```
48 89 c7                  mov  rdi, rax        ; the label pointer
89 ce                     mov  esi, ecx        ; the expected value
89 ca                     mov  edx, ecx        ; edx as the loop leaves it (== label); only when the region has 19+ bytes
48 b8 <stub, 8 bytes>     movabs rax, stub     ; HLE stub of b4s_label_wait
ff d0                     call rax             ; ff e0 = jmp rax in the leaf
90 ...                    nop up to the exit
```

The leaf 0xdbed20 uses `jmp rax`: its next instruction is its `ret`, so the stub's `ret` returns
straight to the leaf's caller. A `[rsp+d8]` (leaf) site without a `ret` right after is left alone.
Checked with capstone on the eboot image (a literal Python port of the C patcher): 4 sites, 95 bytes
changed, all in 0xdbe3cc..0xdbed49. No branch in 0xdb0000..0xdf0000 lands inside a region except the
loops' own. None of the `build/out/patches-*.bin` sets writes there. Log line:

```
B4S: GPU label wait: spin 20 us, then futex sleeps of 1000 us (B4S_LABEL_SPIN_US, B4S_LABEL_TIMEOUT_US)
B4S: GPU label waits sleep (4 sites patched) at image offsets 0xdbe3cc 0xdbe9eb 0xdbecc6 0xdbed36
```

### What the call clobbers

The stub is the usual import stub: `mov eax, idx; mov r10, rcx; syscall; ret`. FEX's `syscall` sets
rcx = next rip and r11 = rflags. `HandleSyscall` writes rax (the result) and xmm0's low 128 bits (v0).
It leaves the other guest registers alone and does not touch the flags. So after the patch: rax, rcx,
rdi, rsi, r10, r11 and xmm0 differ from the loop's exit state. edx is restored by the extra
`mov edx, ecx`, and the counter is never written.

### Liveness after each exit

- **0xdbec30** (exit 0xdbecd9): `mov rax,[rbx+0x11008d8]` and `mov rcx,[rbx+0x11008e0]` reload both, and
  `sub rcx,[rax]` writes the flags before the `cmp` at 0xdbecfb. Nothing reads rdx, rsi, rdi, r8-r11 or
  xmm before `ret`. [rbp-0x24] appears only in the loop. rbx, r14 and rbp are callee-saved and
  untouched by the stub.
- **0xdbe380** (exit 0xdbe3e9): same reload of rax/rcx, `sub` writes the flags, then `xor edx,edx`,
  `mov esi,...` and `mov rdi,...` before the next calls. [rbp-0x34] appears only in the loop.
- **0xdbe990** (exit 0xdbea09): `mov rdi,[..]; test rdi,rdi` (flags written) and then `mov rax,[rdi]`. The
  virtual call [rax+0x30] gets only rdi (no rsi/rdx/rcx set on either path, the same slot is called on
  sRender at 0xdbea2c). [rbp-0x34] appears only in the loop.
- **0xdbed20** (leaf, exit `ret`): the callers (0xdd8c16, 0xdd8d69) reload rdi and rax and make a
  one-argument virtual call. Standard ABI: they cannot expect anything in caller-saved registers.

### Stack

0xdbec30, 0xdbe380 and 0xdbe990 have frames (`push rbp; mov rbp,rsp; push ...; sub rsp,N`). rsp is
below their counters (rbp-0x30 < rbp-0x24, rbp-0x40 < rbp-0x34, rbp-0x80 < rbp-0x34) and 16-byte aligned
at the call. The call's return address goes below the frame, so the stub is entered with the ABI's
rsp ≡ 8 (mod 16). In the leaf the red zone holds only the dropped counter, and the tail `jmp` pushes
nothing. The stub does not care about alignment anyway. `HandleSyscall` reads up to 10 qwords above rsp
(stack arguments), which are inside the caller frames.

## The wait (label_wait.c)

`b4s_label_wait(label, expected)` returns when the 32-bit `*label == expected`, the loop's test:
1. One acquire load. If the label is already written, return (counted "already written").
2. Spin: up to `B4S_LABEL_SPIN_US` (default 20 µs, 0-1000), re-reading with an ARM `yield`.
3. Sleep: `waiters++` (seq_cst plus a fence), then loop: re-read, and
   `futex(label, FUTEX_WAIT_PRIVATE, seen, B4S_LABEL_TIMEOUT_US)` (default 1000 µs, 100-20000).
   EAGAIN and EINTR retry. ETIMEDOUT retries; if the label is then written, the wait counts as "late"
   (the write came with no wake). EFAULT, EINVAL and ENOSYS switch to 0.1 ms nanosleep polls, logged
   once.

`b4s_label_written(address, num_bytes)` (renderer thread, after the store): `fence; if (waiters)
FUTEX_WAKE_PRIVATE(address)`, and also `address+4` for 8-byte writes, where the waited dword may be the
high half. With nobody waiting it costs a `dmb ish` and a load per EOP label. It does nothing when the
feature is off. Ordering is a Dekker pair: the waiter writes `waiters` and then reads the label (the
kernel re-reads it under the futex bucket lock). The writer writes the label, fences, and then reads
`waiters`. At least one of the two sees the other. Any leftover race costs at most one timeout. The
key is (mm, virtual address). The renderer passes the guest address (== host address), the same one
the guest waits on, even when the value was stored through the backing alias (`TryWriteBacking`).

Every 5 s while waits happen, one line (logcat tag B4S/label, and game.log):

```
GPU label waits: 150 in 5.0 s (3 already written, 10 in the spin, 137 slept, 0 late), mean 9.80 ms, max 21.30 ms, 29% of the time; 140 wakes (137 woke a thread)
```

## Switches

- `B4S_LABEL_SLEEP=0`: no patch; the game spins as before. Default on.
- `B4S_LABEL_SPIN_US` (default 20), `B4S_LABEL_TIMEOUT_US` (default 1000): tuning only.

## What to check on the phone

- The log has the two `B4S: GPU label wait...` lines with **4 sites patched**, and the `GPU label waits:`
  lines appear in battle.
- **late ≈ 0.** If late is about the same as slept, the wake does not arrive: the label is written
  another way. Each frame then costs up to one timeout, 1 ms.
- **SDLThread CPU** (`top -H -p <pid>`, or B4S_JIT_PROFILE): from ~72 % down to the real
  work, around 25 %. In jitprof, 0xdbec30 should almost disappear, and `b4s_label_wait` should show
  only the spin time.
- **fps** the same or better (A/B with `B4S_LABEL_SLEEP=0`). The "% of the time" in the label line is
  how long the main thread waits on the GPU, i.e. how GPU-bound the frame is.
- **Clocks when warm** (perf lines `big cores: limit .. MHz`): the limit should stay higher, or drop
  later in a long battle, with one core no longer spinning.

## Risks

- **Wake latency.** A sleeping thread whose core went idle needs ~50-200 µs to run again, once per
  frame, at the point where the main thread would submit. The 20 µs spin covers labels that are
  written almost at once.
- **The governor.** With the main thread idle for part of the frame, schedutil may run its big core
  slower. The real work then takes longer. Before, the spin kept that core at full clock. Watch the
  main thread's work time and fps. ADPF hints (perf_android.c) report frame times, not utilisation, so
  they still push. If fps drops while the clocks look fine, try a larger `B4S_LABEL_SPIN_US` (e.g.
  200-500) before turning the feature off.
- **Labels written outside SignalEop** (EOS, RELEASE_MEM, WRITE_DATA, DMA, or a CPU write) do not
  wake. They cost up to one timeout per wait and show as "late". The four sites wait only on the EOP
  frame label. Before converting other label spins, the runtime/gpu owner should add the same hook to
  those writers.
- **A different eboot** (another game version): the byte signature does not match, and the log says
  "GPU label spins not found". A site whose shape matches but whose surroundings differ would need the
  liveness check repeated. The signature requires the exact registers (rax pointer, ecx value, edx
  load) and the two sRender field offsets.
- The destructor site (0xdbe3cc) runs once at shutdown. A label that never arrives keeps the thread
  asleep in 1 ms steps, as the spin would have kept it spinning.
