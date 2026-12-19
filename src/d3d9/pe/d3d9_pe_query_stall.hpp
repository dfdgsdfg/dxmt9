#pragma once

// @formal-binding: domain=queries lean=Dxmt9Query.ReplayReceipt tla=formal/tla/queries/PeQuerySubmissionHints.tla
#include "dxmt9/assert.hpp"

#include <bit>
#include <cstdint>

namespace dxmt9::d3d9::pe {

enum class PeQueryStallPolicy : std::uint8_t {
  Disabled,
  EventAdaptive,
  OcclusionRecent,
};

// PeQuerySubmissionHints. Each bit represents a distinct admitted END, newest
// first. An early cut changes submission timing only, never result readiness.
class PeQueryStallTracker {
public:
  explicit PeQueryStallTracker(PeQueryStallPolicy policy = PeQueryStallPolicy::Disabled) noexcept
      : policy_(policy) {}

  [[nodiscard]] bool onEnd(bool epochChanged) noexcept {
    if (policy_ == PeQueryStallPolicy::Disabled) return false;
    if (epochChanged) {
      stallMask_ = 0u;
      latched_ = false;
    }
    // HintMatchesHistory: decide before evicting the oldest issue.
    bool hint;
    if (policy_ == PeQueryStallPolicy::OcclusionRecent) {
      hint = (stallMask_ & 3u) != 0u;
    } else {
      const bool qualified =
          latched_ || std::popcount(static_cast<std::uint32_t>(stallMask_)) >= kEventThreshold;
      latched_ = qualified;
      // Adaptive preserves qualification while dormant. One subsequent
      // pending FLUSH wakes it without another 16-issue training interval.
      hint = qualified && stallMask_ != 0u;
    }
    DXMT9_ASSERT(!epochChanged || !hint);
    DXMT9_ASSERT(!latched_ || hint || policy_ == PeQueryStallPolicy::EventAdaptive);
    stallMask_ <<= 1u;
    return hint;
  }

  // Called only for S_FALSE. Repeated FLUSH polls set the same bit.
  void notePending(bool flush, bool currentEnd) noexcept {
    if (flush && currentEnd && (stallMask_ & 1u) == 0u && policy_ != PeQueryStallPolicy::Disabled) {
      // HistoryExact: older issues are immutable during a poll.
      [[maybe_unused]] const auto older = stallMask_ >> 1u;
      stallMask_ |= 1u;
      DXMT9_ASSERT((stallMask_ >> 1u) == older);
    }
  }

private:
  static constexpr int kEventThreshold = 16;
  std::uint64_t stallMask_ = 0u;
  PeQueryStallPolicy policy_;
  bool latched_ = false;
};

// PeQuerySubmissionHints.Poll. Rejected hints and exhausted budgets leave
// the normal FLUSH request available. This decision cannot grant completion.
[[nodiscard]] inline bool needsQueryFlush(bool flush, bool covered) noexcept {
  return flush && !covered;
}

// One shared budget per recorder. A declined ring request can still have
// published a chunk, so even that attempt consumes the optional cut.
class PeOcclusionHintBudget {
public:
  // Returns true when this admitted END registers or refreshes a group in the
  // owning writer. A group retains no query pointer.
  [[nodiscard]] bool onQualifiedEnd(bool ownsEnd, std::uint32_t epoch) noexcept {
    if (!ownsEnd || phase_ == Phase::Spent) return false;
    epoch_ = epoch;
    phase_ = Phase::AfterEnd;
    return true;
  }

  void onOcclusionBoundary(bool begin) noexcept {
    if (phase_ == Phase::AfterEnd || phase_ == Phase::AfterBegin) {
      phase_ = begin ? Phase::AfterBegin : Phase::AfterEnd;
    }
  }

  [[nodiscard]] bool groupPending() const noexcept {
    return phase_ == Phase::AfterBegin || phase_ == Phase::AfterEnd;
  }

  [[nodiscard]] bool readyForDraw() const noexcept { return phase_ == Phase::AfterEnd; }

  [[nodiscard]] bool beforeDraw(bool live, std::uint32_t epoch) noexcept {
    if (!readyForDraw()) return false;
    if (!live || epoch != epoch_) {
      phase_ = Phase::Open;
      return false;
    }
    phase_ = Phase::Spent;
    return true;
  }

  void onWriterClosed(bool publishedPresent) noexcept {
    if (publishedPresent || phase_ != Phase::Spent) phase_ = Phase::Open;
  }

private:
  enum class Phase : std::uint8_t { Open, AfterEnd, AfterBegin, Spent };
  Phase phase_ = Phase::Open;
  std::uint32_t epoch_ = 0u;
};

}  // namespace dxmt9::d3d9::pe
