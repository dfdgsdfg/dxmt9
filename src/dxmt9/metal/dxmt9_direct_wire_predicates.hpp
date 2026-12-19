#pragma once

#include "metal_base/dxmt9_state_tables.generated.hpp"

#include <array>
#include <cstdint>
#include <string_view>

namespace dxmt9::direct_wire {

// Wave 2 contracts (R-BACK-45.5--45.7): ValidatedWireChunk owns a bounded
// unix byte slab, identically indexed resolved handles, generation-qualified
// buffer snapshots/backing leases, chunkSeqId and Present metadata. Ingress
// borrows PE bytes only synchronously; rejection has no queue/sequence effect.
// The slab alone may recycle after decode/no readers; handles/leases transfer
// to completion ownership until tail completion or same-queue failure drain.
// DirectEncodeQueue has ONE bounded FIFO of ValidatedWireChunk |
// ManagedMutationTask, one Encode consumer and one drain fence. Neither kind
// may bypass the head; assign FIFO ordinals to both kinds (chunk seqIds remain
// a separate axis). Stop/failure prevents admission and retry after effects.
// These are ownership contracts, not wire ABI or concrete queue/storage types.

enum class DirectWireOpcodeClass : std::uint8_t {
  Invalid,
  Draw,
  ConstantUpload,
  Clear,
  Present,
  SurfaceOp,
  Query,
  Readback,
  ApplyState,
  UploadCommit,
};

// Numeric V2 schema projection; native tests pin each value to device_c.h.
constexpr DirectWireOpcodeClass classifyDirectWireOpcode(std::uint32_t opcode) noexcept {
  if (opcode >= 1 && opcode <= 4) return DirectWireOpcodeClass::Draw;
  if (opcode >= 14 && opcode <= 19) return DirectWireOpcodeClass::ConstantUpload;
  switch (opcode) {
    case 20:
      return DirectWireOpcodeClass::Clear;
    case 21:
      return DirectWireOpcodeClass::Present;
    case 22:
    case 23:
    case 24:
    case 25:
    case 29:
    case 30:
      return DirectWireOpcodeClass::SurfaceOp;
    case 26:
      return DirectWireOpcodeClass::Query;
    case 27:
      return DirectWireOpcodeClass::Readback;
    case 28:
      return DirectWireOpcodeClass::ApplyState;
    case 31:
    case 32:
      return DirectWireOpcodeClass::UploadCommit;
    default:
      return DirectWireOpcodeClass::Invalid;
  }
}
constexpr bool isValidDirectWireV2Opcode(std::uint32_t opcode) noexcept {
  return classifyDirectWireOpcode(opcode) != DirectWireOpcodeClass::Invalid;
}

// DirectWireEncodeLifecycle: Capture/Admit, SnapshotLeaseSafety.
constexpr bool canAdmitDirectWireIngress(bool wireValid, bool snapshotsCurrent, bool slabAvailable,
                                         bool queueStopped, bool queueFull) noexcept {
  return wireValid && snapshotsCurrent && slabAvailable && !queueStopped && !queueFull;
}
// ApplyMutation/Dequeue, FifoExecution and MutationBeforeDraw. Ordinals are
// queue positions, NOT chunk seqIds (mutations occupy FIFO positions too).
constexpr bool canExecuteDirectWireFifoItem(std::uint64_t headOrdinal, std::uint64_t itemOrdinal,
                                            bool queueStopped) noexcept {
  return !queueStopped && headOrdinal == itemOrdinal;
}
// SubmitTail/EncodeFailure, SlabReadSafety.
constexpr bool canReleaseWireSlabAfterDecode(bool decodeFinished, bool activeReader) noexcept {
  return decodeFinished && !activeReader;
}
// Retire vs FailureRelease: a failed, unsubmitted tail must NEVER advance the
// successful completion waterline. prefixDrained includes earlier in-flight
// work via the same-queue fence, even for a failure before the first prefix.
constexpr bool canRetireChunkCompletion(std::uint64_t completedSeqId, std::uint64_t chunkSeqId,
                                        bool terminalFailure, bool prefixDrained) noexcept {
  return terminalFailure ? prefixDrained : completedSeqId >= chunkSeqId;
}
constexpr bool requiresPostEffectPrefixDrain(std::uint32_t committedPrefixSubCbs,
                                             bool terminalFailure) noexcept {
  return terminalFailure && committedPrefixSubCbs != 0;
}
// CompletionSafety/SequenceIdentity; monotonicity across updates is an owner obligation.
constexpr bool directWireWaterlinesValid(std::uint64_t presentCompletedSeqId,
                                         std::uint64_t completedSeqId,
                                         std::uint64_t lastAdmittedSeqId) noexcept {
  return presentCompletedSeqId <= completedSeqId && completedSeqId <= lastAdmittedSeqId;
}

enum class DirectDirtyMask : std::uint32_t {
  None = 0,
  Pipeline = 1u << 0,
  DepthStencil = 1u << 1,
  CullRasterizer = 1u << 2,
  Viewport = 1u << 3,
  Scissor = 1u << 4,
  StencilRef = 1u << 5,
  BlendFactor = 1u << 6,
  RenderTargets = 1u << 7,
  Streams = 1u << 8,
  IndexBuffer = 1u << 9,
  Textures = 1u << 10,
  Samplers = 1u << 11,
  VsConstF = 1u << 12,
  VsConstI = 1u << 13,
  VsConstB = 1u << 14,
  PsConstF = 1u << 15,
  PsConstI = 1u << 16,
  PsConstB = 1u << 17,
  FfpVs = 1u << 18,
  FfpPs = 1u << 19,
  DrawVolatile = 1u << 20,
};
constexpr DirectDirtyMask operator|(DirectDirtyMask a, DirectDirtyMask b) noexcept {
  return static_cast<DirectDirtyMask>(static_cast<std::uint32_t>(a) |
                                      static_cast<std::uint32_t>(b));
}
constexpr DirectDirtyMask operator&(DirectDirtyMask a, DirectDirtyMask b) noexcept {
  return static_cast<DirectDirtyMask>(static_cast<std::uint32_t>(a) &
                                      static_cast<std::uint32_t>(b));
}
inline constexpr DirectDirtyMask kAllEncoderDirtyBits =
    static_cast<DirectDirtyMask>((1u << 21) - 1);
// Metal 4 render-pass encoder state that resets on each new MTL4RenderCommandEncoder.
// Argument-table bindings (Streams, IndexBuffer, Textures, Samplers, Constants)
// persist in vsTable/fsTable across render passes and are invalidated selectively.
inline constexpr DirectDirtyMask kRenderPassEncoderDirtyBits =
    DirectDirtyMask::Pipeline | DirectDirtyMask::DepthStencil | DirectDirtyMask::CullRasterizer |
    DirectDirtyMask::Viewport | DirectDirtyMask::Scissor | DirectDirtyMask::StencilRef |
    DirectDirtyMask::BlendFactor | DirectDirtyMask::RenderTargets | DirectDirtyMask::DrawVolatile;
// DirectWireStateRefinement: EmitDraw/Open, DrawBindingMatchesReference.
constexpr DirectDirtyMask effectiveDrawDirtyMask(DirectDirtyMask stateDirty,
                                                 DirectDirtyMask encoderDirty) noexcept {
  return stateDirty | encoderDirty;
}
constexpr DirectDirtyMask encoderDirtyAfterPassOpen() noexcept {
  return kAllEncoderDirtyBits;
}
constexpr DirectDirtyMask encoderDirtyAfterMetal4PassClose() noexcept {
  return kRenderPassEncoderDirtyBits;
}

// CommandStreamRefinement.Repeat. Only the preceding serial draw in this
// pass can supply bindings. No draw-specific parameters are carried forward.
enum class IndexedRepeatResult : std::uint8_t { Declined, Encoded, Failed };

[[nodiscard]] constexpr bool canRepeatIndexed(bool adjacent, bool open, bool pendingClear,
                                              bool hazardFree, bool reordered,
                                              std::uint32_t sections, std::uint32_t handles,
                                              std::int32_t baseVertex) noexcept {
  return adjacent && open && !pendingClear && hazardFree && !reordered && sections == 0u &&
         handles == 0u && baseVertex >= 0;
}

[[nodiscard]] constexpr bool indexedTrianglesFit(std::uint32_t primitives, std::uint32_t first,
                                                 std::uint64_t size, bool wide) noexcept {
  const auto count = std::uint64_t{3} * primitives;
  return count != 0u && count <= UINT32_MAX && (first + count) * (wide ? 4u : 2u) <= size;
}

enum class DirectClearAspect : std::uint8_t { Color = 1, Depth = 2, Stencil = 4 };
struct PendingClearEligibilityInput {
  std::uint32_t rectCount = 0;
  bool scissorEnabled = false;
  bool scissorCoversAttachment = false;
  bool viewportCoversAttachment = false;
  // Adapter resolves texture-backed NullRt aliases before deriving this mask;
  // storage-free null targets contribute no backing-present aspects. All
  // requested color slots must have backing, not merely one color slot.
  std::uint8_t requestedAspects = 0;
  std::uint8_t backingPresentAspects = 0;
  bool activePassOpen = false;
  // For D24S8, only requested aspects clear; untouched aspects must Load.
  bool preservesUnclearedAspects = false;
};
// FullClear / PendingClearRefinement; caller must end the active pass FIRST.
constexpr bool canCoalescePendingClear(const PendingClearEligibilityInput& f) noexcept {
  return f.rectCount == 0 && (!f.scissorEnabled || f.scissorCoversAttachment) &&
         f.viewportCoversAttachment && f.requestedAspects != 0 && (f.requestedAspects & ~7u) == 0 &&
         (f.requestedAspects & f.backingPresentAspects) == f.requestedAspects &&
         !f.activePassOpen && f.preservesUnclearedAspects;
}

// Deferred Depth/Stencil StoreActionDontCare: safe only when the active pass is
// closing directly into a full-attachment Clear (no rects, full viewport/scissor,
// compatible attachment preservation) targeting the exact open depth/stencil.
constexpr std::uint8_t computePassCloseDiscardAspects(std::uint64_t openDsHandle,
                                                      std::uint64_t boundDsHandle,
                                                      const PendingClearEligibilityInput& f,
                                                      std::uint32_t clearRectCount) noexcept {
  if (!openDsHandle || openDsHandle != boundDsHandle || clearRectCount != 0u) return 0u;
  if (!f.viewportCoversAttachment) return 0u;
  if (f.scissorEnabled && !f.scissorCoversAttachment) return 0u;
  if (!f.preservesUnclearedAspects) return 0u;
  return static_cast<std::uint8_t>((f.requestedAspects & f.backingPresentAspects) & (2u | 4u));
}

enum class PendingClearFlushReason : std::uint8_t {
  CompatibleDraw,
  CompatibleClear,
  RenderTargetSwitch,
  Barrier,
  SurfaceOp,
  Readback,
  Present,
  IncompatiblePartialClear,
  ChunkEnd,
};
// Incompatible / ObservedAttachmentsMatchReference. ChunkEnd can discard
// intent only when attachment preservation is explicitly not required.
constexpr bool mustFlushPendingClearBefore(PendingClearFlushReason reason, bool hasPendingClear,
                                           bool preservedAttachment) noexcept {
  if (!hasPendingClear) return false;
  switch (reason) {
    case PendingClearFlushReason::CompatibleDraw:
    case PendingClearFlushReason::CompatibleClear:
      return false;
    case PendingClearFlushReason::ChunkEnd:
      return preservedAttachment;
    default:
      return true;
  }
}

struct ActivePassWriteTextures {
  // Canonical owning texture IDs, not surface/view IDs; zero is a valid ID
  // (as in the model). Only entries below count are live. Adapter: count <= 5.
  std::array<std::uint64_t, 5> owningTextures{};
  std::uint8_t count = 0;
};
// SplitRaw / NoActivePassRawRead. Invalid extent fails closed, never reads OOB.
constexpr bool hasActivePassRawHazard(const ActivePassWriteTextures& writes,
                                      std::uint64_t sampledOwningTex) noexcept {
  if (writes.count > writes.owningTextures.size()) return true;
  for (std::uint8_t i = 0; i < writes.count; ++i)
    if (writes.owningTextures[i] == sampledOwningTex) return true;
  return false;
}

// PassElisionRulesRefinement + DepthStencilSemantics (R-VERIF-33): shared pure
// predicates bound to ChunkPassDag, DirectMetalEncoder, and MetalDirectBackendOps.
// Default cullMode = 1u (D3DCULL_NONE) preserves conservative soundness for callers
// that do not track RS_CULL_MODE.
constexpr bool drawWritesStencilState(bool stencilEnable, std::uint32_t stencilWriteMask,
                                      std::uint32_t failOp, std::uint32_t zFailOp,
                                      std::uint32_t passOp, bool twoSidedStencil,
                                      std::uint32_t ccwFailOp, std::uint32_t ccwZFailOp,
                                      std::uint32_t ccwPassOp,
                                      std::uint32_t cullMode = 1u) noexcept {
  return convert::generated::drawWritesStencilState(stencilEnable, stencilWriteMask, failOp,
                                                    zFailOp, passOp, twoSidedStencil, cullMode,
                                                    ccwFailOp, ccwZFailOp, ccwPassOp);
}

constexpr std::uint8_t computeDrawColorWriteMask(std::uint8_t boundRtMask, std::uint32_t cwe0,
                                                 std::uint32_t cwe1, std::uint32_t cwe2,
                                                 std::uint32_t cwe3) noexcept {
  std::uint8_t mask = 0u;
  if ((boundRtMask & 1u) != 0u && (cwe0 & 0xfu) != 0u) mask |= 1u;
  if ((boundRtMask & 2u) != 0u && (cwe1 & 0xfu) != 0u) mask |= 2u;
  if ((boundRtMask & 4u) != 0u && (cwe2 & 0xfu) != 0u) mask |= 4u;
  if ((boundRtMask & 8u) != 0u && (cwe3 & 0xfu) != 0u) mask |= 8u;
  return mask;
}

// Gate 3 (PassElisionRulesRefinement.Draw): a draw has zero observable D3D9
// side effects iff all bound RTs mask off color writes, depth cannot write,
// stencil cannot change, and no occlusion query is counting.
constexpr bool isDeadDrawState(bool tbdr, std::uint8_t boundRtMask, bool hasDepthStencil,
                               std::uint8_t drawColorWriteMask, bool zEnable, bool zWriteEnable,
                               bool writesStencil, bool hasActiveOcclusionQuery) noexcept {
  if (!tbdr || hasActiveOcclusionQuery) return false;
  if (boundRtMask == 0u && !hasDepthStencil) return false;
  if (drawColorWriteMask != 0u) return false;
  if (hasDepthStencil && zEnable && zWriteEnable) return false;
  if (hasDepthStencil && writesStencil) return false;
  return true;
}

// Rule H / G (PassElisionRulesRefinement.NoLostColorWrite): strip color slots
// neither written nor cleared in the pass, while preserving at least one Metal
// attachment (color or depth/stencil) so the pass descriptor remains valid.
constexpr std::uint8_t computePassColorStripMask(bool tbdr, bool hintsValid,
                                                 std::uint8_t presentColorMask,
                                                 std::uint8_t writtenColorMask,
                                                 std::uint8_t clearedColorMask,
                                                 bool hasDepthOrStencilAttachment) noexcept {
  if (!tbdr || !hintsValid) return 0u;
  const std::uint8_t present = static_cast<std::uint8_t>(presentColorMask & 0xfu);
  const std::uint8_t active =
      static_cast<std::uint8_t>(present & (writtenColorMask | clearedColorMask) & 0xfu);
  std::uint8_t strip = static_cast<std::uint8_t>(present & ~active);
  if (!hasDepthOrStencilAttachment && active == 0u && strip != 0u) {
    const std::uint8_t keepBit = static_cast<std::uint8_t>(strip & (~strip + 1u));
    strip = static_cast<std::uint8_t>(strip & ~keepBit);
  }
  return strip;
}

// Gate 1 (PassElisionRulesRefinement.ObservedMemoryMatchesReference): elide
// stencil load+store when stencil is still undefined before this pass and the
// pass neither clears nor writes stencil (and does not stay open across chunk).
constexpr bool canElideUnwrittenStencil(bool tbdr, bool stencilUndefinedBefore, bool clearsStencil,
                                        bool hintsValid, bool passWritesStencil,
                                        bool openAtChunkEnd) noexcept {
  return tbdr && stencilUndefinedBefore && !clearsStencil && hintsValid && !passWritesStencil &&
         !openAtChunkEnd;
}

constexpr bool canElideDeferredUnwrittenStencil(bool tbdr, bool stencilUndefinedAtOpen,
                                                bool passEverWroteStencil) noexcept {
  return tbdr && stencilUndefinedAtOpen && !passEverWroteStencil;
}

// Rules F & I (PassElisionRulesRefinement.FlushPendingClear): drop pending
// clear-only aspects proven dead by backward liveness before any read/barrier.
constexpr std::uint8_t filterLivePendingClearAspects(bool tbdr, bool hintsValid,
                                                     std::uint8_t requestedAspects,
                                                     std::uint8_t postFlushLiveAspects) noexcept {
  if (!tbdr || !hintsValid) return static_cast<std::uint8_t>(requestedAspects & 7u);
  return static_cast<std::uint8_t>(requestedAspects & postFlushLiveAspects & 7u);
}

}  // namespace dxmt9::direct_wire
