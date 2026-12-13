#include "dxmt9/device_c.h"
#include "dxmt9/query_occlusion.hpp"

#include <atomic>
#include <cstdlib>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <memory>
#include <random>
#include <thread>
#include <vector>

namespace {
[[maybe_unused]] inline void requireCheck(bool cond, const char* expr, int line) noexcept {
  if (!cond) {
    std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, line, expr);
    std::abort();
  }
}
}  // namespace

#define require(...) requireCheck(static_cast<bool>(__VA_ARGS__), #__VA_ARGS__, __LINE__)

namespace {

using dxmt9::query::OcclusionResult;
using dxmt9::query::OcclusionScope;

struct SharedTableFixture {
  static constexpr std::size_t kSlots = 16;
  std::vector<D9CSharedQuerySlot> slots;
  std::vector<std::atomic_flag> locks;
  std::shared_ptr<void> owner;

  SharedTableFixture() : slots(kSlots), locks(kSlots) {
    std::memset(slots.data(), 0, slots.size() * sizeof(D9CSharedQuerySlot));
    owner = std::make_shared<int>(1);
  }
};

struct PeSlotView {
  bool resolved = false;
  std::uint32_t value = 0;
};

PeSlotView pePollSlot(const D9CSharedQueueProgress& progress, const D9CSharedQuerySlot& slot,
                      std::uint64_t peEndGen, std::uint32_t peIssueEpoch, bool inBeginOnly) {
  if (peEndGen == 0u || inBeginOnly) return {};
  if (__atomic_load_n(&progress.failStopOrLost, __ATOMIC_ACQUIRE) != 0u) return {};
  const auto devEpoch = __atomic_load_n(&progress.deviceEpoch, __ATOMIC_ACQUIRE);
  if (devEpoch != peIssueEpoch) return {};
  if (__atomic_load_n(&slot.readyGen, __ATOMIC_ACQUIRE) != peEndGen) return {};
  if (__atomic_load_n(&slot.epoch, __ATOMIC_RELAXED) != devEpoch) return {};
  if (__atomic_load_n(&slot.failed, __ATOMIC_RELAXED) != 0u) return {};
  const auto endSeq = __atomic_load_n(&slot.endSeqId, __ATOMIC_RELAXED);
  if (__atomic_load_n(&progress.completedSeqId, __ATOMIC_ACQUIRE) < endSeq) return {};
  return {true, static_cast<std::uint32_t>(__atomic_load_n(&slot.resultValue, __ATOMIC_RELAXED))};
}

}  // namespace

int main() {
  SharedTableFixture fixture;
  D9CSharedQueueProgress progress{};
  __atomic_store_n(&progress.deviceEpoch, 1u, __ATOMIC_RELEASE);

  std::mt19937_64 rng(0x51a2e9uLL);
  std::uint64_t nextSeq = 1u;
  std::uint64_t peEndGen = 0u;

  for (int trial = 0; trial < 300; ++trial) {
    const std::size_t slotIdx = static_cast<std::size_t>(trial) % SharedTableFixture::kSlots;
    auto* slot = &fixture.slots[slotIdx];
    auto* spin = &fixture.locks[slotIdx];
    const std::uint32_t epoch = 1u + static_cast<std::uint32_t>(trial / 40);
    __atomic_store_n(&progress.deviceEpoch, epoch, __ATOMIC_RELEASE);

    // Phase 1: Issue BEGIN
    while (spin->test_and_set(std::memory_order_acquire)) {
    }
    const std::uint64_t tok1 = __atomic_load_n(&slot->activeToken, __ATOMIC_RELAXED) + 2u;
    __atomic_store_n(&slot->activeToken, tok1, __ATOMIC_RELEASE);
    __atomic_store_n(&slot->readyGen, 0u, __ATOMIC_RELEASE);
    spin->clear(std::memory_order_release);

    auto res = std::make_shared<OcclusionResult>(100u + trial, peEndGen + 1u, epoch);
    res->bindSharedSlot(slot, spin, fixture.owner, tok1, true);
    require(res->pending.load(std::memory_order_acquire) == 1u);

    // Optional stale re-BEGIN overwrite ABA check
    if ((rng() % 5u) == 0u) {
      auto staleRes = res;
      while (spin->test_and_set(std::memory_order_acquire)) {
      }
      const std::uint64_t tokNew = __atomic_load_n(&slot->activeToken, __ATOMIC_RELAXED) + 2u;
      __atomic_store_n(&slot->activeToken, tokNew, __ATOMIC_RELEASE);
      __atomic_store_n(&slot->readyGen, 0u, __ATOMIC_RELEASE);
      spin->clear(std::memory_order_release);

      res = std::make_shared<OcclusionResult>(100u + trial, peEndGen + 2u, epoch);
      res->bindSharedSlot(slot, spin, fixture.owner, tokNew, true);

      // Even if the stale query finishes later and calls publishToSharedSlot,
      // activeToken mismatch MUST discard it without clobbering the new slot.
      staleRes->add(9999u);
      staleRes->markSharedSlotEnd(999999u, nextSeq + 1u, epoch, false, true);
      require(__atomic_load_n(&slot->readyGen, __ATOMIC_ACQUIRE) == 0u);
    }

    // Never readable before END
    require(!pePollSlot(progress, *slot, peEndGen + 1u, epoch, false).resolved);

    const std::uint64_t prefixContrib = (rng() % 2u) ? (10u + (rng() % 200u)) : 0u;
    const std::uint64_t tailContrib = (rng() % 2u) ? (5u + (rng() % 300u)) : 0u;
    const bool failPrefix = (prefixContrib > 0u) && ((rng() % 11u) == 0u);
    const bool failTail = (tailContrib > 0u) && ((rng() % 13u) == 0u);
    const std::uint64_t expectedSamples = prefixContrib + tailContrib;

    if (prefixContrib > 0u) {
      res->pending.fetch_add(1u, std::memory_order_acq_rel);
    }
    if (tailContrib > 0u) {
      res->pending.fetch_add(1u, std::memory_order_acq_rel);
    }

    // Prefix completes BEFORE END (must still NOT publish because BEGIN sentinel holds pending >= 1)
    bool prefixCompletedEarly = false;
    if (prefixContrib > 0u && (rng() % 2u) == 0u) {
      prefixCompletedEarly = true;
      if (failPrefix)
        res->failed.store(true, std::memory_order_release);
      else
        res->add(prefixContrib);
      if (res->pending.fetch_sub(1u, std::memory_order_acq_rel) == 1u) {
        res->publishToSharedSlot();
      }
      require(__atomic_load_n(&slot->readyGen, __ATOMIC_ACQUIRE) == 0u);
    }

    const std::uint64_t endGen = ++peEndGen;
    const std::uint64_t endSeq = (nextSeq += 2u);
    __atomic_store_n(&progress.completedSeqId, endSeq - 1u, __ATOMIC_RELEASE);

    // Concurrent completion vs markSharedSlotEnd race
    std::thread cbWorker([&]() {
      if (prefixContrib > 0u && !prefixCompletedEarly) {
        if (failPrefix)
          res->failed.store(true, std::memory_order_release);
        else
          res->add(prefixContrib);
        if (res->pending.fetch_sub(1u, std::memory_order_acq_rel) == 1u) {
          res->publishToSharedSlot();
        }
      }
      if (tailContrib > 0u) {
        if (failTail)
          res->failed.store(true, std::memory_order_release);
        else
          res->add(tailContrib);
        if (res->pending.fetch_sub(1u, std::memory_order_acq_rel) == 1u) {
          res->publishToSharedSlot();
        }
      }
    });

    res->markSharedSlotEnd(endGen, endSeq, epoch, false, true);
    cbWorker.join();

    require(__atomic_load_n(&slot->readyGen, __ATOMIC_ACQUIRE) == endGen);

    // Must still wait until completedSeqId >= endSeq!
    require(!pePollSlot(progress, *slot, endGen, epoch, false).resolved);

    __atomic_store_n(&progress.completedSeqId, endSeq, __ATOMIC_RELEASE);
    const auto polled = pePollSlot(progress, *slot, endGen, epoch, false);
    if (failPrefix || failTail) {
      require(!polled.resolved);
    } else {
      require(polled.resolved);
      require(polled.value == static_cast<std::uint32_t>(expectedSamples));
      // Epoch bump (Reset) must invalidate stale read
      require(!pePollSlot(progress, *slot, endGen, epoch + 1u, false).resolved);
    }
  }

  std::printf("shared_query_table_prop_spec: 300 trials passed\n");
  return 0;
}
