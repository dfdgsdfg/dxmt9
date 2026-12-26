#pragma once

#include "metal_base/generated/dxmt9_state_tables.generated.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>

namespace dxmt9::direct_wire {

// @formal-binding: domain=rings lean=Dxmt9Rings.BumpRingPolicy

struct BumpRingSpan {
  std::size_t begin = 0u;
  std::size_t end = 0u;
};

constexpr std::size_t kDefaultConstRingMaxSegmentBytes = 32u * 1024u * 1024u;
constexpr std::size_t kDefaultTexUploadRingMaxSegmentBytes = 32u * 1024u * 1024u;
constexpr std::size_t kDefaultMaxPooledRingSegments = 2u;
constexpr std::uint64_t kDefaultPooledRingIdleTtlSeqs = 300u;

constexpr std::optional<std::size_t> alignUpPow2Checked(std::size_t value,
                                                        std::size_t align) noexcept {
  const auto res = convert::generated::bumpRingAlignUpPow2Checked(
      static_cast<std::uint64_t>(value), static_cast<std::uint64_t>(align));
  if (!res.has_value()) return std::nullopt;
  return static_cast<std::size_t>(*res);
}

// Finds the lowest aligned offset >= startOffset in [0, capacity) such that:
//   1. offset + requiredTail <= capacity (Metal buffer bounds safety), and
//   2. [offset, offset + payloadBytes) does not overlap any span in protectedSpans.
// Returns std::nullopt if no valid offset exists in this buffer.
constexpr std::optional<std::size_t> findFreeAlignedOffset(
    std::size_t startOffset, std::size_t capacity, std::size_t align, std::size_t payloadBytes,
    std::size_t requiredTail, std::span<const BumpRingSpan> protectedSpans) noexcept {
  if (capacity == 0u || payloadBytes == 0u || requiredTail < payloadBytes) return std::nullopt;
  auto alignedStart = alignUpPow2Checked(startOffset, align);
  if (!alignedStart) return std::nullopt;
  std::size_t cand = *alignedStart;
  const std::size_t maxIterations = protectedSpans.size() + 1u;
  for (std::size_t iter = 0u; iter < maxIterations; ++iter) {
    if (cand > capacity || requiredTail > capacity - cand) return std::nullopt;
    std::size_t maxBlockingEnd = 0u;
    bool blocked = false;
    for (const auto& span : protectedSpans) {
      if (convert::generated::bumpRingSpanOverlaps(
              static_cast<std::uint64_t>(cand), static_cast<std::uint64_t>(payloadBytes),
              static_cast<std::uint64_t>(span.begin), static_cast<std::uint64_t>(span.end))) {
        blocked = true;
        if (span.end > maxBlockingEnd) maxBlockingEnd = span.end;
      }
    }
    if (!blocked) return cand;
    auto nextCand = alignUpPow2Checked(maxBlockingEnd, align);
    if (!nextCand || *nextCand <= cand) return std::nullopt;
    cand = *nextCand;
  }
  return std::nullopt;
}

// Computes the next segment capacity when a bump ring cannot satisfy an allocation
// in its current segment. Normal doubling is strictly capped at maxSegmentCapacity
// so rings never grow exponentially to 512 MiB / 1 GiB. Oversized single allocations
// (> maxSegmentCapacity) allocate an ad-hoc 64 KiB-aligned buffer that is not pooled.
constexpr std::size_t computeNextRingSegmentCapacity(std::size_t currentCapacity,
                                                     std::size_t initialCapacity,
                                                     std::size_t maxSegmentCapacity,
                                                     std::size_t requiredTail) noexcept {
  constexpr std::size_t kAdHocAlign = 64u * 1024u;
  const std::size_t effectiveMax = std::max(initialCapacity, maxSegmentCapacity);
  if (requiredTail > effectiveMax) {
    auto aligned = alignUpPow2Checked(requiredTail, kAdHocAlign);
    return aligned ? *aligned : requiredTail;
  }
  std::size_t cap = std::max<std::size_t>(initialCapacity, 16u);
  if (currentCapacity > 0u) {
    const std::size_t doubled =
        currentCapacity <= (effectiveMax / 2u) ? currentCapacity * 2u : effectiveMax;
    cap = std::max(cap, std::min(doubled, effectiveMax));
  }
  while (cap < requiredTail && cap < effectiveMax) {
    cap = (cap <= effectiveMax / 2u) ? (cap * 2u) : effectiveMax;
  }
  return std::min(std::max(cap, requiredTail), effectiveMax);
}

constexpr bool shouldPoolCompletedRingSegment(
    std::size_t segmentCapacity, std::size_t activeCapacity, std::size_t initialCapacity,
    std::size_t maxSegmentCapacity, std::size_t currentPoolSize, std::size_t maxPoolSize) noexcept {
  return convert::generated::shouldPoolCompletedRingSegment(
      static_cast<std::uint64_t>(segmentCapacity), static_cast<std::uint64_t>(activeCapacity),
      static_cast<std::uint64_t>(initialCapacity), static_cast<std::uint64_t>(maxSegmentCapacity),
      static_cast<std::uint64_t>(currentPoolSize), static_cast<std::uint64_t>(maxPoolSize));
}

constexpr bool isPooledSegmentExpired(std::uint64_t completedSeq, std::uint64_t retiredSeq,
                                      std::uint64_t idleTtlSeqs) noexcept {
  return convert::generated::isPooledSegmentExpired(completedSeq, retiredSeq, idleTtlSeqs);
}

constexpr std::size_t kMaxReusedBumpRingSpans = 8u;
constexpr std::size_t kReusedBumpRingMergeGap = 64u * 1024u;

// Track up to `spans.size()` (8 in production) disjoint reused intervals,
// merging nearby intervals within 64 KiB and collapsing into the closest
// bucket once full. Formally verified in Dxmt9Rings/BumpRingPolicy.lean.
template <typename SpanT>
constexpr void noteReusedBumpRingSpan(std::span<SpanT> spans, std::uint32_t& spanCount,
                                      std::size_t capacity, std::size_t off,
                                      std::size_t bytes) noexcept {
  if (bytes == 0u || capacity == 0u || spans.empty()) return;
  const std::size_t end = (off > capacity || bytes > capacity - off) ? capacity : (off + bytes);
  if (end <= off) return;
  const std::uint32_t maxSpans = static_cast<std::uint32_t>(spans.size());
  if (spanCount > maxSpans) spanCount = maxSpans;
  std::uint32_t bestIdx = spanCount;
  std::size_t bestGap = std::numeric_limits<std::size_t>::max();
  for (std::uint32_t i = 0u; i < spanCount; ++i) {
    const auto& sp = spans[i];
    std::size_t gap = 0u;
    if (end < sp.begin) {
      gap = sp.begin - end;
    } else if (off > sp.end) {
      gap = off - sp.end;
    }
    if (gap <= kReusedBumpRingMergeGap) {
      spans[i].begin = std::min(sp.begin, off);
      spans[i].end = std::max(sp.end, end);
      return;
    }
    if (gap < bestGap) {
      bestGap = gap;
      bestIdx = i;
    }
  }
  if (spanCount < maxSpans) {
    SpanT inserted{};
    inserted.begin = off;
    inserted.end = end;
    spans[spanCount++] = inserted;
  } else if (bestIdx < spanCount) {
    spans[bestIdx].begin = std::min(spans[bestIdx].begin, off);
    spans[bestIdx].end = std::max(spans[bestIdx].end, end);
  }
}

}  // namespace dxmt9::direct_wire
