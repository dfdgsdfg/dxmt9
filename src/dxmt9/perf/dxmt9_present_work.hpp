#pragma once

#include <chrono>
#include <cstdint>

namespace dxmt9::perf {

// One encoder worker owns this accumulator. A successful Present seals all
// FIFO work since the previous Present, including early and deferred closes.
// Timings measure elapsed calls. Nested phases must not be added together.
struct PresentWork {
  using Clock = std::chrono::steady_clock;
  std::uint64_t chunks = 0, dequeueNs = 0, encodeNs = 0;
  std::uint64_t finalCloses = 0, deferredFlushes = 0, timeoutFlushes = 0;
  std::uint64_t ringSlow = 0, ringWraps = 0, ringGrows = 0, ringNs = 0;
  std::uint64_t allocatorWaits = 0, allocatorNs = 0;
  std::uint64_t flatUploadBytes = 0, flatShadowBytes = 0;

  static Clock::time_point start(const PresentWork* work) noexcept {
    return work ? Clock::now() : Clock::time_point{};
  }
  static std::uint64_t elapsedNs(Clock::time_point start) noexcept {
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count());
  }
  void emitAndReset(std::uint64_t ordinal) noexcept;
};

// Thread-local encode-worker observer slot. Keeps diagnostic accumulators out
// of hot-path signatures and type contracts (Observer Boundary).
PresentWork* currentPresentWork() noexcept;
PresentWork* swapCurrentPresentWork(PresentWork* next) noexcept;

class PresentWorkScope final {
public:
  explicit PresentWorkScope(PresentWork* work) noexcept : prev_(swapCurrentPresentWork(work)) {}
  ~PresentWorkScope() noexcept { (void)swapCurrentPresentWork(prev_); }
  PresentWorkScope(const PresentWorkScope&) = delete;
  PresentWorkScope& operator=(const PresentWorkScope&) = delete;

private:
  PresentWork* prev_;
};

}  // namespace dxmt9::perf
