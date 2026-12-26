#pragma once

// @formal-binding: domain=queries lean=Dxmt9Query.ReplayReceipt tla=formal/tla/queries/PeQuerySubmissionHints.tla
#include "dxmt9/assert.hpp"
#include "wire/generated/d3d9_query_api_tables.generated.hpp"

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
    const std::uint64_t mask0 = epochChanged ? 0u : stallMask_;
    const auto pop0 = static_cast<std::uint32_t>(std::popcount(static_cast<std::uint32_t>(mask0)));
    const auto step = generated::peQueryStallOnEndDecision(
        static_cast<std::uint8_t>(policy_), stallMask_, latched_, epochChanged, pop0);
    latched_ = step.nextLatched;
    stallMask_ = step.nextMask;
    DXMT9_ASSERT(!epochChanged || !step.hint);
    DXMT9_ASSERT(!latched_ || step.hint || policy_ == PeQueryStallPolicy::EventAdaptive);
    return step.hint;
  }

  // Called only for S_FALSE. Repeated FLUSH polls set the same bit.
  void notePending(bool flush, bool currentEnd) noexcept {
    [[maybe_unused]] const auto older = stallMask_ >> 1u;
    stallMask_ = generated::peQueryStallNotePendingMask(static_cast<std::uint8_t>(policy_),
                                                        stallMask_, flush, currentEnd);
    DXMT9_ASSERT((stallMask_ >> 1u) == older);
  }

private:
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
    const auto step =
        generated::peOcclusionBudgetOnQualifiedEndStep(phase_, epoch_, ownsEnd, epoch);
    phase_ = step.nextPhase;
    epoch_ = step.nextEpoch;
    return step.result;
  }

  void onOcclusionBoundary(bool begin) noexcept {
    phase_ = generated::peOcclusionBudgetOnBoundaryPhase(phase_, begin);
  }

  [[nodiscard]] bool groupPending() const noexcept {
    return generated::peOcclusionBudgetGroupPendingPhase(phase_);
  }

  [[nodiscard]] bool readyForDraw() const noexcept {
    return generated::peOcclusionBudgetReadyForDrawPhase(phase_);
  }

  [[nodiscard]] bool beforeDraw(bool live, std::uint32_t epoch) noexcept {
    const auto step = generated::peOcclusionBudgetBeforeDrawStep(phase_, epoch_, live, epoch);
    phase_ = step.nextPhase;
    epoch_ = step.nextEpoch;
    return step.result;
  }

  void onWriterClosed(bool publishedPresent) noexcept {
    phase_ = generated::peOcclusionBudgetOnWriterClosedPhase(phase_, publishedPresent);
  }

private:
  generated::PeOcclusionBudgetPhase phase_ = generated::PeOcclusionBudgetPhase::Open;
  std::uint32_t epoch_ = 0u;
};

}  // namespace dxmt9::d3d9::pe
