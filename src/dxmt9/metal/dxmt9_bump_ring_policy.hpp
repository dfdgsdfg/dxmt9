#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>

namespace dxmt9::direct_wire {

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
  if (align == 0u || (align & (align - 1u)) != 0u) return std::nullopt;
  const std::size_t mask = align - 1u;
  if (value > std::numeric_limits<std::size_t>::max() - mask) return std::nullopt;
  return (value + mask) & ~mask;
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
    const std::size_t candEnd = cand + payloadBytes;
    std::size_t maxBlockingEnd = 0u;
    bool blocked = false;
    for (const auto& span : protectedSpans) {
      if (span.begin >= span.end) continue;
      if (cand < span.end && candEnd > span.begin) {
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
    const std::size_t doubled = currentCapacity <= (effectiveMax / 2u)
                                    ? currentCapacity * 2u
                                    : effectiveMax;
    cap = std::max(cap, std::min(doubled, effectiveMax));
  }
  while (cap < requiredTail && cap < effectiveMax) {
    cap = (cap <= effectiveMax / 2u) ? (cap * 2u) : effectiveMax;
  }
  return std::min(std::max(cap, requiredTail), effectiveMax);
}

constexpr bool shouldPoolCompletedRingSegment(std::size_t segmentCapacity,
                                              std::size_t activeCapacity,
                                              std::size_t initialCapacity,
                                              std::size_t maxSegmentCapacity,
                                              std::size_t currentPoolSize,
                                              std::size_t maxPoolSize) noexcept {
  if (maxPoolSize == 0u || currentPoolSize >= maxPoolSize) return false;
  const std::size_t effectiveMax = std::max(initialCapacity, maxSegmentCapacity);
  if (segmentCapacity < initialCapacity || segmentCapacity > effectiveMax) return false;
  // Don't retain undersized obsolete segments once the active ring has stepped up
  // to a larger regular size class (within maxSegmentCapacity).
  const std::size_t activeRegularCap = std::min(activeCapacity, effectiveMax);
  if (activeRegularCap > initialCapacity && segmentCapacity < activeRegularCap) return false;
  return true;
}

constexpr bool isPooledSegmentExpired(std::uint64_t completedSeq, std::uint64_t retiredSeq,
                                      std::uint64_t idleTtlSeqs) noexcept {
  return completedSeq > retiredSeq && (completedSeq - retiredSeq) > idleTtlSeqs;
}

}  // namespace dxmt9::direct_wire
