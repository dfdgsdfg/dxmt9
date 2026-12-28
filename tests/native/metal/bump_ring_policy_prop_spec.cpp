#include "metal/abi/dxmt9_bump_ring_policy.hpp"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <random>
#include <vector>

namespace {

using namespace dxmt9::direct_wire;

void require(bool cond, const char* expr, int line) noexcept {
  if (cond) return;
  std::fprintf(stderr, "bump_ring_policy_prop_spec failed at line %d: %s\n", line, expr);
  std::abort();
}

#define CHECK(expr) require(static_cast<bool>(expr), #expr, __LINE__)

void testSfivPinnedOffsetZeroWrapsWithoutGrowing() {
  // Exact SFIV failure mode: a reused constant slice pins [0, 4096) in-flight
  // while the cursor hits the end of the 8 MiB constRing_.
  constexpr std::size_t kCap = 8u * 1024u * 1024u;
  constexpr std::size_t kAlign = 256u;
  constexpr std::size_t kPayload = 4096u;
  const std::vector<BumpRingSpan> spans = {
      {0u, 4096u},
      {kCap - 8192u, kCap},
  };
  // Forward from cursor near end fails.
  const auto fwd = findFreeAlignedOffset(kCap - 2048u, kCap, kAlign, kPayload, kPayload, spans);
  CHECK(!fwd.has_value());

  // Wrap from 0 skips past pinned [0, 4096) and lands cleanly at 4096.
  const auto wrapped = findFreeAlignedOffset(0u, kCap, kAlign, kPayload, kPayload, spans);
  CHECK(wrapped.has_value());
  CHECK(*wrapped == 4096u);
}

void testForwardSkipPastMidRingIsland() {
  constexpr std::size_t kCap = 65536u;
  constexpr std::size_t kAlign = 256u;
  const std::vector<BumpRingSpan> spans = {
      {4096u, 8192u},
      {10000u, 12000u},
  };
  // Request 2048 bytes starting at 4096 jumps past [10000, 12000) -> 12032 (47 * 256).
  const auto off = findFreeAlignedOffset(4096u, kCap, kAlign, 2048u, 2048u, spans);
  CHECK(off.has_value());
  CHECK(*off == 12032u);
}

void testValidationTailBoundsChecked() {
  constexpr std::size_t kCap = 8192u;
  constexpr std::size_t kAlign = 256u;
  const std::vector<BumpRingSpan> spans = {{0u, 4096u}};
  // Payload is 256 B, but validationTail is 4352 B: offset 4096 + 4352 > 8192 -> no room.
  const auto noFit = findFreeAlignedOffset(0u, kCap, kAlign, 256u, 4352u, spans);
  CHECK(!noFit.has_value());
  // validationTail == 4096 fits at offset 4096.
  const auto fit = findFreeAlignedOffset(0u, kCap, kAlign, 256u, 4096u, spans);
  CHECK(fit.has_value());
  CHECK(*fit == 4096u);
}

void testBoundedSegmentGrowthAndAdHocOversized() {
  constexpr std::size_t kInit = 8u * 1024u * 1024u;
  constexpr std::size_t kMax = 32u * 1024u * 1024u;

  CHECK(computeNextRingSegmentCapacity(0u, kInit, kMax, 4096u) == kInit);
  CHECK(computeNextRingSegmentCapacity(kInit, kInit, kMax, 4096u) == 16u * 1024u * 1024u);
  CHECK(computeNextRingSegmentCapacity(16u * 1024u * 1024u, kInit, kMax, 4096u) == kMax);
  // Once at 32 MiB cap, repeated growths NEVER double to 64/128/512 MiB / 1 GiB.
  CHECK(computeNextRingSegmentCapacity(kMax, kInit, kMax, 4096u) == kMax);
  CHECK(computeNextRingSegmentCapacity(kMax, kInit, kMax, 1024u * 1024u) == kMax);

  // Oversized single upload (> 32 MiB) gets 64 KiB-aligned ad-hoc capacity and is NOT pooled.
  constexpr std::size_t kHuge = 40u * 1024u * 1024u + 123u;
  const std::size_t adHoc = computeNextRingSegmentCapacity(kMax, kInit, kMax, kHuge);
  CHECK(adHoc == 40u * 1024u * 1024u + 65536u);
  CHECK(!shouldPoolCompletedRingSegment(adHoc, kMax, kInit, kMax, 0u, 2u));

  // Undersized obsolete 8 MiB segment is not retained once active stepped up to 32 MiB.
  CHECK(!shouldPoolCompletedRingSegment(kInit, kMax, kInit, kMax, 0u, 2u));
  // Full 32 MiB segment IS pooled up to maxPoolSize.
  CHECK(shouldPoolCompletedRingSegment(kMax, kMax, kInit, kMax, 0u, 2u));
  CHECK(shouldPoolCompletedRingSegment(kMax, kMax, kInit, kMax, 1u, 2u));
  CHECK(!shouldPoolCompletedRingSegment(kMax, kMax, kInit, kMax, 2u, 2u));

  // TTL expiry.
  CHECK(!isPooledSegmentExpired(100u, 100u, 300u));
  CHECK(!isPooledSegmentExpired(400u, 100u, 300u));
  CHECK(isPooledSegmentExpired(401u, 100u, 300u));
}

void testRandomizedMultiFrameNoOverwriteAndBoundedCapacity() {
  constexpr std::size_t kInitCap = 256u * 1024u;
  constexpr std::size_t kMaxCap = 1024u * 1024u;
  constexpr std::size_t kMaxPool = 2u;
  constexpr std::uint64_t kTtl = 16u;

  struct InFlightSpan {
    std::size_t begin = 0;
    std::size_t end = 0;
    std::uint64_t seq = 0;
  };
  struct RetiredSeg {
    std::size_t cap = 0;
    std::uint64_t seq = 0;
  };

  std::size_t activeCap = kInitCap;
  std::size_t cursor = 0u;
  std::uint64_t wrapEpoch = 1u;
  std::uint64_t pinnedEpoch = 0u;
  std::size_t pinnedOff = 0u;
  std::size_t pinnedLen = 0u;

  std::deque<InFlightSpan> inFlight;
  std::vector<BumpRingSpan> curSpans;
  std::deque<RetiredSeg> retired;
  std::vector<RetiredSeg> freePool;

  std::uint64_t nextSeq = 1u;
  std::uint64_t completedSeq = 0u;
  std::uint64_t totalAllocs = 0u;
  std::uint64_t freshGrowths = 0u;
  std::uint64_t poolReuses = 0u;
  std::uint64_t inPlaceWraps = 0u;

  std::mt19937 rng(0x5F1F2026u);
  for (int frame = 0; frame < 500; ++frame) {
    if (nextSeq > 4u) completedSeq = nextSeq - 4u;
    while (!inFlight.empty() && inFlight.front().seq <= completedSeq)
      inFlight.pop_front();
    while (!retired.empty() && retired.front().seq <= completedSeq) {
      const auto r = retired.front();
      retired.pop_front();
      if (shouldPoolCompletedRingSegment(r.cap, activeCap, kInitCap, kMaxCap, freePool.size(),
                                         kMaxPool)) {
        freePool.push_back(r);
      }
    }
    std::vector<RetiredSeg> kept;
    for (const auto& p : freePool) {
      if (!isPooledSegmentExpired(completedSeq, p.seq, kTtl)) kept.push_back(p);
    }
    freePool = std::move(kept);

    // Every frame re-pins a cached slice near offset 0 if still in same wrapEpoch (SFIV pattern).
    if (pinnedEpoch == wrapEpoch && pinnedLen > 0u) {
      curSpans.push_back({pinnedOff, pinnedOff + pinnedLen});
    }

    const int draws = (frame % 40 == 0) ? 120 : 20;
    for (int d = 0; d < draws; ++d) {
      const std::size_t align = (rng() & 1u) ? 256u : 16u;
      const std::size_t payload = ((rng() % 24u) + 1u) * 256u;
      const std::size_t tail = payload + ((rng() & 3u) == 0u ? 1024u : 0u);

      std::vector<BumpRingSpan> protectedSpans;
      protectedSpans.reserve(inFlight.size() + curSpans.size());
      for (const auto& s : inFlight)
        protectedSpans.push_back({s.begin, s.end});
      for (const auto& s : curSpans)
        protectedSpans.push_back(s);

      std::size_t chosenOff = 0u;
      if (const auto fwd =
              findFreeAlignedOffset(cursor, activeCap, align, payload, tail, protectedSpans)) {
        chosenOff = *fwd;
      } else if (const auto wrap =
                     findFreeAlignedOffset(0u, activeCap, align, payload, tail, protectedSpans)) {
        chosenOff = *wrap;
        ++wrapEpoch;
        ++inPlaceWraps;
      } else {
        std::size_t bestIdx = freePool.size();
        for (std::size_t i = 0u; i < freePool.size(); ++i) {
          if (freePool[i].cap >= tail) {
            bestIdx = i;
            break;
          }
        }
        retired.push_back({activeCap, nextSeq});
        inFlight.clear();
        curSpans.clear();
        if (bestIdx < freePool.size()) {
          activeCap = freePool[bestIdx].cap;
          freePool.erase(freePool.begin() + static_cast<std::ptrdiff_t>(bestIdx));
          ++poolReuses;
        } else {
          activeCap = computeNextRingSegmentCapacity(activeCap, kInitCap, kMaxCap, tail);
          ++freshGrowths;
        }
        CHECK(activeCap <= kMaxCap);
        ++wrapEpoch;
        chosenOff = 0u;
        protectedSpans.clear();
      }

      CHECK(chosenOff % align == 0u);
      CHECK(chosenOff + tail <= activeCap);
      for (const auto& s : protectedSpans) {
        CHECK(!(chosenOff < s.end && chosenOff + payload > s.begin));
      }

      curSpans.push_back({chosenOff, chosenOff + payload});
      cursor = chosenOff + payload;
      if (pinnedEpoch != wrapEpoch && chosenOff == 0u) {
        pinnedEpoch = wrapEpoch;
        pinnedOff = 0u;
        pinnedLen = payload;
      }
      ++totalAllocs;
    }

    for (const auto& s : curSpans)
      inFlight.push_back({s.begin, s.end, nextSeq});
    curSpans.clear();
    ++nextSeq;
  }

  CHECK(totalAllocs > 10000u);
  CHECK(activeCap <= kMaxCap);
  CHECK(inPlaceWraps > 0u);
  CHECK(freshGrowths <= 4u);
  std::printf(
      "bump_ring_policy_prop_spec: allocs=%llu wraps=%llu freshGrowths=%llu poolReuses=%llu "
      "finalCap=%zu OK\n",
      static_cast<unsigned long long>(totalAllocs), static_cast<unsigned long long>(inPlaceWraps),
      static_cast<unsigned long long>(freshGrowths), static_cast<unsigned long long>(poolReuses),
      activeCap);
}

#undef CHECK

}  // namespace

int main() {
  testSfivPinnedOffsetZeroWrapsWithoutGrowing();
  testForwardSkipPastMidRingIsland();
  testValidationTailBoundsChecked();
  testBoundedSegmentGrowthAndAdHocOversized();
  testRandomizedMultiFrameNoOverwriteAndBoundedCapacity();
  return 0;
}
