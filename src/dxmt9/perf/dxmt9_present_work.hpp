#pragma once

#include <chrono>
#include <cstdint>

namespace dxmt9::perf {

// Timed inside the two dequeue calls. A direct handoff runs inside the
// provider callback. A lookahead callback runs outside dequeue altogether.
struct DequeueWork {
  using Clock = std::chrono::steady_clock;
  enum class Wait { Idle, Deferred, Retry };

  std::uint64_t calls = 0, ready = 0, direct = 0, flushRequests = 0;
  std::uint64_t ingests = 0, spins = 0, idleWaits = 0, deferredWaits = 0, retryWaits = 0;
  std::uint64_t notifies = 0, cvTimeouts = 0;
  std::uint64_t readyNs = 0, ingestNs = 0, spinNs = 0, lockNs = 0;
  std::uint64_t idleNs = 0, deferredNs = 0, retryNs = 0;
  std::uint64_t toNotifyNs = 0, afterNotifyNs = 0, cvTimeoutNs = 0;
  std::uint64_t lookaheadIngests = 0, lookaheadIngestNs = 0;

  static std::uint64_t nanos(Clock::duration duration) noexcept {
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(duration).count());
  }

  // Notification is a nested split of an empty wait. An expired predicate
  // owns the entire interval even if an unrelated notification woke it.
  void noteWait(Wait kind, Clock::time_point begin, Clock::time_point end,
                Clock::time_point notified, bool timedOut) noexcept {
    const auto elapsed = nanos(end - begin);
    switch (kind) {
      case Wait::Idle:
        ++idleWaits;
        idleNs += elapsed;
        break;
      case Wait::Deferred:
        ++deferredWaits;
        deferredNs += elapsed;
        break;
      case Wait::Retry:
        ++retryWaits;
        retryNs += elapsed;
        return;
    }
    if (timedOut) {
      ++cvTimeouts;
      cvTimeoutNs += elapsed;
    } else if (notified != Clock::time_point{} && notified >= begin && notified <= end) {
      ++notifies;
      const auto before = nanos(notified - begin);
      toNotifyNs += before;
      afterNotifyNs += elapsed - before;
    }
  }
};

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
  DequeueWork dequeue{};

  static Clock::time_point start(const PresentWork* work) noexcept {
    return work ? Clock::now() : Clock::time_point{};
  }
  static std::uint64_t elapsedNs(Clock::time_point start) noexcept {
    return DequeueWork::nanos(Clock::now() - start);
  }
  void emitAndReset(std::uint64_t ordinal) noexcept;
};

}  // namespace dxmt9::perf
