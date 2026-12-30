#pragma once

// Public surface shared by the three implementation TUs that replaced
// device_c_common.cpp:
//   - device_c_marshal.cpp       (WoW64 / native pointer marshaling +
//                                 dxmt9DebugLog definition)
//   - device_c_shader_dump.cpp   (D3D9 shader bytecode debug dump)
//   - device_c_format_utils.cpp  (D3D <-> core enum/struct translation,
//                                 transformStateFromD3D, setShaderFloatConst)
// The header itself is intentionally not split — all three areas share the
// devicec namespace and the D9C* wrapper structs declared below.

#include "provider/wire/device_c_chunk_registry.hpp"
#include "provider/wire/device_c_dense_table.hpp"
#include "provider/wire/device_c_warm_pin_cache.hpp"
#include "wire/d3d9_shared_upload_ring.hpp"
#include "wire/generated/d3d9_lock_flags_tables.generated.hpp"
#include "wire/generated/d3d9_resource_copy_tables.generated.hpp"
#include "metal/state/dxmt9_direct_wire_storage.hpp"
#include "resources/policy/dxmt9_buffer_rename_ring.hpp"
#include "resources/policy/dxmt9_managed_mutation_lease.hpp"
#include "tracing/dxmt9_trace.hpp"

#include "dxmt9/device_c.h"
#include "dxmt9/core_snapshots.hpp"
#include "dxmt9/core.hpp"
#include "dxmt9/thread_safety.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdlib>
#include <cstdint>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace dxmt9::d3d9::devicec {

struct Low4GBAllocation {
  void* ptr = nullptr;
  size_t size = 0;
  bool viaNt = false;
  bool viaHeap = false;
  bool freshlyZeroed = false;

  constexpr explicit operator bool() const noexcept { return ptr != nullptr; }
};

struct ShadowLock {
  void* nativePtr = nullptr;
  uint32_t nativePitch = 0;
  size_t nativeSlicePitch = 0;
  size_t shadowSlicePitch = 0;
  uint32_t rowBytes = 0;
  uint32_t rows = 0;
  uint32_t slices = 0;
  bool active = false;
  bool readOnly = false;
  bool deferredNativeBacking = false;
  size_t shadowOffset = 0;
  Low4GBAllocation shadow{};
};

void dxmt9DebugLog(const char* fmt, ...);
void maybeDumpShaderBytecode(const char* label, const uint32_t* bytecode, size_t wordCount,
                             uint64_t hash);

uint32_t usageFromD3D(uint32_t usage);
uint32_t checkDeviceFormatUsageFromD3D(uint32_t usage);
uint32_t usageToD3D(uint32_t usage);
dxmt9::core::Format fmtFromD3D(uint32_t d3d);
uint32_t fmtToD3D(dxmt9::core::Format format);
dxmt9::core::MultiSampleType msTypeFromD3D(uint32_t d3d);
bool isSupportedD3DMultisample(uint32_t d3d);
uint32_t msTypeToD3D(dxmt9::core::MultiSampleType ms);
dxmt9::core::PresentInterval presentIntervalFromD3D(uint32_t d3d);
uint32_t presentIntervalToD3D(dxmt9::core::PresentInterval interval);
dxmt9::core::Pool poolFromD3D(uint32_t d3d);
uint32_t poolToD3D(dxmt9::core::Pool pool);
uint32_t textureTypeToResourceType(dxmt9::core::TextureType type);
dxmt9::core::PrimitiveType ptFromD3D(uint32_t d3d);
dxmt9::core::IndexType idxTypeFromD3D(uint32_t d3d);
dxmt9::core::PresentParameters ppFromC(const D9CPresentParams& c);
dxmt9::core::DisplayModeEx dmExFromC(const D9CDisplayModeEx& c);
void fillCCaps(const dxmt9::core::DeviceCaps& src, D9CCaps* out);
bool computeShaderBytecodeWordCount(const uint32_t* bytecode, size_t* outWords);
bool pointerFits32Bit(const void* ptr);
bool pointerRangeFits32Bit(const void* ptr, size_t size);
Low4GBAllocation allocateLow4GB(size_t size);
void freeLow4GB(Low4GBAllocation alloc);
// Alias an existing page-aligned CPU buffer (e.g. genuine StorageModeShared
// MTLBuffer contents) into the low 4GB VA range via mach_vm_remap so 32-bit
// WoW64 / Rosetta 2 PE guests can write zero-copy without write-trap overhead.
struct Low4GBRemap {
  void* ptr = nullptr;
  size_t size = 0;
  bool viaNt = false;
  explicit operator bool() const noexcept { return ptr != nullptr; }
};
Low4GBRemap remapMemoryToLow4GB(void* srcPageAlignedPtr, size_t size) noexcept;
void unmapLow4GBRemap(Low4GBRemap remap) noexcept;
// Pool-aware acquire/release for wow64 shadow-lock backing storage. `acquireLow4GB`
// first probes the bounded low-4GB block pool (see device_c_low4gb_pool.hpp) and
// only calls the slow-path `allocateLow4GB` scan on a pool miss or for
// non-poolable (oversized) requests. `releaseLow4GB` offers a block back to the
// pool instead of freeing it immediately when possible. Every shadow-lock caller
// should use these instead of `allocateLow4GB`/`freeLow4GB` directly so freed
// blocks are recycled across distinct D3D9 objects, not just within one
// object's repeated locks (that narrower reuse is `ShadowLock` itself).
Low4GBAllocation acquireLow4GB(size_t size);
void releaseLow4GB(Low4GBAllocation alloc);
void releaseShadowLock(ShadowLock& lock);
bool requiresWow64PointerShadow();
bool isWow64NativePointerAllowed(uint64_t value);

// A compressed multi-slice WoW64 volume exposes logical-height SlicePitch,
// even though its native storage has packed block-row slices. A low native
// address does not remove that layout difference: this narrow case needs the
// same shadow conversion as a high address. Linear and 2D locks keep their
// established pointer-only admission policy.
constexpr bool textureLockRequiresPointerShadow(bool wow64Client, bool nativePointerFits32Bit,
                                                bool volume, bool blockCompressed, uint32_t depth,
                                                uint32_t logicalHeight) noexcept {
  return wow64Client && (!nativePointerFits32Bit ||
                         (volume && blockCompressed && depth > 1u && logicalHeight > 1u));
}

// Wow64 lock-rect shadow allocation upper bound.
//
// `nativePitch` is the byte stride between rows returned by the underlying
// backend lock; `rectHeight` is the locked rect height in texels (clamped
// to the level's logical height). `blockHeight` is the format's block
// height in texels (1 for uncompressed formats, 4 for BC/DXT formats).
//
// The result is the worst-case number of bytes a game may write through
// the lock pointer. It is the max of:
//   1. `nativePitch * blockHeight-aligned(rectHeight)` — the natural
//      block-row span padded to a full block boundary.
//   2. `nativePitch * blockHeight * kCompressedMipMinBlockRows` — a
//      compatibility floor for tiny BC mips where the parent-level
//      pitch is reported by Metal (e.g. 1024 for a BC3 1x1 mip of a
//      256x256 base) and games walk the lock pointer far past the
//      strict block-row bound. Observed in SFIV: writes faulted at
//      offsets 0x1000 and 0x2000 from a single-page shadow. The floor
//      reserves four block rows (16 KB for this case) so the
//      post-buffer page stays unmapped only well past any plausible
//      game write.
// See R-BACK fix for the SFIV BC3 level-9 page-fault (2026-05-10).
size_t computeShadowBytesUpperBound(uint32_t nativePitch, uint32_t rectHeight,
                                    uint32_t blockHeight);
// Extends a one-slice shadow bound across a volume's app-visible SlicePitch.
// Returns zero on an empty input or overflow so callers fail closed instead of
// returning a truncated low-4GB range to D3DX.
size_t computeShadowVolumeBytesUpperBound(size_t perSliceBytes, size_t shadowSlicePitch,
                                          uint32_t slices);

class ScopedWow64ClientCall {
public:
  ScopedWow64ClientCall();
  ~ScopedWow64ClientCall();
  ScopedWow64ClientCall(const ScopedWow64ClientCall&) = delete;
  ScopedWow64ClientCall& operator=(const ScopedWow64ClientCall&) = delete;
};

class ScopedWow64NativePointerAllowance {
public:
  ScopedWow64NativePointerAllowance(const void* ptr, size_t size);
  ~ScopedWow64NativePointerAllowance();
  ScopedWow64NativePointerAllowance(const ScopedWow64NativePointerAllowance&) = delete;
  ScopedWow64NativePointerAllowance& operator=(const ScopedWow64NativePointerAllowance&) = delete;

private:
  const void* ptr_ = nullptr;
  size_t size_ = 0;
};

uint32_t transformStateFromD3D(uint32_t state);

}  // namespace dxmt9::d3d9::devicec

struct D9CFactory {
  std::shared_ptr<dxmt9::core::Factory> factory;
  std::atomic<uint32_t> refs{1};

  explicit D9CFactory(std::shared_ptr<dxmt9::core::Factory> f) : factory(std::move(f)) {}
  dxmt9::core::Factory& fac() { return *factory; }
};

struct D9CSharedQueryTableStorage {
  static constexpr std::uint32_t kSlotCount = 2048u;
  D9CSharedQuerySlot* slots = nullptr;
  std::array<std::atomic_flag, kSlotCount> locks{};
  std::shared_ptr<void> memoryOwner;
};

struct D9CSharedUploadRingStorage {
  static constexpr std::uint32_t kDefaultCapacity = 32u * 1024u * 1024u;
  D9CSharedUploadRingHeader* header = nullptr;
  std::uint8_t* data = nullptr;
  std::uint32_t capacity = 0u;
  std::uint32_t dataBaseOffset = 0u;
  // Declaration order matters: memoryOwner MUST outlive metalBufferOwner
  // (C++ destroys members in reverse order).
  std::shared_ptr<void> memoryOwner;
  std::uint64_t metalBufferHandle = 0u;
  std::uint64_t metalGpuAddress = 0u;
  std::shared_ptr<void> metalBufferOwner;
  dxmt9::d3d9::SharedUploadRingConsumerTracker consumerTracker;
};

struct D9CSharedConstRingStorage {
  static constexpr std::uint32_t kDefaultCapacity = 8u * 1024u * 1024u;
  D9CSharedConstRingHeader* header = nullptr;
  std::uint8_t* data = nullptr;
  std::uint32_t capacity = 0u;
  std::shared_ptr<void> memoryOwner;
  std::uint64_t metalBufferHandle = 0u;
  std::uint64_t metalGpuAddress = 0u;
  std::shared_ptr<void> metalBufferOwner;
};

struct D9CSharedCommandRingStorage {
  D9CSharedCommandRingHeader* header = nullptr;
  std::uint8_t* data = nullptr;
  std::uint32_t slotCount = 0u;
  std::uint32_t slotCapacity = 0u;
  std::shared_ptr<void> memoryOwner;
};

namespace dxmt9::direct_wire {
class DirectEncodeQueue;
}

struct D9CDevice {
  std::shared_ptr<dxmt9::core::Device> coreDev;
  std::atomic<uint32_t> refs{1};
  // Mock upper devices may omit the physical DirectWire queue.
  bool directWireEnabled = false;
  bool wow64Client = false;
  dxmt9::direct_wire::DirectEncodeQueue* cachedDirectEncodeQueue = nullptr;
  std::atomic<std::uint64_t> directMetadataEpoch{1u};
  dxmt9::d3d9::DenseHandleMetadataTable<dxmt9::core::IndexType> directIndexTypes;
  dxmt9::d3d9::DenseHandleMetadataTable<std::uint32_t> directTextureLods;
  dxmt9::d3d9::DenseDeviceSlotTable<D9CShader> directShaders;
  dxmt9::d3d9::DenseDeviceSlotTable<D9CVertexDecl> directVertexDecls;
  dxmt9::d3d9::DenseDeviceSlotTable<D9CQuery> directQueries;
  dxmt9::d3d9::WireObjectRegistry wireObjects;
  dxmt9::d3d9::DirectWireWarmPinCache warmPinCache;
  D9CSharedQueueProgress* sharedQueueProgress = nullptr;
  std::shared_ptr<void> sharedQueueProgressOwner;
  std::shared_ptr<D9CSharedQueryTableStorage> sharedQueryTable;
  std::mutex sharedQueryTableMutex;
  std::vector<std::uint32_t> sharedQueryFreeSlots DXMT9_GUARDED_BY(sharedQueryTableMutex);
  std::shared_ptr<D9CSharedUploadRingStorage> sharedUploadRing;
  std::shared_ptr<D9CSharedConstRingStorage> sharedConstRing;
  std::shared_ptr<D9CSharedCommandRingStorage> sharedCommandRing;
  // Single-consumer deferred retry slot when non-blocking SharedCommandRing
  // ingestion hits concurrent queue saturation after capture (A7-P0-D2).
  // Keeps the adopted slab alive (state=2) and avoids re-running non-idempotent
  // capture side effects until the encode worker frees a queue slot.
  std::shared_ptr<void> deferredSharedCommandIngest;
  // Cold waiter synchronization for PE-thread barriers waiting on the sole
  // encode-worker consumer to advance `sharedCommandRing->header->consumerSeq`.
  // Never touched on steady-state worker ingestion unless `sharedCommandIngestWaiters != 0`.
  std::atomic<std::uint32_t> sharedCommandIngestWaiters{0u};
  std::mutex sharedCommandIngestWaitMutex;
  std::condition_variable sharedCommandIngestWaitCv;
  // Highest admitted chunk sequence ID containing a synchronous Readback
  // (`GetRenderTargetData`). `DOORBELL_SYNC` and `commit_chunk` wait until the
  // encode worker completes this sequence and then materialize the GPU-copied
  // destination textures into their `core::Surface` CPU backings before
  // returning to PE.
  std::atomic<std::uint64_t> lastAdmittedReadbackSeqId{0u};
  std::atomic<std::uint64_t> lastDrainedReadbackSeqId{0u};
  // Unix-authoritative highest present ordinal observed while ingesting
  // SharedCommandRing slots (defends against forged PE producerPresentOrdinal).
  std::atomic<std::uint64_t> lastIngestedPresentOrdinal{0u};
  struct PendingReadbackDestination {
    std::shared_ptr<dxmt9::core::Surface> surface;
    dxmt9::core::TextureHandle ownerTextureHandle{};
    std::uint32_t ownerSlice = 0u;
    std::uint32_t ownerMip = 0u;
  };
  std::mutex pendingReadbackMutex;
  std::vector<PendingReadbackDestination> pendingReadbackDestinations
      DXMT9_GUARDED_BY(pendingReadbackMutex);
  // C35: weak registry of TextureUploadSyncState instances woken on fail-stop
  // or shutdown so single-threaded Reset->drainAllDeferredUnixReleasesLocked()
  // cannot deadlock waiting for queued texture uploads.
  std::mutex uploadWaitersMutex;
  std::vector<std::weak_ptr<struct TextureUploadSyncState>> uploadWaiters
      DXMT9_GUARDED_BY(uploadWaitersMutex);
  bool isDirectQueueFailStopped() const noexcept;
  void registerUploadSync(const std::shared_ptr<struct TextureUploadSyncState>& sync) noexcept;
  void wakeUploadWaitersOnFailStop() noexcept;
  struct PendingManagedPatchFlush {
    std::uint64_t afterProducerSeq = 0u;
    std::shared_ptr<dxmt9::core::Buffer> obj;
    std::shared_ptr<const dxmt9::resources::ManagedPendingPatchPayload> payload;
  };
  // Coalesced partial Lock/Unlock dirty-range patches for GPU-busy MANAGED buffers.
  // Fast-path guarded by atomic `hasDirtyManagedPatches` (zero cost when empty).
  // Lock order: `managedPatchFlushMutex` (outer) -> `dirtyManagedPatchesMutex` (inner);
  // never hold `dirtyManagedPatchesMutex` across `patchManagedBufferRangesGpu`.
  std::mutex managedPatchFlushMutex;
  std::atomic<bool> managedPatchFlushContended{false};
  std::atomic<bool> hasDirtyManagedPatches{false};
  std::mutex dirtyManagedPatchesMutex;
  std::vector<D9CBuffer*> dirtyManagedPatchBuffers DXMT9_GUARDED_BY(dirtyManagedPatchesMutex);
  std::deque<PendingManagedPatchFlush> deferredManagedPatchFlushes
      DXMT9_GUARDED_BY(dirtyManagedPatchesMutex);
  // Persistent static WRITEONLY buffers tracked for opt-in d3d9.drawTimeUpload.
  std::atomic<bool> hasDrawTimeUploadBuffers{false};
  std::mutex drawTimeUploadMutex;
  std::vector<D9CBuffer*> drawTimeUploadBuffers DXMT9_GUARDED_BY(drawTimeUploadMutex);

  std::uint32_t allocSharedQuerySlot() noexcept {
    if (!sharedQueryTable || !sharedQueryTable->slots) {
      return D9C_SHARED_QUERY_INVALID_SLOT;
    }
    std::lock_guard lock(sharedQueryTableMutex);
    if (sharedQueryFreeSlots.empty()) {
      return D9C_SHARED_QUERY_INVALID_SLOT;
    }
    const std::uint32_t idx = sharedQueryFreeSlots.back();
    sharedQueryFreeSlots.pop_back();
    return idx;
  }

  void releaseSharedQuerySlot(std::uint32_t idx) noexcept {
    if (!sharedQueryTable || !sharedQueryTable->slots ||
        idx >= D9CSharedQueryTableStorage::kSlotCount) {
      return;
    }
    auto* spin = &sharedQueryTable->locks[idx];
    while (spin->test_and_set(std::memory_order_acquire)) {
    }
    auto* slot = &sharedQueryTable->slots[idx];
    const auto nextTok = __atomic_load_n(&slot->activeToken, __ATOMIC_RELAXED) + 2u;
    __atomic_store_n(&slot->activeToken, nextTok, __ATOMIC_RELEASE);
    __atomic_store_n(&slot->readyGen, 0u, __ATOMIC_RELEASE);
    spin->clear(std::memory_order_release);
    std::lock_guard lock(sharedQueryTableMutex);
    sharedQueryFreeSlots.push_back(idx);
  }

  explicit D9CDevice(std::shared_ptr<dxmt9::core::Device> d) : coreDev(std::move(d)) {}
  explicit D9CDevice(std::nullptr_t) : coreDev(nullptr) {}
  // Drains the direct queue before releasing the provider.
  ~D9CDevice();

  dxmt9::core::Device& dev() { return *coreDev; }
};

struct D9CSwapChain {
  std::shared_ptr<dxmt9::core::SwapChain> obj;
  std::atomic<uint32_t> refs{1};
  D9CDevice* owner = nullptr;

  explicit D9CSwapChain(std::shared_ptr<dxmt9::core::SwapChain> sc) : obj(std::move(sc)) {}
};

struct TextureUploadSyncState {
  std::atomic<uint32_t> totalPending{0u};
  std::mutex mutex;
  std::condition_variable cv;
  uint64_t pendingSubresourceMask DXMT9_GUARDED_BY(mutex) = 0u;
  uint32_t pendingOverflowCount DXMT9_GUARDED_BY(mutex) = 0u;

  void markPending(uint32_t subresource) noexcept {
    std::lock_guard lock(mutex);
    if (subresource < 64u) {
      pendingSubresourceMask |= (1ull << subresource);
    } else {
      ++pendingOverflowCount;
    }
    totalPending.fetch_add(1u, std::memory_order_release);
  }

  void markCompleted(uint32_t subresource) noexcept {
    {
      std::lock_guard lock(mutex);
      if (subresource < 64u) {
        pendingSubresourceMask &= ~(1ull << subresource);
      } else if (pendingOverflowCount != 0u) {
        --pendingOverflowCount;
      }
      totalPending.fetch_sub(1u, std::memory_order_release);
    }
    cv.notify_all();
  }

  void notifyFailStop() noexcept {
    {
      std::lock_guard lock(mutex);
    }
    cv.notify_all();
  }

  void waitSubresource(uint32_t subresource, const D9CDevice* device = nullptr) noexcept {
    if (totalPending.load(std::memory_order_acquire) == 0u ||
        (device && device->isDirectQueueFailStopped())) {
      return;
    }
    dxmt9::ScopedUniqueLock lock(mutex);
    dxmt9::tracing::TraceScope trace;
    if (dxmt9::tracing::enabled()) {
      trace = dxmt9::tracing::TraceScope(
          static_cast<uint8_t>(dxmt9::tracing::Category::Wait),
          static_cast<uint16_t>(dxmt9::tracing::EventId::UploadWaitBegin),
          static_cast<uint16_t>(dxmt9::tracing::EventId::UploadWaitEnd), 0u, subresource);
    }
    cv.wait(lock.native(), [&]() DXMT9_REQUIRES(mutex) {
      return (subresource < 64u ? (pendingSubresourceMask & (1ull << subresource)) == 0u
                                : pendingOverflowCount == 0u) ||
             (device && device->isDirectQueueFailStopped());
    });
  }

  void waitAll(const D9CDevice* device = nullptr) noexcept {
    if (totalPending.load(std::memory_order_acquire) == 0u ||
        (device && device->isDirectQueueFailStopped())) {
      return;
    }
    std::unique_lock lock(mutex);
    dxmt9::tracing::TraceScope trace;
    if (dxmt9::tracing::enabled()) {
      trace = dxmt9::tracing::TraceScope(
          static_cast<uint8_t>(dxmt9::tracing::Category::Wait),
          static_cast<uint16_t>(dxmt9::tracing::EventId::UploadWaitBegin),
          static_cast<uint16_t>(dxmt9::tracing::EventId::UploadWaitEnd), 0u, 0u);
    }
    cv.wait(lock, [&] {
      return totalPending.load(std::memory_order_acquire) == 0u ||
             (device && device->isDirectQueueFailStopped());
    });
  }
};

struct D9CTexture {
  std::shared_ptr<dxmt9::core::Texture> obj;
  D9CDevice* device;
  D9CWireObjectIdentity wireIdentity{};
  std::atomic<uint32_t> refs{1};
  dxmt9::d3d9::devicec::ShadowLock wow64Lock0{};
  bool wow64Lock0Active = false;
  uint64_t lockedLevelMask = 0u;
  uint64_t readOnlyLockedLevelMask = 0u;
  std::unordered_map<uint32_t, dxmt9::d3d9::devicec::ShadowLock> wow64LocksOverflow;
  std::unordered_set<uint32_t> lockedLevelsOverflow;
  std::unordered_set<uint32_t> readOnlyLockedLevelsOverflow;

  bool isLevelLocked(uint32_t level) const noexcept {
    return level < 64u ? (lockedLevelMask & (1ull << level)) != 0u
                       : lockedLevelsOverflow.contains(level);
  }
  bool isLevelReadOnlyLocked(uint32_t level) const noexcept {
    return level < 64u ? (readOnlyLockedLevelMask & (1ull << level)) != 0u
                       : readOnlyLockedLevelsOverflow.contains(level);
  }
  void markLevelLocked(uint32_t level, bool readOnly) {
    if (level < 64u) {
      const uint64_t bit = 1ull << level;
      lockedLevelMask |= bit;
      if (readOnly) {
        readOnlyLockedLevelMask |= bit;
      } else {
        readOnlyLockedLevelMask &= ~bit;
      }
      return;
    }
    lockedLevelsOverflow.insert(level);
    if (readOnly) {
      readOnlyLockedLevelsOverflow.insert(level);
    } else {
      readOnlyLockedLevelsOverflow.erase(level);
    }
  }
  bool clearLevelLocked(uint32_t level, bool* outWasReadOnly = nullptr) {
    if (level < 64u) {
      const uint64_t bit = 1ull << level;
      if ((lockedLevelMask & bit) == 0u) {
        return false;
      }
      lockedLevelMask &= ~bit;
      const bool wasReadOnly = (readOnlyLockedLevelMask & bit) != 0u;
      readOnlyLockedLevelMask &= ~bit;
      if (outWasReadOnly) {
        *outWasReadOnly = wasReadOnly;
      }
      return true;
    }
    if (!lockedLevelsOverflow.erase(level)) {
      return false;
    }
    const bool wasReadOnly = readOnlyLockedLevelsOverflow.erase(level) != 0u;
    if (outWasReadOnly) {
      *outWasReadOnly = wasReadOnly;
    }
    return true;
  }
  dxmt9::d3d9::devicec::ShadowLock* findWow64Lock(uint32_t level) noexcept {
    if (level == 0u) {
      return wow64Lock0Active ? &wow64Lock0 : nullptr;
    }
    auto it = wow64LocksOverflow.find(level);
    return it != wow64LocksOverflow.end() ? &it->second : nullptr;
  }
  dxmt9::d3d9::devicec::ShadowLock& acquireWow64Lock(uint32_t level) {
    if (level == 0u) {
      wow64Lock0Active = true;
      return wow64Lock0;
    }
    return wow64LocksOverflow[level];
  }
  void eraseWow64Lock(uint32_t level) noexcept {
    if (level == 0u) {
      wow64Lock0 = {};
      wow64Lock0Active = false;
    } else {
      wow64LocksOverflow.erase(level);
    }
  }
  uint32_t d3dFormat = 0;
  bool palettized = false;
  bool sharedOpened = false;
  std::vector<std::vector<uint8_t>> p8Levels;
  std::array<uint32_t, 256> p8Palette{};
  std::atomic<bool> everAdmittedToDirectWire{false};
  std::atomic<uint64_t> writtenLevelMask{0u};
  std::shared_ptr<TextureUploadSyncState> uploadSync;

  std::shared_ptr<TextureUploadSyncState> ensureUploadSync() {
    if (!uploadSync) {
      uploadSync = std::make_shared<TextureUploadSyncState>();
      if (device) {
        device->registerUploadSync(uploadSync);
      }
    }
    return uploadSync;
  }
  void waitPendingSubresourceUpload(uint32_t level) const noexcept {
    if (uploadSync) {
      uploadSync->waitSubresource(level, device);
    }
  }
  void waitAllPendingUploads() const noexcept {
    if (uploadSync) {
      uploadSync->waitAll(device);
    }
  }

  D9CTexture(std::shared_ptr<dxmt9::core::Texture> o, D9CDevice* d) : obj(std::move(o)), device(d) {
    if (obj && (obj->desc().usage &
                (dxmt9::core::UsageRenderTarget | dxmt9::core::UsageDepthStencil)) != 0u) {
      writtenLevelMask.store(~0ull, std::memory_order_release);
    }
    if (device) {
      wireIdentity = device->wireObjects.insert(D9C_CHUNK_HANDLE_KIND_TEXTURE, this);
      if (device->directWireEnabled && obj) {
        device->directTextureLods.set(obj->handle().value, obj->lod());
        device->directMetadataEpoch.fetch_add(1u, std::memory_order_release);
      }
    }
  }

  ~D9CTexture() {
    if (device && device->directWireEnabled && obj) {
      device->directTextureLods.erase(obj->handle().value);
      device->directMetadataEpoch.fetch_add(1u, std::memory_order_release);
    }
    if (device && wireIdentity.objectId != 0u) {
      device->wireObjects.erase(wireIdentity, this);
    }
  }
};

void dxmt9c_expand_palettized_subresource(D9CTexture* texture, uint32_t subresource);

// Copies one palettized subresource's INDEX shadow between two textures and
// re-expands the destination through the DESTINATION's palette. Returns false
// when the pair is not a palettized-to-palettized copy this can serve, in
// which case the caller must fall back to its normal path.
bool dxmt9c_copy_palettized_subresource(D9CTexture* srcTexture, uint32_t srcSubresource,
                                        D9CTexture* dstTexture, uint32_t dstSubresource,
                                        const D9CRect* srcRect, const D9CRect* dstPoint);

struct D9CBuffer {
  std::shared_ptr<dxmt9::core::Buffer> obj;
  D9CDevice* device = nullptr;
  D9CWireObjectIdentity wireIdentity{};
  std::atomic<uint32_t> refs{1};
  dxmt9::d3d9::devicec::ShadowLock wow64Lock;
  D9CBufferDesc desc{};
  bool lastLockReadOnly = false;
  bool sharedOpened = false;
  uint32_t lastLockOffset = 0;
  uint32_t lastLockSize = 0;
  uint32_t lastLockFlags = 0;
  bool lastLockSucceeded = false;
  bool written = false;
  dxmt9::d3d9::generated::ProviderBufferLockMode lockMode =
      dxmt9::d3d9::generated::ProviderBufferLockMode::None;
  bool inDeviceDirtyManagedList = false;
  bool drawTimeUploadPending = false;
  bool inDeviceDrawTimeUploadList = false;
  std::uint8_t drawTimeUploadCleanSubmits = 0u;
  dxmt9::d3d9::devicec::Low4GBAllocation drawTimeUploadLow4{};
  std::vector<std::uint8_t> drawTimeUploadCpu{};
  std::vector<std::uint8_t> drawTimeUploadLastUploaded{};
  const std::uint8_t* managedPartialPatchSrc = nullptr;
  const std::uint8_t* managedPartialPatchBackingPtr = nullptr;
  bool managedPartialPatchHasPendingGpuPatches = false;
  const std::uint8_t* directUmaManagedBackingPtr = nullptr;
  dxmt9::resources::ManagedDirtyRangeMerger managedDirtyRanges{};
  std::uint64_t managedDirtyAfterProducerSeq = 0u;
  dxmt9::d3d9::devicec::Low4GBRemap managedUmaRemap{};
  dxmt9::d3d9::devicec::Low4GBAllocation managedPartialPatchLow4{};
  std::vector<std::uint8_t> managedPartialPatchHeap{};
  std::array<dxmt9::d3d9::devicec::Low4GBRemap, D9C_BUFFER_DIRECT_RING_MAX_SLABS>
      directRingRemaps{};
  std::array<std::uint64_t, D9C_BUFFER_DIRECT_RING_MAX_SLABS> directRingSlabAddrs{};
  std::array<dxmt9::resources::DirectRingSlabMetalMeta, D9C_BUFFER_DIRECT_RING_MAX_SLABS>
      directRingSlabMetalMeta{};
  std::uint32_t directRingSlabCount = 0u;
  std::uint32_t directRingSlabSize = 0u;
  std::size_t directRingReservedVaBytes = 0u;

  bool mayHaveVersionedBacking() const noexcept {
    // Matches Pool::BufferRecord::hasVersionedBacking() (Managed or Default+Dynamic).
    // D9CBuffer::desc stores raw D3D9 D3DPOOL_* and D3DUSAGE_* flags
    // (D3DUSAGE_DYNAMIC = 0x200), NOT normalized dxmt9::core::Usage* bits
    // (where core::UsageDynamic == 0x8 collides with D3DUSAGE_WRITEONLY).
    return dxmt9::d3d9::generated::d3d9BufferMayHaveVersionedBacking(desc.pool, desc.usage);
  }

  explicit D9CBuffer(std::shared_ptr<dxmt9::core::Buffer> o, D9CDevice* d = nullptr)
      : obj(std::move(o)), device(d) {
    if (device) {
      wireIdentity = device->wireObjects.insert(D9C_CHUNK_HANDLE_KIND_BUFFER, this);
    }
  }

  ~D9CBuffer() {
    if (device && device->directWireEnabled && obj) {
      device->directIndexTypes.erase(obj->handle().value);
      device->directMetadataEpoch.fetch_add(1u, std::memory_order_release);
    }
    if (device && wireIdentity.objectId != 0u) {
      device->wireObjects.erase(wireIdentity, this);
    }
  }
};

struct D9CSurface {
  std::shared_ptr<dxmt9::core::Surface> obj;
  D9CDevice* device{nullptr};
  D9CWireObjectIdentity wireIdentity{};
  D9CTexture* ownerTex{nullptr};
  uint32_t ownerLevel = 0;
  std::atomic<uint32_t> refs{1};
  dxmt9::d3d9::devicec::ShadowLock wow64Lock;
  bool locked = false;
  bool readOnlyLocked = false;
  bool written = false;
  bool sharedOpened = false;
  std::atomic<bool> everAdmittedToDirectWire{false};

  explicit D9CSurface(std::shared_ptr<dxmt9::core::Surface> o, D9CTexture* owner = nullptr,
                      uint32_t level = 0, D9CDevice* d = nullptr)
      : obj(std::move(o)),
        device(d       ? d
               : owner ? owner->device
                       : nullptr),
        ownerTex(owner),
        ownerLevel(level) {
    if (device) {
      wireIdentity = device->wireObjects.insert(D9C_CHUNK_HANDLE_KIND_SURFACE, this);
    }
  }

  ~D9CSurface() {
    if (device && wireIdentity.objectId != 0u) {
      device->wireObjects.erase(wireIdentity, this);
    }
  }
};

struct D9CShader {
  dxmt9::core::ShaderRef ref;
  std::vector<uint32_t> bytecodeWords;
  D9CDevice* device = nullptr;
  D9CWireObjectIdentity wireIdentity{};
  std::uint64_t denseId = 0u;
  std::atomic<uint32_t> refs{1};

  explicit D9CShader(D9CDevice* d = nullptr) : device(d) {
    if (device) {
      wireIdentity = device->wireObjects.insert(D9C_CHUNK_HANDLE_KIND_SHADER, this);
      if (device->directWireEnabled) {
        denseId = device->directShaders.insert(this);
        device->directMetadataEpoch.fetch_add(1u, std::memory_order_release);
      }
    }
  }

  ~D9CShader() {
    if (device && device->directWireEnabled && denseId != 0u) {
      device->directShaders.erase(denseId, this);
      device->directMetadataEpoch.fetch_add(1u, std::memory_order_release);
    }
    if (device && wireIdentity.objectId != 0u) {
      device->wireObjects.erase(wireIdentity, this);
    }
  }
};

struct D9CVertexDecl {
  std::vector<dxmt9::core::VertexElement> elements;
  std::vector<D9CVertexElement> raw;
  D9CDevice* device = nullptr;
  D9CWireObjectIdentity wireIdentity{};
  std::uint64_t denseId = 0u;
  std::atomic<uint32_t> refs{1};

  explicit D9CVertexDecl(D9CDevice* d = nullptr) : device(d) {
    if (device) {
      wireIdentity = device->wireObjects.insert(D9C_CHUNK_HANDLE_KIND_VERTEX_DECL, this);
      if (device->directWireEnabled) {
        denseId = device->directVertexDecls.insert(this);
        device->directMetadataEpoch.fetch_add(1u, std::memory_order_release);
      }
    }
  }

  ~D9CVertexDecl() {
    if (device && device->directWireEnabled && denseId != 0u) {
      device->directVertexDecls.erase(denseId, this);
      device->directMetadataEpoch.fetch_add(1u, std::memory_order_release);
    }
    if (device && wireIdentity.objectId != 0u) {
      device->wireObjects.erase(wireIdentity, this);
    }
  }
};

// Direct query issue publishes an owned snapshot before queue completion.
struct D9CQueryPollState {
  std::mutex mutex;
  dxmt9::core::QueryPollSnapshot snapshot;
  std::atomic<std::uint64_t> admittedIssueCount{0};
  std::atomic<std::uint64_t> encodedIssueCount{0};
  std::atomic<std::uint64_t> admittedMaxOrdinal{0};
  std::atomic<std::uint64_t> admittedMaxSeq{0};
  bool isConstant = false;
};

struct D9CQuery {
  std::shared_ptr<dxmt9::core::Query> obj;
  D9CDevice* device{nullptr};
  D9CWireObjectIdentity wireIdentity{};
  std::uint64_t denseId = 0u;
  std::atomic<uint32_t> refs{1};
  std::shared_ptr<D9CQueryPollState> pollState;
  std::uint32_t sharedSlotIndex = D9C_SHARED_QUERY_INVALID_SLOT;
  std::uint64_t unixEndGen = 0u;
  bool sharedBeginBound = false;
  static constexpr std::size_t kTimestampResultRingSize = 4u;
  std::array<dxmt9::query::TimestampResultRef, kTimestampResultRingSize> timestampResultRing_{};
  std::size_t timestampResultRingCursor_ = 0u;

  dxmt9::query::TimestampResultRef acquireTimestampResult() {
    for (std::size_t i = 0u; i < kTimestampResultRingSize; ++i) {
      const std::size_t idx = (timestampResultRingCursor_ + i) % kTimestampResultRingSize;
      auto& slot = timestampResultRing_[idx];
      if (!slot) {
        slot = std::make_shared<dxmt9::query::TimestampResult>();
        timestampResultRingCursor_ = (idx + 1u) % kTimestampResultRingSize;
        return slot;
      }
      if (slot.use_count() == 1 && slot->ready.load(std::memory_order_acquire)) {
        slot->reset();
        timestampResultRingCursor_ = (idx + 1u) % kTimestampResultRingSize;
        return slot;
      }
    }
    return std::make_shared<dxmt9::query::TimestampResult>();
  }

  D9CQuery() = default;

  D9CQuery(std::shared_ptr<dxmt9::core::Query> o, D9CDevice* d) : obj(std::move(o)), device(d) {
    pollState = std::make_shared<D9CQueryPollState>();
    if (device && obj) {
      pollState->snapshot = device->dev().captureQueryPollSnapshot(obj);
      pollState->isConstant = pollState->snapshot.constant();
    }
    if (device) {
      wireIdentity = device->wireObjects.insert(D9C_CHUNK_HANDLE_KIND_QUERY, this);
      if (device->directWireEnabled) {
        if (device->sharedQueryTable && obj &&
            (obj->type() == dxmt9::core::QueryType::Occlusion ||
             obj->type() == dxmt9::core::QueryType::Event ||
             obj->type() == dxmt9::core::QueryType::Timestamp)) {
          sharedSlotIndex = device->allocSharedQuerySlot();
        }
        denseId = device->directQueries.insert(this);
      }
    }
  }

  ~D9CQuery() {
    if (device && device->directWireEnabled && denseId != 0u) {
      device->directQueries.erase(denseId, this);
    }
    if (device && sharedSlotIndex != D9C_SHARED_QUERY_INVALID_SLOT) {
      device->releaseSharedQuerySlot(sharedSlotIndex);
      sharedSlotIndex = D9C_SHARED_QUERY_INVALID_SLOT;
    }
    if (device && wireIdentity.objectId != 0u) {
      device->wireObjects.erase(wireIdentity, this);
    }
  }
};

namespace dxmt9::d3d9 {
bool drainDirectQueue(D9CDevice* device);
struct SharedUploadChunkRecordInput {
  const D9CBufferRangeUpload* ranges = nullptr;
  std::uint32_t rangeCount = 0u;
  std::uint64_t newProducerCursor = dxmt9::d3d9::kSharedUploadNoAdvance;
  std::uint32_t recordIndex = 0u;
  std::span<const std::uint8_t> zeroCopyEligible{};
};
// Batched chunk preparation: acquires bufferArena_ once across all upload
// records in a chunk instead of once per COMMIT_SHARED_UPLOAD_RANGES record.
bool prepareSharedUploadRingChunkBatchForIngress(
    D9CDevice* device, std::span<const SharedUploadChunkRecordInput> records,
    std::vector<dxmt9::direct_wire::DirectInStreamUpload>& outUploads,
    bool* outAnyZeroCopy = nullptr, std::uint64_t replayToken = 0u) noexcept;
}  // namespace dxmt9::d3d9
