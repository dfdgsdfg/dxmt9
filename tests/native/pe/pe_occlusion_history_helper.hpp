#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace dxmt9::d3d9::pe {

// Test-only selector for the P6 offline candidate. Production remains grouped
// until the candidate passes its separate promotion gates.
class PeOcclusionPresentHistoryCandidate {
public:
  static constexpr std::size_t kWindow = 8u;
  static constexpr std::uint8_t kManyCandidates = 2u;
  static constexpr std::uint8_t kImmediateThreshold = 6u;

  // Counts every qualified END in the open Present interval, including ENDs
  // after the optional submission attempt has been consumed. Returns the
  // choice derived only from previously closed, published Present intervals.
  [[nodiscard]] constexpr bool onQualifiedEnd() noexcept {
    const bool immediate = shouldAttemptImmediate();
    if (currentCount_ < kManyCandidates) ++currentCount_;
    return immediate;
  }

  // An interval closes only when its Present was actually published.
  constexpr void onPresentPublished() noexcept {
    closed_[next_] = currentCount_;
    next_ = (next_ + 1u) % kWindow;
    if (closedCount_ < kWindow) ++closedCount_;
    currentCount_ = 0u;
  }

  // Device epoch changes discard both the open interval and its training
  // window so observations from a prior device incarnation cannot select cuts.
  constexpr void onEpochChanged(std::uint32_t epoch) noexcept {
    if (hasEpoch_ && epoch == epoch_) return;
    closed_.fill(0u);
    next_ = 0u;
    closedCount_ = 0u;
    currentCount_ = 0u;
    epoch_ = epoch;
    hasEpoch_ = true;
  }

  [[nodiscard]] constexpr bool shouldAttemptImmediate() const noexcept {
    if (closedCount_ != kWindow) return false;
    std::uint8_t solitary = 0u;
    for (const auto count : closed_) {
      if (count >= kManyCandidates) return false;
      solitary += count == 1u;
    }
    return solitary >= kImmediateThreshold;
  }

  [[nodiscard]] constexpr std::uint8_t currentCount() const noexcept { return currentCount_; }
  [[nodiscard]] constexpr std::uint8_t closedCount() const noexcept { return closedCount_; }
  [[nodiscard]] constexpr const std::array<std::uint8_t, kWindow>& closed() const noexcept {
    return closed_;
  }

private:
  std::array<std::uint8_t, kWindow> closed_{};
  std::size_t next_ = 0u;
  std::uint8_t closedCount_ = 0u;
  std::uint8_t currentCount_ = 0u;
  std::uint32_t epoch_ = 0u;
  bool hasEpoch_ = false;
};

}  // namespace dxmt9::d3d9::pe
