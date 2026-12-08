// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <atomic>
#include <cstddef>
#include <optional>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include "common/assert.h"
#include "common/types.h"
#include "video_core/renderer_vulkan/vk_common.h"

namespace Vulkan {
class Instance;
class Scheduler;
} // namespace Vulkan

VK_DEFINE_HANDLE(VmaAllocation)
VK_DEFINE_HANDLE(VmaAllocator)

struct VmaAllocationInfo;

namespace VideoCore {

namespace Detail {
/// engine: GuestInPlace() and WriteTracking() once known (every buffer binding asks): 0 not yet,
/// 1 on, 2 off.
inline std::atomic<u8> guest_in_place{0}, write_tracking{0};
bool ComputeGuestInPlace();
bool ComputeWriteTracking();
} // namespace Detail

/// engine BB_GUEST_IN_PLACE=1: the GPU uses the game's direct memory where it is (the arena is bound to
/// the Vulkan chunks it lives in, gpu/shim/bbport_guest_memory.cpp) instead of copies in VRAM.
inline bool GuestInPlace() {
    const u8 state = Detail::guest_in_place.load(std::memory_order_relaxed);
    return state != 0 ? state == 1 : Detail::ComputeGuestInPlace();
}
/// The driver cannot bind guest memory to the arena: BB_GUEST_IN_PLACE stays off from now on.
void DisableGuestInPlace();
/// Whether CPU writes to GPU memory are caught by page protection. Off with BB_GUEST_IN_PLACE: the
/// GPU side learns of writes from the writers (file reads, the game's resource loaders, its own
/// DMA and command writes); BB_WRITE_TRACKING=1 brings the protection back.
inline bool WriteTracking() {
    const u8 state = Detail::write_tracking.load(std::memory_order_relaxed);
    return state != 0 ? state == 1 : Detail::ComputeWriteTracking();
}
/// BB_WRITE_VERIFY=1 (diagnostics, without write tracking): pages the GPU side watches are protected as
/// well, so writes into them that nothing announced show up as write faults (their sites).
bool WriteVerify();

/// Hints and requirements for the backing memory type of a commit
enum class MemoryType : u8 {
    DeviceLocal,  ///< Requests device local buffer.
    HostUncached, ///< Requires a host visible memory type optimized for CPU to GPU uploads
    HostCached,   ///< Requires a host visible memory type optimized for GPU to CPU readbacks
    Stream,       ///< Requests device local host visible buffer, falling back host memory.
    Sparse,       ///< Requires an unbacked sparse resident buffer.
};

/// B4S (memory accounting, docs/research/memory-footprint.md): device memory of the live buffers with memory
/// of their own (UniqueBuffer::Create), by MemoryType; the "Memory split" line prints it.
namespace MemStats {
inline std::atomic<u64> buffer_bytes[5]{};
/// The buffer cache's fixed pieces: the BDA page table, the fault buffer (both only read by shaders with
/// BB_DIRECT_MEMORY_ACCESS=1), the stream buffer.
inline std::atomic<u64> bda_table_bytes{0}, fault_buffer_bytes{0}, stream_buffer_bytes{0};
/// The stream buffer's use: bytes reserved, wraps, waits for the GPU on a wrap (count, ns).
inline std::atomic<u64> stream_bytes{0}, stream_wraps{0}, stream_waits{0}, stream_wait_ns{0};
/// B4S, 2026-12-07 (docs/research/memory-adaptive.md): the dense arenas (no sparse buffers, B4S_NO_SPARSE=1): all
/// of them, bytes and count, and of those the ones a merge replaced (GetDenseArena keeps them: recorded commands may
/// still name them). Part of buffer_bytes[DeviceLocal].
inline std::atomic<u64> dense_arena_bytes{0}, dense_arenas{0}, replaced_arena_bytes{0}, replaced_arenas{0};
/// B4S, 2026-12-07 (B4S_FREE_REPLACED_ARENAS=1): replaced arenas whose memory went back to the driver once the GPU had
/// finished with them, since the start. A freed one leaves the four counts above.
inline std::atomic<u64> freed_replaced_arena_bytes{0}, freed_replaced_arenas{0};
} // namespace MemStats

/// B4S B4S_MEM_ADAPT=1 (b4s/mem_pressure.c, docs/research/memory-adaptive.md): what the memory governor asks of the
/// caches, written by the perf monitor thread and read where the caches trim (the GPU command thread). All zero (the
/// governor off, or the system not short): everything as without it.
namespace MemGovern {
/// The governor's level: 0 normal, 1 tight, 2 short, 3 critical.
inline std::atomic<u32> level{0};
/// The texture collector's budget in bytes (0: the driver's). The idle rule starts at 70 % of it. The collector
/// never takes it below its usage / 0.8, so the governor alone never reaches the pressure mark (85 %: write-backs of
/// GPU-written images, eviction by submissions) or the critical one.
inline std::atomic<u64> texture_budget{0};
/// The collector's idle time in seconds (0: BB_GC_IDLE_SECONDS, 20); never above that.
inline std::atomic<u32> idle_seconds{0};
/// The upload and readback staging rings: blocks kept (MiB; 0: BB_STAGING_KEEP_MB) and the submissions a block
/// stays idle before it goes (0: as set; also the large staging buffers').
inline std::atomic<u32> staging_keep_mb{0}, staging_idle_frames{0};
/// Counted for the governor: images the collector freed, staging trimmed, spare residency chunks given back.
inline std::atomic<u64> images_evicted{0}, staging_trimmed_bytes{0}, spare_dropped_bytes{0};
/// The texture collector's last budget from the driver (VK_EXT_memory_budget, or BB_GC_BUDGET_MB).
inline std::atomic<u64> driver_budget{0};
} // namespace MemGovern

constexpr vk::BufferUsageFlags ReadFlags =
    vk::BufferUsageFlagBits::eTransferSrc | vk::BufferUsageFlagBits::eUniformBuffer |
    vk::BufferUsageFlagBits::eIndexBuffer | vk::BufferUsageFlagBits::eVertexBuffer |
    vk::BufferUsageFlagBits::eIndirectBuffer | vk::BufferUsageFlagBits::eShaderDeviceAddress;

constexpr vk::BufferUsageFlags AllFlags =
    ReadFlags | vk::BufferUsageFlagBits::eTransferDst | vk::BufferUsageFlagBits::eStorageBuffer;

struct UniqueBuffer {
    explicit UniqueBuffer(vk::Device device, VmaAllocator allocator);
    ~UniqueBuffer();

    UniqueBuffer(const UniqueBuffer&) = delete;
    UniqueBuffer& operator=(const UniqueBuffer&) = delete;

    UniqueBuffer(UniqueBuffer&& other) noexcept
        : device{other.device}, buffer{std::exchange(other.buffer, VK_NULL_HANDLE)},
          bda_addr{std::exchange(other.bda_addr, 0)},
          allocator{std::exchange(other.allocator, VK_NULL_HANDLE)},
          allocation{std::exchange(other.allocation, VK_NULL_HANDLE)},
          accounted_bytes{std::exchange(other.accounted_bytes, 0)},
          accounted_type{other.accounted_type} {}

    UniqueBuffer& operator=(UniqueBuffer&& other) noexcept {
        if (this != &other) {
            Destroy();
            device = other.device;
            buffer = std::exchange(other.buffer, VK_NULL_HANDLE);
            bda_addr = std::exchange(other.bda_addr, 0);
            allocator = std::exchange(other.allocator, VK_NULL_HANDLE);
            allocation = std::exchange(other.allocation, VK_NULL_HANDLE);
            accounted_bytes = std::exchange(other.accounted_bytes, 0);
            accounted_type = other.accounted_type;
        }
        return *this;
    }

    void Create(vk::BufferCreateInfo& buffer_ci, MemoryType mem_type,
                VmaAllocationInfo* out_alloc_info);

    void Destroy();

    vk::Device device;
    vk::Buffer buffer{};
    vk::DeviceAddress bda_addr{};
    VmaAllocator allocator;
    VmaAllocation allocation{};
    u64 accounted_bytes = 0; ///< B4S: counted in MemStats::buffer_bytes[accounted_type]
    u8 accounted_type = 0;
};

struct Buffer {
    explicit Buffer(const Vulkan::Instance& instance, VAddr cpu_addr_, u64 size_bytes_,
                    MemoryType mem_type, std::string_view debug_name = "");
    /// engine BB_GUEST_IN_PLACE: a buffer over memory owned elsewhere (a guest memory chunk,
    /// exported as a dma-buf): transfers and texel/storage reads, no device address.
    explicit Buffer(const Vulkan::Instance& instance, u64 size_bytes_, vk::DeviceMemory memory,
                    std::string_view debug_name);

    Buffer& operator=(const Buffer&) = delete;
    Buffer(const Buffer&) = delete;

    Buffer& operator=(Buffer&&) = default;
    Buffer(Buffer&&) = default;

    [[nodiscard]] bool IsInBounds(VAddr addr, u64 size) const noexcept {
        return addr >= cpu_addr && addr + size <= cpu_addr + SizeBytes();
    }

    [[nodiscard]] VAddr CpuAddr() const noexcept {
        return cpu_addr;
    }

    [[nodiscard]] u64 Offset(VAddr other_cpu_addr) const noexcept {
        return other_cpu_addr - cpu_addr;
    }

    size_t SizeBytes() const {
        return size_bytes;
    }

    vk::Buffer Handle() const noexcept {
        return buffer.buffer;
    }

    vk::DeviceAddress BufferDeviceAddress() const noexcept {
        ASSERT_MSG(buffer.bda_addr != 0, "Can't get BDA from a non BDA buffer");
        return buffer.bda_addr;
    }

    /// Makes host writes in provided range visible to the device.
    void Flush(u64 offset, u64 size);

    /// Makes device writes in provided range visible to the host.
    void Invalidate(u64 offset, u64 size);

    VAddr cpu_addr = 0;
    size_t size_bytes = 0;
    std::span<u8> mapped_data{};
    bool is_coherent{};
    MemoryType mem_type{MemoryType::DeviceLocal};
    UniqueBuffer buffer;
};

struct StreamBuffer : public Buffer {
    explicit StreamBuffer(const Vulkan::Instance& instance, Vulkan::Scheduler& scheduler,
                          MemoryType mem_type, u64 size_bytes);

    /// Reserves a region of memory from the stream buffer. Must be followed by Commit().
    std::pair<u8*, u64> Map(u64 size, u64 alignment = 0, bool allow_wait = true);

    /// Ensures that reserved bytes of memory are available to the GPU.
    void Commit();

    /// Reserves and commits a region in one step.
    std::optional<u64> Reserve(u64 size, u64 alignment = 0, bool allow_wait = true);

    /// Tick of the most recent commit into this buffer, 0 if never used.
    [[nodiscard]] u64 LastTick() const noexcept {
        return last_tick;
    }

    /// B4S: this ring's use goes into MemStats::stream_* (the buffer cache's stream buffer).
    bool count_stats = false;

    /// Maps and commits a memory region with user provided data
    u64 Copy(auto src, size_t size, size_t alignment = 0) {
        const auto [data, offset] = Map(size, alignment);
        ASSERT_MSG(data, "Failed to copy {:#x} bytes", size);
        std::memcpy(data, reinterpret_cast<const void*>(src), size);
        Commit();
        return offset;
    }

private:
    struct Watch {
        u64 tick{};
        u64 upper_bound{};
    };

    /// Aligns, wraps if needed and waits for the GPU. On success mapped_size is set and the
    /// region starts at offset.
    bool PrepareMap(u64 size, u64 alignment, bool allow_wait);

    /// Advances offset past the mapped region and records the current tick for it.
    void AdvanceAndWatch();

    /// Increases the amount of watches available.
    void ReserveWatches(std::vector<Watch>& watches, std::size_t grow_size);

    /// Waits pending watches until requested upper bound.
    bool WaitPendingOperations(u64 requested_upper_bound, bool allow_wait);

private:
    Vulkan::Scheduler& scheduler;
    vk::DeviceSize non_coherent_atom_size{};
    u64 offset{};
    u64 mapped_size{};
    u64 last_tick{};
    std::vector<Watch> current_watches;
    std::size_t current_watch_cursor{};
    std::optional<size_t> invalidation_mark;
    std::vector<Watch> previous_watches;
    std::size_t wait_cursor{};
    u64 wait_bound{};
};

} // namespace VideoCore
