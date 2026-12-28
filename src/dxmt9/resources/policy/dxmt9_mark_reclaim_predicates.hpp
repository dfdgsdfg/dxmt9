#pragma once

// @formal-binding: domain=resources lean=Dxmt9Lifetime.Lifetime tla=formal/tla/resources/ProducerMarkReclaim.tla

// Shared pure predicates for the producer mark / reclaim protocol.
//
// These two functions are the C++ half of the vocabulary that
// `formal/tla/resources/ProducerMarkReclaim.tla` uses for its transitions.
// Production code, the model, and
// `tests/native/backend/producer_mark_reclaim_spec.cpp` all name the same two
// predicates, so a TLC counterexample trace is mechanically translatable into
// a deterministic native step sequence instead of being hand-reinterpreted.
// See `docs/superpowers/specs/2026-08-20-producer-queue-concurrency-design.md`
// §5 layer 1.
//
// Both are `constexpr` value transforms with no dependency on Wine, Metal, or
// the queue mutex — which is the point: the producer↔queue concurrency track
// (T2a / T2b) moves their call sites off `CommandQueue::mutex_`, and the
// decision they encode must stay identical when it does.

#include "metal_base/generated/dxmt9_state_tables.generated.hpp"

#include <cstdint>

namespace dxmt9::resources {

// TLA+: ProducerMarkReclaim!CanReclaimRecord, the enabling condition of
// ProducerMarkReclaim!Reclaim(r).
//
// Delegates to Lean-extracted `Dxmt9Lifetime.canReclaimRetiredRecord`.
// Callers with replay-resident records pass `replayResident` explicitly so
// retirement and reclaim share one single source of truth.
inline constexpr bool canReclaimRecord(bool destroyPending, std::uint64_t lastUsedSeqId,
                                       std::uint64_t completedSeqId,
                                       bool replayResident = false) noexcept {
  return convert::generated::canReclaimRetiredRecord(destroyPending, lastUsedSeqId, completedSeqId,
                                                     replayResident);
}

// TLA+: ProducerMarkReclaim!MarkStampUpper, the value written by
// ProducerMarkReclaim!StampMark(r).
//
// A monotone max, so a stamp never moves a record's watermark backwards no
// matter what order concurrent marks land in. Ties keep the current value,
// matching `std::max(current, stamp)`.
inline constexpr std::uint64_t markStampUpper(std::uint64_t current, std::uint64_t stamp) noexcept {
  return stamp > current ? stamp : current;
}

}  // namespace dxmt9::resources
