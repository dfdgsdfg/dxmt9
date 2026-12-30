#pragma once

// @formal-binding: domain=pass_lowering lean=Dxmt9Semantics.TbdrPassKernelSemantics tla=formal/tla/direct_wire/InPassClearRefinement.tla

#include "metal/tbdr/dxmt9_chunk_pass_dag.hpp"
#include "metal/tbdr/dxmt9_deferred_pass_close.hpp"
#include "metal/state/dxmt9_direct_encode_state.hpp"
#include "metal/state/dxmt9_direct_wire_storage.hpp"
#include "metal/tbdr/dxmt9_tbdr_subpass_fusion.hpp"
#include "config/config.hpp"
#include "perf/dxmt9_perf_counters.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <optional>
#include <span>
#include <vector>

namespace dxmt9 {
class CommandQueue;
}

namespace dxmt9::direct_wire {

struct TbdrFullscreenWitness;

// Bounded mid-chunk sub-CB commit policy for DirectWireEncode. Production
// defaults to Off; PerRenderPass and PerNRecords remain available for
// deterministic sub-CB prefix-drain unit tests.
enum class MidChunkCommitPolicy : std::uint8_t {
  Off = 0,
  PerRenderPass = 1,
  PerNRecords = 2,
};

inline PassLoweringMode resolvePassLoweringMode(const char* env) noexcept {
  if (!env || env[0] == '\0') return PassLoweringMode::Tbdr;
  auto eqCi = [](const char* a, const char* b) noexcept {
    while (*a && *b) {
      char ca = *a++;
      char cb = *b++;
      if (ca >= 'A' && ca <= 'Z') ca = static_cast<char>(ca - 'A' + 'a');
      if (cb >= 'A' && cb <= 'Z') cb = static_cast<char>(cb - 'A' + 'a');
      if (ca != cb) return false;
    }
    return *a == '\0' && *b == '\0';
  };
  if (eqCi(env, "conservative") || eqCi(env, "0") || eqCi(env, "off") || eqCi(env, "imr")) {
    return PassLoweringMode::Conservative;
  }
  return PassLoweringMode::Tbdr;
}

inline PassLoweringMode resolvePassLoweringModeFromEnv() noexcept {
  static const PassLoweringMode mode = [] {
    const auto env = util::getenvOptionalString("DXMT9_PASS_LOWERING");
    return resolvePassLoweringMode(env ? env->c_str() : nullptr);
  }();
  return mode;
}

struct PassLoweringStats {
  std::uint64_t openedPasses = 0;
  std::uint64_t discardedColorStores = 0;
  std::uint64_t discardedDepthStores = 0;
  std::uint64_t discardedStencilStores = 0;
  std::uint64_t hoistedShadowPasses = 0;
  std::uint64_t coalescedSplitPasses = 0;
  std::uint64_t fusedSubpasses = 0;
  std::uint64_t elidedSubpassStores = 0;
  std::uint64_t subpassBlockedUmaConstIslands = 0;
  std::uint64_t fullscreenOverwriteDontCareLoads = 0;
  std::uint64_t strippedColorAttachments = 0;
  std::uint64_t unwrittenStencilElided = 0;
  std::uint64_t deadDrawsSkipped = 0;
  std::uint64_t deadClearPassesCulled = 0;
  std::uint64_t memorylessSurfacesCreated = 0;
  std::uint64_t conservativeChunks = 0;
  std::uint64_t tbdrChunks = 0;
};

struct DirectEncodeChunkOptions {
  MidChunkCommitPolicy midChunkPolicy = MidChunkCommitPolicy::Off;
  std::uint32_t midChunkCap = 0;
  // R-BACK-45.13: caller caches observer gates once at chunk entry. No runtime
  // polling or diagnostic payload construction per draw when off.
  bool countersEnabled = false;
  bool deferEndOfChunkClose = false;
  PassLoweringMode passLoweringMode = PassLoweringMode::Tbdr;
  std::span<const ChunkLookaheadView> lookaheadChunks{};
  bool traceLowering = false;
  std::uint64_t traceOpIdBase = 1u;
  bool fusionDiagnosticsEnabled = true;
};

// Chunk-level outcome, never a per-draw observer token. Success means the tail
// was submitted, not that GPU completion or resource retirement has occurred.
struct DirectEncodeChunkResult {
  bool succeeded = false;
  bool terminalFailure = false;
  bool prefixDrained = false;
  std::uint32_t committedSubCbs = 0;
  std::uint32_t encodedDraws = 0;
  std::uint32_t openedPasses = 0;
  std::uint32_t pendingClearsFused = 0;
  std::uint32_t pendingClearsFlushed = 0;
  std::uint32_t rawHazardSplits = 0;
  std::uint32_t inPassQueryIssues = 0;
  std::uint32_t inPassClears = 0;
  std::uint32_t discardedColorStores = 0;
  std::uint32_t discardedDepthStores = 0;
  std::uint32_t discardedStencilStores = 0;
  std::uint32_t hoistedShadowPasses = 0;
  std::uint32_t coalescedSplitPasses = 0;
  std::uint32_t fusedSubpasses = 0;
  std::uint32_t elidedSubpassStores = 0;
  std::uint32_t subpassBlockedUmaConstIslands = 0;
  std::uint32_t fullscreenOverwriteDontCareLoads = 0;
  std::uint32_t strippedColorAttachments = 0;
  std::uint32_t unwrittenStencilElided = 0;
  std::uint32_t deadDrawsSkipped = 0;
  std::uint32_t deadClearPassesCulled = 0;
};

using SubpassFusionDiagReason = perf::SubpassFusionDiagBucket;

struct SubpassFeedSummary {
  bool feedsRt = false;
  bool fedRejectPsCoord = false;
  bool fedRejectVs = false;
};

inline SubpassFeedSummary summarizeSubpassFeed(const ChunkPassDag::DagEvent& producer,
                                               const ChunkPassDag::DagEvent& consumer) noexcept {
  SubpassFeedSummary out{};
  for (std::size_t s = 0u; s < producer.rtOwningTex.size(); ++s) {
    const auto own = producer.rtOwningTex[s];
    if (own == 0u) continue;
    if ((producer.colorWrittenMask & (1u << s)) == 0u && (producer.pendingClearAspects & 1u) == 0u)
      continue;
    for (std::size_t k = 0u; k < consumer.sampledTexCount && k < consumer.sampledTexIds.size();
         ++k) {
      if (consumer.sampledTexIds[k] != own) continue;
      out.feedsRt = true;
      const std::uint32_t bit = 1u << k;
      if ((consumer.sampledTexRejectPsCoordMask & bit) != 0u) out.fedRejectPsCoord = true;
      if ((consumer.sampledTexRejectVsMask & bit) != 0u) out.fedRejectVs = true;
    }
  }
  return out;
}

inline bool subpassFeedsTexture(const ChunkPassDag::DagEvent& producer,
                                const ChunkPassDag::DagEvent& consumer) noexcept {
  return summarizeSubpassFeed(producer, consumer).feedsRt;
}

inline bool boundedSubpassSegment(const ChunkPassDag::DagEvent& ev,
                                  std::uint32_t recordCount) noexcept {
  // A pass carried from the previous chunk has no local segment start.
  return ev.firstDrawRecordIndex != ChunkPassDag::kInvalidIndex &&
         ev.firstSegmentRecordIndex != ChunkPassDag::kInvalidIndex &&
         ev.endSegmentRecordIndex > ev.firstSegmentRecordIndex &&
         ev.endSegmentRecordIndex <= recordCount;
}

// Classify each raw edge once, before hoisting or speculative replay. Ready
// means both local segments can enter the scanner. Tile access requires the
// later per-draw proof, which operates on a different (possibly reordered) set.
inline SubpassFusionDiagReason subpassPairGate(const ChunkPassDag::DagEvent& a,
                                               const ChunkPassDag::DagEvent& b,
                                               std::uint32_t recordCount, bool scanChunk,
                                               bool upload, bool hasUmaConstRing = false,
                                               bool gapContiguous = false) noexcept {
  using Reason = SubpassFusionDiagReason;
  const bool boundedContiguous =
      boundedSubpassSegment(a, recordCount) && boundedSubpassSegment(b, recordCount) &&
      (a.endSegmentRecordIndex == b.firstSegmentRecordIndex || gapContiguous);
  switch (generated::tbdrSubpassPairGateOrd(
      scanChunk, a.splitByPerN || b.splitByPerN,
      a.hitQuery || b.hitQuery || a.hasInPassClear || b.hasInPassClear,
      a.hasSharedUp || b.hasSharedUp, hasUmaConstRing, boundedContiguous, upload)) {
    case 0u:
      return Reason::PairBlockedChunk;
    case 1u:
      return Reason::PairBlockedQuery;
    case 2u:
      return Reason::PairBlockedSharedUp;
    case 3u:
      return Reason::PairBlockedSegment;
    case 4u:
      return Reason::PairBlockedUpload;
    default:
      return Reason::PairReady;
  }
}

// Returns true if any pass event in the island references the shared UMA constant
// ring. UMA islands preserve in-order pass execution (no shadow-pass hoisting) so
// mid-chunk CB retirement watermarks stay strictly monotonic across splits.
inline bool islandHasUmaConstBank(std::span<const ChunkPassDag::DagEvent> island) noexcept {
  for (const auto& pass : island) {
    if (pass.hasUmaConstBank) return true;
  }
  return false;
}

// Returns true if any pass event in the island reads `D9C_COMMAND_CHUNK_SECTION_UMA_UP`
// slices from the shared UMA ring. Shared-UP islands require a live UMA ring and
// disable pass hoisting so ring cursor retirement stays strictly monotonic.
inline bool islandHasSharedUp(std::span<const ChunkPassDag::DagEvent> island) noexcept {
  for (const auto& pass : island) {
    if (pass.hasSharedUp) return true;
  }
  return false;
}

// Scratch replay has no query interpreter. UMA constant bank and shared `UMA_UP`
// descriptors are safe to replay read-only when a valid UMA constant ring is bound
// on state_ (with hoisting disabled for cursor monotonicity); without a ring binding,
// such islands decline cleanly onto the serial path.
inline SubpassFusionDiagReason subpassReplayBlocker(std::span<const ChunkPassDag::DagEvent> island,
                                                    bool hasUmaConstRing = false) noexcept {
  using Reason = SubpassFusionDiagReason;
  bool hasPrefixQuery = false;
  bool hasUma = false;
  bool hasSharedUp = false;
  for (const auto& pass : island) {
    if (pass.hasPrefixQuery) {
      hasPrefixQuery = true;
      break;
    }
    hasUma |= pass.hasUmaConstBank;
    hasSharedUp |= pass.hasSharedUp;
  }
  switch (generated::subpassReplayBlockerOrd(
      hasPrefixQuery, generated::tbdrIslandRequiresUmaRing(hasUma, hasSharedUp), hasUmaConstRing)) {
    case 1u:
      return Reason::PreflightQueryIslands;
    case 2u:
      return Reason::PreflightUmaConstIslands;
    default:
      return Reason::None;
  }
}

struct SubpassDrawFusionCheck {
  bool eligible = false;
  SubpassFusionDiagReason rejectReason = SubpassFusionDiagReason::None;
  std::array<std::uint8_t, kMaxTileReadsPerSubpass> tileInputSamplers{0xffu, 0xffu, 0xffu, 0xffu};
  std::array<std::uint64_t, kMaxTileReadsPerSubpass> tileInputOwningIds{};
  std::uint8_t tileInputCount = 0u;
};

enum class InPassQueryResult : std::uint8_t {
  NeedsPassClose = 0,
  Handled = 1,
  Failed = 2,
};

enum class InPassClearResult : std::uint8_t {
  Declined = 0,
  Handled = 1,
  Failed = 2,
};

struct DirectUpData {
  std::span<const std::byte> vertex{};
  std::span<const std::byte> index{};
  std::uint64_t sharedEnd = 0u;
  std::uint32_t vertexOffset = 0u;
  std::uint32_t indexOffset = 0u;
};

// Worker-only backend boundary shared by the real Metal sink and deterministic
// Fake-Metal recorders. All input references/spans are synchronous borrows;
// implementations must not retain them or release chunk handles/backing leases.
// False means encoding/submission failed: no legacy fallback or effect retry.
class DirectMetalBackendOps {
public:
  virtual ~DirectMetalBackendOps() = default;

  // T08: pass/clear/hazard adapter. Null pendingClear means ordinary loads;
  // uncleared aspects Load, and stores remain conservative. writesOut contains
  // at most five canonical owning texture identities, never surface/view IDs.
  virtual bool openRenderPass(const std::array<core::Handle, 4>& rts, core::Handle ds,
                              const PendingClearState* pendingClear,
                              ActivePassWriteTextures& writesOut,
                              std::uint8_t eagerDiscardAspects = 0u, bool deferDsStore = false) = 0;
  virtual bool openRenderPassWithHints(const std::array<core::Handle, 4>& rts, core::Handle ds,
                                       const PendingClearState* pendingClear,
                                       ActivePassWriteTextures& writesOut,
                                       const PassDagHints& hints, OpenedPassAttachments& attached) {
    attached = {static_cast<bool>(ds), static_cast<bool>(ds), hints.colorDiscardMask,
                hints.deferColorStoreMask};
    return openRenderPass(rts, ds, pendingClear, writesOut, hints.dsDiscardMask,
                          hints.deferDsStore);
  }
  virtual void closeRenderPass() = 0;
  virtual void closeRenderPassWithDiscard(std::uint8_t discardAspects,
                                          std::uint8_t colorDiscardMask,
                                          perf::EncoderSplitReason reason) {
    (void)reason;
    (void)discardAspects;
    (void)colorDiscardMask;
    closeRenderPass();
  }
  virtual bool emitImmediateClear(const D9CCommandChunkWireClear& clear,
                                  std::span<const D9CRect> clearRects,
                                  const std::array<core::Handle, 4>& rts, core::Handle ds,
                                  const D9CViewport& viewport, const D9CRect& scissor,
                                  bool scissorEnabled) = 0;
  virtual std::uint64_t resolveOwningTextureId(core::Handle surfaceOrTex) const = 0;
  virtual bool resolveSurfaceIsMsaa(core::Handle surface) const {
    (void)surface;
    return false;
  }
  virtual bool resolveSurfaceIsDiscardable(core::Handle surface) const {
    (void)surface;
    return false;
  }
  virtual std::uint8_t resolveSurfaceCrossFrameDiscardMask(core::Handle surface) const {
    return resolveSurfaceIsDiscardable(surface) ? static_cast<std::uint8_t>(2u | 4u) : 0u;
  }
  virtual std::uint64_t resolveSampledTextureOwningId(core::Handle tex) const {
    return resolveOwningTextureId(tex);
  }
  virtual std::uint8_t resolveSampledTextureAspect(core::Handle tex) const noexcept {
    (void)tex;
    return 0u;
  }
  virtual std::uint8_t resolveSurfaceSupportedAspectMask(core::Handle surface) const noexcept {
    (void)surface;
    return 1u;
  }
  virtual bool resolveDepthStencilCompatibleWithRenderTargets(
      const std::array<core::Handle, core::kMaxRenderTargets>& renderTargets,
      core::Handle depthStencil) const noexcept {
    (void)renderTargets;
    (void)depthStencil;
    return true;
  }
  virtual bool resolveSurfaceTraceState(core::Handle surface, std::uint64_t& owningId,
                                        std::uint8_t& undefMask, bool& isMemoryless,
                                        bool& isDepthStencil) const noexcept {
    (void)surface;
    owningId = 0u;
    undefMask = 0u;
    isMemoryless = false;
    isDepthStencil = false;
    return false;
  }
  virtual bool resolveSurfaceRectIsFull(core::Handle surface, bool hasRect,
                                        const D9CRect& r) const noexcept {
    (void)surface;
    (void)r;
    return !hasRect;
  }
  virtual bool resolveUpdateTextureHasDirtyRegions(
      core::Handle srcTex, core::Handle dstTex,
      const DirectUpdateTextureDirtySnapshot* dirtySnapshot = nullptr) const noexcept {
    (void)srcTex;
    (void)dstTex;
    (void)dirtySnapshot;
    return true;
  }
  virtual std::uint64_t resolveSurfaceSubresourceMask(core::Handle surface) const noexcept {
    (void)surface;
    return 0u;
  }
  virtual std::uint64_t resolveTextureSubresourceMask(core::Handle texture,
                                                      std::uint32_t subresource) const noexcept {
    (void)texture;
    (void)subresource;
    return 0u;
  }
  virtual bool resolveQueryIsOcclusion(core::Handle query) const noexcept {
    (void)query;
    return false;
  }
  virtual void noteActiveTraceOpId(std::uint64_t opId) noexcept { (void)opId; }
  virtual bool resolveSampledTextureIsWritable(core::Handle tex) const {
    (void)tex;
    return false;
  }
  // Bitmask of D3D9 texture slots (bits 0..15 fragment, 16..19 vertex)
  // sampled by the active shaders/FFP stages; fake sinks default conservatively.
  virtual std::uint32_t resolveSampledTextureMask(const DirectEncodeState& state) {
    return state.nonNullTextureMask;
  }
  virtual std::uint32_t resolveSampledTextureMaskForShaders(core::Handle vs, core::Handle ps,
                                                            std::uint32_t ffpStageMask) {
    (void)vs;
    (void)ps;
    (void)ffpStageMask;
    return 0xfffffu;
  }
  // O(1) read-only consumer shader whole-pass and per-slot pre-reject for
  // Subpass Fusion dry-run gating (0=eligible/unknown, 1=RejectPsCoord,
  // 2=RejectVsNotPassthrough).
  virtual FusionConsumerShaderPreInfo resolveShadersFusionConsumerPreInfo(
      core::Handle vs, core::Handle ps) const noexcept {
    (void)vs;
    (void)ps;
    return {};
  }
  virtual PendingClearEligibilityInput resolveAttachmentClearFacts(
      const std::array<core::Handle, 4>& rts, core::Handle ds, std::uint32_t clearFlags,
      const D9CViewport& viewport, const D9CRect& scissor, bool scissorEnabled) const = 0;
  virtual void prefetchLookaheadShaders(std::span<const std::byte> currentSlab,
                                        std::span<const DirectWireHandleRef> currentHandles,
                                        std::uint32_t currentRecordCount,
                                        const DirectEncodeState& currentState,
                                        std::span<const ChunkLookaheadView> lookaheadChunks) {
    (void)currentSlab;
    (void)currentHandles;
    (void)currentRecordCount;
    (void)currentState;
    (void)lookaheadChunks;
  }

  // T09: draw/constant/binding adapter. Apply state deltas before this call;
  // consume stateDirty | encoderDirty, clearing only successfully bound domains.
  // Versioned buffers use captured snapshots, never mutable current backings.
  virtual void applyInStreamBufferOverrides(std::span<const DirectBufferUploadOverride> overrides,
                                            DirectEncodeState& state) {
    (void)overrides;
    (void)state;
  }
  virtual bool encodeUmaTextureUploads(const DirectInStreamUpload& upload) {
    (void)upload;
    return true;
  }
  virtual bool resolveSharedUp(const D9CCommandChunkWireUmaUp&, DirectUpData&) const {
    return false;
  }
  virtual IndexedRepeatResult tryRepeatIndexed(const DirectEncodeState&,
                                               const D9CCommandChunkWireDrawHeader&) {
    return IndexedRepeatResult::Declined;
  }
  virtual bool flushDirtyBindingsAndDraw(DirectEncodeState& state, std::uint32_t recordType,
                                         const D9CCommandChunkWireDrawHeader& drawHeader,
                                         std::span<const DirectWireHandleRef> resolvedHandles,
                                         std::span<const DirectWireBufferSnapshot> bufferSnapshots,
                                         const DirectUpData& upData) = 0;

  // T10: non-draw adapters. Payload spans cover the entire record payload;
  // resolved handles retain the wire handle table's indexing. Surface ops are
  // STRETCH_RECT, COLOR_FILL, UPDATE_TEXTURE, UPDATE_SURFACE,
  // RESZ_DEPTH_RESOLVE, and GENERATE_MIPMAPS.
  virtual bool emitSurfaceOp(std::uint32_t recordType, std::span<const std::byte> payload,
                             std::span<const DirectWireHandleRef> resolvedHandles,
                             const DirectUpdateTextureDirtySnapshot* dirtySnapshot = nullptr) = 0;
  virtual bool emitQueryIssue(std::span<const std::byte> payload,
                              std::span<const DirectWireHandleRef> resolvedHandles,
                              std::uint64_t chunkSeqId) = 0;
  virtual bool supportsInPassQueries() const noexcept { return false; }
  virtual bool supportsInPassClear() const noexcept { return false; }
  virtual bool resolveClearRectsCoverAttachment(const std::array<core::Handle, 4>& rts,
                                                core::Handle ds, std::uint32_t clearFlags,
                                                const D9CViewport& viewport, const D9CRect& scissor,
                                                bool scissorEnabled,
                                                std::span<const D9CRect> clearRects) const {
    (void)rts;
    (void)ds;
    (void)clearFlags;
    (void)viewport;
    (void)scissor;
    (void)scissorEnabled;
    (void)clearRects;
    return false;
  }
  virtual InPassClearResult tryEmitInPassClear(DirectEncodeState& state,
                                               const D9CCommandChunkWireClear& clear,
                                               std::span<const D9CRect> clearRects,
                                               bool scissorEnabled) {
    (void)state;
    (void)clear;
    (void)clearRects;
    (void)scissorEnabled;
    return InPassClearResult::Declined;
  }
  virtual bool hasActiveOcclusionQuery() const noexcept { return false; }
  virtual bool supportsDeadClearElision() const noexcept { return false; }
  virtual bool preservesMetal4TablesOnPassOpen() const noexcept { return false; }
  virtual bool supportsSubpassFusion() const noexcept { return false; }
  virtual void noteSubpassFusionDiag(SubpassFusionDiagReason reason,
                                     std::uint64_t delta = 1u) noexcept {
    (void)reason;
    (void)delta;
  }
  virtual bool resolveSubpassSurfaceMeta(core::Handle surface, SubpassSurfaceMeta& out) const {
    (void)surface;
    (void)out;
    return false;
  }
  virtual SubpassDrawFusionCheck inspectSubpassDrawFusion(
      const DirectEncodeState& state, std::uint32_t recordType,
      const D9CCommandChunkWireDrawHeader& drawHeader,
      std::span<const DirectWireHandleRef> resolvedHandles,
      std::span<const DirectWireBufferSnapshot> bufferSnapshots,
      std::span<const std::byte> upVertexBytes, std::span<const std::byte> upIndexBytes,
      std::span<const std::uint64_t> earlierWrittenOwningIds, std::uint32_t rtWidth,
      std::uint32_t rtHeight, std::span<const DirectInStreamUpload> pendingUploads = {}) {
    (void)state;
    (void)recordType;
    (void)drawHeader;
    (void)resolvedHandles;
    (void)bufferSnapshots;
    (void)upVertexBytes;
    (void)upIndexBytes;
    (void)earlierWrittenOwningIds;
    (void)rtWidth;
    (void)rtHeight;
    (void)pendingUploads;
    return {};
  }
  // Returns bitmask (bits 0..3 -> RT0..RT3) of bound color render targets that are
  // mathematically proven to be 100% overwritten without prior-content reads by this
  // pass-opening draw (enabling MTLLoadActionDontCare).
  virtual std::uint8_t computeFullscreenOpaqueOverwriteMask(
      const DirectEncodeState& state, std::uint32_t recordType,
      const D9CCommandChunkWireDrawHeader& drawHeader,
      std::span<const DirectWireBufferSnapshot> bufferSnapshots,
      std::span<const std::byte> upVertexBytes, std::span<const std::byte> upIndexBytes,
      const PendingClearState* pendingClear,
      std::span<const DirectInStreamUpload> pendingUploads = {}) {
    (void)state;
    (void)recordType;
    (void)drawHeader;
    (void)bufferSnapshots;
    (void)upVertexBytes;
    (void)upIndexBytes;
    (void)pendingClear;
    (void)pendingUploads;
    return 0u;
  }
  virtual std::uint8_t computeFullscreenOpaqueOverwriteMaskWithWitness(
      const DirectEncodeState& state, std::uint32_t recordType,
      const D9CCommandChunkWireDrawHeader& drawHeader,
      std::span<const DirectWireBufferSnapshot> bufferSnapshots,
      std::span<const std::byte> upVertexBytes, std::span<const std::byte> upIndexBytes,
      const PendingClearState* pendingClear, TbdrFullscreenWitness* outWitness,
      std::span<const DirectInStreamUpload> pendingUploads = {}) {
    (void)outWitness;
    return computeFullscreenOpaqueOverwriteMask(state, recordType, drawHeader, bufferSnapshots,
                                                upVertexBytes, upIndexBytes, pendingClear,
                                                pendingUploads);
  }
  virtual bool openFusedSubpassRenderPass(
      const MultiSubpassFusionPlan& plan,
      const std::array<std::optional<PendingClearState>, kMaxFusedSubpasses>& stageClears,
      core::Handle sharedDs, const PassDagHints& mergedHints, ActivePassWriteTextures& writesOut,
      bool& outStencilAttached, bool* outDepthAttached = nullptr) {
    (void)plan;
    (void)stageClears;
    (void)sharedDs;
    (void)mergedHints;
    (void)writesOut;
    outStencilAttached = false;
    if (outDepthAttached) *outDepthAttached = false;
    return false;
  }
  virtual bool advanceFusedSubpass(
      std::uint8_t subpassIndex, const MultiSubpassFusionPlan& plan,
      const std::array<core::Handle, 4>& logicalRts,
      const std::array<std::uint8_t, kMaxTileReadsPerSubpass>& tileInputSamplers) {
    (void)subpassIndex;
    (void)plan;
    (void)logicalRts;
    (void)tileInputSamplers;
    return false;
  }
  virtual InPassQueryResult tryEmitInPassQueryIssue(
      std::span<const std::byte> payload, std::span<const DirectWireHandleRef> resolvedHandles,
      std::uint64_t chunkSeqId) {
    (void)payload;
    (void)resolvedHandles;
    (void)chunkSeqId;
    return InPassQueryResult::NeedsPassClose;
  }
  virtual bool emitReadback(std::span<const std::byte> payload,
                            std::span<const DirectWireHandleRef> resolvedHandles) = 0;
  virtual bool emitPresentTail(std::span<const std::byte> payload,
                               std::span<const DirectWireHandleRef> resolvedHandles,
                               std::uint64_t chunkSeqId, std::uint64_t presentOrdinal) = 0;
  virtual void notifyPresentDiscard(core::Handle autoDepthStencil, bool discardBackbuffer,
                                    bool discardDepthStencil) {
    (void)autoDepthStencil;
    (void)discardBackbuffer;
    (void)discardDepthStencil;
  }

  // T11: sub-CB lifecycle. Only isTail may publish successful sequence/Present
  // completion; prefix commits carry no completion waterline/frame-token effect.
  virtual bool commitSubCommandBuffer(bool isTail, std::uint64_t chunkSeqId, bool hasPresent,
                                      std::uint64_t presentOrdinal) = 0;
  // True only after a same-queue fence drains committed work (including earlier
  // chunks). Failure does not authorize lease release or successful completion.
  virtual bool drainCommittedPrefixFence() = 0;
};

// R-BACK-43.4: worker-owned, one persistent state machine per device. The queue
// binds state() to its Encode thread before use. Reset requires FIFO/GPU
// quiescence; it is not a render-pass close or a completion-retirement operation.
class DirectMetalEncoder {
public:
  DirectEncodeChunkResult encodeWireChunk(ValidatedWireChunk& chunk, DirectMetalBackendOps& ops,
                                          const DirectEncodeChunkOptions& options);

  bool finishDeferredPass(DirectMetalBackendOps& ops, const DirectDeferredCloseRequest& request,
                          bool* outOpenedPass = nullptr,
                          DirectDeferredCloseStats* outStats = nullptr);
  bool finishDeferredPass(DirectMetalBackendOps& ops, bool* outOpenedPass = nullptr);
  void noteExternalRenderPassClosed() noexcept;

  DirectEncodeState& state() noexcept { return state_; }
  const DirectEncodeState& state() const noexcept { return state_; }
  void resetState() noexcept { state_.reset(); }

private:
  struct ChunkSession;
  friend struct ChunkSession;
  DirectEncodeState state_;
  ChunkPassDag passDag_{};
  // Reusable scratch states for pass-reorder / subpass-fusion dry-run replay
  // and per-island draw inspection (avoids per-chunk/per-island ~45 KiB stack
  // or heap DirectEncodeState instantiation).
  std::unique_ptr<DirectEncodeState> dryRunScratchState_{};
  std::unique_ptr<DirectEncodeState> inspectScratchState_{std::make_unique<DirectEncodeState>()};
  std::vector<std::unique_ptr<DirectEncodeState>> passEntryStatePool_{};
};

// Real implementation split: MetalDirectBackendOps' pass/clear/hazard methods
// live in dxmt9_direct_metal_pass.mm (T08), draw/constant/binding methods in
// dxmt9_direct_metal_draw.mm (T09), and non-draw methods in
// dxmt9_direct_metal_ops.mm (T10). Its private Metal-bearing declaration stays
// outside this header. dxmt9_direct_metal_encoder.mm (T11) owns the single-pass
// decoder, sub-CB lifecycle methods, and this factory. Fake sinks need no factory
// or Metal linkage. Queue lifetime must exceed that of the returned sink.
std::unique_ptr<DirectMetalBackendOps> createMetalDirectBackendOps(dxmt9::CommandQueue& queue);

}  // namespace dxmt9::direct_wire
