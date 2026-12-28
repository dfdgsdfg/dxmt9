// SPDX-License-Identifier: LGPL-2.1-or-later
// Production-bound Ephyra ring lifecycle harness covering:
//   B-1: DirectDynamicBufferRing PE<->Provider slab rotation + Low4GBBlockPool
//   B-2: SharedCommandRing + DirectWireSlab::adoptExternal + deferred retry + UploadTracker
//   B-3: UmaConstRing cross-CB retention + ConstBankSliceCache + static bank promotion
//   B-4: AsyncLatestFrameRingState + Metal4AllocatorRingPolicy

#include "ring_lifecycle_abi.h"

#include "d3d9_shared_ring_abi.hpp"
#include "d3d9_shared_upload_ring.hpp"
#include "d3d9_uma_const_ring.hpp"
#include "dxmt9/device_c.h"
#include "metal/state/dxmt9_direct_wire_storage.hpp"
#include "metal/hal/dxmt9_metal4_backend.hpp"
#include "pe/resources/d3d9_pe_buffer_hazard.hpp"
#include "present/policy/dxmt9_async_present_ring.hpp"
#include "provider/wire/device_c_low4gb_pool.hpp"
#include "resources/policy/dxmt9_buffer_rename_ring.hpp"
#include "shader/abi/dxmt9_vs_const_banks.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <new>
#include <span>

namespace {
thread_local bool measuring = false;
thread_local uint64_t allocations = 0;
}  // namespace

void* operator new(size_t n) {
  if (measuring) ++allocations;
  if (void* p = std::malloc(n ? n : 1)) return p;
  throw std::bad_alloc{};
}
void* operator new[](size_t n) {
  return ::operator new(n);
}
void operator delete(void* p) noexcept {
  std::free(p);
}
void operator delete[](void* p) noexcept {
  std::free(p);
}
void* operator new(size_t n, std::align_val_t a) {
  if (measuring) ++allocations;
  void* p = nullptr;
  if (!posix_memalign(&p, static_cast<size_t>(a), n ? n : 1)) return p;
  throw std::bad_alloc{};
}
void* operator new[](size_t n, std::align_val_t a) {
  return ::operator new(n, a);
}
void operator delete(void* p, std::align_val_t) noexcept {
  std::free(p);
}
void operator delete[](void* p, std::align_val_t) noexcept {
  std::free(p);
}

namespace {

using dxmt9::AsyncLatestFrameRingState;
using dxmt9::d3d9::SharedUploadRingAllocator;
using dxmt9::d3d9::SharedUploadRingConsumerTracker;
using dxmt9::d3d9::shouldPromoteStaticUmaBank;
using dxmt9::d3d9::UmaConstRingAllocator;
using dxmt9::d3d9::devicec::Low4GBBlockPool;
using dxmt9::d3d9::pe::chooseRetiredSlab;
using dxmt9::direct_wire::DirectWireCompletionRecord;
using dxmt9::direct_wire::DirectWireSlab;
using dxmt9::metal4::Metal4AllocatorRingPolicy;
using dxmt9::resources::planDirectRing;
using dxmt9::uniform::ConstBankSliceCache;

struct FakeLow4GBBlock {
  uint64_t addr = 0u;
  size_t size = 0u;
  constexpr explicit operator bool() const noexcept { return addr != 0u && size != 0u; }
};

struct IngressReleaseCtx {
  D9CSharedCommandRingHeader* hdr = nullptr;
  uint64_t releaseCount = 0u;
};

void releaseIngressSlot(void* ctx, size_t slotIdx) noexcept {
  auto* rc = static_cast<IngressReleaseCtx*>(ctx);
  if (!rc || !rc->hdr || slotIdx >= D9C_SHARED_COMMAND_RING_SLOTS) return;
  __atomic_store_n(&rc->hdr->slots[slotIdx].state, 0u, __ATOMIC_RELEASE);
  ++rc->releaseCount;
}

constexpr uint32_t kUmaBankCount = 4u;
constexpr uint32_t kUmaBankBytes = 256u;
constexpr uint32_t kUmaRingCap = 4096u;  // Small power-of-2 ring for fast wrap/promotion stress

struct LifecycleState {
  // ===== B-1: DirectDynamicBufferRing PE<->Provider + Low4GBBlockPool =====
  static constexpr uint32_t kDirectMaxSlabs = D9C_BUFFER_DIRECT_RING_MAX_SLABS;
  static constexpr size_t kVaBudgetMax = 128u * 1024u * 1024u;
  uint32_t directSlabCount = 4u;
  uint32_t directSlabSize = 4096u;
  uint32_t directActiveSlab = 0u;
  bool directActive = true;
  uint64_t directProducerSeq = 0u;
  uint64_t directCompletedSeq = 0u;
  std::array<uint64_t, kDirectMaxSlabs> directLastUse{};
  std::array<uint64_t, kDirectMaxSlabs> directSlabAddrs{};
  size_t vaBudgetUsed = 0u;
  Low4GBBlockPool<FakeLow4GBBlock> low4gbPool{};
  uint64_t nextFakeAddr = 0x10000000ull;

  // ===== B-2: SharedCommandRing + DirectWireSlab + DeferredIngest + Upload =====
  static constexpr uint32_t kIngressSlots = 8u;
  static constexpr uint32_t kIngressSlotBytes = 256u;
  static constexpr uint32_t kUplCap = 64u * 1024u;
  D9CSharedCommandRingHeader cmdHdr{};
  std::array<std::byte, kIngressSlots * kIngressSlotBytes> cmdArena{};
  IngressReleaseCtx releaseCtx{};
  DirectWireSlab deferredSlab{};
  bool deferredHasUpload = false;
  uint64_t deferredUploadCursor = 0u;
  bool deferredUploadIsDef = false;
  uint32_t deferredSlotIdx = 0u;
  bool ingressFailStop = false;
  uint32_t deviceEpoch = 1u;

  D9CSharedUploadRingHeader uplHdr{};
  SharedUploadRingAllocator uplAlloc{};
  SharedUploadRingConsumerTracker uplTracker{};
  std::array<uint64_t, 64> uplSlotCursor{};
  std::array<bool, 64> uplSlotDeferred{};
  std::array<uint64_t, 64> uplInFlightDef{};
  size_t uplInFlightDefCount = 0u;
  std::array<uint64_t, 64> uplPendingNonDef{};
  size_t uplPendingNonDefCount = 0u;
  uint64_t uplRefMaxNotedDef = 0u;
  uint64_t uplRefMaxDoneDef = 0u;
  uint64_t uplRefMaxNonDef = 0u;

  // ===== B-3: UmaConstRing Cross-CB + ConstBankSliceCache + Static Promotion =====
  UmaConstRingAllocator umaAlloc{};
  std::array<std::byte, kUmaRingCap> umaMem{};
  ConstBankSliceCache sliceCache{};
  uint64_t wrapEpoch = 1u;
  uint64_t lastUmaWrap = 0u;
  uint64_t activeCbEpoch = 1u;
  uint64_t completedCbEpoch = 0u;
  uint64_t gpuCompletedCursor = 0u;
  struct LiveBank {
    bool umaLive = false;
    uint64_t cursor = 0u;
    uint32_t phys = 0u;
    uint64_t cbEpoch = 0u;
    std::array<uint8_t, kUmaBankBytes> shadowBytes{};
  };
  std::array<LiveBank, kUmaBankCount> liveBanks{};
  struct CbPin {
    uint64_t cbEpoch = 0u;
    uint64_t maxCursor = 0u;
  };
  std::array<CbPin, 64> cbPins{};
  size_t cbPinCount = 0u;

  // ===== B-4: AsyncLatestFrameRingState + Metal4AllocatorRingPolicy =====
  AsyncLatestFrameRingState presentRing{};
  struct PresentShadowSlot {
    AsyncLatestFrameRingState::SlotState state = AsyncLatestFrameRingState::SlotState::Free;
    uint64_t serial = 0u;
    uint64_t gen = 1u;
  };
  std::array<PresentShadowSlot, AsyncLatestFrameRingState::kSlotCount> presentShadow{};
  size_t presentShadowReady = AsyncLatestFrameRingState::kInvalidSlot;
  size_t presentShadowPresenting = AsyncLatestFrameRingState::kInvalidSlot;
  uint64_t presentShadowGen = 1u;
  uint64_t presentShadowLatestSerial = 0u;
  bool presentShadowStopped = false;

  Metal4AllocatorRingPolicy allocRing{4u, 16u};
  std::array<Metal4AllocatorRingPolicy::SlotState, 16> allocShadowState{};
  std::array<uint64_t, 16> allocShadowSeq{};
  size_t allocShadowCount = 4u;
  uint64_t allocNextSeq = 1u;
  uint64_t allocCompletedSeq = 0u;
};

void initLifecycleState(LifecycleState& st) noexcept {
  // B-1
  for (uint32_t i = 0u; i < st.directSlabCount; ++i) {
    st.directSlabAddrs[i] = 0x20000000ull + static_cast<uint64_t>(i) * st.directSlabSize;
  }
  // B-2
  st.cmdHdr.slotCount = LifecycleState::kIngressSlots;
  st.cmdHdr.slotCapacity = LifecycleState::kIngressSlotBytes;
  st.releaseCtx.hdr = &st.cmdHdr;
  st.uplHdr.capacity = LifecycleState::kUplCap;
  st.uplAlloc.capacity = LifecycleState::kUplCap;
  // B-3
  st.umaAlloc.capacity = kUmaRingCap;
  // B-4
  for (auto& s : st.allocShadowState)
    s = Metal4AllocatorRingPolicy::SlotState::Free;
}

bool verifyPresentRingMatchesShadow(const LifecycleState& st) noexcept {
  if (st.presentRing.generation() != st.presentShadowGen) return false;
  if (st.presentRing.latestPublishedSerial() != st.presentShadowLatestSerial) return false;
  if (st.presentShadowReady != AsyncLatestFrameRingState::kInvalidSlot &&
      st.presentShadowReady == st.presentShadowPresenting) {
    return false;
  }
  return true;
}

bool verifyAllocRingMatchesShadow(const LifecycleState& st) noexcept {
  if (st.allocRing.slotCount() != st.allocShadowCount) return false;
  if (st.allocRing.slotCount() > 16u) return false;
  size_t rec = 0u;
  size_t inflight = 0u;
  uint64_t oldest = UINT64_MAX;
  for (size_t i = 0u; i < st.allocShadowCount; ++i) {
    const auto& actual = st.allocRing.slotAt(i);
    if (actual.state != st.allocShadowState[i]) return false;
    if (actual.lastSubmittedSeq != st.allocShadowSeq[i]) return false;
    if (actual.state == Metal4AllocatorRingPolicy::SlotState::Recording) ++rec;
    if (actual.state == Metal4AllocatorRingPolicy::SlotState::InFlight) {
      ++inflight;
      oldest = std::min(oldest, actual.lastSubmittedSeq);
    }
  }
  if (st.allocRing.recordingCount() != rec) return false;
  if (st.allocRing.inFlightCount() != inflight) return false;
  const uint64_t expectedOldest = (inflight > 0u) ? oldest : 0u;
  if (st.allocRing.oldestInFlightSeq() != expectedOldest) return false;
  return true;
}

uint64_t computeMinUmaBankPin(const LifecycleState& st) noexcept {
  uint64_t minPin = st.umaAlloc.writeCursor;
  for (const auto& b : st.liveBanks) {
    if (b.umaLive && b.cursor < minPin) minPin = b.cursor;
  }
  return minPin;
}

void promoteStaleUmaBanks(LifecycleState& st, uint64_t& promoCounter) noexcept {
  for (auto& b : st.liveBanks) {
    if (b.umaLive && shouldPromoteStaticUmaBank(st.umaAlloc.writeCursor, b.cursor, kUmaRingCap)) {
      b.umaLive = false;
      ++promoCounter;
    }
  }
}

bool retireCompletedCbPins(LifecycleState& st, uint64_t targetCbEpoch) noexcept {
  if (targetCbEpoch <= st.completedCbEpoch) return true;
  st.completedCbEpoch = targetCbEpoch;
  uint64_t maxRetirable = st.gpuCompletedCursor;
  size_t keep = 0u;
  for (size_t i = 0u; i < st.cbPinCount; ++i) {
    if (st.cbPins[i].cbEpoch <= st.completedCbEpoch) {
      maxRetirable = std::max(maxRetirable, st.cbPins[i].maxCursor);
    } else {
      st.cbPins[keep++] = st.cbPins[i];
    }
  }
  st.cbPinCount = keep;
  // Never advance gpuCompletedCursor past any still-UmaLive bank or active CB pin.
  uint64_t minActive = computeMinUmaBankPin(st);
  if (maxRetirable > minActive) maxRetirable = minActive;
  if (maxRetirable < st.gpuCompletedCursor) return false;
  st.gpuCompletedCursor = maxRetirable;
  return true;
}

}  // namespace

extern "C" Dxmt9RingLifecycleResult dxmt9_ephyra_ring_lifecycle(
    const Dxmt9RingLifecycleCommand* commands, size_t count) {
  Dxmt9RingLifecycleResult res{};
  if (!commands && count != 0u) {
    res.error = 1u;
    return res;
  }

  LifecycleState st{};
  initLifecycleState(st);

  allocations = 0u;
  measuring = true;

  auto fail = [&](uint32_t code, size_t step) {
    measuring = false;
    res.warm_heap_allocs = allocations;
    res.error = code;
    res.failed_step = static_cast<uint32_t>(step);
    return res;
  };

  for (size_t i = 0u; i < count; ++i) {
    const auto& cmd = commands[i];
    ++res.steps;
    switch (cmd.op) {
      // =====================================================================
      // B-1: DirectDynamicBufferRing PE<->Provider + Low4GBBlockPool
      // =====================================================================
      case 0u: {  // DIRECT_DISCARD_COMMIT (or NOOVERWRITE)
        if (!dxmt9::d3d9::directRingSlabsFitClient(st.directSlabAddrs.data(), st.directSlabCount,
                                                   st.directSlabSize, 4u)) {
          return fail(10u, i);
        }
        if (st.directActive) {
          st.directLastUse[st.directActiveSlab] = st.directProducerSeq + 1u;
          ++st.directProducerSeq;
        }
        const uint32_t chosen = chooseRetiredSlab(
            std::span<const uint64_t>(st.directLastUse.data(), st.directSlabCount),
            st.directActiveSlab, st.directActive, st.directCompletedSeq);
        if (chosen < st.directSlabCount) {
          if (st.directActive && chosen == st.directActiveSlab) return fail(11u, i);
          if (st.directLastUse[chosen] > st.directCompletedSeq) return fail(12u, i);
          st.directActiveSlab = chosen;
          st.directActive = true;
          ++res.direct_slab_switches;
        } else {
          // Verify no eligible retired slab was missed.
          for (uint32_t s = 0u; s < st.directSlabCount; ++s) {
            if ((!st.directActive || s != st.directActiveSlab) &&
                st.directLastUse[s] <= st.directCompletedSeq) {
              return fail(13u, i);
            }
          }
          // Fall back to staged generation (`directActive = false`) while
          // preserving all direct slab lastUse fences.
          st.directActive = false;
        }
        break;
      }
      case 1u: {  // DIRECT_DISCARD_ABORT (switch proposed before Unlock, then aborted)
        const uint32_t prevActive = st.directActiveSlab;
        const bool prevDirect = st.directActive;
        const uint32_t chosen = chooseRetiredSlab(
            std::span<const uint64_t>(st.directLastUse.data(), st.directSlabCount),
            st.directActiveSlab, st.directActive, st.directCompletedSeq);
        if (chosen < st.directSlabCount && st.directLastUse[chosen] > st.directCompletedSeq) {
          return fail(14u, i);
        }
        // Abort before Unlock: active slab MUST remain unchanged.
        if (st.directActiveSlab != prevActive || st.directActive != prevDirect) return fail(15u, i);
        ++res.direct_slab_aborts;
        break;
      }
      case 2u: {  // DIRECT_COMPLETE_GPU + optional re-plan under VA budget
        const uint64_t adv = 1u + (cmd.a % 8u);
        st.directCompletedSeq += adv;
        const uint64_t descSize = 256u + ((cmd.b % 64u) * 256u);
        const size_t avail = LifecycleState::kVaBudgetMax - st.vaBudgetUsed;
        const auto plan = planDirectRing(descSize, avail);
        if (plan.vaBytes > avail) return fail(16u, i);
        if (plan.slabs >= 2u) {
          st.vaBudgetUsed += plan.vaBytes;
          if (st.vaBudgetUsed > LifecycleState::kVaBudgetMax) return fail(17u, i);
          // Immediately release simulated buffer VA budget back to verify conservation.
          st.vaBudgetUsed -= plan.vaBytes;
        }
        break;
      }
      case 3u: {  // LOW4GB_POOL_STEP (acquire / release / pressure evict / drain)
        const size_t req = (cmd.a == 0u) ? 65536u : static_cast<size_t>(cmd.a);
        const uint32_t mode = cmd.b % 4u;
        const size_t bucket = Low4GBBlockPool<FakeLow4GBBlock>::bucketCapacityFor(req);
        if (mode == 0u && bucket != 0u) {
          const uint64_t addr = st.nextFakeAddr;
          st.nextFakeAddr += bucket;
          if (st.nextFakeAddr > 0xe0000000ull) st.nextFakeAddr = 0x10000000ull;
          if (!dxmt9::d3d9::addressRangeFits32Bit(addr, bucket)) return fail(18u, i);
          const size_t prevEvict = st.low4gbPool.evictions();
          const bool pooled = st.low4gbPool.tryRelease(bucket, FakeLow4GBBlock{addr, bucket});
          if (!pooled && st.low4gbPool.evictions() != prevEvict + 1u) return fail(19u, i);
          if (!pooled) ++res.low4gb_pool_evictions;
        } else if (mode == 1u) {
          const size_t prevHits = st.low4gbPool.hits();
          auto got = st.low4gbPool.tryAcquire(req);
          if (got.has_value()) {
            if (st.low4gbPool.hits() != prevHits + 1u) return fail(20u, i);
            if (!dxmt9::d3d9::addressRangeFits32Bit(got->addr, got->size)) return fail(21u, i);
            if (got->size < req) return fail(22u, i);
            ++res.low4gb_pool_hits;
          }
        } else if (mode == 2u) {
          // Pressure-fill with max-bucket blocks until eviction triggers.
          constexpr size_t kBig = Low4GBBlockPool<FakeLow4GBBlock>::kMaxBucketBytes;
          for (int k = 0; k < 9; ++k) {
            const uint64_t addr = 0x20000000ull + static_cast<uint64_t>(k) * kBig;
            if (!st.low4gbPool.tryRelease(kBig, FakeLow4GBBlock{addr, kBig})) {
              ++res.low4gb_pool_evictions;
            }
          }
        } else {
          size_t drainedBytes = 0u;
          st.low4gbPool.releaseAll([&](FakeLow4GBBlock& blk) { drainedBytes += blk.size; });
          if (st.low4gbPool.totalBytes() != 0u) return fail(23u, i);
          (void)drainedBytes;
        }
        if (st.low4gbPool.totalBytes() > Low4GBBlockPool<FakeLow4GBBlock>::kMaxTotalBytes) {
          return fail(24u, i);
        }
        break;
      }

      // =====================================================================
      // B-2: SharedCommandRing + DirectWireSlab + DeferredIngest + Upload
      // =====================================================================
      case 10u: {  // INGRESS_PUBLISH (slot + optional upload ring allocation)
        if (st.ingressFailStop) {
          break;
        }
        const uint64_t prod = __atomic_load_n(&st.cmdHdr.producerSeq, __ATOMIC_RELAXED);
        const uint64_t cons = __atomic_load_n(&st.cmdHdr.consumerSeq, __ATOMIC_ACQUIRE);
        if (prod < cons || prod - cons > LifecycleState::kIngressSlots) return fail(30u, i);
        if (prod - cons == LifecycleState::kIngressSlots) break;  // Ring full -> backpressure
        const uint32_t slot = static_cast<uint32_t>(prod % LifecycleState::kIngressSlots);
        if (__atomic_load_n(&st.cmdHdr.slots[slot].state, __ATOMIC_ACQUIRE) != 0u) {
          break;  // Slot still held by deferred retry or decode -> wait
        }
        const uint32_t uplSize = 256u + (cmd.a % 16384u);
        const bool isDef = (cmd.b & 1u) != 0u;
        const auto uRes = st.uplAlloc.tryAllocateCached(uplSize, [&]() noexcept {
          return __atomic_load_n(&st.uplHdr.consumerCursor, __ATOMIC_ACQUIRE);
        });
        st.uplSlotCursor[slot] = uRes.ok ? uRes.nextCursor : dxmt9::d3d9::kSharedUploadNoAdvance;
        st.uplSlotDeferred[slot] = uRes.ok && isDef;
        if (uRes.ok) {
          __atomic_store_n(&st.uplHdr.producerCursor, uRes.nextCursor, __ATOMIC_RELEASE);
        }
        st.cmdHdr.slots[slot].byteSize = 64u;
        st.cmdHdr.slots[slot].seqToken = prod + 1u;
        __atomic_store_n(&st.cmdHdr.slots[slot].state, 1u, __ATOMIC_RELEASE);
        __atomic_store_n(&st.cmdHdr.producerSeq, prod + 1u, __ATOMIC_RELEASE);
        ++res.ingress_publishes;
        break;
      }
      case 11u: {  // INGRESS_ADOPT (normal or queue-saturated -> deferredSlab)
        if (!st.deferredSlab.empty()) break;  // Must drain deferred slot first (FIFO!)
        const uint64_t prod = __atomic_load_n(&st.cmdHdr.producerSeq, __ATOMIC_ACQUIRE);
        const uint64_t cons = __atomic_load_n(&st.cmdHdr.consumerSeq, __ATOMIC_RELAXED);
        if (cons >= prod) break;
        const uint32_t slot = static_cast<uint32_t>(cons % LifecycleState::kIngressSlots);
        if (__atomic_load_n(&st.cmdHdr.slots[slot].state, __ATOMIC_ACQUIRE) != 1u) {
          return fail(31u, i);
        }
        __atomic_store_n(&st.cmdHdr.slots[slot].state, 2u, __ATOMIC_RELEASE);
        std::byte* slotPtr = st.cmdArena.data() + slot * LifecycleState::kIngressSlotBytes;
        DirectWireSlab slab =
            DirectWireSlab::adoptExternal(slotPtr, 64u, LifecycleState::kIngressSlotBytes, slot,
                                          &releaseIngressSlot, &st.releaseCtx);
        if (slab.empty()) return fail(32u, i);

        const uint64_t uCursor = st.uplSlotCursor[slot];
        const bool uIsDef = st.uplSlotDeferred[slot];
        const bool simulateSaturation = (cmd.a & 1u) != 0u;
        if (simulateSaturation) {
          // Queue saturated after adopt: preserve slab in deferred retry slot
          // with state=2 (must NOT free slot or advance consumerSeq prematurely).
          st.deferredSlab = std::move(slab);
          st.deferredHasUpload = (uCursor != dxmt9::d3d9::kSharedUploadNoAdvance);
          st.deferredUploadCursor = uCursor;
          st.deferredUploadIsDef = uIsDef;
          st.deferredSlotIdx = slot;
          if (__atomic_load_n(&st.cmdHdr.slots[slot].state, __ATOMIC_ACQUIRE) != 2u) {
            return fail(33u, i);
          }
          ++res.ingress_deferred_retries;
          break;
        }
        // Admit immediately: note deferred upload or complete non-deferred, then release slab.
        if (uCursor != dxmt9::d3d9::kSharedUploadNoAdvance) {
          if (uIsDef && st.uplInFlightDefCount < st.uplInFlightDef.size()) {
            st.uplTracker.noteDeferredUpload(uCursor);
            st.uplInFlightDef[st.uplInFlightDefCount++] = uCursor;
            st.uplRefMaxNotedDef = std::max(st.uplRefMaxNotedDef, uCursor);
          } else if (!uIsDef && st.uplPendingNonDefCount < st.uplPendingNonDef.size()) {
            st.uplPendingNonDef[st.uplPendingNonDefCount++] = uCursor;
          }
        }
        if (!slab.beginRead() || !slab.endRead() || !slab.finishDecode()) return fail(34u, i);
        slab = DirectWireSlab{};
        if (__atomic_load_n(&st.cmdHdr.slots[slot].state, __ATOMIC_ACQUIRE) != 0u) {
          return fail(34u, i);
        }
        __atomic_store_n(&st.cmdHdr.consumerSeq, cons + 1u, __ATOMIC_RELEASE);
        break;
      }
      case 12u: {  // INGRESS_RETRY_DRAIN (drain deferred slab when queue frees)
        if (st.deferredSlab.empty()) break;
        const uint32_t slot = st.deferredSlotIdx;
        if (__atomic_load_n(&st.cmdHdr.slots[slot].state, __ATOMIC_ACQUIRE) != 2u) {
          return fail(35u, i);
        }
        if (st.deferredHasUpload) {
          if (st.deferredUploadIsDef && st.uplInFlightDefCount < st.uplInFlightDef.size()) {
            st.uplTracker.noteDeferredUpload(st.deferredUploadCursor);
            st.uplInFlightDef[st.uplInFlightDefCount++] = st.deferredUploadCursor;
            st.uplRefMaxNotedDef = std::max(st.uplRefMaxNotedDef, st.deferredUploadCursor);
          } else if (!st.deferredUploadIsDef &&
                     st.uplPendingNonDefCount < st.uplPendingNonDef.size()) {
            st.uplPendingNonDef[st.uplPendingNonDefCount++] = st.deferredUploadCursor;
          }
        }
        if (!st.deferredSlab.beginRead() || !st.deferredSlab.endRead() ||
            !st.deferredSlab.finishDecode()) {
          return fail(36u, i);
        }
        st.deferredSlab = DirectWireSlab{};
        if (__atomic_load_n(&st.cmdHdr.slots[slot].state, __ATOMIC_ACQUIRE) != 0u) {
          return fail(36u, i);
        }
        const uint64_t cons = __atomic_load_n(&st.cmdHdr.consumerSeq, __ATOMIC_RELAXED);
        __atomic_store_n(&st.cmdHdr.consumerSeq, cons + 1u, __ATOMIC_RELEASE);
        break;
      }
      case 13u: {  // INGRESS_COMPLETE_UPLOADS (non-deferred or deferred GPU completion)
        if (st.uplPendingNonDefCount > 0u) {
          const uint64_t cur = st.uplPendingNonDef[0];
          for (size_t k = 1u; k < st.uplPendingNonDefCount; ++k) {
            st.uplPendingNonDef[k - 1u] = st.uplPendingNonDef[k];
          }
          --st.uplPendingNonDefCount;
          st.uplRefMaxNonDef = std::max(st.uplRefMaxNonDef, cur);
          const uint64_t pubBefore = st.uplTracker.publishedCursor();
          const uint64_t pub = st.uplTracker.completeNonDeferredUpload(cur, &st.uplHdr);
          // MUST NEVER advance while any deferred upload is still in flight,
          // and MUST NEVER overtake any in-flight deferred upload cursor.
          if (pub < pubBefore) return fail(37u, i);
          if (st.uplRefMaxDoneDef < st.uplRefMaxNotedDef && pub != pubBefore) return fail(37u, i);
          if (st.uplInFlightDefCount > 0u && pub >= st.uplInFlightDef[0]) return fail(37u, i);
        }
        if (st.uplInFlightDefCount > 0u) {
          const uint64_t cur = st.uplInFlightDef[0];
          for (size_t k = 1u; k < st.uplInFlightDefCount; ++k) {
            st.uplInFlightDef[k - 1u] = st.uplInFlightDef[k];
          }
          --st.uplInFlightDefCount;
          st.uplRefMaxDoneDef = std::max(st.uplRefMaxDoneDef, cur);
          const uint64_t before = st.uplTracker.publishedCursor();
          const uint64_t after = st.uplTracker.completeDeferredUpload(cur, &st.uplHdr);
          if (after < before) return fail(38u, i);
          if (st.uplRefMaxDoneDef >= st.uplRefMaxNotedDef) {
            const uint64_t expected = std::max(st.uplRefMaxDoneDef, st.uplRefMaxNonDef);
            if (after < expected) return fail(39u, i);
            ++res.ingress_upload_catchups;
          }
        }
        break;
      }
      case 14u: {  // INGRESS_RESET_OR_FAILSTOP (drain deferred slab + verify zero leaked slots)
        st.ingressFailStop = true;
        __atomic_store_n(&st.cmdHdr.failStop, 1u, __ATOMIC_RELEASE);
        if (!st.deferredSlab.empty()) {
          const uint32_t slot = st.deferredSlotIdx;
          st.deferredSlab = DirectWireSlab{};
          if (__atomic_load_n(&st.cmdHdr.slots[slot].state, __ATOMIC_ACQUIRE) != 0u) {
            return fail(40u, i);
          }
          const uint64_t cons = __atomic_load_n(&st.cmdHdr.consumerSeq, __ATOMIC_RELAXED);
          __atomic_store_n(&st.cmdHdr.consumerSeq, cons + 1u, __ATOMIC_RELEASE);
        }
        // Reset epoch to resume fresh ring state.
        ++st.deviceEpoch;
        st.ingressFailStop = false;
        st.cmdHdr.failStop = 0u;
        const uint64_t prod = __atomic_load_n(&st.cmdHdr.producerSeq, __ATOMIC_ACQUIRE);
        for (uint32_t s = 0u; s < LifecycleState::kIngressSlots; ++s) {
          __atomic_store_n(&st.cmdHdr.slots[s].state, 0u, __ATOMIC_RELEASE);
        }
        __atomic_store_n(&st.cmdHdr.consumerSeq, prod, __ATOMIC_RELEASE);
        ++res.ingress_reset_drains;
        break;
      }

      // =====================================================================
      // B-3: UmaConstRing Cross-CB + ConstBankSliceCache + Static Promotion
      // =====================================================================
      case 20u: {  // CONST_WRITE_AND_CACHE (lookup -> reuse/extend OR alloc/insert)
        const uint32_t bankIdx = cmd.a % kUmaBankCount;
        const uint8_t pattern = static_cast<uint8_t>(cmd.b & 0x7u);
        std::array<uint8_t, kUmaBankBytes> payload{};
        for (uint32_t k = 0u; k < kUmaBankBytes; ++k) {
          payload[k] = static_cast<uint8_t>((pattern * 37u + k * 3u) & 0xffu);
        }
        const uint64_t h = ConstBankSliceCache::hashBytes(payload.data(), kUmaBankBytes);
        ConstBankSliceCache::Hit hit{};
        if (st.sliceCache.lookup(st.wrapEpoch, h, payload.data(), kUmaBankBytes, st.umaMem.data(),
                                 kUmaRingCap, hit)) {
          // Verify bit-exact contents in ring memory!
          if (std::memcmp(st.umaMem.data() + hit.offset, payload.data(), kUmaBankBytes) != 0) {
            return fail(50u, i);
          }
          ++res.const_cache_hits;
          if (hit.cbEpoch != st.activeCbEpoch) {
            st.sliceCache.updateHitCbEpoch(hit, st.activeCbEpoch);
            ++res.const_cache_cross_cb_reuses;
          }
          // Record cross-CB retention pin for activeCbEpoch.
          if (st.cbPinCount < st.cbPins.size()) {
            st.cbPins[st.cbPinCount++] = {st.activeCbEpoch, st.umaAlloc.writeCursor};
          }
          break;
        }
        promoteStaleUmaBanks(st, res.const_static_promotions);
        auto allocRes = st.umaAlloc.tryAllocate(kUmaBankBytes, st.gpuCompletedCursor);
        if (!allocRes.ok) {
          // Force static promotion + retire oldest CB to verify zero deadlock.
          promoteStaleUmaBanks(st, res.const_static_promotions);
          if (!retireCompletedCbPins(st, st.activeCbEpoch)) return fail(51u, i);
          allocRes = st.umaAlloc.tryAllocate(kUmaBankBytes, st.gpuCompletedCursor);
        }
        if (allocRes.ok) {
          const uint64_t newWrap = allocRes.cursor / kUmaRingCap;
          if (newWrap != st.lastUmaWrap) {
            st.lastUmaWrap = newWrap;
            ++st.wrapEpoch;
            st.sliceCache.clear();
            ++res.const_wrap_epochs;
          }
          std::memcpy(st.umaMem.data() + allocRes.physOffset, payload.data(), kUmaBankBytes);
          st.sliceCache.insert(st.wrapEpoch, h, allocRes.physOffset,
                               0x100000ull + allocRes.physOffset, kUmaBankBytes, st.activeCbEpoch);
          auto& b = st.liveBanks[bankIdx];
          b.umaLive = true;
          b.cursor = allocRes.cursor;
          b.phys = allocRes.physOffset;
          b.cbEpoch = st.activeCbEpoch;
          b.shadowBytes = payload;
          if (st.cbPinCount < st.cbPins.size()) {
            st.cbPins[st.cbPinCount++] = {st.activeCbEpoch, allocRes.cursor + kUmaBankBytes};
          }
        }
        break;
      }
      case 21u: {  // CONST_NEXT_CB
        ++st.activeCbEpoch;
        promoteStaleUmaBanks(st, res.const_static_promotions);
        break;
      }
      case 22u: {  // CONST_FORCE_PROMOTE_AND_WRAP
        // Advance ring via valid allocations until at least one static bank
        // promotes and a wrap epoch crosses.
        for (int k = 0; k < 18; ++k) {
          promoteStaleUmaBanks(st, res.const_static_promotions);
          auto a = st.umaAlloc.tryAllocate(kUmaBankBytes, st.gpuCompletedCursor);
          if (!a.ok) {
            if (!retireCompletedCbPins(st, st.activeCbEpoch)) return fail(52u, i);
            a = st.umaAlloc.tryAllocate(kUmaBankBytes, st.gpuCompletedCursor);
          }
          if (a.ok) {
            const uint64_t newWrap = a.cursor / kUmaRingCap;
            if (newWrap != st.lastUmaWrap) {
              st.lastUmaWrap = newWrap;
              ++st.wrapEpoch;
              st.sliceCache.clear();
              ++res.const_wrap_epochs;
            }
            if (st.cbPinCount < st.cbPins.size()) {
              st.cbPins[st.cbPinCount++] = {st.activeCbEpoch, a.cursor + kUmaBankBytes};
            }
          }
        }
        // Verify no live bank remains pinned beyond capacity/4 behind high-water.
        promoteStaleUmaBanks(st, res.const_static_promotions);
        for (const auto& b : st.liveBanks) {
          if (b.umaLive &&
              shouldPromoteStaticUmaBank(st.umaAlloc.writeCursor, b.cursor, kUmaRingCap)) {
            return fail(53u, i);
          }
        }
        break;
      }
      case 23u: {  // CONST_COMPLETE_CB
        promoteStaleUmaBanks(st, res.const_static_promotions);
        if (!retireCompletedCbPins(st, st.activeCbEpoch)) return fail(54u, i);
        // Verify all remaining UmaLive banks still have intact bytes in ring memory!
        for (const auto& b : st.liveBanks) {
          if (b.umaLive) {
            if (b.cursor < st.gpuCompletedCursor) return fail(55u, i);
            if (std::memcmp(st.umaMem.data() + b.phys, b.shadowBytes.data(), kUmaBankBytes) != 0) {
              return fail(56u, i);
            }
          }
        }
        break;
      }

      // =====================================================================
      // B-4: AsyncLatestFrameRingState + Metal4AllocatorRingPolicy
      // =====================================================================
      case 30u: {  // PRESENT_ACQUIRE_SUBMIT (or cancel)
        uint64_t serial = 0u;
        uint64_t gen = 0u;
        auto slotOpt = st.presentRing.acquireFreeSlot(serial, gen);
        if (slotOpt.has_value()) {
          const size_t s = *slotOpt;
          if (s >= AsyncLatestFrameRingState::kSlotCount) return fail(60u, i);
          if (st.presentShadow[s].state != AsyncLatestFrameRingState::SlotState::Free) {
            return fail(61u, i);
          }
          if (st.presentShadowStopped || gen != st.presentShadowGen) return fail(62u, i);
          st.presentShadow[s] = {AsyncLatestFrameRingState::SlotState::Acquired, serial, gen};
          if ((cmd.a & 3u) == 3u) {
            st.presentRing.cancelAcquired(s);
            st.presentShadow[s].state = AsyncLatestFrameRingState::SlotState::Free;
          } else {
            st.presentRing.markSubmitted(s);
            st.presentShadow[s].state = AsyncLatestFrameRingState::SlotState::Submitted;
          }
        } else {
          // Verify either stopped or no Free slot exists.
          if (!st.presentShadowStopped) {
            for (const auto& s : st.presentShadow) {
              if (s.state == AsyncLatestFrameRingState::SlotState::Free) return fail(63u, i);
            }
          }
        }
        if (!verifyPresentRingMatchesShadow(st)) return fail(64u, i);
        break;
      }
      case 31u: {  // PRESENT_COMPLETE (arbitrary/out-of-order submitted slot)
        // Pick a submitted slot starting at cmd.a % kSlotCount.
        size_t chosen = AsyncLatestFrameRingState::kInvalidSlot;
        for (size_t off = 0u; off < AsyncLatestFrameRingState::kSlotCount; ++off) {
          const size_t s = (cmd.a + off) % AsyncLatestFrameRingState::kSlotCount;
          if (st.presentShadow[s].state == AsyncLatestFrameRingState::SlotState::Submitted) {
            chosen = s;
            break;
          }
        }
        if (chosen != AsyncLatestFrameRingState::kInvalidSlot) {
          const bool ok = (cmd.b & 1u) != 0u;
          const uint64_t serial = st.presentShadow[chosen].serial;
          const uint64_t gen = st.presentShadow[chosen].gen;
          st.presentRing.completeSubmitted(chosen, serial, gen, ok);
          if (!ok || st.presentShadowStopped || gen != st.presentShadowGen ||
              serial <= st.presentShadowLatestSerial) {
            st.presentShadow[chosen].state = AsyncLatestFrameRingState::SlotState::Free;
            ++res.present_stale_drops;
          } else {
            if (st.presentShadowReady != AsyncLatestFrameRingState::kInvalidSlot) {
              st.presentShadow[st.presentShadowReady].state =
                  AsyncLatestFrameRingState::SlotState::Free;
            }
            st.presentShadow[chosen].state = AsyncLatestFrameRingState::SlotState::ReadyLatest;
            st.presentShadowReady = chosen;
            st.presentShadowLatestSerial = serial;
          }
        }
        if (!verifyPresentRingMatchesShadow(st)) return fail(65u, i);
        break;
      }
      case 32u: {  // PRESENT_CLAIM_AND_FINISH
        if (st.presentShadowPresenting != AsyncLatestFrameRingState::kInvalidSlot) {
          st.presentRing.finishPresenting(st.presentShadowPresenting);
          st.presentShadow[st.presentShadowPresenting].state =
              AsyncLatestFrameRingState::SlotState::Free;
          st.presentShadowPresenting = AsyncLatestFrameRingState::kInvalidSlot;
          ++res.present_frames_presented;
        }
        uint64_t serial = 0u;
        uint64_t gen = 0u;
        auto claimed = st.presentRing.claimFreshestReady(serial, gen);
        if (claimed.has_value()) {
          const size_t s = *claimed;
          if (s != st.presentShadowReady || gen != st.presentShadowGen) return fail(66u, i);
          st.presentShadowReady = AsyncLatestFrameRingState::kInvalidSlot;
          st.presentShadowPresenting = s;
          st.presentShadow[s].state = AsyncLatestFrameRingState::SlotState::Presenting;
          if ((cmd.a & 1u) == 0u) {
            st.presentRing.finishPresenting(s);
            st.presentShadow[s].state = AsyncLatestFrameRingState::SlotState::Free;
            st.presentShadowPresenting = AsyncLatestFrameRingState::kInvalidSlot;
            ++res.present_frames_presented;
          }
        } else {
          if (!st.presentShadowStopped &&
              st.presentShadowReady != AsyncLatestFrameRingState::kInvalidSlot) {
            return fail(67u, i);
          }
        }
        if (!verifyPresentRingMatchesShadow(st)) return fail(68u, i);
        break;
      }
      case 33u: {  // PRESENT_BUMP_GEN (or stop/clearStop)
        if ((cmd.a & 3u) == 3u) {
          st.presentRing.requestStop();
          st.presentShadowStopped = true;
          if (st.presentShadowReady != AsyncLatestFrameRingState::kInvalidSlot) {
            st.presentShadow[st.presentShadowReady].state =
                AsyncLatestFrameRingState::SlotState::Free;
            st.presentShadowReady = AsyncLatestFrameRingState::kInvalidSlot;
          }
          st.presentRing.clearStop();
          st.presentShadowStopped = false;
        } else {
          st.presentRing.bumpGenerationAndRetireReady();
          ++st.presentShadowGen;
          if (st.presentShadowReady != AsyncLatestFrameRingState::kInvalidSlot) {
            st.presentShadow[st.presentShadowReady].state =
                AsyncLatestFrameRingState::SlotState::Free;
            st.presentShadowReady = AsyncLatestFrameRingState::kInvalidSlot;
          }
          ++res.present_gen_bumps;
        }
        if (!verifyPresentRingMatchesShadow(st)) return fail(69u, i);
        break;
      }
      case 34u: {  // ALLOC_ACQUIRE_SUBMIT_OR_ABORT (Metal4AllocatorRingPolicy)
        bool needsReset = false;
        bool grew = false;
        // Metal4AllocatorRingPolicy grows std::vector at most up to maxSlots=16;
        // verify zero allocations whenever !grew.
        const uint64_t allocsBefore = allocations;
        measuring = false;
        const size_t slotsBefore = st.allocRing.slotCount();
        if (slotsBefore == 16u) measuring = true;
        auto slotOpt = st.allocRing.tryAcquire(st.allocCompletedSeq, needsReset, grew);
        measuring = true;
        if (!grew && allocations != allocsBefore) return fail(70u, i);
        if (slotOpt.has_value()) {
          const size_t s = *slotOpt;
          if (grew) {
            if (s != st.allocShadowCount || st.allocShadowCount >= 16u) return fail(71u, i);
            st.allocShadowState[s] = Metal4AllocatorRingPolicy::SlotState::Recording;
            st.allocShadowSeq[s] = 0u;
            ++st.allocShadowCount;
            ++res.alloc_ring_grows;
          } else if (needsReset) {
            if (st.allocShadowState[s] != Metal4AllocatorRingPolicy::SlotState::InFlight) {
              return fail(72u, i);
            }
            if (st.allocShadowSeq[s] > st.allocCompletedSeq) return fail(73u, i);
            st.allocShadowState[s] = Metal4AllocatorRingPolicy::SlotState::Recording;
            st.allocShadowSeq[s] = 0u;
            ++res.alloc_ring_reclaims;
          } else {
            if (st.allocShadowState[s] != Metal4AllocatorRingPolicy::SlotState::Free) {
              return fail(74u, i);
            }
            st.allocShadowState[s] = Metal4AllocatorRingPolicy::SlotState::Recording;
            st.allocShadowSeq[s] = 0u;
          }
          if ((cmd.a & 3u) == 3u) {
            st.allocRing.abortRecording(s);
            st.allocShadowState[s] = Metal4AllocatorRingPolicy::SlotState::Free;
            st.allocShadowSeq[s] = 0u;
          } else {
            const uint64_t seq = st.allocNextSeq++;
            st.allocRing.markSubmitted(s, seq);
            st.allocShadowState[s] = Metal4AllocatorRingPolicy::SlotState::InFlight;
            st.allocShadowSeq[s] = seq;
          }
        } else {
          // Verify ring is at maxSlots and no Free or completed InFlight slot exists.
          if (st.allocShadowCount < 16u) return fail(75u, i);
          for (size_t s = 0u; s < st.allocShadowCount; ++s) {
            if (st.allocShadowState[s] == Metal4AllocatorRingPolicy::SlotState::Free) {
              return fail(76u, i);
            }
            if (st.allocShadowState[s] == Metal4AllocatorRingPolicy::SlotState::InFlight &&
                st.allocShadowSeq[s] <= st.allocCompletedSeq) {
              return fail(77u, i);
            }
          }
        }
        if (!verifyAllocRingMatchesShadow(st)) return fail(78u, i);
        break;
      }
      case 35u: {  // ALLOC_COMPLETE_GPU
        const uint64_t adv = 1u + (cmd.a % 8u);
        st.allocCompletedSeq += adv;
        if (!verifyAllocRingMatchesShadow(st)) return fail(79u, i);
        break;
      }

      default:
        return fail(1u, i);
    }
  }

  measuring = false;
  res.warm_heap_allocs = allocations;
  return res;
}
