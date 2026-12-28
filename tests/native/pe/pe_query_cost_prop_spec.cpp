// SPDX-License-Identifier: LGPL-2.1-or-later
// R-VERIF-8.11. Compare the grouped PE decision with the same history
// without optional hints. Covering publication is an explicit input event.
#include "pe/recorder/d3d9_pe_query_stall.hpp"
#include "pe_occlusion_history_helper.hpp"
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

struct CandidateCost {
  unsigned immediateAttempts = 0u;
  unsigned groupAttempts = 0u;
  unsigned ringAccepted = 0u;
  unsigned flushRequests = 0u;
  unsigned published = 0u;
  unsigned laterOnly = 0u;
  std::array<unsigned, 2> flushesPerIssue{};
  std::array<unsigned, 2> firstPublicationDistance{~0u, ~0u};
};

enum class CandidateFinish { PollAFirst, PollBFirst, PresentFirst };

CandidateCost replayCandidate(bool candidate, bool paired, bool accepted, CandidateFinish finish,
                              unsigned gap = 4u) {
  PeOcclusionPresentHistoryCandidate history;
  PeOcclusionHintBudget groupBudget;
  // Six solitary and two empty published intervals train the candidate.
  for (unsigned i = 0u; i < 6u; ++i) {
    (void)history.onQualifiedEnd();
    history.onPresentPublished();
  }
  for (unsigned i = 0u; i < 2u; ++i)
    history.onPresentPublished();

  CandidateCost cost;
  std::array<unsigned, 2> issuePosition{};
  std::array<bool, 2> issueCovered{};
  std::array<bool, 2> issuePublished{};
  unsigned issueCount = 0u;
  unsigned position = 0u;
  bool attemptSpent = false;
  bool groupedPending = false;
  auto publish = [&] {
    for (unsigned i = 0u; i < issueCount; ++i) {
      if (!issuePublished[i]) {
        issuePublished[i] = true;
        cost.firstPublicationDistance[i] = position - issuePosition[i];
        ++cost.published;
      }
    }
  };

  const unsigned issueLimit = paired ? 2u : 1u;
  for (unsigned issue = 0u; issue < issueLimit; ++issue) {
    ++position;
    issuePosition[issue] = position;
    issueCount = issue + 1u;
    const bool chooseImmediate = history.onQualifiedEnd();
    if (candidate && chooseImmediate) {
      if (!attemptSpent) {
        attemptSpent = true;
        ++cost.immediateAttempts;
        // The PE cut publishes its prefix before the optional ring request.
        publish();
        if (accepted) {
          ++cost.ringAccepted;
          // An accepted request covers only the issue whose END caused it.
          issueCovered[issue] = true;
        }
      } else {
        // The present-local attempt is spent; a later END gets no second cut.
        ++cost.laterOnly;
      }
    } else {
      groupedPending |= groupBudget.onQualifiedEnd(true, 1u);
    }
  }

  if (paired) {
    position += gap;
    if (groupedPending && groupBudget.beforeDraw(true, 1u)) {
      attemptSpent = true;
      ++cost.groupAttempts;
      publish();
      // A grouped cut never marks an individual issue as covered.
    }
    ++position;  // the draw that follows the query group
  }

  auto pollIssue = [&](unsigned issue) {
    for (unsigned poll = 0u; poll < 2u; ++poll) {
      if (!needsQueryFlush(true, issueCovered[issue])) continue;
      ++cost.flushRequests;
      ++cost.flushesPerIssue[issue];
      publish();
      issueCovered[issue] = true;
    }
  };

  if (finish == CandidateFinish::PresentFirst) {
    // Present closes and publishes the writer before these post-Present polls.
    // Publication does not grant query-local FLUSH coverage.
    history.onPresentPublished();
    ++position;
    publish();
    for (unsigned issue = 0u; issue < issueLimit; ++issue)
      pollIssue(issue);
  } else {
    const unsigned first = finish == CandidateFinish::PollAFirst ? 0u : 1u;
    if (first < issueLimit) pollIssue(first);
    for (unsigned issue = 0u; issue < issueLimit; ++issue)
      if (issue != first) pollIssue(issue);
    history.onPresentPublished();
  }
  return cost;
}

void presentHistoryExhaustive() {
  constexpr unsigned kCases = 6561u;  // all 8-tuples over 0, 1 and 2+ ENDs
  for (unsigned encoded = 0u; encoded < kCases; ++encoded) {
    PeOcclusionPresentHistoryCandidate history;
    unsigned digits = encoded;
    unsigned solitary = 0u;
    bool many = false;
    for (unsigned interval = 0u; interval < PeOcclusionPresentHistoryCandidate::kWindow;
         ++interval) {
      const unsigned count = digits % 3u;
      digits /= 3u;
      solitary += count == 1u;
      many |= count == 2u;
      for (unsigned end = 0u; end < count; ++end)
        (void)history.onQualifiedEnd();
      if (interval < 7u) check(!history.shouldAttemptImmediate(), History{});
      history.onPresentPublished();
    }
    check(history.shouldAttemptImmediate() == (solitary >= 6u && !many), History{});
  }
  std::printf("P6 present selector exhaustive=%u interval histories OK\n", kCases);
}

void candidateBudgetAndCost() {
  const auto deniedSolo = replayCandidate(true, false, false, CandidateFinish::PollAFirst);
  if (deniedSolo.immediateAttempts != 1u || deniedSolo.ringAccepted != 0u ||
      deniedSolo.groupAttempts != 0u || deniedSolo.laterOnly != 0u ||
      deniedSolo.flushRequests != 1u ||
      deniedSolo.flushesPerIssue != std::array<unsigned, 2>{1u, 0u} || deniedSolo.published != 1u ||
      deniedSolo.firstPublicationDistance[0] != 0u)
    std::abort();

  // The declined A attempt still publishes A at distance zero. A's own FLUSH
  // then publishes B in the same writer, but B still makes its separate request.
  const auto deniedAFirst = replayCandidate(true, true, false, CandidateFinish::PollAFirst);
  if (deniedAFirst.immediateAttempts != 1u || deniedAFirst.ringAccepted != 0u ||
      deniedAFirst.groupAttempts != 0u || deniedAFirst.laterOnly != 1u ||
      deniedAFirst.flushRequests != 2u ||
      deniedAFirst.flushesPerIssue != std::array<unsigned, 2>{1u, 1u} ||
      deniedAFirst.published != 2u || deniedAFirst.firstPublicationDistance[0] != 0u ||
      deniedAFirst.firstPublicationDistance[1] != 5u)
    std::abort();

  // B's own fallback is distinct from A's accepted request and coverage bit.
  const auto acceptedBFirst = replayCandidate(true, true, true, CandidateFinish::PollBFirst);
  if (acceptedBFirst.immediateAttempts != 1u || acceptedBFirst.ringAccepted != 1u ||
      acceptedBFirst.groupAttempts != 0u || acceptedBFirst.laterOnly != 1u ||
      acceptedBFirst.flushRequests != 1u ||
      acceptedBFirst.flushesPerIssue != std::array<unsigned, 2>{0u, 1u} ||
      acceptedBFirst.published != 2u || acceptedBFirst.firstPublicationDistance[0] != 0u ||
      acceptedBFirst.firstPublicationDistance[1] != 5u)
    std::abort();

  const auto presentFirst = replayCandidate(true, true, true, CandidateFinish::PresentFirst);
  if (presentFirst.immediateAttempts != 1u || presentFirst.ringAccepted != 1u ||
      presentFirst.groupAttempts != 0u || presentFirst.laterOnly != 1u ||
      presentFirst.flushRequests != 1u ||
      presentFirst.flushesPerIssue != std::array<unsigned, 2>{0u, 1u} ||
      presentFirst.published != 2u || presentFirst.firstPublicationDistance[0] != 0u ||
      presentFirst.firstPublicationDistance[1] != 6u)
    std::abort();

  // Grouping publishes both issues but grants neither issue-local coverage.
  const auto grouped = replayCandidate(false, true, false, CandidateFinish::PollBFirst);
  if (grouped.immediateAttempts != 0u || grouped.groupAttempts != 1u || grouped.laterOnly != 0u ||
      grouped.flushRequests != 2u || grouped.flushesPerIssue != std::array<unsigned, 2>{1u, 1u} ||
      grouped.published != 2u || grouped.firstPublicationDistance[0] != 5u ||
      grouped.firstPublicationDistance[1] != 4u)
    std::abort();

  // A missed candidate still chooses grouping until the selector matures.
  PeOcclusionPresentHistoryCandidate cold;
  if (cold.onQualifiedEnd() || cold.shouldAttemptImmediate()) std::abort();

  PeOcclusionPresentHistoryCandidate history;
  history.onEpochChanged(4u);
  for (unsigned i = 0u; i < 6u; ++i) {
    (void)history.onQualifiedEnd();
    history.onPresentPublished();
  }
  history.onPresentPublished();
  history.onPresentPublished();
  if (!history.shouldAttemptImmediate()) std::abort();
  // The selected interval records a burst even after the one attempt is spent.
  if (!history.onQualifiedEnd() || !history.onQualifiedEnd() || history.currentCount() != 2u)
    std::abort();
  history.onPresentPublished();
  if (history.shouldAttemptImmediate()) std::abort();
  // Eight solitary intervals replace the 2+ interval in the last-8 window.
  // The selector stays grouped until that entire interval has been evicted.
  for (unsigned i = 0u; i < 8u; ++i) {
    if (history.onQualifiedEnd()) std::abort();
    history.onPresentPublished();
  }
  if (!history.onQualifiedEnd()) std::abort();
  history.onPresentPublished();
  if (!history.shouldAttemptImmediate()) std::abort();
  history.onEpochChanged(5u);
  if (history.closedCount() != 0u || history.currentCount() != 0u ||
      history.shouldAttemptImmediate())
    std::abort();
  std::puts(
      "P6 per-issue coverage, denied request, publication distances, sliding window, epoch OK");
}
}  // namespace

int main() {
  presentHistoryExhaustive();
  candidateBudgetAndCost();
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
