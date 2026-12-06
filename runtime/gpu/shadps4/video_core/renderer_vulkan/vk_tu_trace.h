// SPDX-License-Identifier: GPL-2.0-or-later
// B4S, 2026-12-06: BB_TU_TRACE=1 reads Turnip's own render pass trace (Mesa u_trace) and sums it every
// 5 s: per kind of pass (size, attachments, the bytes per pixel Turnip loads, stores and clears) how
// many ran in GMEM (tiled) and how many in sysmem, why the mode was forced, the GPU time between the
// pass's start and end timestamps, draws, bins and LRZ. docs/research/gpu-time.md.
//
// Mechanism: before the Vulkan instance exists, MESA_GPU_TRACES=print and
// MESA_GPU_TRACEFILE=/proc/self/fd/<pipe> are set (TU_GPU_TRACEPOINT=-all,+render_pass unless it is
// set already), so the driver writes its text trace into a pipe that a thread of ours reads. The
// driver adds two timestamps per render pass. Only with Turnip (a Mesa driver); the stock driver
// ignores the variables.

#pragma once

namespace Vulkan::TuTrace {

/// Call once before vkCreateInstance. Does nothing unless BB_TU_TRACE=1.
void Prepare();

} // namespace Vulkan::TuTrace
