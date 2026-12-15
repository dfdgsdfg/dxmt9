#pragma once

#include "dxmt9/assert.hpp"

#include <bit>
#include <cstdint>
#include <string_view>

namespace dxmt9::d3d9::pe {

enum class PeQueryStallPolicy : std::uint8_t {
  Disabled,
  EventWindow,
  EventLatch,
  EventAdaptive,
  OcclusionRecent,
};

enum class PeOcclusionHintMode : std::uint8_t { Disabled, Immediate, Grouped };

// The ordinary path is adaptive EVENT plus grouped OCCLUSION. The two
// independent reference overrides are resolved once, before query creation.
struct PeQuerySubmissionPolicy {
  PeQueryStallPolicy event = PeQueryStallPolicy::EventAdaptive;
  PeOcclusionHintMode occlusion = PeOcclusionHintMode::Grouped;

  [[nodiscard]] static constexpr PeQuerySubmissionPolicy fromOverrides(
      std::string_view eventValue, std::string_view occlusionValue) noexcept {
    PeQuerySubmissionPolicy policy;
    if (eventValue == "0") policy.event = PeQueryStallPolicy::EventWindow;
    if (eventValue == "1") policy.event = PeQueryStallPolicy::EventLatch;
    if (occlusionValue == "0") policy.occlusion = PeOcclusionHintMode::Disabled;
    if (occlusionValue == "1") policy.occlusion = PeOcclusionHintMode::Immediate;
    return policy;
  }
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
      latched_ = policy_ != PeQueryStallPolicy::EventWindow && qualified;
      // Adaptive preserves qualification while dormant. One subsequent
      // pending FLUSH wakes it without another 16-issue training interval.
      hint = qualified && (policy_ != PeQueryStallPolicy::EventAdaptive || stallMask_ != 0u);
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
  // Only an immediate cut reserves here. A group retains no query pointer
  // and remains tied to the writer that owns the admitted END.
  [[nodiscard]] bool onQualifiedEnd(PeOcclusionHintMode mode, bool ownsEnd,
                                    std::uint32_t epoch) noexcept {
    if (!ownsEnd || phase_ == Phase::Spent || mode == PeOcclusionHintMode::Disabled) return false;
    if (mode == PeOcclusionHintMode::Grouped) {
      epoch_ = epoch;
      phase_ = Phase::AfterEnd;
      return false;
    }
    // OneDeviceAttempt: only successful Present publication rearms the budget.
    phase_ = Phase::Spent;
    return true;
  }

  void onOcclusionBoundary(bool begin) noexcept {
    if (phase_ == Phase::AfterEnd || phase_ == Phase::AfterBegin) {
      phase_ = begin ? Phase::AfterBegin : Phase::AfterEnd;
    }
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
