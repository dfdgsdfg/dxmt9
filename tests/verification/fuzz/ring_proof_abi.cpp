// SPDX-License-Identifier: LGPL-2.1-or-later
// Unified Ephyra invariant & model-binding harness covering all five production
// ring families (R-VERIF-10.3..10.8) with zero warm-path heap allocations.

#include "ring_proof_abi.h"

#include "d3d9_shared_upload_ring.hpp"
#include "d3d9_uma_const_ring.hpp"
#include "dxmt9/device_c.h"
#include "metal/abi/dxmt9_bump_ring_policy.hpp"
#include "resources/policy/dxmt9_buffer_rename_ring.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <new>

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

using dxmt9::d3d9::kUmaConstRingAlign;
using dxmt9::d3d9::SharedUploadRingAllocator;
using dxmt9::d3d9::SharedUploadRingConsumerTracker;
using dxmt9::d3d9::shouldPromoteStaticUmaBank;
using dxmt9::d3d9::umaBankForReg;
using dxmt9::d3d9::umaBankRegCount;
using dxmt9::d3d9::umaBankStartReg;
using dxmt9::d3d9::umaBankValid;
using dxmt9::d3d9::UmaConstRingAllocator;
using dxmt9::d3d9::umaUpLayout;
using dxmt9::direct_wire::alignUpPow2Checked;
using dxmt9::direct_wire::BumpRingSpan;
using dxmt9::direct_wire::computeNextRingSegmentCapacity;
using dxmt9::direct_wire::findFreeAlignedOffset;
using dxmt9::direct_wire::isPooledSegmentExpired;
using dxmt9::direct_wire::kMaxReusedBumpRingSpans;
using dxmt9::direct_wire::noteReusedBumpRingSpan;
using dxmt9::direct_wire::shouldPoolCompletedRingSegment;
using dxmt9::resources::BufferBackingSelection;
using dxmt9::resources::computePackedDirectRingLayout;
using dxmt9::resources::computeRenameRingTrimCount;
using dxmt9::resources::kPackedDirectRingPageBytes;
using dxmt9::resources::kPackedDirectRingSubAlign;
using dxmt9::resources::planDirectRing;
using dxmt9::resources::RenameSlotMeta;
using dxmt9::resources::selectDiscardRenameSlot;

constexpr uint32_t kCmdSlotFree = 0u;
constexpr uint32_t kCmdSlotPublished = 1u;
constexpr uint32_t kCmdSlotIngested = 2u;

struct LiveSlice {
  uint64_t cursor = 0u;
  uint32_t phys = 0u;
  uint32_t size = 0u;
  uint64_t nextCursor = 0u;
};

struct AllRingsState {
  // 1. Shared Command Ring
  D9CSharedCommandRingHeader cmdHdr{};
  uint64_t cmdAckFlush = 0u;
  uint64_t cmdExpectedFifoNext = 1u;

  // 2. Shared Upload Ring
  SharedUploadRingAllocator uplAlloc{};
  SharedUploadRingConsumerTracker uplTracker{};
  D9CSharedUploadRingHeader uplHdr{};
  std::array<LiveSlice, 64> uplLive{};
  size_t uplLiveCount = 0u;
  std::array<uint64_t, 64> uplDefQueue{};
  size_t uplDefCount = 0u;
  std::array<uint64_t, 64> uplNonDefQueue{};
  size_t uplNonDefCount = 0u;
  uint64_t uplRefNotedDef = 0u;
  uint64_t uplRefDoneDef = 0u;
  uint64_t uplRefPendingNonDef = 0u;

  // 3. UMA Constant & UP Ring
  UmaConstRingAllocator umaAlloc{};
  uint64_t umaGpuCompleted = 0u;
  std::array<LiveSlice, 64> umaLive{};
  size_t umaLiveCount = 0u;

  // 4. Metal Backend Shared Bump Ring Policy
  static constexpr size_t kBumpCap = 1024u * 1024u;
  size_t bumpCursor = 0u;
  std::array<BumpRingSpan, 8> bumpProtected{};
  size_t bumpProtectedCount = 0u;
  std::array<BumpRingSpan, kMaxReusedBumpRingSpans> bumpReused{};
  uint32_t bumpReusedCount = 0u;
  std::array<BumpRingSpan, 64> bumpReusedHistory{};
  size_t bumpReusedHistoryCount = 0u;

  // 5. Dynamic Buffer Rename & Packed Direct Ring
  std::array<RenameSlotMeta, 16> renSlots{};
  uint32_t renSlotCount = 1u;
  uint32_t renActiveIdx = 0u;
  uint64_t renNextSeq = 1u;
  uint64_t renCompletedSeq = 0u;

  void initDefaults() noexcept {
    cmdHdr = D9CSharedCommandRingHeader{};
    cmdHdr.slotCount = 4u;
    cmdAckFlush = 0u;
    cmdExpectedFifoNext = 1u;

    uplAlloc = SharedUploadRingAllocator{};
    uplAlloc.capacity = 65536u;
    uplHdr = D9CSharedUploadRingHeader{};
    uplHdr.capacity = 65536u;

    umaAlloc = UmaConstRingAllocator{};
    umaAlloc.capacity = 8192u;
    umaGpuCompleted = 0u;

    renSlotCount = 1u;
    renActiveIdx = 0u;
    renSlots[0] = RenameSlotMeta{};
  }
};

bool spansOverlap(size_t aLo, size_t aHi, size_t bLo, size_t bHi) noexcept {
  return bLo < bHi && aLo < bHi && aHi > bLo;
}

bool checkCmdRingInvariant(const AllRingsState& s) noexcept {
  const auto& h = s.cmdHdr;
  if (h.slotCount < 2u || h.slotCount > D9C_SHARED_COMMAND_RING_SLOTS) return false;
  if (h.completedProducerSeq > h.consumerSeq) return false;
  if (h.consumerSeq > h.producerSeq) return false;
  if (h.producerSeq - h.completedProducerSeq > h.slotCount) return false;
  if (s.cmdAckFlush > h.requestedFlushProducerSeq) return false;
  if (h.requestedFlushProducerSeq > h.producerSeq) return false;
  // Exact slot ownership across all slots
  for (uint32_t i = 0u; i < h.slotCount; ++i) {
    const auto& m = h.slots[i];
    bool found = false;
    for (uint64_t seq = h.completedProducerSeq; seq < h.producerSeq; ++seq) {
      if ((seq % h.slotCount) == i) {
        found = true;
        const uint32_t wantState = (seq < h.consumerSeq) ? kCmdSlotIngested : kCmdSlotPublished;
        if (m.state != wantState || m.seqToken != seq + 1u) return false;
        break;
      }
    }
    if (!found && (m.state != kCmdSlotFree || m.seqToken != 0u)) return false;
  }
  return true;
}

}  // namespace

extern "C" Dxmt9RingProofResult dxmt9_ephyra_ring_proof(const Dxmt9RingProofCommand* commands,
                                                        size_t count) {
  Dxmt9RingProofResult res{};
  if (count > 0u && commands == nullptr) {
    res.error = 1u;
    return res;
  }

  struct AllocGuard {
    bool prev;
    AllocGuard() : prev(measuring) {
      allocations = 0u;
      measuring = true;
    }
    ~AllocGuard() { measuring = prev; }
  } guard;

  AllRingsState st{};
  st.initDefaults();

  auto fail = [&](uint32_t code, size_t step) noexcept {
    res.error = code;
    res.failed_step = static_cast<uint32_t>(step);
    res.warm_heap_allocs = allocations;
    return res;
  };

  for (size_t i = 0u; i < count; ++i) {
    const auto& cmd = commands[i];
    ++res.steps;

    switch (cmd.op) {
      // ----- Family 0: Shared Command Ring -----
      case 0u: {  // CMD_INIT
        const uint32_t sc = 2u + (cmd.a % (D9C_SHARED_COMMAND_RING_SLOTS - 1u));
        st.cmdHdr = D9CSharedCommandRingHeader{};
        st.cmdHdr.slotCount = sc;
        st.cmdAckFlush = 0u;
        st.cmdExpectedFifoNext = 1u;
        if (!checkCmdRingInvariant(st)) return fail(10u, i);
        break;
      }
      case 1u: {  // CMD_PUBLISH
        auto& h = st.cmdHdr;
        if (h.failStop) {
          ++res.cmd_failstop_blocks;
          break;
        }
        if ((h.producerSeq - h.completedProducerSeq) < h.slotCount) {
          const uint32_t idx = static_cast<uint32_t>(h.producerSeq % h.slotCount);
          if (h.slots[idx].state != kCmdSlotFree) return fail(11u, i);
          const uint64_t nextSeq = h.producerSeq + 1u;
          h.slots[idx].seqToken = nextSeq;
          h.slots[idx].state = kCmdSlotPublished;
          h.producerSeq = nextSeq;
          ++res.cmd_publishes;
        }
        if (!checkCmdRingInvariant(st)) return fail(12u, i);
        break;
      }
      case 2u: {  // CMD_ADOPT
        auto& h = st.cmdHdr;
        if (h.failStop) {
          ++res.cmd_failstop_blocks;
          break;
        }
        if (h.consumerSeq < h.producerSeq) {
          const uint32_t idx = static_cast<uint32_t>(h.consumerSeq % h.slotCount);
          const uint64_t expected = h.consumerSeq + 1u;
          if (h.slots[idx].state != kCmdSlotPublished || h.slots[idx].seqToken != expected ||
              expected != st.cmdExpectedFifoNext) {
            return fail(13u, i);
          }
          h.slots[idx].state = kCmdSlotIngested;
          h.consumerSeq = expected;
          ++st.cmdExpectedFifoNext;
          ++res.cmd_adopts;
        }
        if (!checkCmdRingInvariant(st)) return fail(14u, i);
        break;
      }
      case 3u: {  // CMD_FINISH
        auto& h = st.cmdHdr;
        if (h.completedProducerSeq < h.consumerSeq) {
          const uint32_t idx = static_cast<uint32_t>(h.completedProducerSeq % h.slotCount);
          const uint64_t expected = h.completedProducerSeq + 1u;
          if (h.slots[idx].state != kCmdSlotIngested || h.slots[idx].seqToken != expected) {
            return fail(15u, i);
          }
          h.slots[idx].state = kCmdSlotFree;
          h.slots[idx].seqToken = 0u;
          h.completedProducerSeq = expected;
          ++res.cmd_finishes;
        }
        if (!checkCmdRingInvariant(st)) return fail(16u, i);
        break;
      }
      case 4u: {  // CMD_FLUSH / CMD_ACK
        auto& h = st.cmdHdr;
        if (cmd.a == 0u) {
          if (!h.failStop) {
            h.requestedFlushProducerSeq = std::max(h.requestedFlushProducerSeq, h.producerSeq);
          }
        } else {
          if (h.consumerSeq >= h.requestedFlushProducerSeq) {
            st.cmdAckFlush = std::max(st.cmdAckFlush, h.requestedFlushProducerSeq);
          }
        }
        if (!checkCmdRingInvariant(st)) return fail(17u, i);
        break;
      }
      case 5u: {  // CMD_FAILSTOP
        st.cmdHdr.failStop = 1u;
        if (!checkCmdRingInvariant(st)) return fail(18u, i);
        break;
      }

      // ----- Family 1: Shared Upload Ring -----
      case 10u: {  // UPL_ALLOC
        const uint32_t sz = 1u + (cmd.a % st.uplAlloc.capacity);
        const bool isDeferred = (cmd.b & 1u) != 0u;
        const uint64_t prevWrite = st.uplAlloc.writeCursor;
        const uint64_t liveCons = st.uplHdr.consumerCursor;
        if (st.uplAlloc.cachedConsumer > liveCons) return fail(20u, i);
        const auto allocRes =
            st.uplAlloc.tryAllocateCached(sz, [&]() noexcept { return liveCons; });
        if (allocRes.ok) {
          if (allocRes.physOffset != (allocRes.cursor % st.uplAlloc.capacity)) return fail(21u, i);
          if (allocRes.physOffset + sz > st.uplAlloc.capacity) return fail(22u, i);
          if (allocRes.nextCursor - liveCons > st.uplAlloc.capacity) return fail(23u, i);
          if (allocRes.cursor > prevWrite) ++res.upl_wraps;
          // Prune retired slices and assert physical disjointness with all live slices.
          size_t keep = 0u;
          for (size_t k = 0u; k < st.uplLiveCount; ++k) {
            if (st.uplLive[k].nextCursor > liveCons) {
              if (spansOverlap(allocRes.physOffset, allocRes.physOffset + sz, st.uplLive[k].phys,
                               st.uplLive[k].phys + st.uplLive[k].size)) {
                return fail(24u, i);
              }
              st.uplLive[keep++] = st.uplLive[k];
            }
          }
          st.uplLiveCount = keep;
          if (st.uplLiveCount < st.uplLive.size()) {
            st.uplLive[st.uplLiveCount++] =
                LiveSlice{allocRes.cursor, allocRes.physOffset, sz, allocRes.nextCursor};
          }
          ++res.upl_allocs;
          if (isDeferred && st.uplDefCount < st.uplDefQueue.size()) {
            st.uplTracker.noteDeferredUpload(allocRes.nextCursor);
            if (allocRes.nextCursor > st.uplHdr.consumerCursor) {
              st.uplRefNotedDef = std::max(st.uplRefNotedDef, allocRes.nextCursor);
            }
            st.uplDefQueue[st.uplDefCount++] = allocRes.nextCursor;
          } else if (!isDeferred && st.uplNonDefCount < st.uplNonDefQueue.size()) {
            st.uplNonDefQueue[st.uplNonDefCount++] = allocRes.nextCursor;
          }
        }
        break;
      }
      case 11u: {  // UPL_COMPLETE_NONDEF
        if (st.uplNonDefCount == 0u) break;
        const size_t idx = cmd.a % st.uplNonDefCount;
        const uint64_t cur = st.uplNonDefQueue[idx];
        st.uplNonDefQueue[idx] = st.uplNonDefQueue[--st.uplNonDefCount];
        const uint64_t prevPub = st.uplHdr.consumerCursor;
        const bool deferredInFlight = st.uplRefDoneDef < st.uplRefNotedDef;
        st.uplRefPendingNonDef = std::max(st.uplRefPendingNonDef, cur);
        const uint64_t pub = st.uplTracker.completeNonDeferredUpload(cur, &st.uplHdr);
        if (pub < prevPub || pub != st.uplHdr.consumerCursor) return fail(25u, i);
        if (deferredInFlight) {
          if (pub != prevPub) return fail(26u, i);
          ++res.upl_deferred_holdbacks;
        }
        break;
      }
      case 12u: {  // UPL_COMPLETE_DEF
        if (st.uplDefCount == 0u) break;
        const size_t idx = cmd.a % st.uplDefCount;
        const uint64_t cur = st.uplDefQueue[idx];
        st.uplDefQueue[idx] = st.uplDefQueue[--st.uplDefCount];
        const uint64_t prevPub = st.uplHdr.consumerCursor;
        st.uplRefDoneDef = std::max(st.uplRefDoneDef, cur);
        const uint64_t pub = st.uplTracker.completeDeferredUpload(cur, &st.uplHdr);
        if (pub < prevPub || pub != st.uplHdr.consumerCursor) return fail(27u, i);
        if (st.uplRefDoneDef >= st.uplRefNotedDef) {
          const uint64_t want = std::max(cur, st.uplRefPendingNonDef);
          if (pub < want) return fail(28u, i);
          ++res.upl_deferred_catchups;
        }
        break;
      }

      // ----- Family 2: UMA Constant & UP Ring -----
      case 20u: {  // UMA_ALLOC + UP + bank partition
        const uint32_t alignedBytes = ((cmd.a % 8u) + 1u) * kUmaConstRingAlign;
        const auto allocRes = st.umaAlloc.tryAllocate(alignedBytes, st.umaGpuCompleted);
        if (allocRes.ok) {
          if ((allocRes.cursor % kUmaConstRingAlign) != 0u) return fail(30u, i);
          if (allocRes.physOffset != (allocRes.cursor % st.umaAlloc.capacity)) return fail(31u, i);
          if (allocRes.physOffset + alignedBytes > st.umaAlloc.capacity) return fail(32u, i);
          if (st.umaAlloc.writeCursor - st.umaGpuCompleted > st.umaAlloc.capacity) {
            return fail(33u, i);
          }
          size_t keep = 0u;
          for (size_t k = 0u; k < st.umaLiveCount; ++k) {
            if (st.umaLive[k].nextCursor > st.umaGpuCompleted) {
              if (spansOverlap(allocRes.physOffset, allocRes.physOffset + alignedBytes,
                               st.umaLive[k].phys, st.umaLive[k].phys + st.umaLive[k].size)) {
                return fail(34u, i);
              }
              st.umaLive[keep++] = st.umaLive[k];
            }
          }
          st.umaLiveCount = keep;
          if (st.umaLiveCount < st.umaLive.size()) {
            st.umaLive[st.umaLiveCount++] = LiveSlice{allocRes.cursor, allocRes.physOffset,
                                                      alignedBytes, st.umaAlloc.writeCursor};
          }
          ++res.uma_allocs;
        }
        // UP layout & live predicate check
        const uint64_t vb = 1u + (cmd.b % 2048u);
        const uint64_t ib = cmd.c % 1024u;
        const auto up = umaUpLayout(vb, ib);
        if (up.indexOffset < vb || (up.indexOffset % 16u) != 0u || up.span < up.indexOffset + ib ||
            (up.span % kUmaConstRingAlign) != 0u) {
          return fail(35u, i);
        }
        if (allocRes.ok && up.span <= alignedBytes) {
          if (!up.live(allocRes.cursor, st.umaAlloc.capacity, st.umaGpuCompleted,
                       st.umaAlloc.writeCursor)) {
            return fail(36u, i);
          }
        }
        // Bank partition check
        const uint32_t stage = cmd.d & 1u;
        const uint32_t reg = (stage == 0u) ? (cmd.b % 256u) : (cmd.b % 224u);
        const uint32_t bank = umaBankForReg(stage, reg);
        const uint32_t sr = umaBankStartReg(stage, bank);
        const uint32_t rc = umaBankRegCount(stage, bank);
        if (!umaBankValid(stage, bank, rc) || reg < sr || reg >= sr + rc) return fail(37u, i);
        ++res.uma_up_checks;
        break;
      }
      case 21u: {  // UMA_GPU_COMPLETE (whole-slice prefix retirement) + promotion bound
        if (st.umaLiveCount > 0u) {
          const size_t retireCount = 1u + (cmd.a % st.umaLiveCount);
          const uint64_t releaseCursor = st.umaLive[retireCount - 1u].nextCursor;
          st.umaGpuCompleted = std::max(st.umaGpuCompleted, releaseCursor);
          size_t keep = 0u;
          for (size_t k = retireCount; k < st.umaLiveCount; ++k) {
            st.umaLive[keep++] = st.umaLive[k];
          }
          st.umaLiveCount = keep;
        } else {
          st.umaGpuCompleted = st.umaAlloc.writeCursor;
        }
        const uint64_t bankCur = st.umaGpuCompleted;
        const bool prom =
            shouldPromoteStaticUmaBank(st.umaAlloc.writeCursor, bankCur, st.umaAlloc.capacity);
        if (!prom && st.umaAlloc.writeCursor > bankCur &&
            (st.umaAlloc.writeCursor - bankCur) >= (st.umaAlloc.capacity / 4u)) {
          return fail(38u, i);
        }
        break;
      }

      // ----- Family 3: Metal Backend Shared Bump Ring Policy -----
      case 30u: {  // BUMP_ALLOC_AND_NOTE
        const size_t align = 256u;
        const size_t payload = 256u + ((cmd.a % 32u) * 256u);
        const size_t tail = payload + ((cmd.b % 4u) * 256u);
        std::array<BumpRingSpan, 16> combined{};
        size_t combCount = 0u;
        for (size_t k = 0u; k < st.bumpProtectedCount; ++k) {
          combined[combCount++] = st.bumpProtected[k];
        }
        for (uint32_t k = 0u; k < st.bumpReusedCount; ++k) {
          combined[combCount++] = st.bumpReused[k];
        }
        const std::span<const BumpRingSpan> protSpan(combined.data(), combCount);
        auto found = findFreeAlignedOffset(st.bumpCursor, AllRingsState::kBumpCap, align, payload,
                                           tail, protSpan);
        if (!found) {
          found =
              findFreeAlignedOffset(0u, AllRingsState::kBumpCap, align, payload, tail, protSpan);
          if (found) st.bumpCursor = 0u;
        }
        if (found) {
          const size_t off = *found;
          if ((off % align) != 0u || off + tail > AllRingsState::kBumpCap) return fail(40u, i);
          for (const auto& sp : protSpan) {
            if (spansOverlap(off, off + payload, sp.begin, sp.end)) return fail(41u, i);
          }
          // Verify minimality: no smaller aligned offset >= start is free.
          const auto startAl = alignUpPow2Checked(st.bumpCursor, align);
          if (startAl && *startAl < off) {
            for (size_t probe = *startAl; probe < off; probe += align) {
              bool blocked = false;
              for (const auto& sp : protSpan) {
                if (spansOverlap(probe, probe + payload, sp.begin, sp.end)) {
                  blocked = true;
                  break;
                }
              }
              if (!blocked) return fail(42u, i);
            }
          }
          st.bumpCursor = off + payload;
          // Record as protected or reused
          if ((cmd.c & 1u) == 0u) {
            if (st.bumpProtectedCount < st.bumpProtected.size()) {
              st.bumpProtected[st.bumpProtectedCount++] = {off, off + payload};
            } else {
              st.bumpProtected[cmd.c % st.bumpProtected.size()] = {off, off + payload};
            }
          } else {
            noteReusedBumpRingSpan<BumpRingSpan>(st.bumpReused, st.bumpReusedCount,
                                                 AllRingsState::kBumpCap, off, payload);
            if (st.bumpReusedCount > kMaxReusedBumpRingSpans) return fail(43u, i);
            if (st.bumpReusedHistoryCount < st.bumpReusedHistory.size()) {
              st.bumpReusedHistory[st.bumpReusedHistoryCount++] = {off, off + payload};
            }
            // Verify every historical reused interval is fully covered by bumpReused!
            for (size_t h = 0u; h < st.bumpReusedHistoryCount; ++h) {
              const auto& hs = st.bumpReusedHistory[h];
              bool covered = false;
              for (uint32_t r = 0u; r < st.bumpReusedCount; ++r) {
                if (st.bumpReused[r].begin <= hs.begin && hs.end <= st.bumpReused[r].end) {
                  covered = true;
                  break;
                }
              }
              if (!covered) return fail(44u, i);
            }
            ++res.bump_reused_merges;
          }
          ++res.bump_finds;
        } else {
          // Reset protected/reused spans to simulate CB retirement when full.
          st.bumpProtectedCount = 0u;
          st.bumpReusedCount = 0u;
          st.bumpReusedHistoryCount = 0u;
          st.bumpCursor = 0u;
        }
        break;
      }
      case 31u: {  // BUMP_GROW_AND_POOL
        constexpr size_t kInit = 256u * 1024u;
        constexpr size_t kMax = 4u * 1024u * 1024u;
        const size_t reqTail = 256u + (cmd.a % (6u * 1024u * 1024u));
        const size_t nextCap = computeNextRingSegmentCapacity(kInit, kInit, kMax, reqTail);
        if (nextCap < reqTail) return fail(45u, i);
        if (reqTail <= kMax && nextCap > kMax) return fail(46u, i);
        if (reqTail > kMax && shouldPoolCompletedRingSegment(nextCap, kMax, kInit, kMax, 0u, 2u)) {
          return fail(47u, i);
        }
        const uint64_t comp = cmd.b;
        const uint64_t ret = cmd.c;
        const uint64_t ttl = 100u;
        const bool exp = isPooledSegmentExpired(comp, ret, ttl);
        if (exp != (comp > ret && (comp - ret) > ttl)) return fail(48u, i);
        ++res.bump_pool_checks;
        break;
      }

      // ----- Family 4: Dynamic Buffer Rename & Packed Direct Ring -----
      case 40u: {  // REN_ROTATE_AND_TRIM
        const uint32_t mode = cmd.a % 4u;
        if (mode == 0u) {
          const auto ch = selectDiscardRenameSlot(
              std::span<const RenameSlotMeta>(st.renSlots.data(), st.renSlotCount), st.renActiveIdx,
              st.renCompletedSeq);
          if (ch.selection == BufferBackingSelection::Fresh) {
            if (ch.slotIndex != st.renSlotCount) return fail(50u, i);
            for (uint32_t s = 0u; s < st.renSlotCount; ++s) {
              if (st.renSlots[s].lastUsedSeqId <= st.renCompletedSeq &&
                  !st.renSlots[s].replayResident) {
                return fail(51u, i);
              }
            }
            if (st.renSlotCount < st.renSlots.size()) {
              st.renSlots[st.renSlotCount] = RenameSlotMeta{st.renNextSeq++, false};
              st.renActiveIdx = st.renSlotCount++;
            }
          } else {
            if (ch.slotIndex >= st.renSlotCount) return fail(52u, i);
            const auto& m = st.renSlots[ch.slotIndex];
            if (m.lastUsedSeqId > st.renCompletedSeq || m.replayResident) return fail(53u, i);
            st.renActiveIdx = ch.slotIndex;
            st.renSlots[st.renActiveIdx].lastUsedSeqId = st.renNextSeq++;
          }
          ++res.ren_rotations;
        } else if (mode == 1u) {
          const uint32_t idx = cmd.b % st.renSlotCount;
          st.renSlots[idx].replayResident = ((cmd.c & 1u) != 0u);
        } else if (mode == 2u) {
          const uint64_t adv = 1u + (cmd.b % 400u);
          st.renCompletedSeq += adv;
        } else {
          const uint32_t minKeep = 2u;
          const uint64_t ttl = 50u;
          const uint32_t trim = computeRenameRingTrimCount(
              std::span<const RenameSlotMeta>(st.renSlots.data(), st.renSlotCount), st.renActiveIdx,
              0u, st.renCompletedSeq, minKeep, ttl);
          if (trim > 0u) {
            if (st.renSlotCount < minKeep + trim) return fail(54u, i);
            for (uint32_t j = st.renSlotCount - trim; j < st.renSlotCount; ++j) {
              if (j == st.renActiveIdx || st.renSlots[j].replayResident ||
                  st.renSlots[j].lastUsedSeqId > st.renCompletedSeq ||
                  (st.renCompletedSeq - st.renSlots[j].lastUsedSeqId) < ttl) {
                return fail(55u, i);
              }
            }
            st.renSlotCount -= trim;
            ++res.ren_trims;
          }
        }
        break;
      }
      case 41u: {  // REN_PACKED_PLAN
        const uint64_t descSize = 1u + (cmd.a % 20480u);
        const uint32_t reqSlabs = 2u + (cmd.b % (D9C_BUFFER_DIRECT_RING_MAX_SLABS - 1u));
        const auto layout = computePackedDirectRingLayout(descSize, reqSlabs);
        if (layout.packed) {
          if (layout.subStride < descSize || (layout.subStride % kPackedDirectRingSubAlign) != 0u ||
              (layout.totalBackingBytes % kPackedDirectRingPageBytes) != 0u ||
              static_cast<uint64_t>(layout.subStride) * reqSlabs > layout.totalBackingBytes) {
            return fail(56u, i);
          }
        }
        const uint64_t avail = static_cast<uint64_t>(cmd.c) * 4096u;
        const auto plan = planDirectRing(descSize, avail);
        if (plan.vaBytes > avail) return fail(57u, i);
        if (plan.slabs != 0u && (plan.slabs < 2u || plan.slabs > 16u)) return fail(58u, i);
        if (plan.slabs >= 2u && plan.vaBytes > 0u) {
          // Verify 32-bit WoW64 slab address-range boundaries never admit a
          // straddling or wrapping mapping.
          const uint32_t slabSize = static_cast<uint32_t>(descSize);
          std::array<uint64_t, D9C_BUFFER_DIRECT_RING_MAX_SLABS> fitSlabs{};
          std::array<uint64_t, D9C_BUFFER_DIRECT_RING_MAX_SLABS> wrapSlabs{};
          const uint64_t exactBase = 0x100000000ull - plan.vaBytes;
          const uint64_t stride =
              plan.packed.packed ? plan.packed.subStride : (plan.vaBytes / plan.slabs);
          for (uint32_t s = 0u; s < plan.slabs; ++s) {
            fitSlabs[s] = exactBase + static_cast<uint64_t>(s) * stride;
            wrapSlabs[s] = fitSlabs[s] + 1u;
          }
          if (!dxmt9::d3d9::directRingSlabsFitClient(fitSlabs.data(), plan.slabs, slabSize, 4u)) {
            return fail(59u, i);
          }
          // Last slab ends at exactBase + (slabs-1)*stride + slabSize; shifting
          // the last slab to 0x100000000 - slabSize + 1 must always be rejected.
          wrapSlabs[plan.slabs - 1u] = 0x100000000ull - slabSize + 1u;
          if (dxmt9::d3d9::directRingSlabsFitClient(wrapSlabs.data(), plan.slabs, slabSize, 4u)) {
            return fail(60u, i);
          }
        }
        ++res.ren_packed_plans;
        break;
      }

      default:
        return fail(1u, i);
    }
  }

  res.warm_heap_allocs = allocations;
  return res;
}
