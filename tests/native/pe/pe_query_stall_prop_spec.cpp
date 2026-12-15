// R-CORE-11.5(g), PeQuerySubmissionHints. Production mask vs. an ordered
// list of distinct issue observations. No Wine, GPU, or timing dependency.
#include "pe/d3d9_pe_hot_knobs.hpp"
#include "pe/d3d9_pe_query_stall.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <random>
#include <string_view>

namespace {

using namespace dxmt9::d3d9::pe;
using Policy = PeQueryStallPolicy;
using Occlusion = PeOcclusionHintMode;
constexpr std::array kPolicies{Policy::Disabled, Policy::EventWindow, Policy::EventLatch,
                               Policy::OcclusionRecent, Policy::EventAdaptive};

void check(bool condition, const char* property, unsigned seed, unsigned step) {
  if (condition) return;
  std::fprintf(stderr, "FAIL: %s seed=%u step=%u\n", property, seed, step);
  std::abort();
}

void policySelection() {
  struct Case {
    std::string_view value;
    Policy event;
    Occlusion occlusion;
  };
  constexpr Case cases[] = {
      {"", Policy::EventAdaptive, Occlusion::Grouped},
      {"0", Policy::EventWindow, Occlusion::Disabled},
      {"1", Policy::EventLatch, Occlusion::Immediate},
      {"2", Policy::EventAdaptive, Occlusion::Grouped},
      {"3", Policy::EventAdaptive, Occlusion::Grouped},
      {"-1", Policy::EventAdaptive, Occlusion::Grouped},
      {"01", Policy::EventAdaptive, Occlusion::Grouped},
      {" 1", Policy::EventAdaptive, Occlusion::Grouped},
      {"0x0", Policy::EventAdaptive, Occlusion::Grouped},
      {"4294967296", Policy::EventAdaptive, Occlusion::Grouped},
  };
  for (unsigned i = 0; i < std::size(cases); ++i) {
    for (unsigned j = 0; j < std::size(cases); ++j) {
      const auto policy = PeQuerySubmissionPolicy::fromOverrides(cases[i].value, cases[j].value);
      check(policy.event == cases[i].event && policy.occlusion == cases[j].occlusion,
            "independent policy overrides", i, j);
      PeOcclusionHintBudget budget;
      check(budget.onQualifiedEnd(policy.occlusion, true, 1u) ==
                (cases[j].occlusion == Occlusion::Immediate),
            "immediate submission", i, j);
      check(budget.beforeDraw(true, 1u) == (cases[j].occlusion == Occlusion::Grouped),
            "grouped submission", i, j);
    }
  }

  // This process owns its environment. The first device takes one snapshot
  // even when neither selector exists, and later devices see the same pair.
  constexpr auto event = "DXMT9_PE_EVENT_STALL_LATCH";
  constexpr auto occlusion = "DXMT9_PE_OCCLUSION_STALL_HINT";
  check(unsetenv(event) == 0 && unsetenv(occlusion) == 0, "unset selectors", 0, 0);
  dxmt9PeEnsureHotKnobsInitialized();
  check(setenv(event, "0", 1) == 0 && setenv(occlusion, "0", 1) == 0, "change environment", 0, 0);
  dxmt9PeEnsureHotKnobsInitialized();
  check(peHotKnobs.querySubmission.event == Policy::EventAdaptive &&
            peHotKnobs.querySubmission.occlusion == Occlusion::Grouped,
        "default policy snapshot", 0, 0);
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
    const bool frequent =
        std::count(issues.end() - std::min<std::size_t>(n, 32), issues.end(), true) >= 16;
    const bool awake = std::find(issues.begin(), issues.end(), true) != issues.end();
    const bool recent = (n >= 1 && issues[n - 1]) || (n >= 2 && issues[n - 2]);
    if (n == 64) issues.pop_front();
    issues.push_back(false);
    return (policy == Policy::EventWindow && frequent) ||
           (policy == Policy::EventLatch && crossed) ||
           (policy == Policy::EventAdaptive && crossed && awake) ||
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
  for (const auto policy : {Policy::EventWindow, Policy::EventLatch, Policy::EventAdaptive}) {
    PeQueryStallTracker tracker(policy);
    for (unsigned i = 0; i < 32; ++i) {
      check(!tracker.onEnd(false), "no premature threshold", 0, i);
      if (i == 0 || i >= 17) tracker.notePending(true, true);
    }
    check(tracker.onEnd(false), "oldest END included", 0, 32);
    check(tracker.onEnd(false) == (policy != Policy::EventWindow), "window eviction", 0, 33);
    check(!tracker.onEnd(true), "epoch invalidates latch", 0, 34);
  }
}

void quietRecovery() {
  PeQueryStallTracker tracker(peHotKnobs.querySubmission.event);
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

void deviceBudget() {
  // Two devices, two qualified queries on each, and failed or successful
  // Present. Enumerate five-action words over six device/action combinations.
  for (unsigned word = 0; word < 7776; ++word) {
    PeOcclusionHintBudget budget[2];
    unsigned attempts[2]{};
    unsigned remaining = word;
    for (unsigned step = 0; step < 5; ++step, remaining /= 6) {
      const unsigned device = remaining % 2;
      const unsigned action = remaining / 2 % 3;
      if (action == 2) {
        budget[device].onWriterClosed(true);
        attempts[device] = 0;
        continue;
      }
      check(!budget[device].onQualifiedEnd(Occlusion::Immediate, false, 1u), "unowned END", word,
            step);
      const bool attempt = budget[device].onQualifiedEnd(Occlusion::Immediate, true, 1u);
      check(attempt == (attempts[device] == 0), "OneDeviceAttempt", word, step);
      attempts[device] += attempt;
      // Either object can be the first. A refused request still spent the
      // optional cut. A failed Present never supplies a published writer.
      for (bool flush : {false, true}) {
        const bool covered = attempt && action == 1;
        const bool request = needsQueryFlush(flush, covered);
        check((request || covered) == (flush || covered) && !(request && covered), "CoverageSound",
              word, step);
      }
    }
  }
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
          check(!budget.onQualifiedEnd(Occlusion::Grouped, true, 17u), "defer END", word, step);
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
        check(!budget.onQualifiedEnd(Occlusion::Grouped, false, 17u), "unowned END", word, step);
      } else {
        budget.onWriterClosed(action == 5);
        if (action == 5) spent = false;
        pending = false;
      }
      check(budget.readyForDraw() == (pending && !begin), "GroupLocal", word, step);
    }
  }
}

void randomizedHistories() {
  for (const unsigned seed : {1u, 0x8979u, 0x50a17u, 0x5eed2233u}) {
    std::mt19937 rng(seed);
    std::array trackers{PeQueryStallTracker(kPolicies[0]), PeQueryStallTracker(kPolicies[1]),
                        PeQueryStallTracker(kPolicies[2]), PeQueryStallTracker(kPolicies[3]),
                        PeQueryStallTracker(kPolicies[4])};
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
    check(hits[0] == 0 && *std::min_element(hits.begin() + 1, hits.end()) > 0, "policy coverage",
          seed, 0);
  }
}

}  // namespace

int main() {
  policySelection();
  exhaustiveHistories();
  oldestBit();
  quietRecovery();
  deviceBudget();
  groupedWriters();
  randomizedHistories();
  std::puts(
      "PeQuerySubmissionHints: 100 override pairs, 3840 histories, 7776 device traces, "
      "531441 writer traces, "
      "400000 random steps OK");
}
