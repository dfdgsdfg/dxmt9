#pragma once

// Zero-copy UMA D3DPOOL_MANAGED lock acquisition result and multi-lock
// dirty-range coalescer shared between the Metal resource pool and the
// non-Metal provider layer.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <span>
#include <vector>

namespace dxmt9::resources {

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
};

struct ManagedPatchSlice {
  std::uint64_t dstOffset = 0u;
  std::uint32_t srcOffset = 0u;
  std::uint32_t size = 0u;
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

private:
  std::vector<Span> spans_;
  std::uint64_t totalBytes_ = 0u;
};

}  // namespace dxmt9::resources
