// SPDX-License-Identifier: LGPL-2.1-or-later
#include "buffer_rename_ring_abi.h"
#include "resources/policy/dxmt9_buffer_rename_ring.hpp"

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
using dxmt9::resources::BufferBackingSelection;
using dxmt9::resources::canCoalesceStagedRange;
using dxmt9::resources::RenameSlotMeta;
using dxmt9::resources::requiresChunkSealBeforeStagedLock;
using dxmt9::resources::selectDiscardRenameSlot;

constexpr size_t kNumBuffers = 4;
constexpr size_t kBufferBytes = 16;
constexpr size_t kMaxSlots = 32;
constexpr size_t kStagedCap = 64;
constexpr size_t kPendingDrawCap = 64;
constexpr size_t kInFlightCap = 512;

struct StagedEntry {
  uint32_t buf = 0;
  uint32_t gen = 1;
  uint32_t dstOff = 0;
  uint32_t srcOff = 0;
  uint32_t size = 0;
  uint32_t flags = 0;
};

struct PendingDraw {
  uint32_t buf = 0;
  uint32_t off = 0;
  uint32_t size = 0;
  std::array<uint8_t, kBufferBytes> expected{};
};

struct InFlightDraw {
  uint32_t buf = 0;
  uint32_t slot = 0;
  uint32_t off = 0;
  uint32_t size = 0;
  uint64_t commitSeq = 0;
  std::array<uint8_t, kBufferBytes> expected{};
  bool verified = false;
};

struct BackingSlot {
  RenameSlotMeta meta{};
  std::array<uint8_t, kBufferBytes> bytes{};
};

struct LogicalBuffer {
  std::array<BackingSlot, kMaxSlots> ring{};
  uint32_t ringSize = 1;
  uint32_t activeIndex = 0;
  std::array<uint8_t, kBufferBytes> peShadow{};
  bool pendingChunkRef = false;
};

struct RingModel {
  std::array<LogicalBuffer, kNumBuffers> buffers{};
  std::array<uint8_t, kStagedCap * kBufferBytes> stagedBytes{};
  size_t stagedBytesUsed = 0;
  std::array<StagedEntry, kStagedCap> staged{};
  size_t stagedCount = 0;
  std::array<PendingDraw, kPendingDrawCap> pendingDraws{};
  size_t pendingDrawCount = 0;
  std::array<InFlightDraw, kInFlightCap> inFlight{};
  size_t inFlightCount = 0;
  uint64_t nextSeq = 1;
  uint64_t completedSeq = 0;

  bool verifyDraws(Dxmt9RenameResult& res, uint32_t& errCode) {
    for (size_t i = 0; i < inFlightCount; ++i) {
      auto& d = inFlight[i];
      if (d.verified && d.commitSeq <= completedSeq) continue;
      const auto& mem = buffers[d.buf].ring[d.slot].bytes;
      for (uint32_t k = 0; k < d.size; ++k) {
        if (mem[d.off + k] != d.expected[k]) {
          errCode = 2u;
          return false;
        }
      }
      if (!d.verified) {
        d.verified = true;
        ++res.draws_checked;
      }
    }
    return true;
  }

  bool commitChunk(Dxmt9RenameResult& res, uint32_t& errCode) {
    if (stagedCount == 0 && pendingDrawCount == 0) return true;
    // Step 1: flush staged dynamic uploads in FIFO order.
    for (size_t i = 0; i < stagedCount; ++i) {
      const auto& e = staged[i];
      auto& b = buffers[e.buf];
      if ((e.flags & 1u) != 0u) {
        std::array<RenameSlotMeta, kMaxSlots> metas{};
        for (uint32_t s = 0; s < b.ringSize; ++s)
          metas[s] = b.ring[s].meta;
        const auto choice = selectDiscardRenameSlot(
            std::span<const RenameSlotMeta>(metas.data(), b.ringSize), b.activeIndex, completedSeq);
        if (choice.selection == BufferBackingSelection::Fresh) {
          if (b.ringSize >= kMaxSlots) {
            errCode = 4u;
            return false;
          }
          const uint32_t idx = b.ringSize++;
          b.ring[idx] = BackingSlot{};
          b.activeIndex = idx;
          ++res.fresh_allocations;
        } else {
          if (choice.slotIndex >= b.ringSize) {
            errCode = 3u;
            return false;
          }
          const auto& meta = b.ring[choice.slotIndex].meta;
          if (meta.lastUsedSeqId > completedSeq || meta.replayResident) {
            errCode = 3u;
            return false;
          }
          b.activeIndex = choice.slotIndex;
          if (choice.selection == BufferBackingSelection::ActiveIdle) {
            ++res.active_idle_rotations;
          } else {
            ++res.reused_idle_rotations;
          }
        }
      }
      auto& dst = b.ring[b.activeIndex].bytes;
      std::memcpy(dst.data() + e.dstOff, stagedBytes.data() + e.srcOff, e.size);
    }
    stagedCount = 0;
    stagedBytesUsed = 0;

    // Step 2: encode chunk draws & capture active backing snapshots.
    for (size_t i = 0; i < pendingDrawCount; ++i) {
      const auto& pd = pendingDraws[i];
      auto& b = buffers[pd.buf];
      b.ring[b.activeIndex].meta.lastUsedSeqId = nextSeq;
      if (inFlightCount >= kInFlightCap) {
        // Retire completed slots before failing.
        size_t writeIdx = 0;
        for (size_t k = 0; k < inFlightCount; ++k) {
          if (inFlight[k].commitSeq > completedSeq || !inFlight[k].verified) {
            inFlight[writeIdx++] = inFlight[k];
          }
        }
        inFlightCount = writeIdx;
        if (inFlightCount >= kInFlightCap) {
          errCode = 4u;
          return false;
        }
      }
      InFlightDraw slotDraw{};
      slotDraw.buf = pd.buf;
      slotDraw.slot = b.activeIndex;
      slotDraw.off = pd.off;
      slotDraw.size = pd.size;
      slotDraw.commitSeq = nextSeq;
      slotDraw.expected = pd.expected;
      inFlight[inFlightCount++] = slotDraw;
    }
    pendingDrawCount = 0;
    for (auto& b : buffers)
      b.pendingChunkRef = false;
    ++nextSeq;
    return verifyDraws(res, errCode);
  }
};
}  // namespace

extern "C" Dxmt9RenameResult dxmt9_ephyra_buffer_rename_ring(const Dxmt9RenameCommand* commands,
                                                             size_t count) {
  Dxmt9RenameResult res{};
  if (count > 0 && commands == nullptr) {
    res.error = 1u;
    return res;
  }

  struct AllocGuard {
    bool prev;
    AllocGuard() : prev(measuring) {
      allocations = 0;
      measuring = true;
    }
    ~AllocGuard() { measuring = prev; }
  } guard;

  RingModel model{};
  uint32_t errCode = 0u;

  for (size_t i = 0; i < count; ++i) {
    const auto& cmd = commands[i];
    ++res.steps;
    auto fail = [&](uint32_t e) {
      res.error = e;
      res.failed_step = static_cast<uint32_t>(i);
      res.warm_heap_allocs = allocations;
      return res;
    };

    switch (cmd.op) {
      case 0u:    // StageNoOverwrite
      case 1u: {  // StageDiscard
        if (cmd.buf >= kNumBuffers || cmd.size == 0u || cmd.offset > kBufferBytes ||
            cmd.size > kBufferBytes - cmd.offset) {
          return fail(1u);
        }
        const bool isDiscard = (cmd.op == 1u);
        if (requiresChunkSealBeforeStagedLock(isDiscard, model.buffers[cmd.buf].pendingChunkRef)) {
          if (!model.commitChunk(res, errCode)) return fail(errCode);
          ++res.hazard_seals;
        }
        if (model.stagedCount >= kStagedCap ||
            model.stagedBytesUsed + cmd.size > model.stagedBytes.size()) {
          if (!model.commitChunk(res, errCode)) return fail(errCode);
        }
        const uint32_t srcOff = static_cast<uint32_t>(model.stagedBytesUsed);
        const uint8_t fill = static_cast<uint8_t>(cmd.val & 0xFFu);
        std::memset(model.stagedBytes.data() + srcOff, fill, cmd.size);
        model.stagedBytesUsed += cmd.size;
        std::memset(model.buffers[cmd.buf].peShadow.data() + cmd.offset, fill, cmd.size);
        const uint32_t flags = isDiscard ? 1u : 0u;
        if (isDiscard)
          ++res.staged_discard;
        else
          ++res.staged_nooverwrite;

        if (model.stagedCount > 0u) {
          auto& prev = model.staged[model.stagedCount - 1u];
          if (canCoalesceStagedRange(prev.buf, prev.gen, prev.dstOff, prev.srcOff, prev.size,
                                     prev.flags, cmd.buf, 1u, cmd.offset, srcOff, flags)) {
            prev.size += cmd.size;
            ++res.coalesced_uploads;
            break;
          }
        }
        model.staged[model.stagedCount++] =
            StagedEntry{cmd.buf, 1u, cmd.offset, srcOff, cmd.size, flags};
        break;
      }
      case 2u: {  // RecordDraw
        if (cmd.buf >= kNumBuffers || cmd.size == 0u || cmd.offset > kBufferBytes ||
            cmd.size > kBufferBytes - cmd.offset) {
          return fail(1u);
        }
        if (model.pendingDrawCount >= kPendingDrawCap) {
          if (!model.commitChunk(res, errCode)) return fail(errCode);
        }
        PendingDraw pd{};
        pd.buf = cmd.buf;
        pd.off = cmd.offset;
        pd.size = cmd.size;
        std::memcpy(pd.expected.data(), model.buffers[cmd.buf].peShadow.data() + cmd.offset,
                    cmd.size);
        model.pendingDraws[model.pendingDrawCount++] = pd;
        model.buffers[cmd.buf].pendingChunkRef = true;
        break;
      }
      case 3u: {  // CommitChunk
        if (!model.commitChunk(res, errCode)) return fail(errCode);
        break;
      }
      case 4u: {  // GpuComplete
        if (!model.verifyDraws(res, errCode)) return fail(errCode);
        const uint64_t maxDone = (model.nextSeq > 1u) ? (model.nextSeq - 1u) : 0u;
        const uint64_t advance = cmd.val ? cmd.val : 1u;
        model.completedSeq =
            (model.completedSeq + advance <= maxDone) ? (model.completedSeq + advance) : maxDone;
        break;
      }
      case 5u: {  // SetReplayPin
        if (cmd.buf >= kNumBuffers) return fail(1u);
        const uint32_t slot = cmd.offset % model.buffers[cmd.buf].ringSize;
        model.buffers[cmd.buf].ring[slot].meta.replayResident = (cmd.val != 0u);
        break;
      }
      default:
        return fail(1u);
    }
  }

  if (!model.commitChunk(res, errCode) || !model.verifyDraws(res, errCode)) {
    res.error = errCode ? errCode : 2u;
    res.warm_heap_allocs = allocations;
    return res;
  }

  res.warm_heap_allocs = allocations;
  return res;
}
