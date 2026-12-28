// SPDX-License-Identifier: LGPL-2.1-or-later
#include "query_lifecycle_abi.h"
#include "dxmt9/query_occlusion.hpp"
#include "metal/abi/dxmt9_direct_wire_predicates.hpp"

#include <array>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <memory>
#include <new>

namespace {
thread_local bool measuring = false;
thread_local uint64_t allocations = 0;
}  // namespace

void* operator new(size_t n) {
  if (measuring) ++allocations;
  if (void* p = std::malloc(n ? n : 1)) return p;
  throw std::bad_alloc{};
}
void* operator new[](size_t n) {
  return ::operator new(n);
}
void operator delete(void* p) noexcept {
  std::free(p);
}
void operator delete[](void* p) noexcept {
  std::free(p);
}
void* operator new(size_t n, std::align_val_t a) {
  if (measuring) ++allocations;
  void* p = nullptr;
  if (!posix_memalign(&p, static_cast<size_t>(a), n ? n : 1)) return p;
  throw std::bad_alloc{};
}
void* operator new[](size_t n, std::align_val_t a) {
  return ::operator new(n, a);
}
void operator delete(void* p, std::align_val_t) noexcept {
  std::free(p);
}
void operator delete[](void* p, std::align_val_t) noexcept {
  std::free(p);
}

namespace {
using dxmt9::direct_wire::directWireWaterlinesValid;
using dxmt9::query::OcclusionResult;
using dxmt9::query::OcclusionScope;

constexpr size_t kNumQueries = 8;
constexpr size_t kPoolSize = 128;

// Shared no-op deleter pool so shared_ptr generation objects never allocate
// inside the measured loop.
struct QueryObjectPool {
  std::array<std::shared_ptr<OcclusionResult>, kPoolSize> pool{};
  size_t next = 0;

  void init() {
    for (size_t i = 0; i < kPoolSize; ++i) {
      pool[i] = std::make_shared<OcclusionResult>(i, i + 1u, 1u);
    }
  }

  std::shared_ptr<OcclusionResult> acquire(uint64_t obj, uint64_t issue, uint64_t epoch) {
    if (next >= kPoolSize) return {};
    auto& slot = pool[next++];
    slot->samples.store(0u, std::memory_order_relaxed);
    slot->pending.store(0u, std::memory_order_relaxed);
    slot->failed.store(false, std::memory_order_relaxed);
    slot->abandoned.store(false, std::memory_order_relaxed);
    (void)obj;
    (void)issue;
    (void)epoch;
    return slot;
  }

  void recycleAll() noexcept { next = 0; }
};

struct PassContribution {
  OcclusionScope scope{};
  uint64_t samples = 0;
  bool completed = false;
  bool failed = false;
};

struct QuerySlot {
  bool begun = false;
  bool ended = false;
  bool initReady = false;
  uint64_t endSeqId = 0;
  uint64_t refSamples = 0;
  bool refFailed = false;
  std::shared_ptr<OcclusionResult> current{};
};
}  // namespace

extern "C" Dxmt9QueryResult dxmt9_ephyra_query_lifecycle(const Dxmt9QueryCommand* commands,
                                                         size_t count) {
  Dxmt9QueryResult res{};
  if (count > 0 && commands == nullptr) {
    res.error = 1u;
    return res;
  }

  // Test OcclusionResult::addSaturated on uint64 saturation boundary outside loop.
  {
    const auto umax = std::numeric_limits<uint64_t>::max();
    if (OcclusionResult::addSaturated(umax - 10u, 5u) != umax - 5u ||
        OcclusionResult::addSaturated(umax - 10u, 50u) != umax) {
      res.error = 5u;
      return res;
    }
    ++res.saturated_checks;
  }

  QueryObjectPool objPool{};
  objPool.init();
  std::array<QuerySlot, kNumQueries> slots{};
  std::array<PassContribution, 64> inflightPasses{};
  size_t passCount = 0;

  struct AllocGuard {
    bool prev;
    AllocGuard() : prev(measuring) {
      allocations = 0;
      measuring = true;
    }
    ~AllocGuard() { measuring = prev; }
  } guard;

  uint64_t lastAdmittedSeq = 0;
  uint64_t completedSeq = 0;
  uint64_t presentCompletedSeq = 0;
  OcclusionScope activeScope{};

  auto advanceWaterline = [&](uint64_t target) {
    if (target > lastAdmittedSeq) target = lastAdmittedSeq;
    if (target > completedSeq) {
      completedSeq = target;
      presentCompletedSeq = completedSeq;
    }
  };

  for (size_t i = 0; i < count; ++i) {
    const auto& cmd = commands[i];
    ++res.steps;
    auto fail = [&](uint32_t e) {
      res.error = e;
      res.failed_step = static_cast<uint32_t>(i);
      res.warm_heap_allocs = allocations;
      return res;
    };

    if (!directWireWaterlinesValid(presentCompletedSeq, completedSeq, lastAdmittedSeq)) {
      return fail(2u);
    }

    switch (cmd.op) {
      case 0u: {  // IssueBegin(q) (restart/abandon previous active gen in D3D9 style)
        if (cmd.query >= kNumQueries) return fail(1u);
        auto& q = slots[cmd.query];
        if (q.current) {
          if (activeScope.contains(q.current)) {
            OcclusionScope nextScope{};
            for (size_t k = 0; k < activeScope.count; ++k) {
              if (activeScope.results[k] != q.current) {
                nextScope.results[nextScope.count++] = activeScope.results[k];
              }
            }
            activeScope = nextScope;
          }
          q.current->abandoned.store(true, std::memory_order_release);
        }
        if (objPool.next >= kPoolSize) {
          // Retire completed passes & reset pool cleanly when full.
          advanceWaterline(lastAdmittedSeq);
          for (size_t p = 0; p < passCount; ++p) {
            if (!inflightPasses[p].completed && !inflightPasses[p].failed) {
              for (size_t k = 0; k < inflightPasses[p].scope.count; ++k) {
                inflightPasses[p].scope.results[k]->add(inflightPasses[p].samples);
                inflightPasses[p].scope.results[k]->pending.fetch_sub(1u);
              }
              inflightPasses[p].completed = true;
            }
          }
          passCount = 0;
          objPool.recycleAll();
          for (auto& s : slots)
            s = QuerySlot{};
          activeScope.count = 0;
        }
        q.current = objPool.acquire(cmd.query, i + 1u, i + 1u);
        q.begun = true;
        q.ended = false;
        q.initReady = false;
        q.endSeqId = 0;
        q.refSamples = 0;
        q.refFailed = false;
        if (!activeScope.contains(q.current) && activeScope.count < OcclusionScope::capacity) {
          activeScope.results[activeScope.count++] = q.current;
        }
        ++res.begins;
        break;
      }
      case 1u: {  // IssueEnd(q)
        if (cmd.query >= kNumQueries) return fail(1u);
        auto& q = slots[cmd.query];
        if (!q.begun) break;
        ++lastAdmittedSeq;
        q.begun = false;
        q.ended = true;
        q.endSeqId = lastAdmittedSeq;
        // Remove q.current from activeScope without mutating in-flight passes.
        OcclusionScope nextScope{};
        for (size_t k = 0; k < activeScope.count; ++k) {
          if (activeScope.results[k] != q.current) {
            nextScope.results[nextScope.count++] = activeScope.results[k];
          }
        }
        activeScope = nextScope;
        ++res.ends;
        break;
      }
      case 2u: {  // RecordPassDrawContribution(samples)
        if (activeScope.count == 0u || passCount >= inflightPasses.size()) break;
        auto& p = inflightPasses[passCount++];
        p = PassContribution{};
        p.scope = activeScope;
        p.samples = cmd.value;
        for (size_t k = 0; k < p.scope.count; ++k) {
          p.scope.results[k]->pending.fetch_add(1u, std::memory_order_relaxed);
        }
        for (auto& q : slots) {
          if (q.begun && q.current && activeScope.contains(q.current)) {
            q.refSamples = OcclusionResult::addSaturated(q.refSamples, cmd.value);
          }
        }
        ++res.scope_samples;
        break;
      }
      case 3u: {  // AdvanceInitializerFence(q)
        if (cmd.query >= kNumQueries) return fail(1u);
        slots[cmd.query].initReady = true;
        break;
      }
      case 4u: {  // CompleteNextPassContribution
        for (size_t p = 0; p < passCount; ++p) {
          if (!inflightPasses[p].completed && !inflightPasses[p].failed) {
            for (size_t k = 0; k < inflightPasses[p].scope.count; ++k) {
              inflightPasses[p].scope.results[k]->add(inflightPasses[p].samples);
              inflightPasses[p].scope.results[k]->pending.fetch_sub(1u, std::memory_order_release);
            }
            inflightPasses[p].completed = true;
            break;
          }
        }
        break;
      }
      case 5u: {  // FailNextPassContribution
        for (size_t p = 0; p < passCount; ++p) {
          if (!inflightPasses[p].completed && !inflightPasses[p].failed) {
            inflightPasses[p].scope.fail();
            for (size_t k = 0; k < inflightPasses[p].scope.count; ++k) {
              inflightPasses[p].scope.results[k]->pending.fetch_sub(1u, std::memory_order_release);
            }
            inflightPasses[p].failed = true;
            for (auto& q : slots) {
              if (q.current && inflightPasses[p].scope.contains(q.current)) {
                q.refFailed = true;
              }
            }
            break;
          }
        }
        break;
      }
      case 6u: {  // GetData(q, flush = cmd.flags & 1)
        if (cmd.query >= kNumQueries) return fail(1u);
        auto& q = slots[cmd.query];
        if (!q.ended || !q.current) break;
        const bool flush = (cmd.flags & 1u) != 0u;
        if (flush) {
          ++res.flush_polls;
          advanceWaterline(q.endSeqId);
          for (size_t p = 0; p < passCount; ++p) {
            if (!inflightPasses[p].completed && !inflightPasses[p].failed &&
                inflightPasses[p].scope.contains(q.current)) {
              for (size_t k = 0; k < inflightPasses[p].scope.count; ++k) {
                inflightPasses[p].scope.results[k]->add(inflightPasses[p].samples);
                inflightPasses[p].scope.results[k]->pending.fetch_sub(1u,
                                                                      std::memory_order_release);
              }
              inflightPasses[p].completed = true;
            }
          }
        }
        const bool fenceOk = (completedSeq >= q.endSeqId) && q.initReady;
        const bool readable = fenceOk && q.current->readableAfterFence();
        // Verify no invented completion before waterline+init+pending==0 and no read on failure!
        if (q.refFailed && readable) return fail(3u);
        if (readable) {
          if (q.current->samples.load(std::memory_order_acquire) != q.refSamples) {
            return fail(4u);
          }
          ++res.ready_reads;
        } else if (q.refFailed) {
          ++res.failed_reads;
        } else if (flush && q.initReady) {
          // Flush with satisfied init MUST resolve once pending contributions drained.
          return fail(6u);
        } else {
          ++res.pending_reads;
        }
        break;
      }
      default:
        return fail(1u);
    }
  }

  activeScope.count = 0;
  for (auto& p : inflightPasses)
    p.scope.count = 0;
  for (auto& s : slots)
    s.current.reset();
  objPool.recycleAll();
  res.warm_heap_allocs = allocations;
  return res;
}
