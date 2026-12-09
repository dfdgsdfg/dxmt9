#include "dxmt9_async_pso_prefetch.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <stdexcept>
#include <string>
#include <thread>
#include <unordered_set>
#include <vector>

namespace {

using namespace dxmt9::pipeline;

void check(bool cond, const char* msg) {
  if (!cond) {
    throw std::runtime_error(msg);
  }
}

void verifyInvariants(const AsyncPsoPrefetchScheduler& sched,
                      const std::unordered_set<std::uint64_t>& universe) {
  check(sched.prefetchPendingCount() <= sched.maxPrefetch(),
        "PrefetchCapBounded violated");
  if (sched.isDestroyed()) {
    check(sched.isShutdown(), "QuiescentShutdown requires shutdown");
    check(sched.urgentQueuedCount() == 0u && sched.prefetchQueuedCount() == 0u &&
              sched.inFlightCount() == 0u,
          "QuiescentShutdown requires empty queues and no in-flight compile");
  }
  std::size_t urgentQueued = 0u;
  std::size_t prefetchQueued = 0u;
  std::size_t compiling = 0u;
  for (std::uint64_t k : universe) {
    switch (sched.keyState(k)) {
      case SchedulerKeyState::QueuedUrgent:
        ++urgentQueued;
        break;
      case SchedulerKeyState::QueuedPrefetch:
        ++prefetchQueued;
        break;
      case SchedulerKeyState::Compiling:
        ++compiling;
        break;
      case SchedulerKeyState::Idle:
      case SchedulerKeyState::Ready:
        break;
    }
  }
  check(urgentQueued == sched.urgentQueuedCount(), "Urgent queue state conservation");
  check(prefetchQueued == sched.prefetchQueuedCount(), "Prefetch queue state conservation");
  check(compiling == sched.inFlightCount(), "In-flight compile state conservation (SingleFlight)");
}

void testDeterministicTransitions() {
  AsyncPsoPrefetchScheduler sched(/*maxPrefetch=*/2u);
  const std::unordered_set<std::uint64_t> keys{1u, 2u, 3u, 4u};

  // Prefetch admission + cap enforcement.
  check(sched.submitPrefetch(1u) == PrefetchSubmitOutcome::Queued, "prefetch 1 queued");
  check(sched.submitPrefetch(1u) == PrefetchSubmitOutcome::DedupAlreadyInFlight,
        "prefetch 1 deduped");
  check(sched.submitPrefetch(2u) == PrefetchSubmitOutcome::Queued, "prefetch 2 queued");
  check(sched.submitPrefetch(3u) == PrefetchSubmitOutcome::DroppedOverCap,
        "prefetch 3 dropped over cap");
  verifyInvariants(sched, keys);

  // Urgent promotion frees prefetch slot and preserves single-flight.
  check(sched.submitUrgent(2u) == UrgentSubmitOutcome::PromotedFromPrefetch,
        "urgent promotes key 2 from prefetch");
  check(sched.submitUrgent(2u) == UrgentSubmitOutcome::AttachedInFlight,
        "second urgent attaches to queued key 2");
  check(sched.prefetchPendingCount() == 1u, "promotion releases prefetch cap slot");
  check(sched.submitPrefetch(4u) == PrefetchSubmitOutcome::Queued,
        "prefetch 4 fits after promotion");
  verifyInvariants(sched, keys);

  // Strict priority pop order: Urgent (2) must pop before Prefetch (1, 4).
  std::uint64_t popped = 0u;
  CompilePriority prio = CompilePriority::Prefetch;
  check(sched.popNext(popped, prio), "pop urgent");
  check(popped == 2u && prio == CompilePriority::Urgent, "key 2 popped as Urgent first");
  check(sched.submitUrgent(2u) == UrgentSubmitOutcome::AttachedInFlight,
        "urgent attaches while key 2 is Compiling");
  check(sched.submitPrefetch(2u) == PrefetchSubmitOutcome::DedupAlreadyInFlight,
        "prefetch deduped while key 2 is Compiling");
  verifyInvariants(sched, keys);

  // Start prefetch 1; while running, prefetchPendingCount counts 1 running + 1 queued (4).
  check(sched.popNext(popped, prio), "pop prefetch 1");
  check(popped == 1u && prio == CompilePriority::Prefetch, "key 1 popped as Prefetch");
  check(sched.submitPrefetch(3u) == PrefetchSubmitOutcome::DroppedOverCap,
        "running prefetch still counts toward cap");
  verifyInvariants(sched, keys);

  // Complete urgent 2 & prefetch 1.
  check(sched.complete(2u), "complete 2");
  check(sched.submitUrgent(2u) == UrgentSubmitOutcome::AlreadyReady, "key 2 already ready");
  check(sched.submitPrefetch(2u) == PrefetchSubmitOutcome::DedupAlreadyReady, "prefetch 2 ready");
  check(sched.complete(1u), "complete 1");
  verifyInvariants(sched, keys);

  // Shutdown cancels unstarted prefetch 4 and forbids new admissions.
  check(sched.beginShutdown() == 1u, "beginShutdown cancels queued prefetch 4");
  check(sched.keyState(4u) == SchedulerKeyState::Idle, "canceled prefetch returns to Idle");
  check(sched.submitPrefetch(3u) == PrefetchSubmitOutcome::RejectedShutdown,
        "reject prefetch after shutdown");
  check(sched.submitUrgent(3u) == UrgentSubmitOutcome::RejectedShutdown,
        "reject urgent after shutdown");
  check(!sched.popNext(popped, prio), "popNext empty after shutdown cancels prefetch");
  check(sched.tryDestroy(), "destroy succeeds when quiescent");
  verifyInvariants(sched, keys);
}

void testRandomizedPropertyTrace() {
  std::uint64_t rng = 0x51a7c0de12345678ull;
  auto nextRng = [&]() noexcept {
    rng ^= rng >> 12;
    rng ^= rng << 25;
    rng ^= rng >> 27;
    return rng * 0x2545f4914f6cdd1dull;
  };

  for (int trial = 0; trial < 200; ++trial) {
    const std::size_t cap = 1u + (nextRng() % 4u);
    AsyncPsoPrefetchScheduler sched(cap);
    std::unordered_set<std::uint64_t> keys;
    for (std::uint64_t k = 1u; k <= 8u; ++k) {
      keys.insert(k);
    }
    std::vector<std::uint64_t> inFlight;

    for (int step = 0; step < 50; ++step) {
      const std::uint64_t action = nextRng() % 5u;
      const std::uint64_t key = 1u + (nextRng() % 8u);
      if (action == 0u) {
        const auto outcome = sched.submitPrefetch(key);
        if (sched.isShutdown()) {
          check(outcome == PrefetchSubmitOutcome::RejectedShutdown,
                "prop: no prefetch after shutdown");
        }
      } else if (action == 1u) {
        const auto outcome = sched.submitUrgent(key);
        if (sched.isShutdown()) {
          check(outcome == UrgentSubmitOutcome::RejectedShutdown,
                "prop: no urgent after shutdown");
        }
      } else if (action == 2u) {
        const bool hadUrgentBefore = sched.urgentQueuedCount() > 0u;
        std::uint64_t outKey = 0u;
        CompilePriority outPrio = CompilePriority::Prefetch;
        if (sched.popNext(outKey, outPrio)) {
          if (hadUrgentBefore) {
            check(outPrio == CompilePriority::Urgent,
                  "prop: UrgentNoHeadOfLineBlock");
          }
          inFlight.push_back(outKey);
        }
      } else if (action == 3u) {
        if (!inFlight.empty()) {
          const std::size_t idx = nextRng() % inFlight.size();
          const std::uint64_t doneKey = inFlight[idx];
          inFlight.erase(inFlight.begin() + static_cast<std::ptrdiff_t>(idx));
          check(sched.complete(doneKey), "prop: complete tracked key");
        }
      } else if (action == 4u && step > 35) {
        sched.beginShutdown();
      }
      verifyInvariants(sched, keys);
    }
    sched.beginShutdown();
    std::uint64_t outKey = 0u;
    CompilePriority outPrio = CompilePriority::Prefetch;
    while (sched.popNext(outKey, outPrio)) {
      inFlight.push_back(outKey);
    }
    for (std::uint64_t k : inFlight) {
      check(sched.complete(k), "prop: drain remaining urgent jobs");
    }
    check(sched.tryDestroy(), "prop: clean quiescent destroy");
    verifyInvariants(sched, keys);
  }
}

void testPriorityCompileQueueStress() {
  // 1 worker, prefetch cap = 2: guarantees deterministic serialization so we
  // can observe Urgent overtaking queued Prefetch jobs!
  PriorityCompileQueue<int> queue(/*workerCountOverride=*/1u, /*maxPendingPrefetch=*/2u);
  std::atomic<bool> gate{false};
  std::vector<int> executionOrder;
  std::mutex orderMutex;
  auto record = [&](int id) {
    std::lock_guard lock(orderMutex);
    executionOrder.push_back(id);
  };

  // Occupy the single worker behind `gate`.
  auto blocker = queue.submit([&]() {
    while (!gate.load(std::memory_order_acquire)) {
      std::this_thread::yield();
    }
    record(0);
    return 0;
  });

  // Queue two bounded prefetches (ids 101, 102) and verify 103 is dropped over cap.
  std::atomic<int> prefetchRan{0};
  check(queue.trySubmitPrefetch([&]() {
    record(101);
    prefetchRan.fetch_add(1, std::memory_order_relaxed);
  }),
        "prefetch 101 admitted");
  check(queue.trySubmitPrefetch([&]() {
    record(102);
    prefetchRan.fetch_add(1, std::memory_order_relaxed);
  }),
        "prefetch 102 admitted");
  check(!queue.trySubmitPrefetch([&]() {
    record(103);
    prefetchRan.fetch_add(1, std::memory_order_relaxed);
  }),
        "prefetch 103 rejected over cap");

  // Wait briefly so blocker is executing inside run(), while 101/102 wait in prefetchJobs_.
  std::this_thread::sleep_for(std::chrono::milliseconds(5));

  // Enqueue Urgent job (id 1) AFTER the two prefetches.
  auto urgentFut = queue.submit([&]() {
    record(1);
    return 42;
  });

  // Release worker gate and wait for urgent job first.
  gate.store(true, std::memory_order_release);
  check(blocker.get() == 0, "blocker completed");
  check(urgentFut.get() == 42, "urgent returned 42");

  // Wait until both prefetches complete (queue destructor also joins cleanly).
  while (queue.pendingPrefetchCount() > 0u) {
    std::this_thread::yield();
  }
  {
    std::lock_guard lock(orderMutex);
    check(executionOrder.size() == 4u, "expected 4 executed tasks (blocker + urgent + 2 prefetch)");
    check(executionOrder[0] == 0 && executionOrder[1] == 1,
          "Urgent job preempted queued Prefetch jobs without head-of-line blocking");
    check(executionOrder[2] == 101 && executionOrder[3] == 102,
          "Prefetch jobs ran after Urgent drained in FIFO order");
  }
  check(prefetchRan.load(std::memory_order_relaxed) == 2,
        "dropped 3rd prefetch never executed");
}

}  // namespace

int main() {
  try {
    testDeterministicTransitions();
    testRandomizedPropertyTrace();
    testPriorityCompileQueueStress();
    std::printf("PASS: AsyncPsoPrefetch deterministic + 10000-step prop trace + thread-pool preemption\n");
    return 0;
  } catch (const std::exception& ex) {
    std::fprintf(stderr, "FAIL: %s\n", ex.what());
    return 1;
  }
}
