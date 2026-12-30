#pragma once

// @formal-binding: domain=rings lean=Dxmt9Rings.CommandRing tla=formal/tla/rings/SharedCommandRingDoorbell.tla

#include "wire/generated/d3d9_chunk_layout_tables.generated.hpp"

#include <cstdint>

namespace dxmt9::d3d9::pe {

inline constexpr std::uint32_t kCommandPrefixRecords = 512u;
inline constexpr std::uint32_t kPrefixCpuBoundSuppressStreak = 2u;

[[nodiscard]] constexpr std::uint32_t stepPrefixGpuIdleStreak(
    std::uint32_t streak, std::uint64_t prevSubmittedPresent,
    std::uint64_t completedPresent) noexcept {
  return dxmt9::d3d9::generated::stepPrefixGpuIdleStreak(streak, prevSubmittedPresent,
                                                         completedPresent);
}

// CommandStreamRefinement.Prefix. The sleeping and empty observations are
// hints. Only the existing ring handshake owns wakeup, and only GPU completion
// retires the buffers referenced by these records. Keep prefix cuts gated on
// no in-flight GPU present (submittedPresentOrdinal <= completedPresentOrdinal)
// and suppress cuts once consecutive Presents observe an already-idle GPU
// (CPU-bound runtimes such as Rosetta 2) so mid-frame chunks do not trigger
// worker timeout splits or redundant doorbell wakeups.
[[nodiscard]] constexpr bool shouldPublishCommandPrefix(
    bool firstWriter, std::uint32_t records, bool grouped, bool sleeping, bool failed,
    std::uint64_t producer, std::uint64_t consumer, std::uint64_t submittedPresentOrdinal = 0u,
    std::uint64_t completedPresentOrdinal = 0u, std::uint32_t cpuIdleStreak = 0u) noexcept {
  return dxmt9::d3d9::generated::shouldPublishCommandPrefix(
      firstWriter, records, grouped, sleeping, failed, producer, consumer, submittedPresentOrdinal,
      completedPresentOrdinal, cpuIdleStreak);
}

static_assert(!shouldPublishCommandPrefix(true, kCommandPrefixRecords - 1u, false, true, false, 8u,
                                          8u, 1u, 1u, 0u),
              "kCommandPrefixRecords must match Lean-generated threshold");
static_assert(shouldPublishCommandPrefix(true, kCommandPrefixRecords, false, true, false, 8u, 8u,
                                         1u, 1u, 0u),
              "kCommandPrefixRecords must match Lean-generated threshold");
static_assert(shouldPublishCommandPrefix(true, kCommandPrefixRecords, false, true, false, 8u, 8u,
                                         1u, 1u, kPrefixCpuBoundSuppressStreak - 1u),
              "kPrefixCpuBoundSuppressStreak must match Lean-generated threshold");
static_assert(!shouldPublishCommandPrefix(true, kCommandPrefixRecords, false, true, false, 8u, 8u,
                                          1u, 1u, kPrefixCpuBoundSuppressStreak),
              "kPrefixCpuBoundSuppressStreak must match Lean-generated threshold");
static_assert(stepPrefixGpuIdleStreak(kPrefixCpuBoundSuppressStreak, 5u, 5u) ==
                  kPrefixCpuBoundSuppressStreak,
              "kPrefixCpuBoundSuppressStreak must match Lean-generated saturation cap");

struct PeCommandPrefixCadence {
  std::uint32_t consecutiveGpuIdlePresents = 0u;
  std::uint64_t pendingCompletedOrdinal = 0u;
  bool pendingSampleValid = false;
  bool frameHadSyncBarrier = false;

  void noteSyncBarrier() noexcept { frameHadSyncBarrier = true; }

  void snapshotBeforePresentPublish(std::uint64_t completedPresentOrdinal) noexcept {
    if (frameHadSyncBarrier) {
      pendingSampleValid = false;
      return;
    }
    pendingCompletedOrdinal = completedPresentOrdinal;
    pendingSampleValid = true;
  }

  void onPresentPublished(std::uint64_t prevSubmittedPresentOrdinal) noexcept {
    if (frameHadSyncBarrier) {
      clearPendingSample();
      frameHadSyncBarrier = false;
      return;
    }
    if (pendingSampleValid) {
      consecutiveGpuIdlePresents = stepPrefixGpuIdleStreak(
          consecutiveGpuIdlePresents, prevSubmittedPresentOrdinal, pendingCompletedOrdinal);
      pendingSampleValid = false;
    } else {
      consecutiveGpuIdlePresents = 0u;
    }
  }

  void clearPendingSample() noexcept { pendingSampleValid = false; }

  void reset() noexcept {
    consecutiveGpuIdlePresents = 0u;
    pendingCompletedOrdinal = 0u;
    pendingSampleValid = false;
    frameHadSyncBarrier = false;
  }

  [[nodiscard]] bool isCpuBoundSuppressed() const noexcept {
    return consecutiveGpuIdlePresents >= kPrefixCpuBoundSuppressStreak;
  }
};

}  // namespace dxmt9::d3d9::pe
