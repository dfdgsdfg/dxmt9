#pragma once

// @formal-binding: domain=pass_lowering lean=Dxmt9Semantics.TbdrPassKernelSemantics tla=formal/tla/direct_wire/QueuedPassContinuation.tla

// Pure C++ L2 policy boundary governing deferred render-pass close lookahead
// and CountOnce discard accounting. Shares the Lean-extracted decision kernels
// with `QueuedPassContinuation.tla` (`NoStalePeek`, `FreshClearElided`,
// `CountOnce`). Zero Objective-C++, Metal, or runtime `metal_base/` handle deps.

#include "metal/generated/dxmt9_tbdr_pass_tables.generated.hpp"
#include "metal/state/dxmt9_direct_encode_state.hpp"
#include "metal/tbdr/dxmt9_chunk_pass_dag.hpp"

#include <cstdint>
#include <span>

namespace dxmt9::direct_wire {

// R-BACK-46.1: Orthogonal pass-lowering policy over the single Metal 4 backend.
// Conservative: DRAM-persistent control / differential oracle (no cross-pass
// store elision, no Memoryless, no DS aspect omission, no shadow hoisting, no
// read-only DS hazard relaxation). Tbdr: default Apple Silicon tile-memory lowering.
enum class PassLoweringMode : std::uint8_t {
  Conservative = 0,
  Tbdr = 1,
};

using generated::CarriedDiscardDelta;
using generated::DeferredCloseReason;

struct DirectDeferredCloseStats {
  std::uint32_t discardedColorStores = 0;
  std::uint32_t discardedDepthStores = 0;
  std::uint32_t discardedStencilStores = 0;
};

struct DirectDeferredCloseRequest {
  DeferredCloseReason reason = DeferredCloseReason::Conservative;
  PassLoweringMode passLoweringMode = PassLoweringMode::Tbdr;
  bool resetPending = false;
  std::span<const ChunkLookaheadView> freshLookaheadChunks{};
};

[[nodiscard]] inline bool shouldPollDeferredCloseLookahead(DeferredCloseReason reason,
                                                           PassLoweringMode passLoweringMode,
                                                           const DirectEncodeState& state,
                                                           bool resetPending) noexcept {
  const bool tbdr = (passLoweringMode == PassLoweringMode::Tbdr);
  const bool hasPendingStore = (state.pendingColorStoreMask || state.pendingDsStoreMask);
  return generated::shouldPollDeferredCloseLookahead(reason, tbdr, state.passOpen, hasPendingStore,
                                                     resetPending);
}

[[nodiscard]] inline bool canApplyDeferredCloseLookahead(const DirectDeferredCloseRequest& request,
                                                         bool dagEnabled,
                                                         const DirectEncodeState& state) noexcept {
  const bool tbdr = (request.passLoweringMode == PassLoweringMode::Tbdr);
  const bool hasPendingStore = (state.pendingColorStoreMask || state.pendingDsStoreMask);
  return generated::canApplyDeferredCloseLookahead(request.reason, tbdr, dagEnabled, state.passOpen,
                                                   hasPendingStore, request.resetPending,
                                                   !request.freshLookaheadChunks.empty());
}

[[nodiscard]] inline CarriedDiscardDelta computeCarriedDiscardCloseDelta(
    bool passOpen, std::uint8_t dsDiscardMask, std::uint8_t pendingDsMask,
    std::uint8_t colorDiscardMask, std::uint8_t pendingColorMask) noexcept {
  return generated::countCarriedDiscardDelta(passOpen, dsDiscardMask, pendingDsMask,
                                             colorDiscardMask, pendingColorMask);
}

}  // namespace dxmt9::direct_wire
