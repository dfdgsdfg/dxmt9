// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once
#include "dxmt9/query_occlusion.hpp"
#include "pe/recorder/d3d9_pe_query_stall.hpp"
#include "query_group_helper.hpp"

#include <cstdint>
#include <optional>
#include <span>

namespace dxmt9::test {
// A single tracked occlusion issue, with an adjacent query controlling the
// last writer boundary. Each END has one pending contribution. Only the
// scheduler may supply submission, completion and observation opportunities.
enum class Action : uint32_t {
  End,
  BeginOther,
  EndOther,
  Draw,
  Decline,
  Record,
  Flush,
  Poll,
  Submit,
  Complete,
  Read,
  Close,
  Reset,
  RejectHint,
  Stutter,
  AcceptHint
};
enum class Control : uint32_t { Normal, SuppressFlush, EarlyResult, GroupCoversIssue, SplitInside };

struct QueryEvent {
  uint32_t epoch, issue, published, requested, covered, submitted, complete, observed;
  uint32_t attempts, requests, flushes, pending, polled;
};

inline bool schedule(std::span<const uint32_t> actions, bool grouped, Control control,
                     std::span<QueryEvent> events) {
  using namespace dxmt9::d3d9::pe;
  if (actions.empty() || actions.size() > 64 || events.size() != actions.size()) return false;
  PeOcclusionHintBudget budget;
  PeQueryStallTracker tracker(PeQueryStallPolicy::OcclusionRecent);
  std::optional<query::OcclusionResult> result;
  QueryEvent s{.epoch = 1};
  uint32_t serial = 0;
  bool changed = false;
  auto request = [&] {
    s.published = s.requested = 1;
    ++s.requests;
  };
  for (size_t i = 0; i < actions.size(); ++i) {
    const auto op = static_cast<Action>(actions[i]);
    switch (op) {
      case Action::End:
      case Action::AcceptHint:
      case Action::RejectHint: {
        const bool predicted = tracker.onEnd(changed);
        changed = false;
        if (op != Action::End && !predicted) return false;
        if (result) result->abandoned.store(true);
        s = QueryEvent{.epoch = s.epoch, .issue = ++serial};
        result.emplace(1, serial, s.epoch);
        result->pending.store(1);
        budget.onOcclusionBoundary(false);
        if (op == Action::AcceptHint) {
          // An immediate request covers this issue without a caller FLUSH.
          request();
          s.covered = 1;
        } else if (op == Action::RejectHint) {
          // TLC's immediate rejected hint, projected after a qualifying poll.
          s.covered = control == Control::SuppressFlush;
        } else if (grouped && predicted) {
          registerGroup(budget, s.epoch);
        }
        break;
      }
      case Action::BeginOther:
      case Action::EndOther:
        budget.onOcclusionBoundary(op == Action::BeginOther && control != Control::SplitInside);
        break;
      case Action::Draw:
      case Action::Decline:
        if (budget.beforeDraw(result.has_value(), s.epoch)) {
          ++s.attempts;
          s.published = 1;
          if (op == Action::Draw) request();
          if (control == Control::GroupCoversIssue) s.covered = 1;
          budget.onWriterClosed(false);
        }
        break;
      case Action::Close:
        if (result) s.published = 1;
        budget.onWriterClosed(false);
        break;
      case Action::Flush:
      case Action::Poll:
      case Action::Read:
        if (!result || s.observed) break;
        if ((s.complete && result->readableAfterFence()) ||
            (control == Control::EarlyResult && s.covered)) {
          s.observed = 1;
          break;
        }
        if (op == Action::Read) break;
        ++s.pending;
        tracker.notePending(op == Action::Flush, true);
        if (op == Action::Flush) s.polled = 1;
        if (needsQueryFlush(op == Action::Flush, s.covered)) {
          ++s.flushes;
          request();
          s.covered = 1;
          budget.onWriterClosed(false);
        }
        break;
      case Action::Submit:
        if (s.requested) s.submitted = 1;
        break;
      case Action::Complete:
        if (s.submitted && !s.complete) {
          result->add(1);
          result->pending.fetch_sub(1);
          s.complete = 1;
        }
        break;
      case Action::Reset:
        if (result) result->abandoned.store(true);
        result.reset();
        budget.onWriterClosed(false);
        changed = true;
        s = QueryEvent{.epoch = s.epoch + 1};
        break;
      case Action::Record:
      case Action::Stutter:
        break;
      default:
        return false;
    }
    events[i] = s;
  }
  return true;
}
}  // namespace dxmt9::test
