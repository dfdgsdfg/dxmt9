#pragma once

// @formal-binding: domain=rings lean=Dxmt9Rings.RenameRing tla=formal/tla/rings/PackedSuballocTrimAndUploadCursor.tla

// Zero-copy UMA D3DPOOL_MANAGED lock acquisition policy, bounded in-flight
// GPU partial-patch overlay, data-race-free gap-only RMW seeding, and
// multi-lock dirty-range coalescer shared between the Metal resource pool and
// the non-Metal provider layer.

#include "resources/policy/dxmt9_buffer_rename_ring.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <span>
#include <utility>
#include <vector>

namespace dxmt9::resources {

enum class ManagedUmaLockAction : std::uint8_t {
  DirectMap = 0u,
  PartialPatch = 1u,
  DrainAndRetry = 2u,
};

inline constexpr std::uint64_t kManagedPartialPatchOverlayMaxBytes =
    convert::generated::kManagedPartialPatchOverlayMaxBytes;
inline constexpr std::uint32_t kManagedPartialPatchOverlayMaxEntries =
    convert::generated::kManagedPartialPatchOverlayMaxEntries;

[[nodiscard]] inline constexpr ManagedUmaLockAction planManagedUmaLockAction(
    std::uint64_t bufferSize, std::uint64_t lockSize, bool readOnly, bool activeBusy,
    std::uint32_t pendingPatchCount, std::uint64_t pendingPatchBytes,
    bool lockOverlapsPending) noexcept {
  return static_cast<ManagedUmaLockAction>(convert::generated::planManagedUmaLockActionCode(
      bufferSize, lockSize, readOnly, activeBusy, pendingPatchCount, pendingPatchBytes,
      lockOverlapsPending));
}

[[nodiscard]] inline constexpr bool canDeferManagedLockRingIngest(
    bool allowDirectMapping, bool isManaged, bool notShared, bool noCpuStorage, bool isReadOnly,
    bool notDrawTimeUpload, std::uint64_t bufferSize, std::uint64_t lockSize) noexcept {
  return convert::generated::canDeferManagedLockRingIngest(allowDirectMapping, isManaged, notShared,
                                                           noCpuStorage, isReadOnly,
                                                           notDrawTimeUpload, bufferSize, lockSize);
}

[[nodiscard]] inline constexpr bool shouldFlushOrderedManagedPatchBeforeSlot(
    std::uint64_t patchAfterProducerSeq, std::uint64_t nextSlotSeq) noexcept {
  return convert::generated::shouldFlushOrderedManagedPatchBeforeSlot(patchAfterProducerSeq,
                                                                      nextSlotSeq);
}

struct ManagedPatchSlice {
  std::uint64_t dstOffset = 0u;
  std::uint32_t srcOffset = 0u;
  std::uint32_t size = 0u;
};

struct ManagedPendingPatchPayload {
  std::vector<ManagedPatchSlice> slices;
  std::vector<std::uint8_t> bytes;
  std::uint64_t minOffset = 0u;
  std::uint64_t maxEnd = 0u;
  std::uint64_t totalSliceBytes = 0u;
  std::uint64_t orderSeq = 0u;
  mutable std::atomic<bool> gpuCompleted{false};

  [[nodiscard]] bool overlaps(std::uint64_t offset, std::uint64_t size) const noexcept {
    if (size == 0u || slices.empty()) return false;
    if (offset > std::numeric_limits<std::uint64_t>::max() - size) return true;
    const std::uint64_t end = offset + size;
    if (end <= minOffset || offset >= maxEnd) return false;
    for (const auto& sl : slices) {
      const std::uint64_t slEnd = sl.dstOffset + sl.size;
      if (sl.dstOffset < end && slEnd > offset) {
        return true;
      }
    }
    return false;
  }
};

[[nodiscard]] inline std::uint64_t nextManagedPatchOrderSeq() noexcept {
  static std::atomic<std::uint64_t> seq{1u};
  return seq.fetch_add(1u, std::memory_order_relaxed);
}

[[nodiscard]] inline std::shared_ptr<ManagedPendingPatchPayload> buildManagedPendingPatchPayload(
    std::span<const ManagedPatchSlice> slices, std::span<const std::uint8_t> patchBytes) {
  if (slices.empty() || patchBytes.empty()) {
    return nullptr;
  }
  std::uint64_t minOff = std::numeric_limits<std::uint64_t>::max();
  std::uint64_t maxEnd = 0u;
  std::uint64_t totalSliceBytes = 0u;
  for (const auto& sl : slices) {
    if (sl.size == 0u || sl.srcOffset > patchBytes.size() ||
        sl.size > patchBytes.size() - sl.srcOffset) {
      return nullptr;
    }
    if (sl.dstOffset > std::numeric_limits<std::uint64_t>::max() - sl.size) {
      return nullptr;
    }
    const std::uint64_t slEnd = sl.dstOffset + sl.size;
    minOff = std::min(minOff, sl.dstOffset);
    maxEnd = std::max(maxEnd, slEnd);
    totalSliceBytes += sl.size;
  }
  if (totalSliceBytes == 0u) {
    return nullptr;
  }
  auto payload = std::make_shared<ManagedPendingPatchPayload>();
  payload->slices.assign(slices.begin(), slices.end());
  payload->bytes.assign(patchBytes.begin(), patchBytes.end());
  payload->minOffset = minOff;
  payload->maxEnd = maxEnd;
  payload->totalSliceBytes = totalSliceBytes;
  payload->orderSeq = nextManagedPatchOrderSeq();
  return payload;
}

class ManagedPendingPatchOverlay {
public:
  struct Entry {
    std::shared_ptr<const ManagedPendingPatchPayload> payload;
    std::shared_ptr<std::atomic<bool>> completed;
  };

  void pruneCompleted() noexcept {
    std::size_t writeIdx = 0u;
    std::uint64_t totalBytes = 0u;
    for (std::size_t i = 0u; i < entries_.size(); ++i) {
      auto& e = entries_[i];
      const bool done = !e.payload || !e.completed ||
                        e.completed->load(std::memory_order_acquire) ||
                        e.payload->gpuCompleted.load(std::memory_order_acquire);
      if (done) {
        if (e.payload && e.completed && e.completed->load(std::memory_order_acquire)) {
          e.payload->gpuCompleted.store(true, std::memory_order_release);
        }
        continue;
      }
      totalBytes += e.payload->totalSliceBytes;
      if (writeIdx != i) {
        entries_[writeIdx] = std::move(e);
      }
      ++writeIdx;
    }
    entries_.resize(writeIdx);
    totalBytes_ = totalBytes;
  }

  // Remove a prepared entry when enqueue fails without marking it GPU-completed.
  void rollback(const ManagedPendingPatchPayload* ptr) noexcept {
    if (!ptr) return;
    std::size_t writeIdx = 0u;
    std::uint64_t totalBytes = 0u;
    for (std::size_t i = 0u; i < entries_.size(); ++i) {
      auto& e = entries_[i];
      if (e.payload.get() == ptr) {
        continue;
      }
      if (e.payload) {
        totalBytes += e.payload->totalSliceBytes;
      }
      if (writeIdx != i) {
        entries_[writeIdx] = std::move(e);
      }
      ++writeIdx;
    }
    entries_.resize(writeIdx);
    totalBytes_ = totalBytes;
  }

  void push(std::shared_ptr<const ManagedPendingPatchPayload> payload,
            std::shared_ptr<std::atomic<bool>> completed) {
    if (!payload || !completed) return;
    totalBytes_ += payload->totalSliceBytes;
    entries_.push_back(Entry{std::move(payload), std::move(completed)});
  }

  void clear() noexcept {
    entries_.clear();
    totalBytes_ = 0u;
  }

  [[nodiscard]] bool empty() const noexcept { return entries_.empty(); }
  [[nodiscard]] std::uint32_t pendingCount() const noexcept {
    return static_cast<std::uint32_t>(
        std::min<std::size_t>(entries_.size(), std::numeric_limits<std::uint32_t>::max()));
  }
  [[nodiscard]] std::uint64_t pendingBytes() const noexcept { return totalBytes_; }

  [[nodiscard]] bool overlaps(std::uint64_t offset, std::uint64_t size) const noexcept {
    for (const auto& e : entries_) {
      if (!e.payload || !e.completed || e.completed->load(std::memory_order_acquire)) {
        continue;
      }
      if (e.payload->overlaps(offset, size)) {
        return true;
      }
    }
    return false;
  }

  void liveSummary(std::uint64_t offset, std::uint64_t size, std::uint32_t& outLiveCount,
                   std::uint64_t& outLiveBytes, bool& outOverlaps) const noexcept {
    outLiveCount = 0u;
    outLiveBytes = 0u;
    outOverlaps = false;
    for (const auto& e : entries_) {
      if (!e.payload || !e.completed || e.completed->load(std::memory_order_acquire)) {
        continue;
      }
      if (outLiveCount < std::numeric_limits<std::uint32_t>::max()) {
        ++outLiveCount;
      }
      outLiveBytes += e.payload->totalSliceBytes;
      if (!outOverlaps && e.payload->overlaps(offset, size)) {
        outOverlaps = true;
      }
    }
  }

  [[nodiscard]] bool containsPayload(const ManagedPendingPatchPayload* ptr) const noexcept {
    if (!ptr) return false;
    for (const auto& e : entries_) {
      if (!e.payload || !e.completed || e.completed->load(std::memory_order_acquire)) {
        continue;
      }
      if (e.payload.get() == ptr) {
        return true;
      }
    }
    return false;
  }

  [[nodiscard]] bool containsPayloadAnyState(const ManagedPendingPatchPayload* ptr) const noexcept {
    if (!ptr) return false;
    for (const auto& e : entries_) {
      if (e.payload && e.payload.get() == ptr) {
        return true;
      }
    }
    return false;
  }

  void snapshotOverlapping(
      std::uint64_t offset, std::uint64_t size,
      std::vector<std::shared_ptr<const ManagedPendingPatchPayload>>& out) const {
    for (const auto& e : entries_) {
      if (!e.payload || !e.completed || e.completed->load(std::memory_order_acquire)) {
        continue;
      }
      if (e.payload->overlaps(offset, size)) {
        out.push_back(e.payload);
      }
    }
  }

  [[nodiscard]] std::span<const Entry> entries() const noexcept { return entries_; }

private:
  std::vector<Entry> entries_;
  std::uint64_t totalBytes_ = 0u;
};

inline void appendUniqueOrderedManagedPayloads(
    const ManagedPendingPatchOverlay& overlay,
    std::span<const std::shared_ptr<const ManagedPendingPatchPayload>> extraOrderedPayloads,
    std::uint64_t lockOffset, std::uint64_t lockSize, std::uint32_t& outLiveCount,
    std::uint64_t& outLiveBytes, bool& outOverlaps,
    std::vector<std::shared_ptr<const ManagedPendingPatchPayload>>* outOverlapping) {
  outLiveCount = 0u;
  outLiveBytes = 0u;
  outOverlaps = false;
  for (const auto& e : overlay.entries()) {
    if (!e.payload || !e.completed) {
      continue;
    }
    if (e.completed->load(std::memory_order_acquire) ||
        e.payload->gpuCompleted.load(std::memory_order_acquire)) {
      e.payload->gpuCompleted.store(true, std::memory_order_release);
      continue;
    }
    if (outLiveCount < std::numeric_limits<std::uint32_t>::max()) {
      ++outLiveCount;
    }
    outLiveBytes =
        (e.payload->totalSliceBytes > std::numeric_limits<std::uint64_t>::max() - outLiveBytes)
            ? std::numeric_limits<std::uint64_t>::max()
            : (outLiveBytes + e.payload->totalSliceBytes);
    if (e.payload->overlaps(lockOffset, lockSize)) {
      outOverlaps = true;
      if (outOverlapping != nullptr) {
        outOverlapping->push_back(e.payload);
      }
    }
  }
  for (std::size_t i = 0u; i < extraOrderedPayloads.size(); ++i) {
    const auto& payload = extraOrderedPayloads[i];
    if (!payload || payload->gpuCompleted.load(std::memory_order_acquire) ||
        overlay.containsPayloadAnyState(payload.get())) {
      continue;
    }
    bool dupInExtra = false;
    for (std::size_t j = 0u; j < i; ++j) {
      if (extraOrderedPayloads[j].get() == payload.get()) {
        dupInExtra = true;
        break;
      }
    }
    if (dupInExtra) {
      continue;
    }
    if (outLiveCount < std::numeric_limits<std::uint32_t>::max()) {
      ++outLiveCount;
    }
    outLiveBytes =
        (payload->totalSliceBytes > std::numeric_limits<std::uint64_t>::max() - outLiveBytes)
            ? std::numeric_limits<std::uint64_t>::max()
            : (outLiveBytes + payload->totalSliceBytes);
    if (payload->overlaps(lockOffset, lockSize)) {
      outOverlaps = true;
      if (outOverlapping != nullptr) {
        outOverlapping->push_back(payload);
      }
    }
  }
  if (outOverlapping != nullptr && outOverlapping->size() > 1u) {
    std::stable_sort(
        outOverlapping->begin(), outOverlapping->end(),
        [](const auto& a, const auto& b) noexcept { return a->orderSeq < b->orderSeq; });
  }
}

struct DirectManagedUmaLockResult {
  bool ok = false;
  void* contents = nullptr;
  std::uint64_t metalHandle = 0u;
  std::uint64_t allocatedBytes = 0u;
  std::uint64_t contentRevision = 0u;
  bool rotated = false;
  // True when an active GPU-busy large MANAGED buffer takes the partial GPU
  // patch path instead of full-buffer rotation + memcpy.
  bool partialPatch = false;
  // True when a prior partial GPU patch blit into `active` is still pending on
  // the GPU; caller must drain the queue and retry so CPU reads observe it.
  bool needsPendingPatchDrain = false;
  // True when one or more GPU partial-patch blits are active on `active`,
  // forbidding direct backing reads for gap-bridging during Unlock.
  bool hasAnyPendingPatches = false;
  // Live in-flight patch payloads overlapping the locked range (oldest->newest)
  // for data-race-free RMW seeding.
  std::vector<std::shared_ptr<const ManagedPendingPatchPayload>> overlappingPendingPatches{};
};

// Coalesces multiple partial Lock/Unlock byte ranges on a GPU-busy
// D3DPOOL_MANAGED buffer into sorted, non-overlapping spans so consecutive
// partial updates before the next draw upload in a single batched GPU patch.
class ManagedDirtyRangeMerger {
public:
  static constexpr std::size_t kMaxSpans = 16u;
  static constexpr std::uint64_t kMergeGapBytes = 64u;

  struct Span {
    std::uint64_t offset = 0u;
    std::vector<std::uint8_t> data;

    [[nodiscard]] std::uint64_t end() const noexcept { return offset + data.size(); }
  };

  [[nodiscard]] bool empty() const noexcept { return spans_.empty(); }
  [[nodiscard]] std::size_t spanCount() const noexcept { return spans_.size(); }
  [[nodiscard]] std::uint64_t totalBytes() const noexcept { return totalBytes_; }
  [[nodiscard]] std::span<const Span> spans() const noexcept { return spans_; }

  void clear() noexcept {
    spans_.clear();
    totalBytes_ = 0u;
  }

  // Seed a new Lock buffer with `backingContents[offset..offset+size)` overlaid
  // with any already-staged dirty ranges so back-to-back Read-Modify-Write
  // partial Locks observe prior uncommitted writes without draining the GPU.
  void seedFromStaged(std::uint64_t offset, std::uint64_t size, std::uint8_t* dst,
                      const std::uint8_t* backingContents,
                      std::uint64_t backingSize) const noexcept {
    if (!dst || size == 0u) return;
    if (backingContents && offset < backingSize) {
      const std::uint64_t copyLen = std::min<std::uint64_t>(size, backingSize - offset);
      std::memcpy(dst, backingContents + offset, static_cast<std::size_t>(copyLen));
    }
    const std::uint64_t lockEnd = offset + size;
    for (const auto& s : spans_) {
      if (s.end() <= offset) continue;
      if (s.offset >= lockEnd) break;
      const std::uint64_t ovStart = std::max(offset, s.offset);
      const std::uint64_t ovEnd = std::min(lockEnd, s.end());
      if (ovEnd > ovStart) {
        std::memcpy(dst + (ovStart - offset), s.data.data() + (ovStart - s.offset),
                    static_cast<std::size_t>(ovEnd - ovStart));
      }
    }
  }

  // Merge `[offset, offset + data.size())` into the sorted non-overlapping
  // dirty-span list. Overlapping/adjacent spans (or spans separated by at most
  // `kMergeGapBytes` when `backingContents` is supplied) are fused into one
  // contiguous range, with the newer write taking precedence on overlap.
  void addRange(std::uint64_t offset, std::span<const std::uint8_t> data,
                const std::uint8_t* backingContents = nullptr, std::uint64_t backingSize = 0u) {
    if (data.empty()) return;
    const std::uint64_t newStart = offset;
    const std::uint64_t newEnd = offset + data.size();
    const std::uint64_t gapTol = (backingContents && newEnd <= backingSize) ? kMergeGapBytes : 0u;

    std::size_t first = 0u;
    while (first < spans_.size() && spans_[first].end() + gapTol < newStart) {
      ++first;
    }
    std::size_t last = first;
    while (last < spans_.size() && spans_[last].offset <= newEnd + gapTol) {
      ++last;
    }

    if (first == last) {
      Span inserted;
      inserted.offset = newStart;
      inserted.data.assign(data.begin(), data.end());
      totalBytes_ += inserted.data.size();
      spans_.insert(spans_.begin() + static_cast<std::ptrdiff_t>(first), std::move(inserted));
    } else {
      const std::uint64_t mergedStart = std::min(newStart, spans_[first].offset);
      const std::uint64_t mergedEnd = std::max(newEnd, spans_[last - 1u].end());
      const std::size_t mergedLen = static_cast<std::size_t>(mergedEnd - mergedStart);
      std::vector<std::uint8_t> mergedData(mergedLen, 0u);
      if (backingContents && mergedEnd <= backingSize) {
        std::memcpy(mergedData.data(), backingContents + mergedStart, mergedLen);
      }
      std::uint64_t removedBytes = 0u;
      for (std::size_t i = first; i < last; ++i) {
        removedBytes += spans_[i].data.size();
        std::memcpy(mergedData.data() + (spans_[i].offset - mergedStart), spans_[i].data.data(),
                    spans_[i].data.size());
      }
      std::memcpy(mergedData.data() + (newStart - mergedStart), data.data(), data.size());

      spans_[first].offset = mergedStart;
      spans_[first].data = std::move(mergedData);
      if (last > first + 1u) {
        spans_.erase(spans_.begin() + static_cast<std::ptrdiff_t>(first + 1u),
                     spans_.begin() + static_cast<std::ptrdiff_t>(last));
      }
      totalBytes_ = totalBytes_ - removedBytes + mergedLen;
    }

    // Keep span count bounded by fusing the closest adjacent pair.
    while (spans_.size() > kMaxSpans && backingContents != nullptr) {
      std::size_t bestIdx = 0u;
      std::uint64_t bestGap = std::numeric_limits<std::uint64_t>::max();
      for (std::size_t i = 0u; i + 1u < spans_.size(); ++i) {
        if (spans_[i + 1u].end() > backingSize) continue;
        const std::uint64_t gap = spans_[i + 1u].offset - spans_[i].end();
        if (gap < bestGap) {
          bestGap = gap;
          bestIdx = i;
        }
      }
      if (bestGap == std::numeric_limits<std::uint64_t>::max()) {
        break;
      }
      auto& left = spans_[bestIdx];
      auto& right = spans_[bestIdx + 1u];
      const std::uint64_t gapStart = left.end();
      const std::size_t gapLen = static_cast<std::size_t>(right.offset - gapStart);
      const std::size_t oldLeft = left.data.size();
      left.data.resize(oldLeft + gapLen + right.data.size());
      if (gapLen != 0u) {
        std::memcpy(left.data.data() + oldLeft, backingContents + gapStart, gapLen);
      }
      std::memcpy(left.data.data() + oldLeft + gapLen, right.data.data(), right.data.size());
      totalBytes_ += gapLen;
      spans_.erase(spans_.begin() + static_cast<std::ptrdiff_t>(bestIdx + 1u));
    }
  }

  void takeCoalesced(std::vector<ManagedPatchSlice>& outSlices,
                     std::vector<std::uint8_t>& outBytes) {
    outSlices.clear();
    outBytes.clear();
    if (spans_.empty()) return;
    outSlices.reserve(spans_.size());
    outBytes.reserve(static_cast<std::size_t>(totalBytes_));
    for (const auto& s : spans_) {
      if (s.data.empty()) continue;
      const std::uint32_t srcOff = static_cast<std::uint32_t>(outBytes.size());
      outSlices.push_back(ManagedPatchSlice{
          .dstOffset = s.offset,
          .srcOffset = srcOff,
          .size = static_cast<std::uint32_t>(s.data.size()),
      });
      outBytes.insert(outBytes.end(), s.data.begin(), s.data.end());
    }
    clear();
  }

  // Seal coalesced dirty ranges directly into an immutable GPU patch payload.
  // Moves the backing vector with zero copy on the common single-span path.
  [[nodiscard]] std::shared_ptr<const ManagedPendingPatchPayload> takeCoalescedPayload() {
    if (spans_.empty()) {
      return nullptr;
    }
    if (spans_.size() == 1u) {
      auto& s = spans_.front();
      if (s.data.empty() || s.data.size() > std::numeric_limits<std::uint32_t>::max() ||
          s.offset > std::numeric_limits<std::uint64_t>::max() - s.data.size()) {
        clear();
        return nullptr;
      }
      const std::uint32_t sz = static_cast<std::uint32_t>(s.data.size());
      const std::uint64_t dstOffset = s.offset;
      auto payload = std::make_shared<ManagedPendingPatchPayload>();
      payload->slices.push_back(ManagedPatchSlice{
          .dstOffset = dstOffset,
          .srcOffset = 0u,
          .size = sz,
      });
      payload->bytes = std::move(s.data);
      if (payload->bytes.capacity() > payload->bytes.size() * 2u &&
          payload->bytes.capacity() > 4096u) {
        payload->bytes.shrink_to_fit();
      }
      payload->minOffset = dstOffset;
      payload->maxEnd = dstOffset + sz;
      payload->totalSliceBytes = sz;
      payload->orderSeq = nextManagedPatchOrderSeq();
      clear();
      return payload;
    }
    auto payload = std::make_shared<ManagedPendingPatchPayload>();
    payload->slices.reserve(spans_.size());
    if (totalBytes_ > payload->bytes.max_size()) {
      clear();
      return nullptr;
    }
    payload->bytes.reserve(static_cast<std::size_t>(totalBytes_));
    std::uint64_t minOff = std::numeric_limits<std::uint64_t>::max();
    std::uint64_t maxEnd = 0u;
    std::uint64_t totalSliceBytes = 0u;
    for (const auto& s : spans_) {
      if (s.data.empty()) continue;
      if (s.data.size() > std::numeric_limits<std::uint32_t>::max() ||
          payload->bytes.size() > std::numeric_limits<std::uint32_t>::max() - s.data.size() ||
          s.offset > std::numeric_limits<std::uint64_t>::max() - s.data.size()) {
        clear();
        return nullptr;
      }
      const std::uint32_t srcOff = static_cast<std::uint32_t>(payload->bytes.size());
      const std::uint32_t sz = static_cast<std::uint32_t>(s.data.size());
      const std::uint64_t slEnd = s.offset + sz;
      minOff = std::min(minOff, s.offset);
      maxEnd = std::max(maxEnd, slEnd);
      totalSliceBytes += sz;
      payload->slices.push_back(ManagedPatchSlice{
          .dstOffset = s.offset,
          .srcOffset = srcOff,
          .size = sz,
      });
      payload->bytes.insert(payload->bytes.end(), s.data.begin(), s.data.end());
    }
    clear();
    if (totalSliceBytes == 0u) {
      return nullptr;
    }
    payload->minOffset = minOff;
    payload->maxEnd = maxEnd;
    payload->totalSliceBytes = totalSliceBytes;
    payload->orderSeq = nextManagedPatchOrderSeq();
    return payload;
  }

private:
  std::vector<Span> spans_;
  std::uint64_t totalBytes_ = 0u;
};

// Seed a writable partial-lock scratch buffer for `[offset, offset + size)`
// without reading any byte currently targeted by an in-flight GPU patch blit.
// Uncovered gaps are copied from `backingContents`, then `pendingPayloads` are
// replayed oldest->newest, and finally uncommitted `stagedDirty` spans overlay
// on top.
inline void seedManagedLockRangeDataRaceFree(
    std::uint64_t offset, std::uint64_t size, std::uint8_t* dst,
    const std::uint8_t* backingContents, std::uint64_t backingSize,
    std::span<const std::shared_ptr<const ManagedPendingPatchPayload>> pendingPayloads,
    const ManagedDirtyRangeMerger* stagedDirty = nullptr) {
  if (!dst || size == 0u) return;
  if (pendingPayloads.empty()) {
    if (stagedDirty != nullptr) {
      stagedDirty->seedFromStaged(offset, size, dst, backingContents, backingSize);
    } else if (backingContents && offset < backingSize) {
      const std::uint64_t copyLen = std::min<std::uint64_t>(size, backingSize - offset);
      std::memcpy(dst, backingContents + offset, static_cast<std::size_t>(copyLen));
    }
    return;
  }

  const std::uint64_t lockEnd = (offset <= std::numeric_limits<std::uint64_t>::max() - size)
                                    ? (offset + size)
                                    : std::numeric_limits<std::uint64_t>::max();
  const std::uint64_t backingEnd = std::min<std::uint64_t>(lockEnd, backingSize);

  using Interval = std::pair<std::uint64_t, std::uint64_t>;
  std::array<Interval, 64u> stackIntervals{};
  std::size_t stackCount = 0u;
  std::vector<Interval> heapIntervals;
  auto pushInterval = [&](std::uint64_t s, std::uint64_t e) {
    if (e <= s) return;
    if (!heapIntervals.empty()) {
      heapIntervals.emplace_back(s, e);
    } else if (stackCount < stackIntervals.size()) {
      stackIntervals[stackCount++] = {s, e};
    } else {
      heapIntervals.assign(stackIntervals.begin(), stackIntervals.end());
      heapIntervals.emplace_back(s, e);
    }
  };
  for (const auto& payload : pendingPayloads) {
    if (!payload) continue;
    for (const auto& sl : payload->slices) {
      const std::uint64_t slEnd = sl.dstOffset + sl.size;
      const std::uint64_t ovStart = std::max(offset, sl.dstOffset);
      const std::uint64_t ovEnd = std::min(lockEnd, slEnd);
      if (ovEnd > ovStart) {
        pushInterval(ovStart, ovEnd);
      }
    }
  }
  const std::span<Interval> intervals =
      !heapIntervals.empty() ? std::span<Interval>(heapIntervals.data(), heapIntervals.size())
                             : std::span<Interval>(stackIntervals.data(), stackCount);
  std::sort(intervals.begin(), intervals.end(),
            [](const Interval& a, const Interval& b) { return a.first < b.first; });

  // Copy ONLY uncovered gaps from the live GPU-visible backing.
  if (backingContents && offset < backingEnd) {
    std::uint64_t cursor = offset;
    for (const auto& iv : intervals) {
      if (iv.first >= backingEnd) break;
      if (iv.first > cursor) {
        const std::uint64_t gapEnd = std::min(iv.first, backingEnd);
        std::memcpy(dst + (cursor - offset), backingContents + cursor,
                    static_cast<std::size_t>(gapEnd - cursor));
      }
      if (iv.second > cursor) {
        cursor = std::min(iv.second, backingEnd);
      }
    }
    if (cursor < backingEnd) {
      std::memcpy(dst + (cursor - offset), backingContents + cursor,
                  static_cast<std::size_t>(backingEnd - cursor));
    }
  }

  // Replay overlapping in-flight GPU patches in FIFO submission order.
  for (const auto& payload : pendingPayloads) {
    if (!payload) continue;
    for (const auto& sl : payload->slices) {
      const std::uint64_t slEnd = sl.dstOffset + sl.size;
      const std::uint64_t ovStart = std::max(offset, sl.dstOffset);
      const std::uint64_t ovEnd = std::min(lockEnd, slEnd);
      if (ovEnd > ovStart) {
        const std::size_t sliceLocalOff = static_cast<std::size_t>(ovStart - sl.dstOffset);
        std::memcpy(dst + (ovStart - offset), payload->bytes.data() + sl.srcOffset + sliceLocalOff,
                    static_cast<std::size_t>(ovEnd - ovStart));
      }
    }
  }

  // Overlay any staged uncommitted CPU dirty spans on top.
  if (stagedDirty != nullptr) {
    for (const auto& s : stagedDirty->spans()) {
      if (s.end() <= offset) continue;
      if (s.offset >= lockEnd) break;
      const std::uint64_t ovStart = std::max(offset, s.offset);
      const std::uint64_t ovEnd = std::min(lockEnd, s.end());
      if (ovEnd > ovStart) {
        std::memcpy(dst + (ovStart - offset), s.data.data() + (ovStart - s.offset),
                    static_cast<std::size_t>(ovEnd - ovStart));
      }
    }
  }
}

}  // namespace dxmt9::resources
