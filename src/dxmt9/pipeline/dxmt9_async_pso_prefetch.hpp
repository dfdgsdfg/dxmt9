#pragma once

#include <algorithm>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <deque>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <unordered_map>
#include <vector>

namespace dxmt9::pipeline {

enum class CompilePriority : std::uint8_t {
  Urgent = 0,
  Prefetch = 1,
};

enum class PrefetchSubmitOutcome : std::uint8_t {
  Queued = 0,
  DedupAlreadyReady = 1,
  DedupAlreadyInFlight = 2,
  DroppedOverCap = 3,
  RejectedShutdown = 4,
};

enum class UrgentSubmitOutcome : std::uint8_t {
  Queued = 0,
  PromotedFromPrefetch = 1,
  AttachedInFlight = 2,
  AlreadyReady = 3,
  RejectedShutdown = 4,
};

enum class SchedulerKeyState : std::uint8_t {
  Idle = 0,
  QueuedUrgent = 1,
  QueuedPrefetch = 2,
  Compiling = 3,
  Ready = 4,
};

inline std::size_t resolveCompileWorkerCount() noexcept {
  std::size_t workers = 0u;
  if (const char* env = std::getenv("DXMT9_PSO_COMPILE_THREADS"); env && env[0] != '\0') {
    char* end = nullptr;
    const auto parsed = std::strtoull(env, &end, 10);
    if (end != env) {
      workers = static_cast<std::size_t>(parsed);
    }
  }
  if (workers == 0u) {
    const auto hw = std::thread::hardware_concurrency();
    workers = hw == 0u ? 2u : std::min<std::size_t>(4u, std::max<std::size_t>(2u, hw / 2u));
  }
  return std::clamp<std::size_t>(workers, 1u, 8u);
}

inline std::size_t resolvePrefetchCapFromEnv(std::size_t defaultCap = 16u) noexcept {
  if (const char* env = std::getenv("DXMT9_PSO_PREFETCH_CAP"); env && env[0] != '\0') {
    char* end = nullptr;
    const auto parsed = std::strtoull(env, &end, 10);
    if (end != env) {
      return static_cast<std::size_t>(parsed);
    }
  }
  return defaultCap;
}

// Deterministic priority-separated single-flight state machine matching
// specs/verification/tla/AsyncPsoPrefetch.tla.
class AsyncPsoPrefetchScheduler {
public:
  explicit AsyncPsoPrefetchScheduler(std::size_t maxPrefetch = 16u) noexcept
      : maxPrefetch_(maxPrefetch) {}

  PrefetchSubmitOutcome submitPrefetch(std::uint64_t key) {
    if (destroyed_ || shutdown_) {
      return PrefetchSubmitOutcome::RejectedShutdown;
    }
    const auto st = keyState(key);
    if (st == SchedulerKeyState::Ready) {
      return PrefetchSubmitOutcome::DedupAlreadyReady;
    }
    if (st == SchedulerKeyState::QueuedUrgent || st == SchedulerKeyState::QueuedPrefetch ||
        st == SchedulerKeyState::Compiling) {
      return PrefetchSubmitOutcome::DedupAlreadyInFlight;
    }
    if (prefetchPendingCount() >= maxPrefetch_) {
      return PrefetchSubmitOutcome::DroppedOverCap;
    }
    states_[key] = SchedulerKeyState::QueuedPrefetch;
    prefetchQueue_.push_back(key);
    return PrefetchSubmitOutcome::Queued;
  }

  UrgentSubmitOutcome submitUrgent(std::uint64_t key) {
    if (destroyed_ || shutdown_) {
      return UrgentSubmitOutcome::RejectedShutdown;
    }
    const auto st = keyState(key);
    if (st == SchedulerKeyState::Ready) {
      return UrgentSubmitOutcome::AlreadyReady;
    }
    if (st == SchedulerKeyState::QueuedUrgent || st == SchedulerKeyState::Compiling) {
      return UrgentSubmitOutcome::AttachedInFlight;
    }
    if (st == SchedulerKeyState::QueuedPrefetch) {
      auto it = std::find(prefetchQueue_.begin(), prefetchQueue_.end(), key);
      if (it != prefetchQueue_.end()) {
        prefetchQueue_.erase(it);
      }
      states_[key] = SchedulerKeyState::QueuedUrgent;
      urgentQueue_.push_back(key);
      return UrgentSubmitOutcome::PromotedFromPrefetch;
    }
    states_[key] = SchedulerKeyState::QueuedUrgent;
    urgentQueue_.push_back(key);
    return UrgentSubmitOutcome::Queued;
  }

  struct PoppedCompileJob {
    std::uint64_t key = 0;
    CompilePriority priority = CompilePriority::Prefetch;
  };

  std::optional<PoppedCompileJob> popNext() {
    if (destroyed_) {
      return std::nullopt;
    }
    if (!urgentQueue_.empty()) {
      const std::uint64_t key = urgentQueue_.front();
      urgentQueue_.pop_front();
      states_[key] = SchedulerKeyState::Compiling;
      compiling_[key] = CompilePriority::Urgent;
      return PoppedCompileJob{key, CompilePriority::Urgent};
    }
    if (!shutdown_ && !prefetchQueue_.empty()) {
      const std::uint64_t key = prefetchQueue_.front();
      prefetchQueue_.pop_front();
      states_[key] = SchedulerKeyState::Compiling;
      compiling_[key] = CompilePriority::Prefetch;
      ++prefetchRunning_;
      return PoppedCompileJob{key, CompilePriority::Prefetch};
    }
    return std::nullopt;
  }

  bool complete(std::uint64_t key) {
    auto it = compiling_.find(key);
    if (it == compiling_.end()) {
      return false;
    }
    if (it->second == CompilePriority::Prefetch && prefetchRunning_ > 0u) {
      --prefetchRunning_;
    }
    compiling_.erase(it);
    states_[key] = SchedulerKeyState::Ready;
    return true;
  }

  std::size_t beginShutdown() {
    if (shutdown_) {
      return 0u;
    }
    shutdown_ = true;
    const std::size_t canceled = prefetchQueue_.size();
    for (std::uint64_t key : prefetchQueue_) {
      auto it = states_.find(key);
      if (it != states_.end() && it->second == SchedulerKeyState::QueuedPrefetch) {
        it->second = SchedulerKeyState::Idle;
      }
    }
    prefetchQueue_.clear();
    return canceled;
  }

  bool tryDestroy() noexcept {
    if (!isQuiescent()) {
      return false;
    }
    destroyed_ = true;
    return true;
  }

  bool isQuiescent() const noexcept {
    return shutdown_ && urgentQueue_.empty() && prefetchQueue_.empty() && compiling_.empty();
  }

  bool isShutdown() const noexcept { return shutdown_; }
  bool isDestroyed() const noexcept { return destroyed_; }
  std::size_t maxPrefetch() const noexcept { return maxPrefetch_; }
  std::size_t urgentQueuedCount() const noexcept { return urgentQueue_.size(); }
  std::size_t prefetchQueuedCount() const noexcept { return prefetchQueue_.size(); }
  std::size_t prefetchRunningCount() const noexcept { return prefetchRunning_; }
  std::size_t prefetchPendingCount() const noexcept {
    return prefetchQueue_.size() + prefetchRunning_;
  }
  std::size_t inFlightCount() const noexcept { return compiling_.size(); }

  SchedulerKeyState keyState(std::uint64_t key) const noexcept {
    const auto it = states_.find(key);
    return it != states_.end() ? it->second : SchedulerKeyState::Idle;
  }

private:
  std::size_t maxPrefetch_ = 16u;
  bool shutdown_ = false;
  bool destroyed_ = false;
  std::size_t prefetchRunning_ = 0u;
  std::deque<std::uint64_t> urgentQueue_{};
  std::deque<std::uint64_t> prefetchQueue_{};
  std::unordered_map<std::uint64_t, SchedulerKeyState> states_{};
  std::unordered_map<std::uint64_t, CompilePriority> compiling_{};
};

// Bounded priority-separated worker pool for pipeline/library compilation:
// Urgent misses always preempt queued speculative Prefetch jobs, while pending
// Prefetch jobs are capped and cleanly discarded on shutdown.
template <typename Result>
class PriorityCompileQueue {
public:
  explicit PriorityCompileQueue(std::size_t workerCountOverride = 0u,
                                std::size_t maxPendingPrefetch = resolvePrefetchCapFromEnv())
      : maxPendingPrefetch_(maxPendingPrefetch) {
    const std::size_t workers = workerCountOverride != 0u
                                    ? std::clamp<std::size_t>(workerCountOverride, 1u, 8u)
                                    : resolveCompileWorkerCount();
    workers_.reserve(workers);
    for (std::size_t i = 0u; i < workers; ++i) {
      workers_.emplace_back([this] { run(); });
    }
  }

  ~PriorityCompileQueue() {
    {
      std::lock_guard lock(mutex_);
      stop_ = true;
      prefetchJobs_.clear();
    }
    cv_.notify_all();
    for (auto& worker : workers_) {
      if (worker.joinable()) {
        worker.join();
      }
    }
  }

  PriorityCompileQueue(const PriorityCompileQueue&) = delete;
  PriorityCompileQueue& operator=(const PriorityCompileQueue&) = delete;

  template <typename Fn>
  std::shared_future<Result> submit(Fn&& fn) {
    auto task = std::make_shared<std::packaged_task<Result()>>(std::forward<Fn>(fn));
    auto future = task->get_future().share();
    {
      std::lock_guard lock(mutex_);
      urgentJobs_.push_back([task = std::move(task)]() mutable { (*task)(); });
    }
    cv_.notify_one();
    return future;
  }

  void submitDetached(std::function<void()> fn) {
    {
      std::lock_guard lock(mutex_);
      urgentJobs_.push_back(std::move(fn));
    }
    cv_.notify_one();
  }

  bool trySubmitPrefetch(std::function<void()> fn) {
    {
      std::lock_guard lock(mutex_);
      if (stop_ || maxPendingPrefetch_ == 0u ||
          prefetchJobs_.size() + activePrefetch_ >= maxPendingPrefetch_) {
        return false;
      }
      prefetchJobs_.push_back(std::move(fn));
    }
    cv_.notify_one();
    return true;
  }

  std::size_t cancelPendingPrefetch() {
    std::lock_guard lock(mutex_);
    const std::size_t dropped = prefetchJobs_.size();
    prefetchJobs_.clear();
    return dropped;
  }

  std::size_t pendingUrgentCount() const {
    std::lock_guard lock(mutex_);
    return urgentJobs_.size();
  }

  std::size_t pendingPrefetchCount() const {
    std::lock_guard lock(mutex_);
    return prefetchJobs_.size() + activePrefetch_;
  }

private:
  void run() {
    while (true) {
      std::function<void()> task;
      bool isPrefetch = false;
      {
        std::unique_lock lock(mutex_);
        cv_.wait(lock, [this] { return stop_ || !urgentJobs_.empty() || !prefetchJobs_.empty(); });
        if (!urgentJobs_.empty()) {
          task = std::move(urgentJobs_.front());
          urgentJobs_.pop_front();
        } else if (!stop_ && !prefetchJobs_.empty()) {
          task = std::move(prefetchJobs_.front());
          prefetchJobs_.pop_front();
          isPrefetch = true;
          ++activePrefetch_;
        } else if (stop_) {
          return;
        }
      }
      task();
      if (isPrefetch) {
        std::lock_guard lock(mutex_);
        if (activePrefetch_ > 0u) {
          --activePrefetch_;
        }
      }
    }
  }

  mutable std::mutex mutex_{};
  std::condition_variable cv_{};
  bool stop_ = false;
  std::size_t maxPendingPrefetch_ = 16u;
  std::size_t activePrefetch_ = 0u;
  std::deque<std::function<void()>> urgentJobs_{};
  std::deque<std::function<void()>> prefetchJobs_{};
  std::vector<std::thread> workers_{};
};

}  // namespace dxmt9::pipeline
