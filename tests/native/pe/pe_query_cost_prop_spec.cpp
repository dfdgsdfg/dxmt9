// SPDX-License-Identifier: MIT
// R-VERIF-8.11. Compare the grouped PE decision with the same history
// without optional hints. Covering publication is an explicit input event.
#include "pe/d3d9_pe_query_stall.hpp"
#include "query_group_helper.hpp"

#include <array>
#include <cstdio>
#include <cstdlib>

namespace {
using namespace dxmt9::d3d9::pe;

enum class Finish { Flush, Close, Reset, Stop };
struct History {
  unsigned ends, gap;
  bool begin, accepted;
  Finish finish;
};
struct Cost {
  unsigned attempts = 0, groupRequests = 0, flushes = 0, published = 0, cancelled = 0,
           unresolved = 0, distance = 0;
  bool operator==(const Cost&) const = default;
};

void check(bool ok, History h) {
  if (ok) return;
  std::fprintf(stderr, "QueryPublicationDistance ends=%u gap=%u begin=%d accepted=%d finish=%d\n",
               h.ends, h.gap, h.begin, h.accepted, int(h.finish));
  std::abort();
}

Cost replay(History h, bool grouped) {
  PeOcclusionHintBudget budget;
  Cost cost;
  std::array<unsigned, 8> pending{};
  unsigned count = 0, position = 0;
  auto publish = [&] {
    while (count) {
      cost.distance += position - pending[--count];
      ++cost.published;
    }
  };
  for (unsigned i = 0; i < h.ends; ++i) {
    // Distinct queries each have a prior pending FLUSH on their own END.
    PeQueryStallTracker tracker(PeQueryStallPolicy::OcclusionRecent);
    check(!tracker.onEnd(false), h);
    tracker.notePending(true, true);
    check(tracker.onEnd(false), h);
    budget.onOcclusionBoundary(false);
    pending[count++] = ++position;
    if (grouped) dxmt9::test::registerGroup(budget, 1u);
  }
  if (h.begin) {
    budget.onOcclusionBoundary(true);
    ++position;
  }
  position += h.gap;
  if (budget.beforeDraw(true, 1)) {
    ++cost.attempts;
    // The prefix is published even if the subsequent ring request declines.
    publish();
    if (h.accepted) ++cost.groupRequests;
  }
  check(!budget.beforeDraw(true, 1), h);
  ++position;  // admitted draw
  if (h.finish == Finish::Flush) {
    // Poll one still-pending issue twice. A grouped cut never owns this bit.
    bool flushedForIssue = false;
    for (unsigned poll = 0; poll < 2; ++poll) {
      if (!needsQueryFlush(true, flushedForIssue)) continue;
      ++cost.flushes;
      publish();
      flushedForIssue = true;
    }
  } else if (h.finish == Finish::Close) {
    budget.onWriterClosed(false);
    publish();
  } else if (h.finish == Finish::Reset) {
    budget.onWriterClosed(false);
    cost.cancelled = count;
    count = 0;
  }
  cost.unresolved = count;
  return cost;
}

Cost expected(History h, bool grouped) {
  // Closed form over the ordered records, independent of the PE phase machine.
  const bool attempt = grouped && !h.begin;
  const bool early = attempt;
  const bool late = !early && (h.finish == Finish::Flush || h.finish == Finish::Close);
  const unsigned n = h.ends;
  const unsigned distance = n * (n - 1) / 2 + n * (h.gap + h.begin + late);
  return {attempt,
          attempt && h.accepted,
          h.finish == Finish::Flush,
          early || late ? n : 0,
          !early && h.finish == Finish::Reset ? n : 0,
          !early && h.finish == Finish::Stop ? n : 0,
          early || late ? distance : 0};
}
}  // namespace

int main() {
  // Regression: accepted group, pending GetData(FLUSH), repeated GetData(FLUSH).
  const History regression{1, 0, false, true, Finish::Flush};
  const auto result = replay(regression, true);
  check(result.published == 1 && result.groupRequests == 1 && result.flushes == 1, regression);
  unsigned pairs = 0, improved = 0;
  for (unsigned n = 1; n <= 8; ++n)
    for (unsigned gap = 0; gap <= 8; ++gap)
      for (bool begin : {false, true})
        for (bool accepted : {false, true})
          for (auto finish : {Finish::Flush, Finish::Close, Finish::Reset, Finish::Stop}) {
            History h{n, gap, begin, accepted, finish};
            const auto baseline = replay(h, false);
            const auto grouped = replay(h, true);
            check(baseline == expected(h, false) && grouped == expected(h, true), h);
            if (baseline.published == n && grouped.published == n) {
              check(grouped.distance <= baseline.distance, h);
              improved += grouped.distance < baseline.distance;
            }
            ++pairs;
          }
  std::printf("QueryPublicationDistance pairs=%u fewer_intervening_records=%u\n", pairs, improved);
  return pairs == 1152 && improved == 288 ? 0 : 1;
}
