#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

enum class PeRecorderFlushReason : std::uint32_t {
  Explicit = 0,
  CapacityPre,
  CapacityPost,
  Barrier,
  Present,
  Readback,
  Reset,
  StateBlock,
  Child,
  Destructor,
  StateMutation,
  // Clear/Draw have no producers since the DXMT9_PE_FLUSH_AFTER_CLEAR /
  // DXMT9_PE_FLUSH_AFTER_DRAW pacing probes were removed; the values stay
  // for stats-index numbering stability and historical log decoding.
  Clear,
  Draw,
  Count,
};

enum class PeRecorderFlushDisposition : std::uint8_t {
  Submit,
  DiscardForRecovery,
};

enum class PeRecorderFlushAction : std::uint8_t {
  Submit,
  RejectPoisoned,
  Discard,
};

constexpr PeRecorderFlushAction planPeRecorderFlush(PeRecorderFlushDisposition disposition,
                                                    bool recorderPoisoned) noexcept {
  if (disposition == PeRecorderFlushDisposition::DiscardForRecovery) {
    return PeRecorderFlushAction::Discard;
  }
  return recorderPoisoned ? PeRecorderFlushAction::RejectPoisoned : PeRecorderFlushAction::Submit;
}

// BridgePre retry admission is transport-agnostic: either the legacy builder
// is sealed or the semantic owner has a valid immutable emission. Empty owner
// state is not retry bytes, and a non-retryable transaction must never reopen.
constexpr bool peRecorderRetryBytesReady(bool legacySealed, bool semanticEmissionValid,
                                         bool transactionRetryable) noexcept {
  return transactionRetryable && (legacySealed || semanticEmissionValid);
}

// A healthy Reset is an ordering boundary: queued command work must reach the
// unix device before the backend reset. Only poisoned recovery may discard the
// sealed projection, because its earlier bridge effect is unknown.
constexpr PeRecorderFlushDisposition peRecorderResetDisposition(bool recorderPoisoned) noexcept {
  return recorderPoisoned ? PeRecorderFlushDisposition::DiscardForRecovery
                          : PeRecorderFlushDisposition::Submit;
}

static constexpr std::size_t kPeRecorderFlushReasonCount =
    static_cast<std::size_t>(PeRecorderFlushReason::Count);

inline const char* peRecorderFlushReasonName(PeRecorderFlushReason reason) {
  switch (reason) {
    case PeRecorderFlushReason::Explicit:
      return "explicit";
    case PeRecorderFlushReason::CapacityPre:
      return "capacity_pre";
    case PeRecorderFlushReason::CapacityPost:
      return "capacity_post";
    case PeRecorderFlushReason::Barrier:
      return "barrier";
    case PeRecorderFlushReason::Present:
      return "present";
    case PeRecorderFlushReason::Readback:
      return "readback";
    case PeRecorderFlushReason::Reset:
      return "reset";
    case PeRecorderFlushReason::StateBlock:
      return "stateblock";
    case PeRecorderFlushReason::Child:
      return "child";
    case PeRecorderFlushReason::Destructor:
      return "destructor";
    case PeRecorderFlushReason::StateMutation:
      return "state_mutation";
    case PeRecorderFlushReason::Clear:
      return "clear";
    case PeRecorderFlushReason::Draw:
      return "draw";
    case PeRecorderFlushReason::Count:
      break;
  }
  return "unknown";
}

struct PeCommandChunkCommitInfo {
  std::uint32_t recordCount = 0;
  std::uint32_t payloadBytes = 0;
  std::uint32_t handleCount = 0;
  std::uint32_t wireBytes = 0;
};
