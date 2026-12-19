#pragma once

#include "d3d9_pe_recorder_settlement.hpp"

#include <cstdint>

namespace dxmt9::d3d9::pe {

// Host-buildable commit settlement vocabulary.  This is deliberately a
// value-only companion to CommandChunkBuilder: it decides
// whether the next side effect is legal, but owns no bytes, refs, or journal.
enum class RecorderCommitPhase : std::uint8_t {
  Unsealed,
  Sealed,
  Accepted,
  CaptureSettled,
  Draining,
  Drained,
  Reset,
  WarmAdvanced,
  Poisoned,
  Discarded,
};

enum class RecorderCommitEvent : std::uint8_t {
  SealAccepted,
  SealFailed,
  BridgeAccepted,
  BridgePreEffectFailed,
  BridgeEffectUnknown,
  CaptureMaterialized,
  CaptureRejected,
  CaptureSkipped,
  DrainPending,
  DrainAlias,
  DrainParent,
  DrainComplete,
  BuilderReset,
  WarmEpochAdvance,
  ExplicitDiscard,
  DeviceReset,
};

enum class RecorderCommitAction : std::uint8_t {
  NoOp,
  Retry,
  Seal,
  AcceptCommand,
  CaptureCommit,
  CaptureReject,
  BeginDrain,
  DestroyAlias,
  DestroyParent,
  FinishDrain,
  ResetBuilder,
  AdvanceWarmEpoch,
  DiscardAll,
  FailStop,
  Invalid,
};

struct RecorderCommitFacts {
  RecorderCommitPhase phase = RecorderCommitPhase::Unsealed;
  RecorderCommitEvent event = RecorderCommitEvent::SealFailed;
  bool aliasesRemain = false;
  bool parentPending = false;
};

class RecorderCommitPlan {
public:
  constexpr RecorderCommitPhase next() const noexcept { return next_; }
  constexpr RecorderCommitAction action() const noexcept { return action_; }
  constexpr bool valid() const noexcept { return valid_; }
  constexpr bool preserveRetryBytes() const noexcept {
    return action_ == RecorderCommitAction::Retry;
  }
  constexpr bool commandAccepted() const noexcept {
    return action_ == RecorderCommitAction::AcceptCommand;
  }
  constexpr bool objectDestroy() const noexcept {
    return action_ == RecorderCommitAction::DestroyAlias ||
           action_ == RecorderCommitAction::DestroyParent;
  }
  constexpr bool resetBuilder() const noexcept {
    return action_ == RecorderCommitAction::ResetBuilder ||
           action_ == RecorderCommitAction::DiscardAll;
  }
  constexpr bool advanceWarmEpoch() const noexcept {
    return action_ == RecorderCommitAction::AdvanceWarmEpoch;
  }
  constexpr bool poisons() const noexcept { return action_ == RecorderCommitAction::FailStop; }

private:
  constexpr RecorderCommitPlan(RecorderCommitPhase next, RecorderCommitAction action, bool valid)
      : next_(next), action_(action), valid_(valid) {}

  static constexpr bool isKnownTransition(RecorderCommitPhase next,
                                          RecorderCommitAction action) noexcept {
    switch (action) {
      case RecorderCommitAction::NoOp:
        return next == RecorderCommitPhase::CaptureSettled || next == RecorderCommitPhase::Unsealed;
      case RecorderCommitAction::Retry:
        return next == RecorderCommitPhase::Unsealed || next == RecorderCommitPhase::Sealed;
      case RecorderCommitAction::Seal:
        return next == RecorderCommitPhase::Sealed;
      case RecorderCommitAction::AcceptCommand:
        return next == RecorderCommitPhase::Accepted;
      case RecorderCommitAction::CaptureCommit:
      case RecorderCommitAction::CaptureReject:
        return next == RecorderCommitPhase::CaptureSettled;
      case RecorderCommitAction::BeginDrain:
      case RecorderCommitAction::DestroyAlias:
        return next == RecorderCommitPhase::Draining;
      case RecorderCommitAction::DestroyParent:
      case RecorderCommitAction::FinishDrain:
        return next == RecorderCommitPhase::Drained;
      case RecorderCommitAction::ResetBuilder:
        return next == RecorderCommitPhase::Reset;
      case RecorderCommitAction::AdvanceWarmEpoch:
        return next == RecorderCommitPhase::WarmAdvanced;
      case RecorderCommitAction::DiscardAll:
        return next == RecorderCommitPhase::Discarded;
      case RecorderCommitAction::FailStop:
        return next == RecorderCommitPhase::Poisoned;
      case RecorderCommitAction::Invalid:
        return false;
    }
    return false;
  }

  static constexpr RecorderCommitPlan fromAction(RecorderCommitPhase next,
                                                 RecorderCommitAction action) noexcept {
    return RecorderCommitPlan(next, action, isKnownTransition(next, action));
  }

  RecorderCommitPhase next_;
  RecorderCommitAction action_;
  bool valid_;

  friend constexpr RecorderCommitPlan commitPlan(RecorderCommitPhase,
                                                 RecorderCommitAction) noexcept;
  friend constexpr RecorderCommitPlan invalidCommitPlan() noexcept;
};

constexpr RecorderCommitPlan commitPlan(RecorderCommitPhase next,
                                        RecorderCommitAction action) noexcept {
  return RecorderCommitPlan::fromAction(next, action);
}

constexpr RecorderCommitPlan invalidCommitPlan() noexcept {
  return RecorderCommitPlan(RecorderCommitPhase::Unsealed, RecorderCommitAction::Invalid, false);
}

enum class RecorderCommitGuard : std::uint8_t {
  None,
  NotDiscarded,
  AliasesRemain,
  ParentDrainAllowed,
  AllDrained,
};

struct RecorderCommitTableRow {
  bool anyPhase = false;
  RecorderCommitPhase phase = RecorderCommitPhase::Unsealed;
  RecorderCommitEvent event = RecorderCommitEvent::SealFailed;
  RecorderCommitPhase next = RecorderCommitPhase::Unsealed;
  RecorderCommitAction action = RecorderCommitAction::Invalid;
  RecorderCommitGuard guard = RecorderCommitGuard::None;
};

namespace detail {
inline constexpr RecorderCommitTableRow makeCommitRow(bool anyPhase, RecorderCommitPhase phase,
                                                      RecorderCommitEvent event,
                                                      RecorderCommitPhase next,
                                                      RecorderCommitAction action,
                                                      RecorderCommitGuard guard) noexcept {
  return RecorderCommitTableRow{anyPhase, phase, event, next, action, guard};
}

constexpr bool commitGuardSatisfied(RecorderCommitGuard guard,
                                    const RecorderCommitFacts& facts) noexcept {
  switch (guard) {
    case RecorderCommitGuard::None:
      return true;
    case RecorderCommitGuard::NotDiscarded:
      return facts.phase != RecorderCommitPhase::Discarded;
    case RecorderCommitGuard::AliasesRemain:
      return facts.aliasesRemain;
    case RecorderCommitGuard::ParentDrainAllowed:
      return recorderParentDrainAllowed(facts.aliasesRemain, facts.parentPending);
    case RecorderCommitGuard::AllDrained:
      return !facts.aliasesRemain && !facts.parentPending;
  }
  return false;
}
}  // namespace detail

// Forward-generated from formal/specs/pe_tables.toml alongside PeRecorderCommitTable.tla.
inline constexpr RecorderCommitTableRow kRecorderCommitTable[] = {
#define DXMT9_PE_COMMIT_PHASE_Any true, RecorderCommitPhase::Unsealed
#define DXMT9_PE_COMMIT_PHASE_Unsealed false, RecorderCommitPhase::Unsealed
#define DXMT9_PE_COMMIT_PHASE_Sealed false, RecorderCommitPhase::Sealed
#define DXMT9_PE_COMMIT_PHASE_Accepted false, RecorderCommitPhase::Accepted
#define DXMT9_PE_COMMIT_PHASE_CaptureSettled false, RecorderCommitPhase::CaptureSettled
#define DXMT9_PE_COMMIT_PHASE_Draining false, RecorderCommitPhase::Draining
#define DXMT9_PE_COMMIT_PHASE_Drained false, RecorderCommitPhase::Drained
#define DXMT9_PE_COMMIT_PHASE_Reset false, RecorderCommitPhase::Reset
#define DXMT9_PE_COMMIT_PHASE_WarmAdvanced false, RecorderCommitPhase::WarmAdvanced
#define DXMT9_PE_COMMIT_PHASE_Poisoned false, RecorderCommitPhase::Poisoned
#define DXMT9_PE_COMMIT_PHASE_Discarded false, RecorderCommitPhase::Discarded
#define DXMT9_PE_COMMIT_ROW(Phase, Event, Next, Action, Guard)                     \
  detail::makeCommitRow(DXMT9_PE_COMMIT_PHASE_##Phase, RecorderCommitEvent::Event, \
                        RecorderCommitPhase::Next, RecorderCommitAction::Action,   \
                        RecorderCommitGuard::Guard),
#include "generated/d3d9_pe_commit_transition_table.generated.inc"
#undef DXMT9_PE_COMMIT_ROW
#undef DXMT9_PE_COMMIT_PHASE_Discarded
#undef DXMT9_PE_COMMIT_PHASE_Poisoned
#undef DXMT9_PE_COMMIT_PHASE_WarmAdvanced
#undef DXMT9_PE_COMMIT_PHASE_Reset
#undef DXMT9_PE_COMMIT_PHASE_Drained
#undef DXMT9_PE_COMMIT_PHASE_Draining
#undef DXMT9_PE_COMMIT_PHASE_CaptureSettled
#undef DXMT9_PE_COMMIT_PHASE_Accepted
#undef DXMT9_PE_COMMIT_PHASE_Sealed
#undef DXMT9_PE_COMMIT_PHASE_Unsealed
#undef DXMT9_PE_COMMIT_PHASE_Any
};

// The production commit/discard paths and native/TLA witnesses use this exact
// transition table generated from formal/specs/pe_tables.toml.
constexpr RecorderCommitPlan settleRecorderCommit(RecorderCommitFacts facts) noexcept {
  for (const auto& row : kRecorderCommitTable) {
    if ((row.anyPhase || row.phase == facts.phase) && row.event == facts.event) {
      if (detail::commitGuardSatisfied(row.guard, facts)) {
        return commitPlan(row.next, row.action);
      }
      return invalidCommitPlan();
    }
  }
  return invalidCommitPlan();
}

}  // namespace dxmt9::d3d9::pe
