#pragma once

// The PE draw-packet / sparse-state producer.
//
// buildSparseStatePlan is the ordinary PE recorder producer. It selects a
// compact, non-consuming plan before CapacityPre; destination-chunk selection
// is finalized afterwards and production admission writes directly into the
// semantic owner's canonical payload. The builder adapter remains a differential
// oracle. buildSparseState/addChunkContextSections remain the value-owned
// compatibility projection for oversized, Render Tape, and SWVP overrides.
//
// buildSparseState is a pure read of its inputs, including constant dirty
// ranges when asked to fold them inline. It does NOT clear pending state;
// callers settle the exact accepted record afterwards. The
// DXMT9_PE_STATS_DECIMATION `draw_packet` scope stays on the device side, in the
// forwarder, because that scope historically covered the COM-to-wire binding
// translation too. Timing only this function would quietly shrink the measured
// figure while the real work moved outside it.
//
// Why this is a separate translation unit: d3d9_pe_device.cpp includes
// windows.h and d3d9.h, so no meson test can compile it. Moving the producer out
// is what lets native tests call the real function instead of mirroring it --
// which is how the golden corpus in pe_producer_differential_spec can be trusted.
// See docs/superpowers/specs/2026-07-29-pe-legacy-record-removal-design.md §4.

#include "d3d9_pe_producer_views.hpp"
#include "d3d9_pe_batch.hpp"
#include "d3d9_pe_semantic_tokens.hpp"
#include "d3d9_pe_state_shadow.hpp"
#include "d3d9_pe_wire_handle.hpp"
#include "dxmt9/device_c.h"
#include "util/config/config.hpp"

#include <cstdint>

namespace dxmt9::d3d9::pe {

// DXMT9_PE_DRAW_FULL_SNAPSHOT: emit a self-contained packet with every valid
// bit set, read from the full shadow, instead of a delta. Costs ~10x wire
// bandwidth and defeats importer run-coalescing; debug / stress /
// out-of-order-replay only.
//
// Equivalence guarantee: applying a delta-mode packet sequence versus the
// matching full-snapshot sequence yields identical effective state. The
// regression guard is tests/native/bridge/pe_full_snapshot_equivalence_spec.cpp.
inline bool dxmt9PeFullSnapshotEnabled() {
  static const bool enabled = dxmt9::util::getenvFlag("DXMT9_PE_DRAW_FULL_SNAPSHOT");
  return enabled;
}

// `primitiveType` is the D3DPRIMITIVETYPE value widened to uint32_t; this TU
// cannot see the D3D9 enum. Callers cast.
// Fills SparseStateInput directly from the shadows and the binding view, with
// no fat packet in between.
//
// NOTE: no PeChunkContext. Destination-chunk re-emission is a draw-site step
// applied after this function -- see the header comment in
// d3d9_pe_producer_views.hpp.
// `constants` is read when DXMT9_PE_INLINE_CONST_DELTA=1 so draw sites can fold
// dirty ranges into the record instead of flushing standalone SET_CONST
// records. Preparation is non-consuming; acceptInlineConstantDelta settles the
// exact ranges only after the builder accepts their record.
bool buildSparseState(const PeHotStateShadow& shadow, PeConstShadowBlock& constants,
                      const PeBindingView& bindings, const PeDrawPayloads& payloads,
                      const PeDrawParams& params, bool forceFullSnapshot, bool inlineConstDelta,
                      PeSparseScratch& scratch, D9CCommandChunkWireDrawHeader& header,
                      SparseStateInput& out) noexcept;

// Pass 1 for ordinary APPLY_STATE and draw production. Selects canonical
// rows/ranges without constructing wire rows, retaining handles, consuming
// PendingDelta, or touching the builder.
bool buildSparseStatePlan(const RecorderLockCapability& access, const PeHotStateShadow& shadow,
                          PeConstShadowBlock& constants, const PeBindingView& bindings,
                          const PeDrawPayloads& payloads, const PeDrawParams& params,
                          bool forceFullSnapshot, bool inlineConstDelta,
                          SparseStatePlan& plan) noexcept;

// Finalizes only the destination-chunk-dependent stream/index selection. This
// belongs inside the append emitter because CapacityPre may flush first.
bool finalizeSparseStatePlanChunkContext(const RecorderLockCapability& access,
                                         const PeChunkContext& chunk,
                                         SparseStatePlan& plan) noexcept;

// Production compact path: bind the current semantic owner directly through
// a typed call-local callback. Unlike PeChunkContext's compatibility mask, the
// callback is never stored and is reached only for bound, unselected streams
// or an indexed buffer whose known/changed/selected predicates did not already
// force emission. CapacityPre therefore re-resolves fresh each time.
template <typename Retention>
  requires SparseStreamRetentionFn<Retention>
bool finalizeSparseStatePlanChunkContext(const RecorderLockCapability& access,
                                         const PeChunkContext& chunk, SparseStatePlan& plan,
                                         Retention&& retained, PendingDeltaTicket transactionTicket,
                                         PendingDeltaTicket currentTicket,
                                         std::uint32_t candidateStreamMask) noexcept;

template <typename Retention>
  requires SparseStreamRetentionFn<Retention>
bool finalizeSparseStatePlanChunkContext(const RecorderLockCapability& access,
                                         const PeChunkContext& chunk, SparseStatePlan& plan,
                                         Retention&& retained, PendingDeltaTicket transactionTicket,
                                         PendingDeltaTicket currentTicket) noexcept {
  constexpr std::uint32_t kAllStreamsMask =
      D9C_DRAW_PACKET_MAX_STREAMS >= 32u ? 0xffffffffu : (1u << D9C_DRAW_PACKET_MAX_STREAMS) - 1u;
  return finalizeSparseStatePlanChunkContext(access, chunk, plan, std::forward<Retention>(retained),
                                             transactionTicket, currentTicket, kAllStreamsMask);
}

template <typename Retention>
  requires SparseStreamRetentionFn<Retention>
bool finalizeSparseStatePlanChunkContext(const RecorderLockCapability& access,
                                         const PeChunkContext& chunk, SparseStatePlan& plan,
                                         Retention&& retained) noexcept {
  return finalizeSparseStatePlanChunkContext(access, chunk, plan, std::forward<Retention>(retained),
                                             plan.pendingTicket(), plan.pendingTicket());
}

// Preflight consumes copied tickets, not an arbitrary callback that could
// invalidate the freshly qualified source before destination resolution.
// The caller reads both tickets inside its recorder guard. Actual source
// qualification and the post-retention callback check remain mandatory.
template <typename Retention>
  requires SparseStreamRetentionFn<Retention>
bool finalizeSparseStatePlanChunkContext(const RecorderLockCapability& access,
                                         const PeChunkContext& chunk, SparseStatePlan& plan,
                                         Retention&& retained, PendingDeltaTicket transactionTicket,
                                         PendingDeltaTicket currentTicket,
                                         std::uint32_t candidateStreamMask) noexcept {
  bool finalized = false;
  const bool invoked = plan.withQualifiedSources(
      access, [&](const SparseStatePlan::QualifiedSources& sources) noexcept {
        if (!transactionTicket.valid() || !currentTicket.valid() ||
            transactionTicket.generation != sources.source.pendingTicket.generation ||
            currentTicket.generation != sources.source.pendingTicket.generation)
          return;
        if (sources.source.draw.recordType == 0u) return;
        const auto& source = sources.source;
        const auto& bindings = sources.bindings;
        plan.destination_.streamMask =
            source.fullSnapshot ? source.selectedStreamMask
                                : resolveSparseStreamMask(source.selectedStreamMask, bindings,
                                                          retained, candidateStreamMask);
        if (source.draw.recordType == D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE) {
          const std::uint64_t wire = d9cWireHandleValue(toWireHandle(bindings.indexBuffer.object));
          plan.destination_.indexBuffer = resolveSparseIndexBuffer(
              true, source.selectedIndexBuffer, chunk.indexBufferKnown,
              chunk.submittedIndexBufferWire, wire, bindings.indexBuffer,
              [&](const BufferRef& buffer) noexcept { return retained(0u, buffer); });
        } else {
          plan.destination_.indexBuffer = false;
        }
        plan.destination_.chunkContextFinalized = true;
        finalized = true;
      });
  // Retention is a callable destination provider and may cross an
  // invalidating boundary.  Requalify after that callback before publishing
  // the finalized destination facts.
  return invoked && finalized && plan.validFor(access);
}

// Pass 2: materializes every selected row directly into the builder's final
// payload and retains binding handles through the active-record checkpoint.
// The access witness must be reacquired from the live recorder guard for this
// pass; a plan's source epoch alone is not sufficient.
bool appendSparseStatePlan(const RecorderLockCapability& access, CommandChunkBuilder& builder,
                           std::uint32_t type, const SparseStatePlan& plan) noexcept;
bool appendApplyStatePlan(const RecorderLockCapability& access, CommandChunkBuilder& builder,
                          std::uint32_t flags, const SparseStatePlan& plan) noexcept;

// Accepts exactly the source witness selected and emitted by a durable plan.
// Settlement mutates recorder state and therefore requires fresh access.
bool acceptSparseStatePlan(const RecorderLockCapability& access, PeHotStateShadow& shadow,
                           PeConstShadowBlock& constants, const SparseStatePlan& state,
                           const AppendPlan& plan, PeScalarSemanticTokenLedger* tokens = nullptr,
                           std::uint64_t recordOrdinal = 0u,
                           PendingDeltaTicket transactionTicket = {}) noexcept;

std::size_t sparseStateInputConstantPayloadBytes(const SparseStateInput& state) noexcept;

// Settles only the constant ranges prepared by buildSparseState after the
// builder has accepted their record. A failed append must skip this call.
bool acceptInlineConstantDelta(PeConstShadowBlock& constants, const SparseStateInput& state,
                               const AppendPlan& plan) noexcept;

// Settles exactly the pending keys/ranges represented by `state`.  The same
// AppendPlan vocabulary is shared by draw, barrier, oversized-category,
// tail, and inline-constant append sites; prepare/fail/discard never consume.
bool acceptPreparedSparseState(PeHotStateShadow& shadow, PeConstShadowBlock& constants,
                               const SparseStateInput& state, const AppendPlan& plan,
                               PeScalarSemanticTokenLedger* tokens = nullptr,
                               std::uint64_t recordOrdinal = 0u,
                               PendingDeltaTicket transactionTicket = {}) noexcept;

// Builds the value-owned checkpoint form used by Render Tape. Unlike the
// normal draw path this preserves the complete constant shadow rather than
// consuming only dirty ranges; the caller may then append the result to a
// temporary APPLY_STATE builder without touching the live command chunk.
bool buildFullSnapshotState(const PeHotStateShadow& shadow, PeConstShadowBlock& constants,
                            const PeBindingView& bindings, PeSparseScratch& scratch,
                            D9CCommandChunkWireDrawHeader& header, SparseStateInput& out) noexcept;

// Applies destination-chunk re-emission on top of a buildSparseState result.
// Draw sites only: the barrier path never calls this, matching production.
//
// It REBUILDS the stream and index spans rather than appending to them. The
// emitted set is the union of "dirty" and "bound but not retained by this
// chunk", and canonical sections must be in strictly ascending slot order
// (appendSparseRecord's orderedSlot); merging two independently-ordered
// subsets is easy to get wrong, so one ascending pass over the union is the
// whole point.
//
// Must be called INSIDE the append emitter, after any CapacityPre flush has
// resealed the chunk -- the retention answers are about the DESTINATION chunk.
// `bindings.streams` must be authoritative for every slot, not just pending
// ones; setters and scoped SWVP overrides maintain that single live authority.
// The paired buildSparseState call records the effective disposition in
// `out.fullSnapshot`. Under snapshot that call emits all 16 stream sections,
// including null unbinds, and this function must then leave them alone: legacy's
// populateDrawPacketStreamDependencies only ever ADDED mask bits, so an all-ones
// snapshot mask survived the dependency checkpoint untouched. Rebuilding the span
// here would drop every bound-but-retained-and-clean slot and every null unbind,
// breaking the self-contained-record contract DXMT9_PE_DRAW_FULL_SNAPSHOT exists
// to provide.
bool addChunkContextSections(const PeChunkContext& chunk, const PeHotStateShadow& shadow,
                             const PeBindingView& bindings, const PeDrawParams& params,
                             PeSparseScratch& scratch, SparseStateInput& out) noexcept;

}  // namespace dxmt9::d3d9::pe
