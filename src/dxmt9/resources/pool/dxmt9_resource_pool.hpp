#pragma once

#include <algorithm>

#include "metal_base/generated/dxmt9_state_tables.generated.hpp"
#include <unordered_map>

// Resource pool — per-backend storage for buffer/texture/surface records
// keyed by opaque Handle. Lifted out of backend_metal.mm so the pool has a
// named home matching dxmt's per-resource-type managers.
//
// Concurrency contract:
//
//  * **Mutating ops** (`createBuffer`/`createTexture`/`createSurface`,
//    `destroy*`, `reclaim*`) normally require `CommandQueue::mutex_`. Three
//    named families are exceptions, each because the state it reaches is
//    serialized by something narrower than the queue mutex. The exceptions
//    are exhaustive: nothing else may touch Pool outside
//    `CommandQueue::mutex_`.
//
//    (1) THE ARENA-STAMP EXCEPTION — `mark*`. Every `mark*Use` /
//    `mark*Resources` entry point bottoms out in an `arena.update()` on the
//    record's own slot and touches no other Pool or queue state, so
//    HandleArena's own mutex is sufficient to serialize it. A caller may
//    therefore stamp retained objects with a seqId while holding no queue
//    lock.
//
//    Three production callers use it (`src/dxmt9/metal/dxmt9_command_queue.mm`):
//      - strict arena publication, which pins the ticket/source transaction,
//        releases the queue scheduling lock, and stamps with that ticket's
//        exact seqId;
//      - the producer's commit-time bulk mark
//        (`markChunkResources` / `markChunkResourcesAndCaptureBufferBindings`,
//        design T2a);
//      - final-storage publication, which marks the completed slot contents
//        through the same exact sequence ticket before publication.
//
//    A caller that stamps outside the queue mutex owes TWO obligations, both
//    model-checked in `formal/tla/ProducerMarkReclaim.tla` with a
//    purpose-built counterexample configuration each:
//      1. PIN ORDERING — every record it stamps must be held by a reference
//         the caller owns for the whole stamping window, so `destroyPending`
//         cannot be set for it and `gcArena` cannot reach it.
//         (`PinDiscipline = "Removed"`.)
//      2. RE-STAMP — the seq ticket is an acquire load of `nextSeqId_`, which
//         a concurrent publish may raise before the stamped records reach the
//         slot. The caller must re-read the ticket once it holds
//         `CommandQueue::mutex_` (which freezes it) and re-stamp if it moved,
//         before the mutex-protected step the stamps have to cover.
//         (`RestampDiscipline = "Removed"`.)
//
//    (2) THE COMMIT-TIME CAPTURE — `captureChunkBufferBindings` (design T2b).
//    Until 2026-08-21 clause (1) ended with the carve-out "this exception
//    does not permit capture ... outside `CommandQueue::mutex_`". That is no
//    longer the contract, and the narrower truth that replaces it is: the
//    capture may run outside the queue mutex, and owes obligation 1 above and
//    NOT obligation 2.
//      - It owes PIN ORDERING for the same reason the stamps do, and for the
//        same records: the chunk names them, so the PE retainer holds a unix
//        reference on each for the whole of `commit_chunk`. That is the entire
//        existence argument. TLA+ obligation `NoCaptureAfterFree`,
//        counterexample `ProducerMarkReclaim.capture.counterexample.cfg`.
//      - It owes NO RE-STAMP because it copies producer-written VALUES, not a
//        seq: nothing it reads derives from the ticket, so no concurrent
//        publish can make the snapshot stale. What it does owe instead is
//        ORDER — the same commit's stamps must already have run
//        (`StampsPrecedeCapture`), because a too-low stamp is repairable by a
//        monotone re-stamp and an early capture is not repairable at all.
//      - Its read-set is arena-protected (the per-field split is on
//        `BufferRecord` below), which is why no ordering against the
//        replay worker or the encode thread is required. The arena's shared
//        lock keeps this read-set synchronized with record mutation.
//      - A concurrent worker-driven reclaim of some OTHER record is safe on
//        the arena's own terms, not the queue mutex's: each probe holds
//        HandleArena's shared lock, `gcArena` takes its unique lock, and slot
//        storage is a pointer-stable paged lock-free array (R-VERIF-3.4, below).
//
//    (3) THE MAP FAST PATH — `mapWaitSeqId` + `finalizeBufferMap` when
//    `mapWaitSeqId` returned 0 (design T2c). Also outside the queue mutex.
//    `mapWaitSeqId` reads the arena-protected flavor flags and
//    `lastUsedSeqId`, all under the arena's shared lock —
//    `CommandQueue::mutex_` has not protected that watermark since T2a' moved
//    both mark paths onto exception (1), so the read's race profile is
//    unchanged by moving it out. `finalizeBufferMap` mutates only
//    arena-protected ring state inside one `arena.update()`, and takes the
//    GPU watermark as a value from `CommandQueue::completedSeqId_`'s acquire
//    load (`owner-published`; TLA+ `MapFastRead` / `MapReadSound`). The SLOW
//    path — visibility wait, force-commit — keeps the queue mutex, because it
//    reads `lastCommittedSeqId_` and drives `commitCurrentChunk` /
//    `waitForSequence`, which are `queue-shared`.
//
//    One consequence of (3) worth spelling out, because the queue mutex used
//    to hide it: `finalizeBufferMap`'s `rotateBufferBacking` can now run
//    concurrently with the replay worker's `snapshotBufferBinding` loop in
//    `CommandQueue::submitDrawRun`, which reads the LIVE ring under the queue
//    mutex. That is safe for two reasons, NEITHER of which was the queue
//    mutex:
//      - Per-record atomicity is the arena's: the rotate holds
//        `bufferArena_.update`'s unique lock and each snapshot probe holds
//        `inspect`'s shared lock, so no probe can see a half-rotated record.
//        Cross-BUFFER atomicity of the worker's loop is genuinely given up,
//        and is not needed: each stream's binding is correct as of the
//        instant it was read, and no consumer requires two streams to have
//        been read at one instant.
//      - A rotate can never hand out a backing an in-flight replay still
//        uses, and the guard for that is NOT `lastUsedSeqId` — the worker may
//        not have stamped it yet, and `submitDrawRun` already unlocks between
//        its snapshot and its mark. It is the monotonic
//        `BufferRenameRingEntry::lastReplaySeq` compared against
//        `Pool::replayCompletedWaterline()`, stamped under commit-time capture
//        with a `ReplayTokenGuard` held until `splitForCompletion()` (right
//        after `markBufferSnapshotUsesBatch`); `rotateBufferBacking`'s idle
//        test reads `replayResident(replayCompletedWaterline)` inside the same
//        `arena.update()`. Zero heap allocations and zero refcount traffic.
//    A change that releases the replay token before `markBufferSnapshotUsesBatch`
//    or skips `lastReplaySeq` checks breaks `ReplayWaterlineAndNoSharedPtr.tla`.
//
//  * **Lookup ops** (`findBuffer`/`findTexture`/`findSurface`) may be
//    called without the queue mutex. HandleArena's `find()` and `findCached()`
//    are wait-free lock-free via atomic page pointers + acquire/release
//    generation-tagged slot metadata, so encoder-side lookups never contend
//    with PE-thread insert/reclaim even though `encodeChunk` runs with
//    `CommandQueue::mutex_` released.
//
//  * **Pointer stability**: a record pointer returned by `find*()`
//    stays valid for the entire lifetime of a single `encodeChunk`
//    even if a PE-thread `createBuffer`/`createTexture` runs in
//    parallel. Two reasons:
//      - `HandleArena::pages_` allocates fixed-size heap pages whose element
//        addresses never relocate for the lifetime of the arena, and new slots
//        are published release-after-init via atomic `Slot::tag`.
//      - The TLA+ `NoUseAfterFree` invariant guarantees a record is
//        not released into the free list while its `lastUsedSeqId`
//        is ahead of the GPU-completed watermark; chunk N's encoder
//        holds the marking that pins every record it consumes.
//
//  * **Buffer rename mutation + capture transaction** are arena-protected:
//    mutation uses the buffer arena's unique lock and commit-time capture
//    keeps its shared lock across the read. The binding identity published to
//    replay is the immutable snapshot. `HandleArena::find` protects handle
//    resolution only; its returned pointer-stable live view is not covered by
//    this lock claim and retains separate ordering/lifetime obligations.

#include "dxmt9/core.hpp"
#include "dxmt9/thread_safety.hpp"
#include "resources/policy/dxmt9_buffer_rename_ring.hpp"
#include "resources/policy/dxmt9_buffer_use_batch.hpp"
#include "resources/policy/dxmt9_buffer_upload_types.hpp"
#include "resources/heap/dxmt9_heap_manager.hpp"
#include "resources/policy/dxmt9_managed_mutation_lease.hpp"
#include "resources/policy/dxmt9_mark_reclaim_predicates.hpp"
#include "resources/policy/dxmt9_readback_staging_pool.hpp"
#include "resources/policy/dxmt9_replay_waterline.hpp"
#include "resources/heap/dxmt9_residency_set.hpp"
#include "resources/policy/dxmt9_resource_lifetime.hpp"
#include "perf/dxmt9_upload_arena_lock_diag.hpp"
#include "metal_base/dxmt9_objc_handle.hpp"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <span>
#include <type_traits>
#include <unordered_set>
#include <utility>
#include <vector>

namespace dxmt9 {

class CommandQueue;

// Same-process D3D9Ex shared-resource backing. These records retain the
// concrete Metal allocations while each importing device receives its own
// pool handle. Cross-process handle transport is intentionally kept out of
// this layer; the PE/provider bridge owns the public opaque-handle policy.
struct SharedBufferBacking {
  metal_base::MtlBufferHandle buffer;
  void* contents = nullptr;
};

struct SharedTextureBacking {
  metal_base::MtlTextureHandle texture;
  metal_base::MtlTextureHandle shaderReadTexture;
  metal_base::MtlTextureHandle srgbShaderReadTexture;
  std::uint32_t ioSurfaceId = 0u;
  std::uint8_t suppressedReadSwizzle = 0u;
  bool needsStagingBlit = false;
};

struct SharedSurfaceBacking {
  metal_base::MtlTextureHandle texture;
  metal_base::MtlTextureHandle srgbTexture;
  metal_base::MtlTextureHandle resolveTexture;
  metal_base::MtlTextureHandle srgbResolveTexture;
};

}  // namespace dxmt9

namespace dxmt9::resources {

using u8 = std::uint8_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;

inline u32 fullTextureMipLevelCount(u32 width, u32 height, u32 depth) noexcept {
  u32 dimension = std::max({std::max(1u, width), std::max(1u, height), std::max(1u, depth)});
  u32 levels = 1u;
  while (dimension > 1u) {
    dimension >>= 1u;
    ++levels;
  }
  return levels;
}

// Model-code binding for the D3D9 AUTOGEN split: TextureDesc::levels is the
// public topology, while this value sizes the hidden Metal pyramid.
// Formats that report D3DOK_NOAUTOGEN (compressed, depth, A8, 32-bit float)
// keep a single physical mip level instead of failing creation (A37).
inline u32 physicalTextureMipLevelCount(const core::TextureDesc& desc,
                                        const core::BackendLimits& limits = {}) noexcept {
  return (desc.usage & core::UsageAutoGenMipmap) != 0u &&
                 core::formatSupportsUsage(desc.format, core::UsageAutoGenMipmap, limits)
             ? fullTextureMipLevelCount(desc.width, desc.height, desc.depth)
             : std::max(1u, desc.levels);
}

enum class CapturedBufferSnapshotStatus : u8 {
  NotRequired,
  Valid,
  Invalid,
};

// R-BACK-5.8 / 5.11 — per-buffer-handle backing-version entry. DYNAMIC +
// DEFAULT buffers rotate these Shared allocations on D3DLOCK_DISCARD;
// MANAGED buffers rotate them on writable unlock/upload. Draw submissions
// snapshot the concrete Metal buffer backing so already-recorded work does
// not observe a later rotation of the same logical BufferHandle.
// Movable atomic sequence watermark so per-chunk mark*UsesBatch can stamp
// monotonically under a shared_lock (eliminating exclusive unique_lock
// contention against ingress captureChunkBufferBindings). Moves only happen
// under the arena unique_lock during insert or vector growth.
struct AtomicSeqWatermark {
  mutable std::atomic<u64> value{0};

  AtomicSeqWatermark() noexcept = default;
  explicit AtomicSeqWatermark(u64 v) noexcept : value(v) {}
  AtomicSeqWatermark(const AtomicSeqWatermark& other) noexcept
      : value(other.value.load(std::memory_order_relaxed)) {}
  AtomicSeqWatermark(AtomicSeqWatermark&& other) noexcept
      : value(other.value.load(std::memory_order_relaxed)) {}
  AtomicSeqWatermark& operator=(const AtomicSeqWatermark& other) noexcept {
    value.store(other.value.load(std::memory_order_relaxed), std::memory_order_relaxed);
    return *this;
  }
  AtomicSeqWatermark& operator=(AtomicSeqWatermark&& other) noexcept {
    value.store(other.value.load(std::memory_order_relaxed), std::memory_order_relaxed);
    return *this;
  }
  AtomicSeqWatermark& operator=(u64 v) noexcept {
    value.store(v, std::memory_order_release);
    return *this;
  }
  operator u64() const noexcept { return value.load(std::memory_order_acquire); }
  u64 load() const noexcept { return value.load(std::memory_order_acquire); }
  u64 stampUpper(u64 seqId) const noexcept {
    u64 cur = value.load(std::memory_order_relaxed);
    while (seqId > cur && !value.compare_exchange_weak(cur, seqId, std::memory_order_acq_rel,
                                                       std::memory_order_relaxed)) {
    }
    return cur > seqId ? cur : seqId;
  }
};

struct AtomicAspectMask {
  std::atomic<u8> value{0};
  AtomicAspectMask() noexcept = default;
  explicit AtomicAspectMask(u8 v) noexcept : value(v) {}
  AtomicAspectMask(const AtomicAspectMask& other) noexcept
      : value(other.value.load(std::memory_order_relaxed)) {}
  AtomicAspectMask(AtomicAspectMask&& other) noexcept
      : value(other.value.load(std::memory_order_relaxed)) {}
  AtomicAspectMask& operator=(const AtomicAspectMask& other) noexcept {
    value.store(other.value.load(std::memory_order_relaxed), std::memory_order_relaxed);
    return *this;
  }
  AtomicAspectMask& operator=(AtomicAspectMask&& other) noexcept {
    value.store(other.value.load(std::memory_order_relaxed), std::memory_order_relaxed);
    return *this;
  }
  AtomicAspectMask& operator=(u8 v) noexcept {
    value.store(v, std::memory_order_release);
    return *this;
  }
  operator u8() const noexcept { return value.load(std::memory_order_acquire); }
  u8 load() const noexcept { return value.load(std::memory_order_acquire); }
  void store(u8 v) noexcept { value.store(v, std::memory_order_release); }
  void update(u8 clearBits, u8 setBits) noexcept {
    u8 cur = value.load(std::memory_order_relaxed);
    for (;;) {
      const u8 next = static_cast<u8>(((cur & ~clearBits) | setBits) & 0xFu);
      if (next == cur || value.compare_exchange_weak(cur, next, std::memory_order_acq_rel,
                                                     std::memory_order_relaxed)) {
        return;
      }
    }
  }
};

struct BufferRenameRingEntry {
  metal_base::MtlBufferHandle buffer;
  void* contents = nullptr;  // shared-mode CPU pointer (already includes subOffset)
  u64 gpuAddress = 0;        // base MTLBuffer GPU address
  u64 subOffset = 0;         // byte offset inside `buffer` (non-zero for packed single-page slabs)
  u64 allocatedBytes = 0;    // byte span owned by this slot (>= desc.size)
  bool isHeapBacked = false;
  metal_base::MtlHeapRef heap{};
  AtomicSeqWatermark lastUsedSeqId{0};
  // Highest monotonic ReplayWaterlineTracker admission token that captured or
  // targeted this concrete backing. Resident iff `lastReplaySeq > completedWaterline`.
  AtomicSeqWatermark lastReplaySeq{0};

  bool replayResident(u64 replayCompletedWaterline) const noexcept {
    return lastReplaySeq.load() > replayCompletedWaterline;
  }
};

// Monotonic atomic revision counter movable like a plain u64 so `BufferRecord`
// remains movable while allowing lock-minimal `NOOVERWRITE` updates under
// `HandleArena`'s shared lock without exclusive lock contention.
struct AtomicRevision {
  std::atomic<u64> value{1u};

  AtomicRevision() noexcept = default;
  explicit AtomicRevision(u64 v) noexcept : value(v) {}
  AtomicRevision(const AtomicRevision& o) noexcept
      : value(o.value.load(std::memory_order_relaxed)) {}
  AtomicRevision& operator=(const AtomicRevision& o) noexcept {
    value.store(o.value.load(std::memory_order_relaxed), std::memory_order_relaxed);
    return *this;
  }
  AtomicRevision(AtomicRevision&& o) noexcept : value(o.value.load(std::memory_order_relaxed)) {}
  AtomicRevision& operator=(AtomicRevision&& o) noexcept {
    value.store(o.value.load(std::memory_order_relaxed), std::memory_order_relaxed);
    return *this;
  }
  u64 load() const noexcept { return value.load(std::memory_order_acquire); }
  operator u64() const noexcept { return load(); }
  u64 operator++() noexcept { return value.fetch_add(1u, std::memory_order_acq_rel) + 1u; }
};

struct BufferRecord {
  // R-BACK-43.4 — the fields `Pool::captureChunkBufferBinding` reads
  // (`desc.size`, `buffer`, `contents`, `contentRevision`,
  // `renameActiveIndex`, `renameRing[].lastReplaySeq`, and the
  // `isDynamicRename` / `isManagedVersioned` flavor flags) form the chunk
  // buffer-binding CAPTURE READ-SET. Mutation and commit-time capture are
  // serialized by the buffer HandleArena's unique/shared lock. Capture copies
  // the values into the immutable `ChunkBufferBindingSnapshot`; compatibility
  // and diagnostic raw views returned by `findBuffer` are outside this lock
  // claim. Sequence watermarks are stamped through the arena update path.
  core::BufferDesc desc{};
  metal_base::MtlBufferHandle buffer;
  void* contents = nullptr;  // CPU-mapped pointer (shared mode only)
  u64 gpuAddress = 0;
  u64 bufferSubOffset = 0;
  std::vector<u8> shadow;
  bool destroyPending = false;
  AtomicSeqWatermark lastUsedSeqId{0};
  AtomicSeqWatermark lastReplaySeq{0};
  // Content revision invalidates derived immutable buffers, such as
  // cached reordered index buffers, without freeing in-flight entries.
  AtomicRevision contentRevision{1u};
  // R-BACK-14.* — heap-backed allocation tracking. When `isHeapBacked`
  // is true, `heap` is a non-owning view of the MTLHeap that owns this
  // buffer; the MtlBufferHandle above still owns the suballocation. On
  // record reclaim, Pool calls heapManager.releaseHeapMember(heap,
  // lastUsedSeqId) before dropping the reference so retire bookkeeping
  // sees the final use.
  bool isHeapBacked = false;
  metal_base::MtlHeapRef heap{};
  // R-BACK-5.8 / 5.11 — Shared-buffer backing-version state.
  // `isDynamicRename` selects DEFAULT+DYNAMIC DISCARD rotation;
  // `isManagedVersioned` selects MANAGED writable-unlock rotation.
  // `renameRing` always carries at least the create-time allocation for
  // either policy, and `renameActiveIndex` points at the entry mirrored into
  // `buffer` / `contents`. Runtime rotation is safe only when draw bindings
  // snapshot concrete ring entries.
  //
  // R-BACK-43.4 — the ring SHAPE (`renameActiveIndex`, ring membership, and
  // the `buffer`/`contents` mirror above) is mutated through the buffer
  // HandleArena lock and captured through `inspect`. The worker/encode binding
  // path consumes the immutable commit-time `ChunkBufferBindingSnapshot`;
  // raw `findBuffer` views do not inherit the lookup lock. Backing sequence
  // watermarks and replay residency retain their independent obligations.
  bool isDynamicRename = false;
  bool isManagedVersioned = false;
  u32 renameActiveIndex = 0;
  // Number of leading renameRing slots [0..directRingSlabCount) exclusively
  // managed by the PE direct-mapped dynamic buffer ring protocol (never TTL trimmed).
  u32 directRingSlabCount = 0;
  bool directRingPackedPage = false;
  // Reference-counted in-flight counter and bounded FIFO payload overlay for
  // ordered GPU partial-patch blits into `active` on a large D3DPOOL_MANAGED
  // buffer (lazily populated only if the partial-patch path is taken).
  std::shared_ptr<std::atomic<u32>> pendingGpuPatchCounter;
  ManagedPendingPatchOverlay pendingPatchOverlay{};
  std::vector<BufferRenameRingEntry> renameRing;

  bool hasVersionedBacking() const noexcept { return isDynamicRename || isManagedVersioned; }
};

struct TextureDirtyBox {
  u32 left = 0u;
  u32 top = 0u;
  u32 front = 0u;
  u32 right = 0u;
  u32 bottom = 0u;
  u32 back = 0u;
  bool dirty = false;
};

struct TextureDirtySubresource {
  std::vector<TextureDirtyBox> boxes{};
  [[nodiscard]] bool dirty() const noexcept { return !boxes.empty(); }
  void clear() noexcept { boxes.clear(); }
};

struct TextureDirtySnapshot {
  bool allDirty = false;
  u32 slices = 0u;
  u32 levels = 0u;
  std::vector<TextureDirtySubresource> subresources{};
};

struct TextureDirtyTracker {
  static constexpr std::size_t kMaxSubresourceDirtyBoxes = 16u;

  mutable std::mutex mutex{};
  bool allDirty = true;
  u32 slices = 1u;
  u32 levels = 1u;
  std::vector<TextureDirtySubresource> subresources{};

  void markLocked(u32 slice, u32 level, u32 mipW, u32 mipH, u32 mipD, bool hasBox, u32 left,
                  u32 top, u32 front, u32 right, u32 bottom, u32 back) noexcept {
    if (allDirty) return;
    if (slice >= slices || level >= levels) return;
    const std::size_t idx = static_cast<std::size_t>(slice) * levels + level;
    if (idx >= subresources.size()) return;
    const u32 l = hasBox ? std::min(left, mipW) : 0u;
    const u32 t = hasBox ? std::min(top, mipH) : 0u;
    const u32 f = hasBox ? std::min(front, mipD) : 0u;
    const u32 r = hasBox ? std::min(std::max(l, right), mipW) : mipW;
    const u32 bt = hasBox ? std::min(std::max(t, bottom), mipH) : mipH;
    const u32 bk = hasBox ? std::min(std::max(f, back), mipD) : mipD;
    if (r <= l || bt <= t || bk <= f) return;
    auto& boxes = subresources[idx].boxes;
    for (const auto& b : boxes) {
      if (b.left <= l && b.top <= t && b.front <= f && b.right >= r && b.bottom >= bt &&
          b.back >= bk) {
        return;
      }
    }
    try {
      std::erase_if(boxes, [&](const TextureDirtyBox& b) noexcept {
        return l <= b.left && t <= b.top && f <= b.front && r >= b.right && bt >= b.bottom &&
               bk >= b.back;
      });
      if (boxes.size() < kMaxSubresourceDirtyBoxes) {
        boxes.push_back({l, t, f, r, bt, bk, true});
        return;
      }
    } catch (...) {
      // Fall through to single bounding box collapse below without losing dirtiness.
    }
    if (boxes.empty()) {
      allDirty = true;
      return;
    }
    TextureDirtyBox merged{l, t, f, r, bt, bk, true};
    for (const auto& b : boxes) {
      merged.left = std::min(merged.left, b.left);
      merged.top = std::min(merged.top, b.top);
      merged.front = std::min(merged.front, b.front);
      merged.right = std::max(merged.right, b.right);
      merged.bottom = std::max(merged.bottom, b.bottom);
      merged.back = std::max(merged.back, b.back);
    }
    boxes.assign(1u, merged);
  }

  void mark(u32 slice, u32 level, u32 mipW, u32 mipH, u32 mipD, bool hasBox, u32 left, u32 top,
            u32 front, u32 right, u32 bottom, u32 back) noexcept {
    std::lock_guard lock(mutex);
    markLocked(slice, level, mipW, mipH, mipD, hasBox, left, top, front, right, bottom, back);
  }
};

struct TextureRecord {
  core::TextureDesc desc{};
  // D3D9 AUTOGEN textures expose only level 0 through GetLevelCount /
  // GetSurfaceLevel, while the backend owns a complete hidden mip pyramid.
  // Keep that physical allocation fact out of TextureDesc: desc.levels is the
  // public subresource topology and is intentionally 1 for AUTOGEN.
  u32 physicalMipLevels = 1;
  u32 ioSurfaceId = 0;
  u32 sharedMachPort = 0;
  metal_base::MtlTextureHandle texture;
  // Some D3D9 formats store compact Metal R/RG data but sample with expanded
  // channels (luminance replication, float missing channels as one, XRGB alpha
  // as one). `shaderReadTexture` is an optional swizzled view used only for
  // shader binding; uploads, copies, and surface aliases keep using the storage
  // texture above.
  metal_base::MtlTextureHandle shaderReadTexture;
  metal_base::MtlTextureHandle srgbShaderReadTexture;
  // R-BACK-5.7: storage-mode classification recorded at create time and
  // never updated. `needsStagingBlit` is true when CPU-side
  // `replaceRegion` cannot write directly (Private backing).
  bool needsStagingBlit = false;
  bool destroyPending = false;
  AtomicSeqWatermark lastUsedSeqId{0};
  // R-BACK-14.* — heap-backed allocation tracking; same shape as
  // BufferRecord. `isHeapBacked` drives the encoder's useHeap dedup
  // path (collapses N useResource calls into a single useHeap per
  // owning MTLHeap).
  bool isHeapBacked = false;
  // Precomputed DirectWire texture shape byte (bits: 0=bound, 1..3=TextureType,
  // 4=shadowDepth, 5=halfSafe, 6=depth, 7=fetch4). Immutable after create.
  std::uint8_t directShape = 0u;
  // Suppressed shader-read swizzle mode when PixelFormatView is omitted on a
  // render target (0=none, 1=X8(.a=1), 2=R16F/R32F(.gba=1), 3=G16R16F/G32R32F(.ba=1)).
  std::uint8_t suppressedReadSwizzle = 0u;
  metal_base::MtlHeapRef heap{};
  u64 gpuResourceId = 0u;
  u64 shaderReadGpuResourceId = 0u;
  u64 srgbShaderReadGpuResourceId = 0u;
  std::shared_ptr<struct DepthAliasBacking> depthAliasBacking;
  std::shared_ptr<TextureDirtyTracker> dirtyTracker;
  u64 depthAliasGroupId = 0u;
};

constexpr std::uint8_t computeDirectTextureShape(core::TextureType type,
                                                 core::Format format) noexcept {
  using core::Format;
  const bool rawDepth = format == Format::INTZ || format == Format::DF16 || format == Format::DF24;
  const bool depth = convert::generated::lookupFormatHasDepthAspect(format);
  const bool shadowDepth = depth && !rawDepth;
  const bool fetch4 = rawDepth || format == Format::R16F || format == Format::R32F ||
                      format == Format::A8 || format == Format::L8 || format == Format::L16;
  const bool halfSafe =
      !depth &&
      (format == Format::A8R8G8B8 || format == Format::X8R8G8B8 || format == Format::A8B8G8R8 ||
       format == Format::X8B8G8R8 || format == Format::R5G6B5 || format == Format::X1R5G5B5 ||
       format == Format::A1R5G5B5 || format == Format::A4R4G4B4 || format == Format::X4R4G4B4 ||
       format == Format::A8 || format == Format::L8 || format == Format::A8L8 ||
       format == Format::A4L4 || format == Format::DXT1 || format == Format::DXT2 ||
       format == Format::DXT3 || format == Format::DXT4 || format == Format::DXT5 ||
       format == Format::A16B16G16R16F || format == Format::G16R16F || format == Format::R16F ||
       format == Format::V8U8 || format == Format::Q8W8V8U8 || format == Format::ATI1 ||
       format == Format::ATI2);
  return static_cast<std::uint8_t>(1u | (static_cast<std::uint8_t>(type) << 1u) |
                                   (shadowDepth ? 0x10u : 0u) | (halfSafe ? 0x20u : 0u) |
                                   (depth ? 0x40u : 0u) | (fetch4 ? 0x80u : 0u));
}

inline metal_base::MtlTextureRef textureForShaderRead(const TextureRecord& record,
                                                      bool srgb = false) noexcept {
  if (srgb && record.srgbShaderReadTexture) {
    return metal_base::MtlTextureRef{record.srgbShaderReadTexture.handle};
  }
  return record.shaderReadTexture ? metal_base::MtlTextureRef{record.shaderReadTexture.handle}
                                  : metal_base::MtlTextureRef{record.texture.handle};
}

inline u64 textureGpuResourceIdForShaderRead(const TextureRecord& record,
                                             bool srgb = false) noexcept {
  if (srgb && record.srgbShaderReadTexture) {
    return record.srgbShaderReadGpuResourceId;
  }
  return record.shaderReadTexture ? record.shaderReadGpuResourceId : record.gpuResourceId;
}

struct SurfaceRecord {
  core::SurfaceDesc desc{};
  metal_base::MtlTextureHandle texture;
  metal_base::MtlTextureHandle srgbTexture;
  metal_base::MtlTextureHandle resolveTexture;
  metal_base::MtlTextureHandle srgbResolveTexture;
  // Auxiliary plane textures for planar YUV offscreen plain surfaces:
  //   YV12: texture=Y(R8Unorm), planeTexture1=V(R8Unorm), planeTexture2=U(R8Unorm)
  //   NV12: texture=Y(R8Unorm), planeTexture1=UV(RG8Unorm), planeTexture2=unused
  metal_base::MtlTextureHandle planeTexture1;
  metal_base::MtlTextureHandle planeTexture2;
  core::TextureHandle aliasTexture{};
  u32 level = 0;
  u32 slice = 0;
  // Parent texture coordinates for barrier subresource masking when `texture`
  // is a 1-mip/1-slice view (`level`/`slice` stay 0 for copyFromTexture:).
  u32 parentLevel = 0;
  u32 parentSlice = 0;
  bool destroyPending = false;
  bool isMemoryless = false;
  std::shared_ptr<struct DepthAliasBacking> depthAliasBacking;
  u64 depthAliasGroupId = 0u;
  AtomicAspectMask undefinedAspectMask{0u};
  AtomicSeqWatermark lastUsedSeqId{0};
};

struct DepthAliasBacking {
  metal_base::MtlTextureHandle texture;
  u64 aliasGroupId = 0u;
};

struct DepthAliasKey {
  u32 width = 0u;
  u32 height = 0u;
  u8 bucket = 0u;
  bool operator==(const DepthAliasKey&) const = default;
};

struct DepthAliasKeyHash {
  std::size_t operator()(const DepthAliasKey& k) const noexcept {
    std::size_t h = static_cast<std::size_t>(k.width);
    h = h * 1315423911u ^ static_cast<std::size_t>(k.height);
    h = h * 1315423911u ^ static_cast<std::size_t>(k.bucket);
    return h;
  }
};

namespace detail {

enum class ResourceHandleKind : u64 {
  Buffer = 1,
  Texture = 2,
  Surface = 3,
};

template <typename Record>
struct HandleEncodeCache {
  struct Entry {
    u64 handle = 0;
    Record* record = nullptr;
    u32 gen = 0;
  };
  static constexpr std::size_t kCapacity = 256u;
  const void* ownerArena = nullptr;
  u64 observedEpoch = 0;
  u32 cacheGen = 1;
  std::array<Entry, kCapacity> entries{};

  static constexpr std::size_t slotIndex(u64 handleValue) noexcept {
    return static_cast<std::size_t>(handleValue) & (kCapacity - 1u);
  }

  void invalidate() noexcept {
    ++cacheGen;
    if (cacheGen == 0u) {
      entries.fill({});
      cacheGen = 1u;
    }
  }
};

// Slot-reuse + per-slot 24-bit generation handle arena. The ABA-safety
// invariants of this pattern (a stale handle whose slot has been
// re-occupied resolves to nullptr rather than aliasing onto the new
// record) are formally proven in
// formal/tla/PresentIdAba.tla — StaleResolvesNull,
// NoCrossSlotAlias, GenerationMonotone, EventualReclaim. The spec
// documents the boundedness assumption that the 24-bit generation
// counter never wraps during the lifetime of any outstanding handle.
template <typename Record, ResourceHandleKind Kind>
class HandleArena {
public:
  using RecordType = Record;

  HandleArena() = default;

  const std::shared_mutex& lockCapability() const DXMT9_THREAD_ATTRIBUTE(lock_returned(mutex_)) {
    return mutex_;
  }
  HandleArena(const HandleArena&) = delete;
  HandleArena& operator=(const HandleArena&) = delete;
  ~HandleArena() {
    for (auto& pageAtom : pages_) {
      std::unique_ptr<Page> page(pageAtom.exchange(nullptr, std::memory_order_acq_rel));
    }
  }

  core::Handle insert(Record&& record) {
    std::lock_guard lock(mutex_);
    EpochWriteGuard epochGuard(structureEpoch_);
    u32 index = 0;
    if (!freeList_.empty()) {
      index = freeList_.back();
      freeList_.pop_back();
    } else {
      const u32 curAllocated = allocatedSlots_.load(std::memory_order_relaxed);
      if (curAllocated >= kMaxTotalSlots) {
        return {};
      }
      const u32 pageIdx = curAllocated >> kPageShift;
      if (pages_[pageIdx].load(std::memory_order_relaxed) == nullptr) {
        pages_[pageIdx].store(std::make_unique<Page>().release(), std::memory_order_release);
      }
      index = curAllocated;
      allocatedSlots_.store(curAllocated + 1u, std::memory_order_release);
    }

    auto& slot = slotAtUnlocked(index);
    if (slot.generation == 0) {
      slot.generation = 1;
    }
    slot.record.emplace(std::move(record));
    // Release-publish live tag AFTER constructing slot.record so wait-free
    // readers observing `tag == (gen << 1) | 1` always see a valid Record.
    slot.tag.store((static_cast<u64>(slot.generation) << 1u) | 1ull, std::memory_order_release);
    return core::Handle{encode(index, slot.generation)};
  }

  // Wait-free lock-free lookup over pointer-stable 256-slot pages.
  // Eliminates shared_mutex acquisition on hot resource resolution.
  Record* find(u64 handleValue) noexcept {
    const auto decoded = decode(handleValue);
    if (!decoded) {
      return nullptr;
    }
    const u32 pageIdx = decoded->index >> kPageShift;
    if (pageIdx >= kMaxPages) {
      return nullptr;
    }
    Page* page = pages_[pageIdx].load(std::memory_order_acquire);
    if (!page) {
      return nullptr;
    }
    Slot& slot = page->slots[decoded->index & kPageMask];
    const u64 expectedTag = (static_cast<u64>(decoded->generation) << 1u) | 1ull;
    if (slot.tag.load(std::memory_order_acquire) != expectedTag) {
      return nullptr;
    }
    Record* rec = &*slot.record;
    if (slot.tag.load(std::memory_order_acquire) != expectedTag) {
      return nullptr;
    }
    return rec;
  }

  const Record* find(u64 handleValue) const noexcept {
    return const_cast<HandleArena*>(this)->find(handleValue);
  }

  // Encode-thread fast path (verified in LockFreeHandleCache.tla). Both L0
  // hits AND misses resolve wait-free over pointer-stable pages with zero
  // shared_mutex acquisition; L0 cache refreshes only when structureEpoch_ is
  // stable and even.
  Record* findCached(u64 handleValue, HandleEncodeCache<Record>& cache) noexcept {
    if (!decode(handleValue)) {
      return nullptr;
    }
    const u64 e0 = structureEpoch_.load(std::memory_order_acquire);
    if (cache.ownerArena == this && (e0 & 1u) == 0u && e0 == cache.observedEpoch) {
      const auto& entry = cache.entries[HandleEncodeCache<Record>::slotIndex(handleValue)];
      if (entry.gen == cache.cacheGen && entry.handle == handleValue) {
        std::atomic_thread_fence(std::memory_order_acquire);
        if (structureEpoch_.load(std::memory_order_acquire) == e0) {
          return entry.record;
        }
      }
    }
    Record* rec = find(handleValue);
    const u64 e1 = structureEpoch_.load(std::memory_order_acquire);
    if ((e0 & 1u) == 0u && e0 == e1) {
      if (cache.ownerArena != this || e1 != cache.observedEpoch) {
        cache.invalidate();
        cache.ownerArena = this;
        cache.observedEpoch = e1;
      }
      if (rec) {
        auto& entry = cache.entries[HandleEncodeCache<Record>::slotIndex(handleValue)];
        entry.handle = handleValue;
        entry.record = rec;
        entry.gen = cache.cacheGen;
      }
    }
    return rec;
  }

  const Record* findCached(u64 handleValue, HandleEncodeCache<Record>& cache) const noexcept {
    return const_cast<HandleArena*>(this)->findCached(handleValue, cache);
  }

  u64 structureEpoch() const noexcept { return structureEpoch_.load(std::memory_order_acquire); }

  template <typename Fn>
  bool update(u64 handleValue, Fn&& fn) {
    return withExclusiveLock(UploadLockOperation::Update, [&]() DXMT9_REQUIRES(mutex_) {
      auto* record = findUnlocked(handleValue);
      if (!record) {
        return false;
      }
      fn(*record);
      return true;
    });
  }

  template <typename Fn>
  bool updateMetadata(u64 handleValue, Fn&& fn) {
    if (!decode(handleValue)) {
      return false;
    }
    return withExclusiveLockNoEpoch(UploadLockOperation::Update, [&]() DXMT9_REQUIRES(mutex_) {
      auto* record = findUnlocked(handleValue);
      if (!record) {
        return false;
      }
      fn(*record);
      return true;
    });
  }

  template <typename Fn>
  bool updateMetadataShared(u64 handleValue, Fn&& fn) {
    if (!decode(handleValue)) {
      return false;
    }
    return withSharedLock(UploadLockOperation::Update, [&]() DXMT9_REQUIRES_SHARED(mutex_) {
      auto* record = findUnlocked(handleValue);
      if (!record) {
        return false;
      }
      fn(*record);
      return true;
    });
  }

  template <typename Fn>
  std::size_t updateManyMetadataShared(std::span<const core::Handle> handles, Fn&& fn) {
    return withSharedLock(UploadLockOperation::UpdateMany, [&]() DXMT9_REQUIRES_SHARED(mutex_) {
      std::size_t updated = 0;
      for (const auto handle : handles) {
        auto* record = findUnlocked(handle.value);
        if (!record) {
          continue;
        }
        fn(*record);
        ++updated;
      }
      return updated;
    });
  }

  template <typename Item, typename Project, typename Fn>
  std::size_t updateManyMetadataShared(std::span<const Item> items, Project&& project, Fn&& fn) {
    return withSharedLock(UploadLockOperation::UpdateMany, [&]() DXMT9_REQUIRES_SHARED(mutex_) {
      std::size_t updated = 0;
      for (const auto& item : items) {
        const auto handleValue = project(item);
        auto* record = findUnlocked(handleValue);
        if (!record) {
          continue;
        }
        fn(*record, item);
        ++updated;
      }
      return updated;
    });
  }

  template <typename Fn>
  std::size_t updateManyMetadata(std::span<const core::Handle> handles, Fn&& fn) {
    return withExclusiveLockNoEpoch(UploadLockOperation::UpdateMany, [&]() DXMT9_REQUIRES(mutex_) {
      std::size_t updated = 0;
      for (const auto handle : handles) {
        auto* record = findUnlocked(handle.value);
        if (!record) {
          continue;
        }
        fn(*record);
        ++updated;
      }
      return updated;
    });
  }

  template <typename Item, typename Project, typename Fn>
  std::size_t updateManyMetadata(std::span<const Item> items, Project&& project, Fn&& fn) {
    return withExclusiveLockNoEpoch(UploadLockOperation::UpdateMany, [&]() DXMT9_REQUIRES(mutex_) {
      std::size_t updated = 0;
      for (const auto& item : items) {
        const auto handleValue = project(item);
        auto* record = findUnlocked(handleValue);
        if (!record) {
          continue;
        }
        fn(*record, item);
        ++updated;
      }
      return updated;
    });
  }

  template <typename Fn>
  std::size_t updateMany(std::span<const u64> handleValues, Fn&& fn) {
    return withExclusiveLock(UploadLockOperation::UpdateMany, [&]() DXMT9_REQUIRES(mutex_) {
      std::size_t updated = 0;
      for (const auto handleValue : handleValues) {
        auto* record = findUnlocked(handleValue);
        if (!record) {
          continue;
        }
        fn(*record);
        ++updated;
      }
      return updated;
    });
  }

  template <typename Fn>
  std::size_t updateMany(std::span<const core::Handle> handles, Fn&& fn) {
    return withExclusiveLock(UploadLockOperation::UpdateMany, [&]() DXMT9_REQUIRES(mutex_) {
      std::size_t updated = 0;
      for (const auto handle : handles) {
        auto* record = findUnlocked(handle.value);
        if (!record) {
          continue;
        }
        fn(*record);
        ++updated;
      }
      return updated;
    });
  }

  // Project each bounded input to a complete generation-qualified handle
  // while retaining one exclusive arena lock for the entire walk.  The item
  // itself is passed to the reducer so captured backing identity cannot escape
  // as a raw record pointer or be reconstructed from a slot index later.
  template <typename Item, typename Project, typename Fn>
  std::size_t updateMany(std::span<const Item> items, Project&& project, Fn&& fn) {
    return withExclusiveLock(UploadLockOperation::UpdateMany, [&]() DXMT9_REQUIRES(mutex_) {
      std::size_t updated = 0;
      for (const auto& item : items) {
        const auto handleValue = project(item);
        auto* record = findUnlocked(handleValue);
        if (!record) {
          continue;
        }
        fn(*record, item);
        ++updated;
      }
      return updated;
    });
  }

  template <typename Fn>
  bool runExclusiveBatch(UploadLockOperation op, Fn&& fn) {
    return withExclusiveLock(op, [&]() DXMT9_REQUIRES(mutex_) {
      return fn([this](u64 handleValue) -> Record* { return find(handleValue); });
    });
  }

  template <typename Fn>
  bool runSharedBatch(UploadLockOperation op, Fn&& fn) {
    return withSharedLock(op, [&]() DXMT9_REQUIRES_SHARED(mutex_) {
      return fn([this](u64 handleValue) -> Record* { return find(handleValue); });
    });
  }

  template <typename Fn>
  bool inspect(u64 handleValue, Fn&& fn) const {
    return withSharedLock(UploadLockOperation::Inspect, [&]() DXMT9_REQUIRES_SHARED(mutex_) {
      const auto* record = findUnlocked(handleValue);
      if (!record) {
        return false;
      }
      fn(*record);
      return true;
    });
  }

  // Cold two-phase inspection. Resolve every complete handle and validate all
  // members before the final synchronous visitor, retaining ONE shared lock
  // across both phases. Missing/stale records are passed as nullptr. Visitors
  // may not retain record pointers or recursively enter this arena.
  template <typename Item, typename Project, typename Inspect, typename Finish>
  bool inspectMany(std::span<const Item> items, Project&& project, Inspect&& inspect,
                   Finish&& finish) const {
    return withSharedLock(UploadLockOperation::Inspect, [&]() DXMT9_REQUIRES_SHARED(mutex_) {
      for (std::size_t index = 0u; index < items.size(); ++index) {
        const auto* record = findUnlocked(project(items[index]));
        if (!inspect(record, items[index], index)) return false;
      }
      return finish();
    });
  }

  bool hasPendingDestroy() const noexcept {
    return pendingDestroyCount_.load(std::memory_order_acquire) != 0u;
  }

  static bool recordReplayIdle(const Record& record, u64 replayCompletedWaterline) noexcept {
    if constexpr (requires { record.lastReplaySeq; }) {
      return record.lastReplaySeq.load() <= replayCompletedWaterline;
    } else {
      (void)record;
      (void)replayCompletedWaterline;
      return true;
    }
  }

  template <typename BeforeErase>
  bool markDestroyAndTryReclaim(u64 handleValue, u64 completedSeqId, BeforeErase&& beforeErase,
                                bool* outReclaimed = nullptr,
                                u64 replayCompletedWaterline = ~u64{0u}) {
    if (outReclaimed) {
      *outReclaimed = false;
    }
    const auto decoded = decode(handleValue);
    if (!decoded) {
      return false;
    }
    return withExclusiveLockNoEpoch(UploadLockOperation::Reclaim, [&]() DXMT9_REQUIRES(mutex_) {
      auto* record = findUnlocked(handleValue);
      if (!record) {
        return false;
      }
      record->destroyPending = true;
      auto& slot = slotAtUnlocked(decoded->index);
      if (canReclaimRecord(record->destroyPending, record->lastUsedSeqId, completedSeqId,
                           !recordReplayIdle(*record, replayCompletedWaterline))) {
        EpochWriteGuard epochGuard(structureEpoch_);
        beforeErase(*record);
        releaseSlot(decoded->index);
        if (outReclaimed) {
          *outReclaimed = true;
        }
        return true;
      }
      if (!slot.pendingDestroyTracked) {
        slot.pendingDestroyTracked = true;
        pendingDestroySlots_.push_back(decoded->index);
        pendingDestroyCount_.store(pendingDestroySlots_.size(), std::memory_order_release);
      }
      return true;
    });
  }

  template <typename BeforeErase>
  std::size_t reclaimTrackedPending(u64 completedSeqId, BeforeErase&& beforeErase,
                                    u64 replayCompletedWaterline = ~u64{0u}) {
    if (pendingDestroyCount_.load(std::memory_order_acquire) == 0u) {
      return 0u;
    }
    return withExclusiveLockNoEpoch(UploadLockOperation::Reclaim, [&]() DXMT9_REQUIRES(mutex_) {
      std::size_t reclaimedCount = 0u;
      std::optional<EpochWriteGuard> epochGuard;
      const u32 totalSlots = allocatedSlots_.load(std::memory_order_relaxed);
      std::size_t i = 0u;
      while (i < pendingDestroySlots_.size()) {
        const u32 index = pendingDestroySlots_[i];
        if (index >= totalSlots) {
          pendingDestroySlots_[i] = pendingDestroySlots_.back();
          pendingDestroySlots_.pop_back();
          continue;
        }
        auto& slot = slotAtUnlocked(index);
        if (!slot.record || !slot.record->destroyPending) {
          slot.pendingDestroyTracked = false;
          pendingDestroySlots_[i] = pendingDestroySlots_.back();
          pendingDestroySlots_.pop_back();
          continue;
        }
        if (canReclaimRecord(slot.record->destroyPending, slot.record->lastUsedSeqId,
                             completedSeqId,
                             !recordReplayIdle(*slot.record, replayCompletedWaterline))) {
          if (!epochGuard) {
            epochGuard.emplace(structureEpoch_);
          }
          beforeErase(*slot.record);
          releaseSlot(index);
          pendingDestroySlots_[i] = pendingDestroySlots_.back();
          pendingDestroySlots_.pop_back();
          ++reclaimedCount;
          continue;
        }
        ++i;
      }
      pendingDestroyCount_.store(pendingDestroySlots_.size(), std::memory_order_release);
      return reclaimedCount;
    });
  }

  // Full-arena scan helper retained for unit tests that toggle `destroyPending`
  // directly via `update()`; production `Pool::reclaimCompleted` uses O(pending)
  // `reclaimTrackedPending()`.
  template <typename BeforeErase>
  void reclaimCompleted(u64 completedSeqId, BeforeErase&& beforeErase) {
    withExclusiveLockNoEpoch(UploadLockOperation::Reclaim, [&]() DXMT9_REQUIRES(mutex_) {
      std::optional<EpochWriteGuard> epochGuard;
      const u32 totalSlots = allocatedSlots_.load(std::memory_order_relaxed);
      for (u32 i = 0u; i < totalSlots; ++i) {
        auto& slot = slotAtUnlocked(i);
        if (!slot.record) {
          continue;
        }
        auto& record = *slot.record;
        if (canReclaimRecord(record.destroyPending, record.lastUsedSeqId, completedSeqId)) {
          if (!epochGuard) {
            epochGuard.emplace(structureEpoch_);
          }
          beforeErase(record);
          releaseSlot(i);
        }
      }
    });
  }

  template <typename BeforeErase>
  void clear(BeforeErase&& beforeErase) noexcept {
    std::lock_guard lock(mutex_);
    EpochWriteGuard epochGuard(structureEpoch_);
    const u32 totalSlots = allocatedSlots_.load(std::memory_order_relaxed);
    for (u32 i = 0u; i < totalSlots; ++i) {
      auto& slot = slotAtUnlocked(i);
      slot.tag.store(0u, std::memory_order_release);
      if (slot.record) {
        beforeErase(*slot.record);
        slot.record.reset();
      }
      slot.pendingDestroyTracked = false;
      slot.generation = nextGeneration(slot.generation);
    }
    allocatedSlots_.store(0u, std::memory_order_release);
    for (auto& pageAtom : pages_) {
      std::unique_ptr<Page> page(pageAtom.exchange(nullptr, std::memory_order_acq_rel));
    }
    freeList_.clear();
    pendingDestroySlots_.clear();
    pendingDestroyCount_.store(0u, std::memory_order_release);
  }

  void clear() noexcept {
    clear([](const Record&) {});
  }

private:
  struct EpochWriteGuard {
    std::atomic<u64>& epoch;
    explicit EpochWriteGuard(std::atomic<u64>& e) noexcept : epoch(e) {
      epoch.fetch_add(1u, std::memory_order_acq_rel);
    }
    ~EpochWriteGuard() { epoch.fetch_add(1u, std::memory_order_release); }
  };

  class DXMT9_THREAD_ATTRIBUTE(scoped_lockable) ArenaReadLock {
  public:
    explicit ArenaReadLock(std::shared_mutex& mutex)
        DXMT9_THREAD_ATTRIBUTE(acquire_shared_capability(mutex))
        : lock_(mutex) {}
    ~ArenaReadLock() DXMT9_THREAD_ATTRIBUTE(release_capability()) = default;

  private:
    std::shared_lock<std::shared_mutex> lock_;
  };

  template <typename Fn>
  decltype(auto) withExclusiveLockNoEpoch(UploadLockOperation operation, Fn&& fn) {
    if constexpr (Kind == ResourceHandleKind::Buffer) {
      if (uploadArenaLockSplitEnabled()) {
        UploadArenaUniqueLockScope lock(mutex_, UploadLockSite::BufferArena, operation);
        return std::forward<Fn>(fn)();
      }
    }
    std::lock_guard lock(mutex_);
    return std::forward<Fn>(fn)();
  }

  template <typename Fn>
  decltype(auto) withExclusiveLock(UploadLockOperation operation, Fn&& fn) {
    if constexpr (Kind == ResourceHandleKind::Buffer) {
      if (uploadArenaLockSplitEnabled()) {
        UploadArenaUniqueLockScope lock(mutex_, UploadLockSite::BufferArena, operation);
        EpochWriteGuard epochGuard(structureEpoch_);
        return std::forward<Fn>(fn)();
      }
    }
    std::lock_guard lock(mutex_);
    EpochWriteGuard epochGuard(structureEpoch_);
    return std::forward<Fn>(fn)();
  }

  template <typename Fn>
  decltype(auto) withSharedLock(UploadLockOperation operation, Fn&& fn) const {
    if constexpr (Kind == ResourceHandleKind::Buffer) {
      if (uploadArenaLockSplitEnabled()) {
        UploadArenaSharedLockScope lock(mutex_, UploadLockSite::BufferArena, operation);
        return std::forward<Fn>(fn)();
      }
    }
    ArenaReadLock lock(mutex_);
    return std::forward<Fn>(fn)();
  }

  struct DecodedHandle {
    u32 index = 0;
    u32 generation = 0;
  };

  static constexpr u32 kPageShift = 8u;
  static constexpr u32 kPageSize = 1u << kPageShift;  // 256 slots/page
  static constexpr u32 kPageMask = kPageSize - 1u;
  static constexpr std::size_t kMaxPages = 4096u;  // 1,048,576 concurrent slots
  static constexpr u32 kMaxTotalSlots = static_cast<u32>(kMaxPages * kPageSize);

  struct Slot {
    std::atomic<u64> tag{0u};  // (generation << 1) | liveBit
    std::optional<Record> record;
    u32 generation = 1;
    bool pendingDestroyTracked = false;
  };

  struct Page {
    std::array<Slot, kPageSize> slots{};
  };

  Slot& slotAtUnlocked(u32 index) noexcept DXMT9_REQUIRES_SHARED(mutex_) {
    Page* page = pages_[index >> kPageShift].load(std::memory_order_relaxed);
    return page->slots[index & kPageMask];
  }

  const Slot& slotAtUnlocked(u32 index) const noexcept DXMT9_REQUIRES_SHARED(mutex_) {
    const Page* page = pages_[index >> kPageShift].load(std::memory_order_relaxed);
    return page->slots[index & kPageMask];
  }

  Record* findUnlocked(u64 handleValue) noexcept DXMT9_REQUIRES_SHARED(mutex_) {
    const auto decoded = decode(handleValue);
    if (!decoded) {
      return nullptr;
    }
    auto& [index, generation] = *decoded;
    if (index >= allocatedSlots_.load(std::memory_order_relaxed)) {
      return nullptr;
    }
    auto& slot = slotAtUnlocked(index);
    if (!slot.record || slot.generation != generation) {
      return nullptr;
    }
    return &*slot.record;
  }

  const Record* findUnlocked(u64 handleValue) const noexcept DXMT9_REQUIRES_SHARED(mutex_) {
    const auto decoded = decode(handleValue);
    if (!decoded) {
      return nullptr;
    }
    auto& [index, generation] = *decoded;
    if (index >= allocatedSlots_.load(std::memory_order_relaxed)) {
      return nullptr;
    }
    const auto& slot = slotAtUnlocked(index);
    if (!slot.record || slot.generation != generation) {
      return nullptr;
    }
    return &*slot.record;
  }

  static constexpr u32 kIndexBits = 32;
  static constexpr u32 kGenerationBits = 24;
  static constexpr u32 kKindBits = 8;
  static constexpr u32 kGenerationShift = kIndexBits;
  static constexpr u32 kKindShift = kIndexBits + kGenerationBits;
  static constexpr u64 kIndexMask = (u64{1} << kIndexBits) - 1u;
  static constexpr u64 kGenerationMask = (u64{1} << kGenerationBits) - 1u;
  static constexpr u64 kKindMask = (u64{1} << kKindBits) - 1u;

  static u64 encode(u32 index, u32 generation) noexcept {
    return (static_cast<u64>(Kind) << kKindShift) |
           ((static_cast<u64>(generation) & kGenerationMask) << kGenerationShift) |
           (static_cast<u64>(index) & kIndexMask);
  }

  static std::optional<DecodedHandle> decode(u64 handleValue) noexcept {
    if (handleValue == 0) {
      return std::nullopt;
    }
    const u64 kind = (handleValue >> kKindShift) & kKindMask;
    if (kind != static_cast<u64>(Kind)) {
      return std::nullopt;
    }
    const u32 generation = static_cast<u32>((handleValue >> kGenerationShift) & kGenerationMask);
    if (generation == 0) {
      return std::nullopt;
    }
    return DecodedHandle{
        .index = static_cast<u32>(handleValue & kIndexMask),
        .generation = generation,
    };
  }

  static u32 nextGeneration(u32 generation) noexcept {
    generation = (generation + 1u) & static_cast<u32>(kGenerationMask);
    return generation == 0 ? 1u : generation;
  }

  void releaseSlot(u32 index) noexcept DXMT9_REQUIRES(mutex_) {
    auto& slot = slotAtUnlocked(index);
    const u32 nextGen = nextGeneration(slot.generation);
    slot.generation = nextGen;
    // Clear liveBit + advance generation BEFORE resetting slot.record so
    // wait-free readers fail tag verification before destruction.
    slot.tag.store(static_cast<u64>(nextGen) << 1u, std::memory_order_release);
    slot.record.reset();
    slot.pendingDestroyTracked = false;
    freeList_.push_back(index);
  }

  // Fixed 256-slot heap pages guarantee permanent pointer stability across
  // growth (R-VERIF-3.4 SlotIdentityStable) while enabling wait-free lock-free
  // `find()` and `findCached()` lookups via atomic page pointers and
  // generation-tagged slot states.
  mutable std::shared_mutex mutex_;
  std::atomic<u64> structureEpoch_{0};
  std::array<std::atomic<Page*>, kMaxPages> pages_{};
  std::atomic<u32> allocatedSlots_{0u};
  std::vector<u32> freeList_ DXMT9_GUARDED_BY(mutex_);
  std::vector<u32> pendingDestroySlots_ DXMT9_GUARDED_BY(mutex_);
  std::atomic<std::size_t> pendingDestroyCount_{0};

  static_assert(std::is_same_v<decltype(pages_), std::array<std::atomic<Page*>, kMaxPages>>,
                "HandleArena::pages_ must be a fixed pointer-stable page table — R-VERIF-3.4 "
                "SlotIdentityStable depends on pointer-stable growth");
};

}  // namespace detail

template <typename Record>
using HandleEncodeCache = detail::HandleEncodeCache<Record>;
using BufferHandleCache = HandleEncodeCache<BufferRecord>;
using TextureHandleCache = HandleEncodeCache<TextureRecord>;
using SurfaceHandleCache = HandleEncodeCache<SurfaceRecord>;

// Pool container. The typed arenas are the only production storage path.
class Pool {
public:
  class ManagedGpuPatchRollbackKey {
    friend class ::dxmt9::CommandQueue;
    constexpr ManagedGpuPatchRollbackKey() noexcept = default;
  };
  // Apple3 GPU family capability cache. Set once at device init via
  // `setSupportsApple3` so memoryless surface eligibility can gate on a
  // single bool without re-querying Metal.
  void setSupportsApple3(bool value) noexcept { supportsApple3_ = value; }
  bool supportsApple3() const noexcept { return supportsApple3_; }
  void setAllowTbdrSurfaceOpts(bool value) noexcept {
    allowTbdrSurfaceOpts_.store(value, std::memory_order_release);
  }
  bool allowTbdrSurfaceOpts() const noexcept {
    return allowTbdrSurfaceOpts_.load(std::memory_order_acquire);
  }
  std::uint64_t memorylessSurfacesCreated() const noexcept {
    return memorylessSurfacesCreated_.load(std::memory_order_relaxed);
  }
  void resetMemorylessSurfacesCreatedForTest() noexcept {
    memorylessSurfacesCreated_.store(0u, std::memory_order_relaxed);
  }

  // R-BACK-14.* — small-resource heap pooling. Owned by the pool so the
  // create/destroy paths can route eligible allocations through the heap
  // before falling back to direct allocation. Initialized once from
  // CommandQueue::CommandQueue.
  HeapManager& heapManager() noexcept { return heapManager_; }
  const HeapManager& heapManager() const noexcept { return heapManager_; }

  void setResidencySet(ResidencySetTracker* tracker) noexcept { residencySet_ = tracker; }
  ResidencySetTracker* residencySet() const noexcept { return residencySet_; }

  // Lookup helpers — return nullptr on miss. Safe to call from the
  // encoder thread without holding the queue mutex; the returned
  // pointer remains valid for the duration of a single encodeChunk
  // (see HandleArena::slots_ stability note in this header).
  BufferRecord* findBuffer(u64 handle) noexcept;
  const BufferRecord* findBuffer(u64 handle) const noexcept;
  TextureRecord* findTexture(u64 handle) noexcept;
  const TextureRecord* findTexture(u64 handle) const noexcept;
  SurfaceRecord* findSurface(u64 handle) noexcept;
  const SurfaceRecord* findSurface(u64 handle) const noexcept;
  BufferRecord* findBuffer(u64 handle, BufferHandleCache& cache) noexcept;
  const BufferRecord* findBuffer(u64 handle, BufferHandleCache& cache) const noexcept;
  TextureRecord* findTexture(u64 handle, TextureHandleCache& cache) noexcept;
  const TextureRecord* findTexture(u64 handle, TextureHandleCache& cache) const noexcept;
  SurfaceRecord* findSurface(u64 handle, SurfaceHandleCache& cache) noexcept;
  const SurfaceRecord* findSurface(u64 handle, SurfaceHandleCache& cache) const noexcept;

  // Free records whose destroyPending is set and lastUsedSeqId is ≤ the
  // GPU-completed watermark. Called from the finish thread under the queue
  // mutex. Preserves dxmt9's TLA+ NoUseAfterFree invariant.
  void reclaimCompleted(u64 completedSeqId);

  // Mark a record destroy-pending and immediately reclaim if the GPU has
  // already passed its last-used watermark. Returns true if the record
  // existed.
  bool markBufferDestroyAndGc(u64 handleValue, u64 completedSeqId);
  bool markTextureDestroyAndGc(u64 handleValue, u64 completedSeqId);
  bool markSurfaceDestroyAndGc(u64 handleValue, u64 completedSeqId);

  // Drop ALL records (teardown path; bypasses destroyPending / seq checks).
  void purgeAll() noexcept;

  class ReadbackStagingLease {
  public:
    ReadbackStagingLease() noexcept = default;
    ReadbackStagingLease(Pool* pool, metal_base::MtlBufferHandle buffer, void* contents,
                         u64 capacityBytes, u32 slotIndex, bool pooled) noexcept
        : pool_(pool),
          buffer_(std::move(buffer)),
          contents_(contents),
          capacityBytes_(capacityBytes),
          slotIndex_(slotIndex),
          pooled_(pooled),
          active_(static_cast<bool>(buffer_)) {}
    ~ReadbackStagingLease() noexcept;
    ReadbackStagingLease(const ReadbackStagingLease&) = delete;
    ReadbackStagingLease& operator=(const ReadbackStagingLease&) = delete;
    ReadbackStagingLease(ReadbackStagingLease&& other) noexcept;
    ReadbackStagingLease& operator=(ReadbackStagingLease&& other) noexcept;

    [[nodiscard]] bool valid() const noexcept { return active_ && buffer_ && contents_ != nullptr; }
    [[nodiscard]] bool pooled() const noexcept { return pooled_; }
    [[nodiscard]] metal_base::MtlBufferRef buffer() const noexcept {
      return metal_base::MtlBufferRef{buffer_.handle};
    }
    [[nodiscard]] void* contents() const noexcept { return contents_; }
    [[nodiscard]] u64 capacityBytes() const noexcept { return capacityBytes_; }
    [[nodiscard]] u32 slotIndex() const noexcept { return slotIndex_; }

    void release(u64 submittedSeq, bool gpuCompleted) noexcept;

  private:
    Pool* pool_ = nullptr;
    metal_base::MtlBufferHandle buffer_{};
    void* contents_ = nullptr;
    u64 capacityBytes_ = 0u;
    u32 slotIndex_ = 0u;
    bool pooled_ = false;
    bool active_ = false;
  };

  ReadbackStagingLease acquireReadbackStagingBuffer(metal_base::MtlDeviceRef device,
                                                    u64 requestedBytes, u64 metal4CompletedSeq);
  void reclaimRetiredReadbackStaging(u64 metal4CompletedSeq) noexcept;
  ReadbackStagingPoolStats readbackStagingPoolStatsForTest() const noexcept;

  // Record a CPU-visible write to a buffer. MANAGED writes rotate to an idle
  // or fresh Shared Metal backing before the full CPU shadow is copied;
  // other pools mirror into the active `contents` directly. Returns true if
  // the handle resolved. The buffer arena's unique lock serializes the
  // record mutation; the caller need not hold the queue mutex.
  bool uploadBufferData(metal_base::MtlDeviceRef device, u64 handleValue, const std::uint8_t* bytes,
                        std::size_t byteCount, u64 completedSeqId);
  bool readActiveBufferContents(u64 handleValue, std::span<std::uint8_t> dst) const noexcept;

  // Publish only the byte range written by a DEFAULT+DYNAMIC
  // D3DLOCK_NOOVERWRITE lock. The range is validated against the logical
  // buffer extent before either the CPU shadow or the active Shared backing
  // is touched. The buffer arena's unique lock serializes the record
  // mutation; the caller need not hold the queue mutex.
  bool uploadBufferDataRange(metal_base::MtlDeviceRef device, u64 handleValue, u64 offset,
                             const std::uint8_t* bytes, std::size_t byteCount, u64 completedSeqId);
  bool prepareOffloadedBufferDataRanges(
      metal_base::MtlDeviceRef device, std::span<const core::BufferRangeUploadSpec> ranges,
      const std::uint8_t* ringData, std::size_t ringCapacity, u64 completedSeqId,
      std::vector<direct_wire::DirectBufferUploadCopy>& outOffloadCopies,
      std::uint64_t& outOffloadBytes,
      std::vector<direct_wire::DirectBufferUploadOverride>* outOverrides = nullptr,
      u64 replayToken = 0u);
  // The mapper never observes an installed direct ring on a failed attempt.
  bool enableDirectDynamicBufferRing(metal_base::MtlDeviceRef device, u64 handleValue,
                                     u32 requestedSlabs, DirectRingMapper& mapper);

  [[nodiscard]] ReplayTokenGuard beginReplayToken() noexcept {
    return ReplayTokenGuard(&replayWaterline_, replayWaterline_.beginToken());
  }
  [[nodiscard]] u64 replayCompletedWaterline() const noexcept {
    return replayWaterline_.completedWaterline();
  }
  [[nodiscard]] ReplayWaterlineTracker& replayWaterlineForTest() noexcept {
    return replayWaterline_;
  }

private:
  bool uploadBufferDataRangesImpl(
      metal_base::MtlDeviceRef device, std::span<const core::BufferRangeUploadSpec> ranges,
      const std::uint8_t* data, std::size_t dataBytes, u64 completedSeqId,
      std::vector<direct_wire::DirectBufferUploadCopy>* outOffloadCopies,
      std::uint64_t* outOffloadBytes,
      std::vector<direct_wire::DirectBufferUploadOverride>* outOverrides = nullptr,
      u64 replayToken = 0u);

public:
  // Exposes whether the buffer record uses a versioned rename ring (Managed or
  // Default+Dynamic) under the arena shared lock; false for missing handles.
  bool bufferHasVersionedBacking(u64 handleValue) const noexcept;

  // Returns the seqId the CPU should wait on before this buffer is safe
  // to CPU-map, given `flags`. Returns 0 if the caller may proceed
  // immediately (UsageNoOverwrite, MANAGED, missing handle, or the buffer is
  // idle).
  // UsageDiscard skips the wait for DYNAMIC + DEFAULT buffers when dynamic
  // renaming is enabled because draw payloads snapshot the concrete backing.
  // Pure storage-side query; does not consult queue state — the caller
  // compares against completedSeqId_.
  u64 mapWaitSeqId(core::BufferHandle handle, u32 flags) const noexcept;

  // Apply the map flags' side effects (UsageDiscard zero-fill) and
  // return the CPU pointer for the buffer. Must be called AFTER any
  // required wait has completed. Returns nullptr for missing handle
  // or empty storage. The buffer arena's unique lock serializes the record
  // mutation; the caller need not hold the queue mutex.
  //
  // R-BACK-5.8 — when the record is `isDynamicRename` and `flags` carries
  // `UsageDiscard`, this rotates the per-handle rename ring before returning
  // the CPU pointer. MANAGED rotation is deliberately deferred to writable
  // unlock/upload (R-BACK-5.11), so mapping never mutates an in-flight
  // MANAGED backing.
  void* finalizeBufferMap(metal_base::MtlDeviceRef device, core::BufferHandle handle, u32 flags,
                          u64 completedSeqId);

  // Zero-copy UMA D3DPOOL_MANAGED lock acquisition: returns the active
  // StorageModeShared MTLBuffer.contents directly (rotating to an idle backing
  // and preserving untouched prefix/suffix bytes if the active backing is
  // currently in-flight or replay-resident, or selecting the partial GPU patch
  // path for small partial locks of large GPU-busy MANAGED buffers).
  bool acquireDirectManagedUmaLock(
      metal_base::MtlDeviceRef device, u64 handleValue, u64 offset, u64 size, bool readOnly,
      u64 completedSeqId, DirectManagedUmaLockResult& out, bool forceBusy = false,
      std::span<const std::shared_ptr<const ManagedPendingPatchPayload>> extraPendingPayloads = {});

  // Prepares an ordered GPU partial-patch blit into the active backing of a
  // D3DPOOL_MANAGED buffer, retaining the active Metal buffer and tracking the
  // bounded FIFO overlay + `pendingGpuPatchCounter` until the GPU CB completes.
  bool prepareManagedGpuPatch(u64 handleValue,
                              std::shared_ptr<const ManagedPendingPatchPayload> payload,
                              metal_base::MtlBufferHandle& outBuffer, u64& outSubOffset,
                              std::shared_ptr<std::atomic<u32>>& outPendingCounter,
                              std::shared_ptr<std::atomic<bool>>& outCompletedFlag);
  void rollbackManagedGpuPatch(ManagedGpuPatchRollbackKey, u64 handleValue,
                               const ManagedPendingPatchPayload* payloadPtr) noexcept;
  void pruneManagedPendingPatches(u64 handleValue) noexcept;
  // Applies pending MANAGED buffer patch slices directly to CPU backing while
  // the encode worker is stopped and the GPU is idle (C24 fail-stop recovery).
  bool applyManagedBufferPatchCpu(u64 handleValue, std::span<const ManagedPatchSlice> slices,
                                  std::span<const std::uint8_t> bytes);

  // Allocate a new buffer record (shared-mode Metal buffer + shadow).
  // Pool::Scratch / Pool::SystemMem skip the Metal buffer allocation.
  core::BufferHandle createBuffer(metal_base::MtlDeviceRef device, const core::BufferDesc& desc);
  bool exportSharedBuffer(core::BufferHandle handle, SharedBufferBacking& out) const;
  core::BufferHandle importSharedBuffer(const core::BufferDesc& desc,
                                        const SharedBufferBacking& backing);

  // Allocate a new texture record. A Metal texture is created for non-system
  // pools; pixel format + storage mode derived from the device limits.
  core::TextureHandle createTexture(metal_base::MtlDeviceRef device,
                                    const core::BackendLimits& limits,
                                    const core::TextureDesc& desc);
  bool exportSharedTexture(core::TextureHandle handle, SharedTextureBacking& out) const;
  core::TextureHandle importSharedTexture(const core::TextureDesc& desc,
                                          const SharedTextureBacking& backing);
  u32 exportSharedTextureIoSurfaceId(core::TextureHandle handle) const;
  core::TextureHandle importSharedTextureFromIoSurfaceId(metal_base::MtlDeviceRef device,
                                                         const core::BackendLimits& limits,
                                                         const core::TextureDesc& desc,
                                                         u32 ioSurfaceId);
  core::TextureHandle createSharedMachTexture(metal_base::MtlDeviceRef device,
                                              const core::BackendLimits& limits,
                                              const core::TextureDesc& desc, char outPortName[56]);
  core::TextureHandle importSharedMachTexture(metal_base::MtlDeviceRef device,
                                              const core::BackendLimits& limits,
                                              const core::TextureDesc& desc, const char* portName);

  // Allocate a new surface record (render target / depth-stencil attachment).
  // For MSAA surfaces (sampleCount > 1), also allocates a matching resolve
  // texture.
  core::SurfaceHandle createSurface(metal_base::MtlDeviceRef device,
                                    const core::BackendLimits& limits,
                                    const core::SurfaceDesc& desc);
  bool exportSharedSurface(core::SurfaceHandle handle, SharedSurfaceBacking& out) const;
  core::SurfaceHandle importSharedSurface(const core::SurfaceDesc& desc,
                                          const SharedSurfaceBacking& backing);
  void uploadSurface(core::SurfaceHandle handle, const void* data, u32 rowPitch,
                     std::size_t byteSize);

  // Create a surface record that aliases an existing texture's mip level.
  // If the surface covers the full level-0 of the parent, it references the
  // texture directly; otherwise a Metal texture view is created.
  core::SurfaceHandle createSurfaceForTexture(core::TextureHandle textureHandle, u32 level,
                                              const core::SurfaceDesc& desc);
  bool promoteMemorylessSurfaceToPrivate(metal_base::MtlDeviceRef device,
                                         const core::BackendLimits& limits, core::Handle handle,
                                         u64 retireSeqId);
  void setSurfaceUndefinedAspectMask(core::Handle handle, std::uint8_t mask) noexcept;
  void updateSurfaceUndefinedAspectMask(core::Handle handle, std::uint8_t clearBits,
                                        std::uint8_t setBits) noexcept;

  // Deferred-upload variant. Handles shared-mode inline via replaceRegion
  // (no command buffer work). For private-mode textures, allocates a
  // staging texture + populates it from `bytes`, and returns a
  // StagingCopy describing the blit that the caller must encode. The
  // ResourceInitializer batches these across frames and commits them
  // behind a single SharedEvent signal before the next render chunk.
  struct StagingCopy {
    metal_base::MtlTextureHandle stagingTexture;
    // Preferred UMA buffer staging path (zero CPU texture-layout swizzle via
    // `[MTL4ComputeCommandEncoder copyFromBuffer:toTexture:]`).
    metal_base::MtlBufferHandle stagingBuffer;
    u32 stagingBytesPerRow = 0;
    u32 stagingBytesPerImage = 0;
    // RETAINED, and it must stay that way. A pending upload outlives the
    // caller's reference: staging does not bump the destination's
    // lastUsedSeqId, so gcArena's gate
    // (`record.lastUsedSeqId <= completedSeqId`, dxmt9_resource_pool.cpp) is
    // trivially satisfied on release and frees the Metal texture while this
    // entry is still sitting in Initializer::pendingUploads_. flushToWaitUnlocked
    // then blits into freed memory; AGX faults on the winemetal-owned
    // `dxmt9-encode` pthread, which has no Wine TEB, so Wine's handler
    // dereferences a NULL NtCurrentTeb() and faults again and the process wedges
    // rather than crashing. The gate's comment reasons only about in-flight
    // ENCODERS -- pending initializer uploads are not encoders, which is the
    // hole. Holding a reference here closes it without touching the seq-id
    // invariant. See specs/d3d9/gap.md 2026-08-02.
    metal_base::MtlTextureHandle destTexture;
    core::TextureHandle destHandle{};
    u32 mipLevel = 0;
    u32 slice = 0;
    u32 width = 0;
    u32 height = 0;
    u32 depth = 1;
    // R-BACK-14.3 — capture the destination TextureRecord's heap-backed
    // flag and heap at staging time so the Initializer's batched flush
    // can perform the per-encoder useHeap dedup walk without an extra
    // Pool lookup (the raw destTexture handle would not be
    // reverse-resolvable to a TextureRecord). Default-zero values mean
    // "not heap-backed"; the flush walk skips them.
    //
    // RETAINED for the same reason destTexture is, and the hazard is one
    // level up from that one. `HeapManager::retireFreedHeaps` erases an
    // Instance -- releasing the pool's sole `Reference<Heap>` -- as soon
    // as `liveMembers == 0 && lastUsedSeqId <= completedSeqId`, and a
    // pending initializer upload satisfies neither condition: it is not a
    // live member and it never advanced a seq id. Without this reference
    // the flush's `blit.useHeap(destHeap)` would pass a handle the pool no
    // longer owns. It happens to survive today because a heap-placed
    // MTLTexture retains its MTLHeap internally, so the retained
    // destTexture transitively pins it -- but that is an undocumented
    // Apple implementation detail holding up a correctness argument, and
    // nothing at the useHeap walk said so. Owning it here is one
    // retain/release on the cold texture-initialization path.
    bool destIsHeapBacked = false;
    bool isGenerateMipmaps = false;
    bool isZeroInitClear = false;
    metal_base::MtlHeapHandle destHeap;
  };
  struct InlineTextureUploadTarget {
    core::TextureDesc desc{};
    metal_base::MtlTextureHandle texture{};
    u32 mipLevel = 0;
    u32 slice = 0;
    u64 lastUsedSeqId = 0;
    bool destinationPresent = false;
    bool physicalBackingPresent = false;
    bool subresourceValid = false;
    bool needsStagingBlit = false;
    bool isHeapBacked = false;
    metal_base::MtlHeapHandle heap{};
  };
  InlineTextureUploadTarget inspectTextureForInlineUpload(core::TextureHandle handle,
                                                          u32 level) const;
  struct NormalizedTextureUpload {
    std::span<const std::uint8_t> bytes{};
    u32 rowPitch = 0u;
    u32 slicePitch = 0u;
    u32 elementBytes = 0u;
  };
  static NormalizedTextureUpload normalizeTextureUploadBytes(core::Format format, u32 width,
                                                             u32 height, u32 depth, u32 pitch,
                                                             u32 slicePitch,
                                                             std::span<const std::uint8_t> bytes,
                                                             std::vector<std::uint8_t>& scratch);

  struct TextureUploadStageResult {
    std::optional<StagingCopy> staging{};
    bool destinationPresent = false;
    bool physicalBackingPresent = false;
    bool subresourceValid = false;
    bool stagingRequired = false;
    bool handleInvalid = false;
  };
  TextureUploadStageResult stageTextureUploadWithOutcome(
      metal_base::MtlDeviceRef device, core::TextureHandle handle, u32 level, u32 width, u32 height,
      u32 depth, u32 pitch, u32 slicePitch, const std::uint8_t* bytes, std::size_t byteCount,
      bool forceStagingBlit = false);
  bool readbackSharedTextureLevel(core::TextureHandle handle, u32 level, u32 width, u32 height,
                                  u32 depth, u32 pitch, u32 slicePitch, std::span<u8> dst) const;
  u64 textureArenaEpoch() const noexcept { return textureArena_.structureEpoch(); }
  u64 bufferArenaEpoch() const noexcept { return bufferArena_.structureEpoch(); }

  // Stamp lastUsedSeqId on a record so the finish-thread GC respects the
  // in-flight watermark. No-ops on zero handle. These operations synchronize
  // through HandleArena's own mutex and are the explicit §5.4 exception used
  // by strict arena publication after app admission has retained the raw
  // handle table/backing-residency leases: callers must run them outside the
  // CommandQueue scheduling mutex, with the exact reserved ticket seqId.
  void markBufferUse(core::Handle handle, u64 seqId);
  void markBufferSnapshotUse(core::Handle handle, const core::DrawBufferBindingSnapshot& snapshot,
                             u64 seqId);
  // The builder admits only captured stamps and bounds the lock to 64 keys.
  // Logical/current marks remain scalar flush fences; raw spans cannot bypass
  // either admission rule.
  void markBufferSnapshotUsesBatch(const BufferUseStampBatch& stamps, u64 seqId);
  void markTextureUse(core::Handle handle, u64 seqId);
  void addTextureDirtyBox(core::Handle handle, u32 slice, u32 level, bool hasBox, u32 left, u32 top,
                          u32 front, u32 right, u32 bottom, u32 back) noexcept;
  bool takeTextureDirtySnapshot(core::Handle handle, TextureDirtySnapshot& out) noexcept;
  void mergeTextureDirtySnapshot(core::Handle handle, const TextureDirtySnapshot& snap) noexcept;
  void markSurfaceUse(core::Handle handle, u64 seqId);
  u64 textureLastUsedSeqId(core::Handle handle) const noexcept;
  u64 surfaceLastUsedSeqId(core::Handle handle) const noexcept;
  void markBufferUsesBatch(std::span<const core::Handle> handles, u64 seqId);
  void markTextureUsesBatch(std::span<const core::Handle> handles, u64 seqId);
  void markSurfaceUsesBatch(std::span<const core::Handle> handles, u64 seqId);

  core::ChunkBufferBindingSnapshot captureChunkBufferBinding(core::Handle handle,
                                                             u64 replayToken = 0u) const noexcept;

  // T2b — the commit-time binding capture for one chunk's whole resource
  // ledger, callable WITHOUT `CommandQueue::mutex_`; see this header's
  // concurrency contract for the two obligations that licenses it.
  //
  // The loop lives here rather than in `CommandQueue` so each per-record
  // capture uses the buffer arena's shared lock in the same way as
  // `snapshotBufferBinding`; this keeps capture and rename mutation
  // synchronized even when sequential callers alternate threads.
  core::ChunkBufferBindingCaptureResult captureChunkBufferBindings(
      std::span<const core::ChunkHandleEntry> entries,
      std::vector<core::ChunkBufferBindingSnapshot>& snapshots, u64 replayToken = 0u) const;

  // Reclaim any trailing idle renameRing slots past `kRenameRingKeepMinSlots`
  // whose `lastUsedSeqId + ttlSeqs <= completedSeqId`.
  std::uint32_t trimIdleRenameRings(u64 completedSeqId, u64 ttlSeqs = kRenameRingTrimTtlSeqs);

  static bool expandPalettizedTextureLevelOnGpu(
      metal_base::MtlDeviceRef device, void* rawCommandQueue, metal_base::MtlTextureRef dstTexture,
      std::uint32_t level, std::uint32_t slice, std::uint32_t width, std::uint32_t height,
      std::uint32_t depth, bool isA8P8, std::span<const std::uint8_t> indices,
      std::span<const std::uint32_t, 256> paletteArgb);

  // Lightweight 32-bit allocation throttling signal (DXVK 10 MiB threshold):
  // true when fresh rename-ring growth since the last GPU reclaim exceeded
  // `kFreshAllocThrottleThresholdBytes` so callers can trigger an eager flush.
  static constexpr u64 kFreshAllocThrottleThresholdBytes = 10u * 1024u * 1024u;
  [[nodiscard]] bool shouldThrottleAllocations() const noexcept {
    return freshAllocBytesSinceReclaim_.load(std::memory_order_relaxed) >=
           kFreshAllocThrottleThresholdBytes;
  }

private:
  struct RetiredTexture {
    metal_base::MtlTextureHandle texture;
    u64 lastUsedSeqId = 0;
  };
  struct ReadbackStagingBacking {
    metal_base::MtlBufferHandle buffer{};
    void* contents = nullptr;
    u64 capacityBytes = 0u;
  };
  void noteTrimmableRenameBuffer(u64 handleValue);
  void releaseReadbackStagingBuffer(u32 slotIndex, u64 submittedSeq, bool gpuCompleted) noexcept;
  std::shared_ptr<DepthAliasBacking> acquireOrCreateDepthAliasBacking(
      metal_base::MtlDeviceRef device, const core::BackendLimits& limits, u32 width, u32 height,
      u8 bucket);
  // Keep these members before replayWaterline_ and the typed arenas so field
  // layout and destruction order (arenas before heapManager_) stay unchanged.
  bool supportsApple3_ = false;
  std::atomic<bool> allowTbdrSurfaceOpts_{true};
  std::atomic<std::uint64_t> memorylessSurfacesCreated_{0u};
  std::mutex depthAliasMutex_;
  std::unordered_map<DepthAliasKey, std::weak_ptr<DepthAliasBacking>, DepthAliasKeyHash>
      depthAliasRegistry_ DXMT9_GUARDED_BY(depthAliasMutex_);
  std::atomic<u64> nextDepthAliasGroupId_{1u};
  HeapManager heapManager_{};
  ResidencySetTracker* residencySet_ = nullptr;
  ReplayWaterlineTracker replayWaterline_{};
  std::atomic<bool> hasRetiredTextures_{false};
  std::mutex retiredTexturesMutex_ DXMT9_ACQUIRED_AFTER(surfaceArena_.lockCapability());
  std::vector<RetiredTexture> retiredTextures_ DXMT9_GUARDED_BY(retiredTexturesMutex_);
  std::atomic<bool> hasRetiredReadbackStaging_{false};
  mutable std::mutex readbackStagingMutex_;
  ReadbackStagingPoolTable readbackStagingTable_ DXMT9_GUARDED_BY(readbackStagingMutex_);
  std::array<ReadbackStagingBacking, kReadbackStagingMaxSlots> readbackStagingBackings_
      DXMT9_GUARDED_BY(readbackStagingMutex_);
  std::atomic<bool> hasTrimmableRenameBuffers_{false};
  std::atomic<u64> nextRenameTrimSeq_{0u};
  std::mutex trimmableRenameMutex_;
  std::vector<u64> trimmableRenameHandles_ DXMT9_GUARDED_BY(trimmableRenameMutex_);
  std::atomic<u64> freshAllocBytesSinceReclaim_{0u};
  detail::HandleArena<BufferRecord, detail::ResourceHandleKind::Buffer> bufferArena_;
  detail::HandleArena<TextureRecord, detail::ResourceHandleKind::Texture> textureArena_;
  detail::HandleArena<SurfaceRecord, detail::ResourceHandleKind::Surface> surfaceArena_;
};

inline Pool::ReadbackStagingLease::~ReadbackStagingLease() noexcept {
  if (active_ && pooled_ && pool_) {
    pool_->releaseReadbackStagingBuffer(slotIndex_, 0u, true);
  }
}

inline Pool::ReadbackStagingLease::ReadbackStagingLease(ReadbackStagingLease&& other) noexcept
    : pool_(std::exchange(other.pool_, nullptr)),
      buffer_(std::move(other.buffer_)),
      contents_(std::exchange(other.contents_, nullptr)),
      capacityBytes_(std::exchange(other.capacityBytes_, 0u)),
      slotIndex_(std::exchange(other.slotIndex_, 0u)),
      pooled_(std::exchange(other.pooled_, false)),
      active_(std::exchange(other.active_, false)) {}

inline Pool::ReadbackStagingLease& Pool::ReadbackStagingLease::operator=(
    ReadbackStagingLease&& other) noexcept {
  if (this != &other) {
    if (active_ && pooled_ && pool_) {
      pool_->releaseReadbackStagingBuffer(slotIndex_, 0u, true);
    }
    pool_ = std::exchange(other.pool_, nullptr);
    buffer_ = std::move(other.buffer_);
    contents_ = std::exchange(other.contents_, nullptr);
    capacityBytes_ = std::exchange(other.capacityBytes_, 0u);
    slotIndex_ = std::exchange(other.slotIndex_, 0u);
    pooled_ = std::exchange(other.pooled_, false);
    active_ = std::exchange(other.active_, false);
  }
  return *this;
}

inline void Pool::ReadbackStagingLease::release(u64 submittedSeq, bool gpuCompleted) noexcept {
  if (!active_) return;
  active_ = false;
  if (pooled_ && pool_) {
    pool_->releaseReadbackStagingBuffer(slotIndex_, submittedSeq, gpuCompleted);
  }
  buffer_.reset();
  contents_ = nullptr;
  capacityBytes_ = 0u;
  slotIndex_ = 0u;
  pooled_ = false;
  pool_ = nullptr;
}

}  // namespace dxmt9::resources
