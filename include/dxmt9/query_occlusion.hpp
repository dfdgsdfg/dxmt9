#pragma once

#include "dxmt9/device_c.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <limits>
#include <memory>
#include <utility>

namespace dxmt9::query {

// Optional binding to a unix/PE shared query slot in D9CSharedQuerySlot.
// Keeps the backing table alive via tableOwner across asynchronous GPU CBs.
struct OcclusionSharedSlotBinding {
  D9CSharedQuerySlot* slot = nullptr;
  std::atomic_flag* spinLock = nullptr;
  std::shared_ptr<void> tableOwner;
  std::uint64_t token = 0u;
  std::uint64_t endGen = 0u;
  std::uint64_t endSeqId = 0u;
  std::uint32_t epoch = 0u;
  bool endFailed = false;
  bool endSet = false;
};

// Unix-owned issue generation. No public Query/COM object is retained by GPU
// work. A new BEGIN allocates a new result rather than resetting live storage.
struct OcclusionResult {
  const std::uint64_t object;
  const std::uint64_t issue;
  const std::uint64_t epoch;
  std::atomic<std::uint64_t> samples{0};
  std::atomic<std::uint32_t> pending{0};
  std::atomic<bool> failed{false};
  std::atomic<bool> abandoned{false};
  OcclusionSharedSlotBinding sharedSlot{};

  OcclusionResult(std::uint64_t object, std::uint64_t issue, std::uint64_t epoch) noexcept
      : object(object), issue(issue), epoch(epoch) {}

  static constexpr std::uint64_t addSaturated(std::uint64_t a, std::uint64_t b) noexcept {
    return b > std::numeric_limits<std::uint64_t>::max() - a
               ? std::numeric_limits<std::uint64_t>::max()
               : a + b;
  }
  void add(std::uint64_t value) noexcept {
    auto old = samples.load(std::memory_order_relaxed);
    while (!samples.compare_exchange_weak(old, addSaturated(old, value), std::memory_order_acq_rel,
                                          std::memory_order_relaxed)) {
    }
  }
  void bindSharedSlot(D9CSharedQuerySlot* slot, std::atomic_flag* spinLock,
                      std::shared_ptr<void> tableOwner, std::uint64_t token,
                      bool addBeginSentinel) noexcept {
    sharedSlot.slot = slot;
    sharedSlot.spinLock = spinLock;
    sharedSlot.tableOwner = std::move(tableOwner);
    sharedSlot.token = token;
    sharedSlot.endGen = 0u;
    sharedSlot.endSeqId = 0u;
    sharedSlot.epoch = 0u;
    sharedSlot.endFailed = false;
    sharedSlot.endSet = false;
    if (addBeginSentinel) {
      pending.fetch_add(1u, std::memory_order_acq_rel);
    }
  }
  void publishToSharedSlot() noexcept {
    if (!sharedSlot.slot || !sharedSlot.spinLock || !sharedSlot.endSet) {
      return;
    }
    while (sharedSlot.spinLock->test_and_set(std::memory_order_acquire)) {
    }
    if (__atomic_load_n(&sharedSlot.slot->activeToken, __ATOMIC_ACQUIRE) == sharedSlot.token) {
      const bool isFailed = sharedSlot.endFailed || failed.load(std::memory_order_acquire);
      __atomic_store_n(&sharedSlot.slot->endSeqId, sharedSlot.endSeqId, __ATOMIC_RELAXED);
      __atomic_store_n(&sharedSlot.slot->resultValue, samples.load(std::memory_order_acquire),
                       __ATOMIC_RELAXED);
      __atomic_store_n(&sharedSlot.slot->epoch, sharedSlot.epoch, __ATOMIC_RELAXED);
      __atomic_store_n(&sharedSlot.slot->failed, isFailed ? 1u : 0u, __ATOMIC_RELAXED);
      __atomic_store_n(&sharedSlot.slot->readyGen, sharedSlot.endGen, __ATOMIC_RELEASE);
    }
    sharedSlot.spinLock->clear(std::memory_order_release);
  }
  void markSharedSlotEnd(std::uint64_t endGen, std::uint64_t endSeqId, std::uint32_t devEpoch,
                         bool endFailed, bool hadBeginSentinel) noexcept {
    sharedSlot.endGen = endGen;
    sharedSlot.endSeqId = endSeqId;
    sharedSlot.epoch = devEpoch;
    sharedSlot.endFailed = endFailed;
    sharedSlot.endSet = true;
    if (hadBeginSentinel) {
      if (pending.fetch_sub(1u, std::memory_order_acq_rel) == 1u) {
        publishToSharedSlot();
      }
    } else if (pending.load(std::memory_order_acquire) == 0u) {
      publishToSharedSlot();
    }
  }
  // This is an additional condition, never a substitute for the actual END
  // fence. In particular pending==0 before encoding does not mean complete.
  bool readableAfterFence() const noexcept {
    return !failed.load(std::memory_order_acquire) && pending.load(std::memory_order_acquire) == 0;
  }
};

// Membership changes are ordered source boundaries. One pass contribution is
// shared by all overlapping queries, without replaying any draw twice.
struct OcclusionScope {
  static constexpr std::size_t capacity = 64;
  std::array<std::shared_ptr<OcclusionResult>, capacity> results{};
  std::size_t count = 0;

  bool contains(const std::shared_ptr<OcclusionResult>& result) const noexcept {
    for (std::size_t i = 0; i < count; ++i)
      if (results[i] == result) return true;
    return false;
  }
  void fail() const noexcept {
    for (std::size_t i = 0; i < count; ++i)
      results[i]->failed.store(true, std::memory_order_release);
  }
};

using OcclusionScopeRef = std::shared_ptr<const OcclusionScope>;

// Metal 4 MTL4CounterHeap GPU timestamp query result (nanoseconds).
// Published on GPU CB completion before the queue completion waterline advances.
struct TimestampResult {
  std::atomic<std::uint64_t> timestampNs{0u};
  std::atomic<bool> ready{false};
  std::atomic<bool> failed{false};
  OcclusionSharedSlotBinding sharedSlot{};

  void reset() noexcept {
    timestampNs.store(0u, std::memory_order_relaxed);
    ready.store(false, std::memory_order_relaxed);
    failed.store(false, std::memory_order_relaxed);
    sharedSlot = {};
  }

  void bindSharedSlot(D9CSharedQuerySlot* slot, std::atomic_flag* spinLock,
                      std::shared_ptr<void> tableOwner, std::uint64_t token, std::uint64_t endGen,
                      std::uint64_t endSeqId, std::uint32_t epoch) noexcept {
    sharedSlot.slot = slot;
    sharedSlot.spinLock = spinLock;
    sharedSlot.tableOwner = std::move(tableOwner);
    sharedSlot.token = token;
    sharedSlot.endGen = endGen;
    sharedSlot.endSeqId = endSeqId;
    sharedSlot.epoch = epoch;
    sharedSlot.endFailed = false;
    sharedSlot.endSet = true;
  }

  void publish(std::uint64_t ns, bool ok) noexcept {
    if (!ok) {
      failed.store(true, std::memory_order_release);
    } else {
      timestampNs.store(ns, std::memory_order_release);
    }
    ready.store(true, std::memory_order_release);
    if (!sharedSlot.slot || !sharedSlot.spinLock || !sharedSlot.endSet) {
      return;
    }
    while (sharedSlot.spinLock->test_and_set(std::memory_order_acquire)) {
    }
    if (__atomic_load_n(&sharedSlot.slot->activeToken, __ATOMIC_ACQUIRE) == sharedSlot.token) {
      __atomic_store_n(&sharedSlot.slot->endSeqId, sharedSlot.endSeqId, __ATOMIC_RELAXED);
      __atomic_store_n(&sharedSlot.slot->resultValue, ok ? ns : 0u, __ATOMIC_RELAXED);
      __atomic_store_n(&sharedSlot.slot->epoch, sharedSlot.epoch, __ATOMIC_RELAXED);
      __atomic_store_n(&sharedSlot.slot->failed, ok ? 0u : 1u, __ATOMIC_RELAXED);
      __atomic_store_n(&sharedSlot.slot->readyGen, sharedSlot.endGen, __ATOMIC_RELEASE);
    }
    sharedSlot.spinLock->clear(std::memory_order_release);
  }
};

using TimestampResultRef = std::shared_ptr<TimestampResult>;

}  // namespace dxmt9::query
