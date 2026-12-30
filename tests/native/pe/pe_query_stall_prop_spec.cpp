// R-CORE-11.5(g), PeQuerySubmissionHints. Production mask vs. an ordered
// list of distinct issue observations. No Wine, GPU, or timing dependency.
#include "pe/recorder/d3d9_pe_query_stall.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <random>

namespace {

using namespace dxmt9::d3d9::pe;
using Policy = PeQueryStallPolicy;
constexpr std::array kPolicies{Policy::Disabled, Policy::OcclusionRecent, Policy::EventAdaptive};

void check(bool condition, const char* property, unsigned seed, unsigned step) {
  if (condition) return;
  std::fprintf(stderr, "FAIL: %s seed=%u step=%u\n", property, seed, step);
  std::abort();
}

struct Oracle {
  std::deque<bool> issues;
  bool crossed = false;

  bool end(Policy policy, bool reset) {
    if (reset) {
      issues.clear();
      crossed = false;
    }
    const auto n = issues.size();
    const bool awake = std::find(issues.begin(), issues.end(), true) != issues.end();
    const bool recent = (n >= 1 && issues[n - 1]) || (n >= 2 && issues[n - 2]);
    if (n == 64) issues.pop_front();
    issues.push_back(false);
    return (policy == Policy::EventAdaptive && crossed && awake) ||
           (policy == Policy::OcclusionRecent && recent);
  }

  void stall() {
    issues.back() = true;
    if (std::count(issues.end() - std::min<std::size_t>(issues.size(), 32), issues.end(), true) >=
        16)
      crossed = true;
  }
};

// Exhaust all 8-issue binary prefixes after 0, 15 and 16 stalls. Append 65
// clean issues to expose wrong-side shifts, oldest-bit loss and false latches.
void exhaustiveHistories() {
  for (const auto policy : kPolicies) {
    for (const unsigned prefix : {0u, 15u, 16u}) {
      for (unsigned bits = 0; bits < 256; ++bits) {
        PeQueryStallTracker tracker(policy);
        Oracle history;
        tracker.notePending(true, false);  // pre-issue
        for (unsigned i = 0; i < prefix + 8 + 65; ++i) {
          check(tracker.onEnd(false) == history.end(policy, false), "HintMatchesHistory", bits, i);
          tracker.notePending(false, true);
          tracker.notePending(true, false);  // BEGIN-only or stale issue
          if (i < prefix || (i < prefix + 8 && (bits & (1u << (i - prefix))))) {
            history.stall();
            for (unsigned j = 0; j < 7; ++j)
              tracker.notePending(true, true);
          }
        }
        check(!tracker.onEnd(true), "clean epoch", bits, prefix);
      }
    }
  }
}

// Only the oldest bit separates 15 from 16 here. A 33rd END must still see it.
void oldestBit() {
  PeQueryStallTracker tracker(Policy::EventAdaptive);
  for (unsigned i = 0; i < 32; ++i) {
    check(!tracker.onEnd(false), "no premature threshold", 0, i);
    if (i == 0 || i >= 17) tracker.notePending(true, true);
  }
  check(tracker.onEnd(false), "oldest END included", 0, 32);
  check(tracker.onEnd(false), "adaptive qualification retained", 0, 33);
  check(!tracker.onEnd(true), "epoch invalidates latch", 0, 34);
}

void quietRecovery() {
  PeQueryStallTracker tracker(Policy::EventAdaptive);
  for (unsigned i = 0; i < 16; ++i) {
    check(!tracker.onEnd(false), "adaptive threshold", 0, i);
    tracker.notePending(true, true);
  }
  for (unsigned cycle = 0; cycle < 3; ++cycle) {
    for (unsigned i = 0; i < 64; ++i) {
      check(tracker.onEnd(false), "adaptive awake", cycle, i);
      tracker.notePending(false, true);
    }
    for (unsigned i = 0; i < 8; ++i) {
      check(!tracker.onEnd(false), "adaptive dormant", cycle, i);
      tracker.notePending(true, false);
    }
    tracker.notePending(true, true);
  }
  check(!tracker.onEnd(true), "epoch clears qualification", 0, 0);
  tracker.notePending(true, true);
  check(!tracker.onEnd(false), "retrain after reset", 0, 1);
}

void groupedWriters() {
  // All six-step words. The oracle tracks the last boundary in an ordered
  // writer and counts actual attempts independently of the production phase.
  for (unsigned word = 0; word < 531441; ++word) {
    PeOcclusionHintBudget budget;
    bool pending = false, begin = false, spent = false;
    unsigned remaining = word;
    for (unsigned step = 0; step < 6; ++step, remaining /= 9) {
      const auto action = remaining % 9;
      if (action < 3) {
        begin = action == 1;
        budget.onOcclusionBoundary(begin);
        if (action == 0) {
          check(budget.onQualifiedEnd(true, 17u) == !spent, "register grouped END", word, step);
          pending = !spent;
        }
      } else if (action == 3 || action == 6 || action == 7) {
        const bool ready = pending && !begin;
        const bool attempt = ready && action == 3;
        check(budget.beforeDraw(action != 6, action == 7 ? 18u : 17u) == attempt, "CutAfterEnd",
              word, step);
        // UP fallback can enter the draw preparation twice. A skipped or
        // consumed group must not cause another attempt for the same draw.
        check(!budget.beforeDraw(true, 17u), "one cut across UP fallback", word, step);
        if (ready) pending = false;
        spent |= attempt;
      } else if (action == 8) {
        check(!budget.onQualifiedEnd(false, 17u), "unowned END", word, step);
      } else {
        budget.onWriterClosed(action == 5);
        if (action == 5) spent = false;
        pending = false;
      }
      check(budget.readyForDraw() == (pending && !begin), "GroupLocal", word, step);
    }
  }
}

void flushCoverage() {
  for (const bool flush : {false, true}) {
    for (const bool covered : {false, true}) {
      const bool request = needsQueryFlush(flush, covered);
      check(request == (flush && !covered), "only covered FLUSH can be suppressed", flush, covered);
    }
  }
}

void prePublishAndExactFlushTarget() {
  constexpr std::array<std::uint32_t, 4> kRecordCounts{
      0u, dxmt9::d3d9::generated::kQueryPrePublishMinRecords - 1u,
      dxmt9::d3d9::generated::kQueryPrePublishMinRecords, 2048u};
  for (unsigned mask = 0u; mask < 256u; ++mask) {
    const bool isFlushPoll = (mask & (1u << 0u)) != 0u;
    const bool queryRefInPending = (mask & (1u << 1u)) != 0u;
    const bool pendingHasQueryIssue = (mask & (1u << 2u)) != 0u;
    const bool pendingHasPresentOrReadback = (mask & (1u << 3u)) != 0u;
    const bool occlusionGroupPending = (mask & (1u << 4u)) != 0u;
    const bool sharedRingActive = (mask & (1u << 5u)) != 0u;
    const bool ringHasFreeSlot = (mask & (1u << 6u)) != 0u;
    const bool ringFailStop = (mask & (1u << 7u)) != 0u;
    for (const auto count : kRecordCounts) {
      const bool expected = isFlushPoll && !queryRefInPending && !pendingHasQueryIssue &&
                            !pendingHasPresentOrReadback && !occlusionGroupPending &&
                            sharedRingActive && ringHasFreeSlot && !ringFailStop &&
                            count >= dxmt9::d3d9::generated::kQueryPrePublishMinRecords;
      check(shouldPrePublishPendingChunkForQuery(isFlushPoll, queryRefInPending,
                                                 pendingHasQueryIssue, pendingHasPresentOrReadback,
                                                 occlusionGroupPending, sharedRingActive,
                                                 ringHasFreeSlot, ringFailStop, count) == expected,
            "shouldPrePublishPendingChunkForQuery exact", mask, count);
    }
  }
  check(queryFlushTargetSeq(0u, 5u) == 5u, "fallback to producerSeq when no query published", 0, 5);
  check(queryFlushTargetSeq(3u, 5u) == 3u, "exact query flush target", 3, 5);
  check(queryFlushTargetSeq(5u, 5u) == 5u, "query flush target equals producerSeq", 5, 5);
  check(queryFlushTargetSeq(7u, 5u) == 5u, "clamp stale query seq to producerSeq", 7, 5);
  check(queryFlushTargetSeq(0u, 0u) == 0u, "zero seq when empty", 0, 0);

  for (const bool hasQueryIssue : {false, true}) {
    for (const bool usedSharedRing : {false, true}) {
      const std::uint64_t expected = hasQueryIssue ? (usedSharedRing ? 42u : 0u) : 17u;
      check(updateLastQueryPublishedSeq(17u, hasQueryIssue, usedSharedRing, 42u) == expected,
            "updateLastQueryPublishedSeq exact", hasQueryIssue ? 1u : 0u, usedSharedRing ? 1u : 0u);
    }
  }
  // Exact fallback-underflush regression: Q1(ring,1) -> Q2(fallback) -> C3(ring,2).
  std::uint64_t lastQuerySeq = 0u;
  lastQuerySeq = updateLastQueryPublishedSeq(lastQuerySeq, /*hasQueryIssue=*/true,
                                             /*usedSharedRing=*/true, /*nextProducerSeq=*/1u);
  check(lastQuerySeq == 1u, "Q1 ring records seq 1", 0u, 1u);
  lastQuerySeq = updateLastQueryPublishedSeq(lastQuerySeq, /*hasQueryIssue=*/true,
                                             /*usedSharedRing=*/false, /*nextProducerSeq=*/0u);
  check(lastQuerySeq == 0u, "Q2 fallback clears stale seq", 0u, 2u);
  lastQuerySeq = updateLastQueryPublishedSeq(lastQuerySeq, /*hasQueryIssue=*/false,
                                             /*usedSharedRing=*/true, /*nextProducerSeq=*/2u);
  check(lastQuerySeq == 0u, "C3 non-query ring keeps cleared seq", 0u, 3u);
  check(queryFlushTargetSeq(lastQuerySeq, 2u) == 2u, "Q2 poll flushes through C3 (seq 2)", 0u, 4u);
}

struct KeyedOcclusionHistory {
  PeQueryStallTracker tracker{Policy::OcclusionRecent};
  std::uint32_t objectGeneration = 0u;
  std::uint64_t endGeneration = 0u;
  std::uint32_t epoch = 0u;
  bool initialized = false;

  bool end(std::uint32_t nextObjectGeneration, std::uint32_t deviceEpoch) {
    const bool changed =
        !initialized || objectGeneration != nextObjectGeneration || epoch != deviceEpoch;
    if (changed) tracker = PeQueryStallTracker(Policy::OcclusionRecent);
    objectGeneration = nextObjectGeneration;
    epoch = deviceEpoch;
    initialized = true;
    ++endGeneration;
    return tracker.onEnd(changed);
  }

  void pending(std::uint32_t nextObjectGeneration, std::uint32_t deviceEpoch,
               std::uint64_t polledEndGeneration, bool flush) {
    if (initialized && objectGeneration == nextObjectGeneration && epoch == deviceEpoch &&
        endGeneration == polledEndGeneration)
      tracker.notePending(flush, true);
  }
};

void keyedAndOverlappingHistories() {
  KeyedOcclusionHistory a, b;
  check(!a.end(1u, 7u) && !b.end(1u, 7u), "objects train independently", 0u, 0u);
  a.pending(1u, 7u, a.endGeneration, true);
  check(a.end(1u, 7u), "same object sees prior stall", 0u, 1u);
  a.pending(1u, 7u, a.endGeneration - 1u, true);  // stale poll for the prior END
  check(a.end(1u, 7u), "same-object END reissue retains two-END history", 0u, 2u);
  check(!b.end(1u, 7u), "other object has no borrowed stall", 0u, 2u);

  // Repeated ENDs remain distinct observations. A new object generation,
  // unlike a same-object END reissue, starts with an empty stall history.
  check(!a.end(2u, 7u), "new object generation resets history", 0u, 3u);
  a.pending(1u, 7u, a.endGeneration, true);
  check(!a.end(2u, 7u), "stale generation poll is ignored", 0u, 4u);
  a.pending(2u, 7u, a.endGeneration, true);
  check(a.end(2u, 7u), "current generation stall qualifies next END", 0u, 5u);
  check(!a.end(2u, 8u), "new device epoch resets query history", 0u, 6u);
}

void randomizedHistories() {
  for (const unsigned seed : {1u, 0x8979u, 0x50a17u, 0x5eed2233u}) {
    std::mt19937 rng(seed);
    std::array trackers{PeQueryStallTracker(kPolicies[0]), PeQueryStallTracker(kPolicies[1]),
                        PeQueryStallTracker(kPolicies[2])};
    std::array<Oracle, kPolicies.size()> histories;
    std::array<bool, kPolicies.size()> changed{};
    std::array<bool, kPolicies.size()> active{};
    std::array<unsigned, kPolicies.size()> hits{};
    for (unsigned step = 0; step < 100000; ++step) {
      const unsigned i = rng() % trackers.size();
      if (rng() % 997u == 0) {
        changed.fill(true);
        active.fill(false);
      }
      if (rng() % 17u == 0) active[i] = false;  // BEGIN, before the next END
      if (rng() % 3u == 0) {
        const auto hint = trackers[i].onEnd(changed[i]);
        check(hint == histories[i].end(kPolicies[i], changed[i]), "HistoryExact", seed, step);
        hits[i] += hint;
        changed[i] = false;
        active[i] = true;
      }
      const bool flush = rng() % 2u != 0;
      const bool valid = active[i] && rng() % 7u != 0;
      if (flush && valid) histories[i].stall();
      for (unsigned repeat = 0; repeat < 1u + (step % 23u); ++repeat)
        trackers[i].notePending(flush, valid);
    }
    check(hits[0] == 0 && hits[1] > 0 && hits[2] > 0, "active policy coverage", seed, 0);
  }
}

}  // namespace

int main() {
  exhaustiveHistories();
  oldestBit();
  quietRecovery();
  groupedWriters();
  flushCoverage();
  prePublishAndExactFlushTarget();
  keyedAndOverlappingHistories();
  randomizedHistories();
  std::puts(
      "PeQuerySubmissionHints: 2304 active histories, 531441 writer traces, "
      "400000 random steps OK");
}
