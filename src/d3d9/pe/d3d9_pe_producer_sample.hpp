#pragma once

#include <cstdint>
#if defined(_WIN32)
#include <windows.h>
#endif

namespace dxmt9::d3d9::pe {

inline std::uint64_t pePerfQpcNow() noexcept {
#if defined(_WIN32)
  LARGE_INTEGER value{};
  return QueryPerformanceCounter(&value) && value.QuadPart > 0
             ? static_cast<std::uint64_t>(value.QuadPart)
             : 0u;
#else
  return 0u;
#endif
}

inline std::uint64_t pePerfGapNs(std::uint64_t begin, std::uint64_t end,
                                 std::uint64_t frequency) noexcept {
  if (begin == 0u || end < begin || frequency == 0u) return 0u;
  const long double ns =
      static_cast<long double>(end - begin) * 1000000000.0L / static_cast<long double>(frequency);
  return ns >= static_cast<long double>(UINT64_MAX) ? UINT64_MAX : static_cast<std::uint64_t>(ns);
}

// An uninterrupted shared publication chain spans Present boundaries. A
// failed clock read or nonshared commit leaves a visible hole in its count.
struct PeProducerPublicationSample {
  std::uint64_t lastQpc = 0, settledQpc = 0, firstSceneQpc = 0;
  std::uint64_t calls = 0, gaps = 0, firstNs = 0, restNs = 0, maxNs = 0;
  std::uint64_t sceneSamples = 0, tailNs = 0, toSceneNs = 0;
  bool sawScene = false;

  void invalidateContinuity() noexcept { lastQpc = 0; }

  void noteBeginScene(std::uint64_t qpc) noexcept {
    sawScene = true;
    firstSceneQpc = qpc;
  }

  void record(std::uint64_t qpc, std::uint64_t frequency) noexcept {
    const bool first = calls++ == 0;
    if (lastQpc && qpc >= lastQpc && frequency) {
      const auto gap = pePerfGapNs(lastQpc, qpc, frequency);
      ++gaps;
      if (gap > maxNs) maxNs = gap;
      if (first) {
        firstNs = gap;
        // Difference cumulative offsets so rounding cannot overcount the gap.
        if (settledQpc >= lastQpc && firstSceneQpc >= settledQpc && firstSceneQpc <= qpc) {
          sceneSamples = 1;
          tailNs = pePerfGapNs(lastQpc, settledQpc, frequency);
          toSceneNs = pePerfGapNs(lastQpc, firstSceneQpc, frequency) - tailNs;
        }
      } else {
        restNs += gap;
      }
    }
    lastQpc = frequency ? qpc : 0;
  }

  PeProducerPublicationSample nextFrame() const noexcept { return {.lastQpc = lastQpc}; }
};

}  // namespace dxmt9::d3d9::pe
