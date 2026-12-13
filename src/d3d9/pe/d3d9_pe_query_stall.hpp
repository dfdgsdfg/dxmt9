#pragma once

#include <bit>
#include <cstdint>

namespace dxmt9::d3d9::pe {

// Adaptive stall tracker for D3DQUERYTYPE_EVENT queries (e.g. X-Ray Engine
// q_sync_point). Tracks a 32-issue sliding window of whether each Issue(END)
// experienced a D3DGETDATA_FLUSH stall (S_FALSE). Once >= 16 of the last 32
// completed issues stalled, Issue(D3DISSUE_END) eagerly flushes the pending
// PE command chunk and nudges the shared command ring so GPU work starts
// before the first GetData(FLUSH) arrives.
struct PeEventStallTracker {
  static constexpr std::uint32_t kEagerFlushThreshold = 16u;

  std::uint32_t stallMask = 0u;
  bool stalledInCurrentIssue = false;

  [[nodiscard]] bool shouldEagerFlushOnEnd() const noexcept {
    return static_cast<std::uint32_t>(std::popcount(stallMask)) >= kEagerFlushThreshold;
  }

  void noteIssueEnd() noexcept {
    stallMask <<= 1u;
    stalledInCurrentIssue = false;
  }

  void noteGetDataFlushStall() noexcept {
    if (!stalledInCurrentIssue) {
      stalledInCurrentIssue = true;
      stallMask |= 1u;
    }
  }

  void reset() noexcept {
    stallMask = 0u;
    stalledInCurrentIssue = false;
  }
};

}  // namespace dxmt9::d3d9::pe
