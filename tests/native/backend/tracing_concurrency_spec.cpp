#include "tracing/session_state.hpp"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include <iostream>
#include <thread>

namespace {
[[maybe_unused]] inline void requireCheck(bool cond, const char* expr, int line) noexcept {
  if (!cond) {
    std::fprintf(stderr, "Assertion failed: %s (line %d)\n", expr, line);
    std::abort();
  }
}
}  // namespace
#define require(expr) requireCheck(static_cast<bool>(expr), #expr, __LINE__)

int main() {
  using namespace dxmt9::tracing;

  // A producer snapshots generation N, then is descheduled before its count
  // increment. Close, quiesce and reopen as N+1 before it resumes. Its probe
  // must reject the old token instead of admitting into N+1 storage.
  std::atomic<uint64_t> gate{makeAdmissionGate(41, 0, false)};
  const uint64_t delayedGeneration = captureAdmissionGeneration(gate);
  require(delayedGeneration == 41);
  require(mayAcquireWriter(TraceState::Collecting, gate.load(std::memory_order_acquire),
                           delayedGeneration));
  closeAdmission(gate);
  require(admissionClosed(gate));
  require(!mayAcquireWriter(TraceState::Collecting, gate.load(std::memory_order_acquire),
                            delayedGeneration));
  require(admissionWriters(gate.load(std::memory_order_acquire)) == 0);
  openAdmission(gate, 42);
  require(!tryAcquireWriter(gate, TraceState::Collecting, delayedGeneration));
  require(admissionWriters(gate.load(std::memory_order_acquire)) == 0);
  require(tryAcquireWriter(gate, TraceState::Collecting, captureAdmissionGeneration(gate)));
  require(admissionWriters(gate.load(std::memory_order_acquire)) == 1);
  closeAdmission(gate);
  require(!tryAcquireWriter(gate, TraceState::Collecting, 42));
  releaseWriter(gate);
  require(admissionWriters(gate.load(std::memory_order_acquire)) == 0);

  // A rejected stale probe may be paused between its fetch_add and undo.
  // Reopen must never overwrite that count and let the undo corrupt N+1.
  std::atomic<uint64_t> probeGate{makeAdmissionGate(50, 0, true)};
  const uint64_t rejectedProbe = probeGate.fetch_add(1, std::memory_order_acq_rel);
  require(!mayAcquireWriter(TraceState::Collecting, rejectedProbe, 49));
  require(!openAdmission(probeGate, 51));
  releaseWriter(probeGate);
  require(openAdmission(probeGate, 51));
  require(admissionGeneration(probeGate.load()) == 51);
  require(admissionWriters(probeGate.load()) == 0);

  // Exercise the close/admit linearization under simultaneous contenders.
  // Once closeAdmission returns, no new producer may acquire a lease. A
  // producer which won first remains counted until its explicit release.
  for (uint64_t generation = 1; generation <= 256; ++generation) {
    std::atomic<uint64_t> raceGate{makeAdmissionGate(generation, 0, false)};
    std::atomic<bool> start{false};
    std::atomic<bool> admitted{false};
    std::thread producer([&] {
      while (!start.load(std::memory_order_acquire)) {
        std::this_thread::yield();
      }
      admitted.store(tryAcquireWriter(raceGate, TraceState::Collecting, generation),
                     std::memory_order_release);
    });
    start.store(true, std::memory_order_release);
    closeAdmission(raceGate);
    producer.join();
    const uint32_t count = admissionWriters(raceGate.load(std::memory_order_acquire));
    require(count == (admitted.load(std::memory_order_acquire) ? 1u : 0u));
    if (count) releaseWriter(raceGate);
    require(admissionWriters(raceGate.load(std::memory_order_acquire)) == 0);
    require(!tryAcquireWriter(raceGate, TraceState::Collecting, generation));
  }

  std::cout << "TracingSession atomic admission interleavings passed\n";
}
