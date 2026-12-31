#pragma once

// Unix-only Metal contract shared by the direct pass/draw/ops/decoder TUs.
// Never import this header into the pointer-free wire or PE boundary.
#include "metal/tbdr/dxmt9_cross_validator_client.hpp"
#include "metal/tbdr/dxmt9_direct_metal_encoder.hpp"
#include "metal/tbdr/dxmt9_tbdr_lowering_trace.hpp"
#include "metal/tbdr/dxmt9_tbdr_validator_client.hpp"
#include "metal/state/dxmt9_flat_encode_cache.hpp"
#include "metal/tbdr/dxmt9_tbdr_ps_coord_proof.hpp"
#include "metal/abi/dxmt9_direct_wire_query_adapter.hpp"
#include "metal/tbdr/dxmt9_tbdr_barrier_tracker.hpp"
#include "metal/state/dxmt9_direct_binding_shadow.hpp"
#include "metal/abi/dxmt9_bump_ring_policy.hpp"
#include "metal/state/dxmt9_direct_pso_memo.hpp"
#include "shader/abi/dxmt9_vs_const_banks.hpp"
#include "metal/hal/dxmt9_command_queue.hpp"
#include "metal_base/dxmt9_format_convert.hpp"
#include "metal_base/dxmt9_objc_handle.hpp"
#include "metal/abi/dxmt9_direct_wire_draw_adapter.hpp"
#include "shader/service/dxmt9_draw_shader.hpp"
#include "shader/abi/dxmt9_draw_state.hpp"
#include "shader/msl/dxmt9_shader_sources.hpp"
#include "shader/abi/dxmt9_vertex_descriptor.hpp"
#include "tracing/dxmt9_trace_gpu.hpp"
#include "config/config.hpp"
#include "perf/dxmt9_perf_counters.hpp"
#include "perf/dxmt9_present_work.hpp"

#include <array>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <tuple>
#include <utility>
#include <vector>

namespace dxmt9::direct_wire {

inline constexpr bool inPassOcclusionEnabled() noexcept {
  return true;
}

class MetalDirectBackendOps final : public DirectMetalBackendOps {
public:
  struct RingSpan {
    std::size_t begin = 0;
    std::size_t end = 0;
    std::uint64_t seqId = 0;
  };
  struct RetiredRingBuffer {
    metal_base::MtlBufferHandle buffer{};
    std::byte* contents = nullptr;
    std::uint64_t gpuAddress = 0;
    std::size_t capacity = 0;
    std::uint64_t seqId = 0;
    std::uint64_t orphanId = 0;
  };
  struct PooledRingBuffer {
    metal_base::MtlBufferHandle buffer{};
    std::byte* contents = nullptr;
    std::uint64_t gpuAddress = 0;
    std::size_t capacity = 0;
    std::uint64_t retiredSeq = 0;
  };
  struct DirectMetal4ImpCache {
    void* lastEnc = nullptr;
    void* encCls = nullptr;
    void* selSetPso = nullptr;
    void* selSetDss = nullptr;
    void* selSetStencilRef = nullptr;
    void* selSetCull = nullptr;
    void* selSetViewport = nullptr;
    void* selSetScissor = nullptr;
    void* selDrawIndexed = nullptr;
    void* selDrawPrim = nullptr;
    void* impSetPso = nullptr;
    void* impSetDss = nullptr;
    void* impSetStencilRef = nullptr;
    void* impSetCull = nullptr;
    void* impSetViewport = nullptr;
    void* impSetScissor = nullptr;
    void* impDrawIndexed = nullptr;
    void* impDrawPrim = nullptr;
    void* lastTbl = nullptr;
    void* tblCls = nullptr;
    void* selSetAddr = nullptr;
    void* selSetAddrStride = nullptr;
    void* selSetTex = nullptr;
    void* selSetSamp = nullptr;
    void* impSetAddr = nullptr;
    void* impSetAddrStride = nullptr;
    void* impSetTex = nullptr;
    void* impSetSamp = nullptr;
  };
  struct SharedBumpRingState {
    const char* label = "direct_wire_const_ring";
    std::size_t initialCapacity = 2u * 1024u * 1024u;
    std::size_t maxSegmentCapacity = kDefaultConstRingMaxSegmentBytes;
    metal_base::MtlBufferHandle buffer{};
    std::byte* contents = nullptr;
    std::uint64_t gpuAddress = 0;
    std::size_t capacity = 0;
    std::size_t cursor = 0;
    std::size_t safeEnd = 0;
    std::size_t cbStart = 0;
    bool cbHasSpan = false;
    static constexpr std::size_t kMaxReusedSpans = kMaxReusedBumpRingSpans;
    std::array<RingSpan, kMaxReusedSpans> cbReusedSpans{};
    std::uint32_t cbReusedSpanCount = 0u;
    std::uint64_t wrapEpoch = 1u;
    std::uint64_t lastCommittedSeq = 0;
    std::uint64_t lastCommittedOrphanId = 0;
    std::vector<RingSpan> currentCbSpans{};
    std::deque<RingSpan> inFlight{};
    std::deque<RingSpan> orphanInFlight{};
    std::vector<PooledRingBuffer> currentCbRetired{};
    std::deque<RetiredRingBuffer> retired{};
    std::vector<PooledRingBuffer> freePool{};

    // Track up to 8 disjoint reused intervals (merging nearby intervals within
    // 64 KiB) instead of collapsing all reused slices into one whole-ring
    // bounding box that pins the entire 8 MiB constRing_ in-flight.
    void noteReusedSlice(std::size_t off, std::size_t bytes) noexcept {
      noteReusedBumpRingSpan<RingSpan>(cbReusedSpans, cbReusedSpanCount, capacity, off, bytes);
    }
  };

  explicit MetalDirectBackendOps(CommandQueue& queue)
      : queue_(queue), presentWork_(perf::currentPresentWork()) {
    localPsoCache_.reserve(256u);
    localSamplerCache_.reserve(64u);
    localDepthStencilCache_.reserve(64u);
    shaderUsageCache_.reserve(256u);
    visibilityPool_->residencySet = &queue_.residencySet();
    cbHazardTracker_.setFencePoolEnabled(true);
  }
  ~MetalDirectBackendOps() override;
  void publishDrawCounters() {
    if (countersEnabled_ && activeEncodeState_) {
      drawCounters_.flatShadowBytes += std::exchange(activeEncodeState_->flatShadowBytes, 0u);
      drawCounters_.bankShadowBytes += std::exchange(activeEncodeState_->bankShadowBytes, 0u);
    }
    if (presentWork_) {
      presentWork_->flatUploadBytes += drawCounters_.flatUploadBytes;
      presentWork_->flatShadowBytes += drawCounters_.flatShadowBytes;
    }
    perf::publishDrawCounters(drawCounters_);
  }
  std::uint32_t takeDeferredUnwrittenStencilElided() noexcept {
    return std::exchange(deferredUnwrittenStencilElided_, 0u);
  }
  void beginChunk(std::uint64_t seq, bool counters,
                  PassLoweringMode passLoweringMode = PassLoweringMode::Tbdr);
  void setDeferTailCommit(bool defer) noexcept { deferTailCommit_ = defer; }
  bool hasOpenRenderPass() const noexcept { return renderPassOpen_; }
  bool flushDeferredTail(std::uint64_t seq);
  bool takePendingZeroWorkElision(std::uint64_t& outSeq, std::uint64_t& outDepSeq) noexcept {
    if (pendingZeroWorkElideSeq_ == 0u) return false;
    outSeq = pendingZeroWorkElideSeq_;
    outDepSeq = pendingZeroWorkElideDepSeq_;
    pendingZeroWorkElideSeq_ = 0u;
    pendingZeroWorkElideDepSeq_ = 0u;
    return true;
  }
  bool commitOrphanActiveCommandBuffer();
  bool hasDeferredTail() const noexcept { return deferredTailSeq_ != 0; }
  bool hasActiveCommandBuffer() const noexcept { return activeMetal4_.valid(); }
  bool encodeInlineTextureUpload(core::TextureHandle handle, std::uint32_t level,
                                 std::uint32_t width, std::uint32_t height, std::uint32_t depth,
                                 std::uint32_t pitch, std::uint32_t slicePitch,
                                 std::span<const std::uint8_t> bytes);
  bool encodeInlineBufferPatch(core::Handle buffer, std::uint64_t dstMetalHandle,
                               std::uint64_t dstSubOffset, std::uint64_t dstOffset,
                               std::span<const resources::ManagedPatchSlice> slices,
                               std::span<const std::uint8_t> bytes,
                               std::shared_ptr<void>& completionToken);

  bool openRenderPass(const std::array<core::Handle, 4>& rts, core::Handle ds,
                      const PendingClearState* pendingClear, ActivePassWriteTextures& writesOut,
                      std::uint8_t eagerDiscardAspects = 0u, bool deferDsStore = false) override;
  bool openRenderPassWithHints(const std::array<core::Handle, 4>& rts, core::Handle ds,
                               const PendingClearState* pendingClear,
                               ActivePassWriteTextures& writesOut, const PassDagHints& hints,
                               OpenedPassAttachments& attached) override;
  void closeRenderPass() override;
  void closeRenderPassWithDiscard(std::uint8_t discardAspects, std::uint8_t colorDiscardMask,
                                  perf::EncoderSplitReason reason) override;
  bool emitImmediateClear(const D9CCommandChunkWireClear& clear,
                          std::span<const D9CRect> clearRects,
                          const std::array<core::Handle, 4>& rts, core::Handle ds,
                          const D9CViewport& viewport, const D9CRect& scissor,
                          bool scissorEnabled) override;
  std::uint64_t resolveOwningTextureId(core::Handle surfaceOrTex) const override;
  std::uint64_t resolveSubresourceMask(core::Handle surfaceOrTex) const;
  bool resolveSurfaceIsMsaa(core::Handle surface) const override;
  bool resolveSurfaceIsDiscardable(core::Handle surface) const override;
  std::uint8_t resolveSurfaceCrossFrameDiscardMask(core::Handle surface) const override;
  std::uint64_t resolveSampledTextureOwningId(core::Handle tex) const noexcept override;
  std::uint8_t resolveSampledTextureAspect(core::Handle tex) const noexcept override;
  std::uint8_t resolveSurfaceSupportedAspectMask(core::Handle surface) const noexcept override;
  bool resolveDepthStencilCompatibleWithRenderTargets(
      const std::array<core::Handle, core::kMaxRenderTargets>& renderTargets,
      core::Handle depthStencil) const noexcept override;
  bool resolveSurfaceTraceState(core::Handle surface, std::uint64_t& owningId,
                                std::uint8_t& undefMask, bool& isMemoryless,
                                bool& isDepthStencil) const noexcept override;
  bool resolveSurfaceRectIsFull(core::Handle surface, bool hasRect,
                                const D9CRect& r) const noexcept override;
  bool resolveUpdateTextureHasDirtyRegions(
      core::Handle srcTex, core::Handle dstTex,
      const DirectUpdateTextureDirtySnapshot* dirtySnapshot = nullptr) const noexcept override;
  std::uint64_t resolveSurfaceSubresourceMask(core::Handle surface) const noexcept override;
  std::uint64_t resolveTextureSubresourceMask(core::Handle texture,
                                              std::uint32_t subresource) const noexcept override;
  bool resolveQueryIsOcclusion(core::Handle query) const noexcept override;
  void noteActiveTraceOpId(std::uint64_t opId) noexcept override { activeTraceOpId_ = opId; }
  void setLoweringTrace(TbdrLoweringTrace* trace) noexcept { loweringTrace_ = trace; }
  void setCrossCertifyCapture(RuntimeCrossCertifyCapture* capture) noexcept {
    crossCertifyCapture_ = capture;
    if (!capture) {
      lastBoundCrossShaderCtxValid_ = false;
      crossMemoCtxByPso_.clear();
    }
  }
  void noteNonWritableTextureWritten(std::uint64_t owningTexId) noexcept;
  bool resolveSampledTextureIsWritable(core::Handle tex) const override;
  std::uint32_t resolveSampledTextureMask(const DirectEncodeState& state) override;
  std::uint32_t resolveSampledTextureMaskForShaders(core::Handle vs, core::Handle ps,
                                                    std::uint32_t ffpStageMask) override;
  FusionConsumerShaderPreInfo resolveShadersFusionConsumerPreInfo(
      core::Handle vs, core::Handle ps) const noexcept override;
  PendingClearEligibilityInput resolveAttachmentClearFacts(
      const std::array<core::Handle, 4>& rts, core::Handle ds, std::uint32_t clearFlags,
      const D9CViewport& viewport, const D9CRect& scissor, bool scissorEnabled) const override;
  void prefetchLookaheadShaders(std::span<const std::byte> currentSlab,
                                std::span<const DirectWireHandleRef> currentHandles,
                                std::uint32_t currentRecordCount,
                                const DirectEncodeState& currentState,
                                std::span<const ChunkLookaheadView> lookaheadChunks) override;
  void applyInStreamBufferOverrides(std::span<const DirectBufferUploadOverride> overrides,
                                    DirectEncodeState& state) override;
  bool encodeUmaTextureUploads(const DirectInStreamUpload& upload) override;
  bool resolveSharedUp(const D9CCommandChunkWireUmaUp& slice, DirectUpData& data) const override;
  IndexedRepeatResult tryRepeatIndexed(const DirectEncodeState& state,
                                       const D9CCommandChunkWireDrawHeader& draw) override;
  bool flushDirtyBindingsAndDraw(DirectEncodeState& state, std::uint32_t recordType,
                                 const D9CCommandChunkWireDrawHeader& drawHeader,
                                 std::span<const DirectWireHandleRef> resolvedHandles,
                                 std::span<const DirectWireBufferSnapshot> bufferSnapshots,
                                 const DirectUpData& upData) override;
  bool emitSurfaceOp(std::uint32_t recordType, std::span<const std::byte> payload,
                     std::span<const DirectWireHandleRef> resolvedHandles,
                     const DirectUpdateTextureDirtySnapshot* dirtySnapshot = nullptr) override;
  bool emitQueryIssue(std::span<const std::byte> payload,
                      std::span<const DirectWireHandleRef> resolvedHandles,
                      std::uint64_t chunkSeqId) override;
  bool supportsInPassQueries() const noexcept override { return true; }
  bool supportsInPassClear() const noexcept override {
    return passLoweringMode_ == PassLoweringMode::Tbdr;
  }
  bool resolveClearRectsCoverAttachment(const std::array<core::Handle, 4>& rts, core::Handle ds,
                                        std::uint32_t clearFlags, const D9CViewport& viewport,
                                        const D9CRect& scissor, bool scissorEnabled,
                                        std::span<const D9CRect> clearRects) const override;
  InPassClearResult tryEmitInPassClear(DirectEncodeState& state,
                                       const D9CCommandChunkWireClear& clear,
                                       std::span<const D9CRect> clearRects,
                                       bool scissorEnabled) override;
  bool hasActiveOcclusionQuery() const noexcept override {
    return queue_.hasActiveOcclusionScope();
  }
  bool supportsDeadClearElision() const noexcept override {
    return passLoweringMode_ == PassLoweringMode::Tbdr;
  }
  bool preservesMetal4TablesOnPassOpen() const noexcept override { return true; }
  bool supportsSubpassFusion() const noexcept override {
    return passLoweringMode_ == PassLoweringMode::Tbdr;
  }
  void bindEncodeState(DirectEncodeState* state) noexcept {
    activeEncodeState_ = state;
    syncSharedConstRingBinding();
  }
  void syncSharedConstRingBinding() noexcept;
  void noteSubpassFusionDiag(SubpassFusionDiagReason reason,
                             std::uint64_t delta = 1u) noexcept override;
  void onCertifiedPassSchedule(std::span<const ChunkPassDag::DagEvent> events,
                               const CertifiedPassSchedule& schedule) override;
  bool resolveSubpassSurfaceMeta(core::Handle surface, SubpassSurfaceMeta& out) const override;
  SubpassDrawFusionCheck inspectSubpassDrawFusion(
      const DirectEncodeState& state, std::uint32_t recordType,
      const D9CCommandChunkWireDrawHeader& drawHeader,
      std::span<const DirectWireHandleRef> resolvedHandles,
      std::span<const DirectWireBufferSnapshot> bufferSnapshots,
      std::span<const std::byte> upVertexBytes, std::span<const std::byte> upIndexBytes,
      std::span<const std::uint64_t> earlierWrittenOwningIds, std::uint32_t rtWidth,
      std::uint32_t rtHeight, std::span<const DirectInStreamUpload> pendingUploads = {}) override;
  std::uint8_t computeFullscreenOpaqueOverwriteMask(
      const DirectEncodeState& state, std::uint32_t recordType,
      const D9CCommandChunkWireDrawHeader& drawHeader,
      std::span<const DirectWireBufferSnapshot> bufferSnapshots,
      std::span<const std::byte> upVertexBytes, std::span<const std::byte> upIndexBytes,
      const PendingClearState* pendingClear,
      std::span<const DirectInStreamUpload> pendingUploads = {}) override;
  std::uint8_t computeFullscreenOpaqueOverwriteMaskWithWitness(
      const DirectEncodeState& state, std::uint32_t recordType,
      const D9CCommandChunkWireDrawHeader& drawHeader,
      std::span<const DirectWireBufferSnapshot> bufferSnapshots,
      std::span<const std::byte> upVertexBytes, std::span<const std::byte> upIndexBytes,
      const PendingClearState* pendingClear, TbdrFullscreenWitness* outWitness,
      std::span<const DirectInStreamUpload> pendingUploads = {}) override;
  bool openFusedSubpassRenderPass(
      const MultiSubpassFusionPlan& plan,
      const std::array<std::optional<PendingClearState>, kMaxFusedSubpasses>& stageClears,
      core::Handle sharedDs, const PassDagHints& mergedHints, ActivePassWriteTextures& writesOut,
      bool& outStencilAttached, bool* outDepthAttached = nullptr) override;
  bool advanceFusedSubpass(
      std::uint8_t subpassIndex, const MultiSubpassFusionPlan& plan,
      const std::array<core::Handle, 4>& logicalRts,
      const std::array<std::uint8_t, kMaxTileReadsPerSubpass>& tileInputSamplers) override;
  InPassQueryResult tryEmitInPassQueryIssue(std::span<const std::byte> payload,
                                            std::span<const DirectWireHandleRef> resolvedHandles,
                                            std::uint64_t chunkSeqId) override;
  bool emitReadback(std::span<const std::byte> payload,
                    std::span<const DirectWireHandleRef> resolvedHandles) override;
  bool emitPresentTail(std::span<const std::byte> payload,
                       std::span<const DirectWireHandleRef> resolvedHandles,
                       std::uint64_t chunkSeqId, std::uint64_t presentOrdinal) override;
  void notifyPresentDiscard(core::Handle autoDepthStencil, bool discardBackbuffer,
                            bool discardDepthStencil) override;
  bool commitSubCommandBuffer(bool isTail, std::uint64_t chunkSeqId, bool hasPresent,
                              std::uint64_t presentOrdinal) override;
  bool drainCommittedPrefixFence() override;

  metal_base::PixelFormat activeColorFormat(std::size_t i) const noexcept {
    return i < activeColorFormats_.size() ? activeColorFormats_[i]
                                          : metal_base::PixelFormat::Invalid;
  }
  metal_base::PixelFormat activeDepthFormat() const noexcept { return activeDepthFormat_; }
  metal_base::PixelFormat activeStencilFormat() const noexcept { return activeStencilFormat_; }
  std::uint32_t activeSampleCount() const noexcept { return activeSampleCount_; }
  std::uint32_t activeWidth() const noexcept { return activeWidth_; }
  std::uint32_t activeHeight() const noexcept { return activeHeight_; }

private:
  // T11 owns allocation, initializer waits, submission, and failure drain.
  bool ensureActiveCommandBuffer();
  bool ensureCbVisibilityBuffer();
  struct PassVisibility;
  bool preparePassVisibility(bool mayStartQuery, PassVisibility& visibility);
  void activatePassVisibility(PassVisibility&& visibility) noexcept;

  struct CachedShaderUsage {
    core::ShaderConstantUsageBounds constants{};
    std::array<std::uint64_t, 4> usedFloatMask{};
    std::uint32_t samplerMask = 0;
    bool readsFfpPs = false;
    bool allowsFfpFog = true;
    bool psWritesDepth = false;
    bool psUsesDiscard = false;
    std::uint8_t psWrittenColorMask = 0u;
    bool hasPsLiveness = false;
    std::uint16_t usedDirectBankMask = 0u;
    shaders::VSOutLayout psLivenessNoFog{};
    shaders::VSOutLayout psLivenessWithFog{};
    shaders::ProgrammableVertexDclSemantics vertexInputs{};
    // TBDR Subpass Fusion static proof metadata (cached once per shader):
    // For PS: `psTileCoordProofs[s]` proves whether EVERY sample on fragment
    // sampler `s` evaluates at a deterministic 2D affine function of `TEXCOORD[k].xy`,
    // packed `TEXCOORD[k].zw`, or `VPOS.xy` (via `texld`/`texldl`/`texldd`/`texldp`).
    std::array<PsSamplerTileCoordProof, 16> psTileCoordProofs{};
    // For VS: true iff `oPos` is a direct unmodified `MOV` of input `POSITION`
    // with no control flow or vertex texture sampling.
    bool vsIsDirectNdcPassThrough = false;
    VsPosTransform vsPosTransform{};
    // For VS: maps output `TEXCOORD[t]` -> input `TEXCOORD[k]` when copied by
    // direct unmodified `MOV`, else `-1`.
    std::array<std::int8_t, 8> vsPassthroughTexcoord{-1, -1, -1, -1, -1, -1, -1, -1};
    std::uint8_t vsPassthroughTexcoordZWMask = 0u;
  };
  const CachedShaderUsage& resolveShaderUsage(const core::ShaderRef& ref, bool vertex);
  core::ShaderConstantUsageBounds resolveShaderConstantUsage(const core::ShaderRef& ref,
                                                             bool vertex);
  SoaFlatL0Cache<CachedShaderUsage, 64u> shaderUsageCache_{};
  FlatOpenHashSet<std::uint64_t, U64MixHash> prefetchedShaderHandles_{};
  std::array<std::uint64_t, 256u> prefetchedShaderL0_{};
  FlatOpenHashSet<pipeline::ShaderVariantKey, pipeline::ShaderVariantKeyHash> prefetchedPsoKeys_{};
  std::uint64_t activeCbEpoch_ = 1u;
  std::uint64_t lastConstBoundPassGen_ = 0;
  std::uint64_t lastSeenResetGeneration_ = 0;
  std::array<std::uint64_t, 2> boundConstVersion_{}, boundConstBytes_{}, uploadedConstVersion_{},
      uploadedConstBytes_{}, uploadedConstSeq_{}, absorbedConstVersion_{};
  std::array<std::array<std::uint64_t, 4>, 2> staleBankConstFloatMask_{};
  std::array<std::array<std::uint64_t, 4>, 2> staleFlatConstFloatMask_{};
  std::array<std::array<std::uint64_t, 4>, 2> everWrittenConstFloatMask_{};
  std::array<bool, 2> staleConstInt_{};
  std::array<bool, 2> uploadedConstIsCompactInt_{};
  // Non-owning slices: reuse only in the CB epoch that owns the reservation.
  std::array<metal_base::MtlBufferRef, 2> uploadedConstBuffer_{};
  std::array<std::uint64_t, 2> uploadedConstOffset_{};
  std::array<std::uint64_t, 2> uploadedConstGpuAddr_{};
  std::array<metal_base::MtlBufferRef, uniform::kVsDirectBankCount> uploadedVsBankBuffer_{};
  std::array<std::uint64_t, uniform::kVsDirectBankCount> uploadedVsBankOffset_{};
  std::array<std::uint64_t, uniform::kVsDirectBankCount> uploadedVsBankGpuAddr_{};
  std::array<std::size_t, uniform::kVsDirectBankCount> uploadedVsBankBytes_{};
  std::array<std::uint64_t, uniform::kVsDirectBankCount> uploadedVsBankSeq_{};
  std::array<std::uint64_t, uniform::kVsDirectBankCount> uploadedVsBankCbEpoch_{};
  static constexpr std::size_t kPsConstBankCount = 7u;
  std::array<metal_base::MtlBufferRef, kPsConstBankCount> uploadedPsBankBuffer_{};
  std::array<std::uint64_t, kPsConstBankCount> uploadedPsBankOffset_{};
  std::array<std::uint64_t, kPsConstBankCount> uploadedPsBankGpuAddr_{};
  std::array<std::size_t, kPsConstBankCount> uploadedPsBankBytes_{};
  std::array<std::uint64_t, kPsConstBankCount> uploadedPsBankSeq_{};
  std::array<std::uint64_t, kPsConstBankCount> uploadedPsBankCbEpoch_{};
  std::array<std::uint64_t, 2> uploadedConstCbEpoch_{};
  std::array<std::uint64_t, 2> fastConstShaderHash_{};
  std::array<std::uint64_t, 2> fastConstWrapEpoch_{};
  std::array<std::uint64_t, 2> fastConstCbEpoch_{};
  std::array<std::uint8_t, 2> fastConstMode_{};
  std::array<bool, 2> fastConstClean_{};
  std::array<uniform::ConstBankSliceCache, uniform::kVsDirectBankCount> vsBankSliceCache_{};
  std::array<uniform::ConstBankSliceCache, uniform::kPsConstBankCount> psBankSliceCache_{};
  std::array<uniform::ConstBankSliceCache, 2> flatSliceCache_{};
  std::uint64_t lastConstShadowWrapEpoch_ = 0u;
  const bool airBackendEnabled_ = shaders::useAirShaderBackend();
  const bool debugFragmentModeEnabled_ =
      util::getenvOptionalString("DXMT9_DEBUG_FRAGMENT_MODE").has_value();
  const bool vsoutTrimEnabled_ = shaders::vsoutTrimEnabled();
  const bool vsoutTrimHasAllowlist_ =
      util::getenvOptionalString("DXMT9_TRIM_UNUSED_VARYINGS_VS_HASHES").has_value() ||
      util::getenvOptionalString("DXMT9_TRIM_UNUSED_VARYINGS_PS_HASHES").has_value();
  bool shouldTrimVsOut(std::uint64_t vsHash, std::uint64_t psHash) const noexcept {
    return vsoutTrimEnabled_ &&
           (!vsoutTrimHasAllowlist_ || drawshader::vsoutTrimAllowlistMatches(vsHash, psHash));
  }
  bool lastDrawVolatileWasStageIn_ = false;
  // Persistent CB-watermark bump ring shared between D3D9 constants / UP
  // vertices (`constRing_`, 8 MB initial, 32 MB segment cap) and inline
  // texture uploads (`texUploadRing_`, 16 MB initial, 32 MB segment cap).
  SharedBumpRingState constRing_{"direct_wire_const_ring", 8u * 1024u * 1024u,
                                 kDefaultConstRingMaxSegmentBytes};
  SharedBumpRingState texUploadRing_{"direct_wire_tex_upload_ring", 16u * 1024u * 1024u,
                                     kDefaultTexUploadRingMaxSegmentBytes};
  DirectEncodeState* activeEncodeState_ = nullptr;
  D9CSharedConstRingHeader* umaConstRingHeader_ = nullptr;
  const std::byte* umaConstRingCpuData_ = nullptr;
  std::uint64_t umaConstRingGpuDataAddr_ = 0u;
  metal_base::MtlBufferRef umaConstRingBuffer_{};
  std::uint32_t umaConstRingCapacity_ = 0u;
  std::uint64_t umaConstRingEpoch_ = 0u;
  std::uint64_t umaConstRingHighWater_ = 0u;
  std::uint64_t activeCbMaxUmaConstCursor_ = 0u;
  std::shared_ptr<void> umaConstRingMemOwner_{};
  std::shared_ptr<void> umaConstRingBufOwner_{};
  void materializeStageUmaBanksToShadow(DirectEncodeState& state, std::uint32_t stage) noexcept;
  void materializeStageUmaFlatToShadow(DirectEncodeState& state, std::uint32_t stage) noexcept;
  void releaseUmaConstRingOnDrain() noexcept;
  void recomputeRingSafeEnd(SharedBumpRingState& ring) noexcept;
  void drainCompletedRingSegments(SharedBumpRingState& ring, std::uint64_t completedSeq) noexcept;
  void retireRingCbSpans(SharedBumpRingState& ring, std::uint64_t committedSeq, bool tailCommit,
                         bool drainedCompleted) noexcept;
  void retireCbRingSpans(std::uint64_t committedSeq, bool tailCommit,
                         bool drainedCompleted) noexcept;
  bool reserveRingBump(SharedBumpRingState& ring, std::size_t bytes, std::size_t align,
                       std::size_t validationTail, metal_base::MtlBufferRef& outBuffer,
                       std::uint64_t& outOffset, std::byte*& outContents);
  bool reserveConstBump(std::size_t bytes, std::size_t align, std::size_t validationTail,
                        metal_base::MtlBufferRef& outBuffer, std::uint64_t& outOffset,
                        std::byte*& outContents);

  bool reserveUpTransient(std::size_t bytes, std::size_t align, metal_base::MtlBufferRef& outBuffer,
                          std::uint64_t& outOffset, std::byte*& outContents);

  // Shared static triangle-fan index buffer for non-indexed draws up to
  // kStaticFanMaxU16Prims primitives, eliminating per-draw transient allocations
  // and CPU index generation.
  static constexpr std::uint32_t kStaticFanMaxU16Prims = 1024u;
  metal_base::MtlBufferHandle staticFanIndexBuffer_{};
  std::uint64_t staticFanIndexGpuAddr_ = 0u;
  std::uint64_t staticFanIndexBytes_ = 0u;
  std::uint32_t staticFanCapacityPrims_ = 0;
  bool ensureStaticFanIndexBuffer(std::uint32_t primitiveCount);

  CommandQueue& queue_;
  mutable resources::BufferHandleCache bufHandleCache_{};
  mutable resources::TextureHandleCache texHandleCache_{};
  mutable resources::SurfaceHandleCache surfHandleCache_{};
  resources::BufferRecord* findCachedBuffer(std::uint64_t handle) const noexcept {
    return queue_.pool().findBuffer(handle, bufHandleCache_);
  }
  resources::TextureRecord* findCachedTexture(std::uint64_t handle) const noexcept {
    return queue_.pool().findTexture(handle, texHandleCache_);
  }
  resources::SurfaceRecord* findCachedSurface(std::uint64_t handle) const noexcept {
    return queue_.pool().findSurface(handle, surfHandleCache_);
  }
  // Ingress retains these identities through chunk completion. Retain
  // resolved metadata across chunks while the device metadata epoch is unchanged.
  std::uint64_t cachedAdaptersEpoch_ = 0u;
  DirectDrawResourceAdapter cachedDrawAdapter_{};
  DirectQueryIssueAdapter cachedQueryAdapter_{};
  DirectPresentDescAdapter cachedPresentAdapter_{};
  void* lastMetadataUserdata_ = nullptr;
  std::uint64_t lastMetadataEpoch_ = 0u;
  bool chunkSnapshotsBound_ = false;
  bool hasAnySliceOverride_ = false;
  std::uint64_t sliceOverrideBloomMask_ = 0u;
  std::vector<DirectBufferUploadOverride> inStreamBufferOverrides_{};
  core::Handle cachedVsHandle_{}, cachedPsHandle_{}, cachedDeclHandle_{}, cachedIbHandle_{};
  struct ResolvedDirectShader {
    core::ShaderRef ref{};
    const CachedShaderUsage* usage = nullptr;
    std::uint32_t usageGen = 0u;
  };
  struct TexLodL0Entry {
    std::uint64_t handle = 0u;
    std::uint32_t lod = 0u;
    std::uint32_t pad = 0u;
  };
  const core::ShaderRef* cachedVsRef_ = nullptr;
  const core::ShaderRef* cachedPsRef_ = nullptr;
  const CachedShaderUsage* cachedVsUsage_ = nullptr;
  const CachedShaderUsage* cachedPsUsage_ = nullptr;
  std::uint32_t cachedShaderUsageGen_ = 0u;
  DirectMetal4ImpCache metal4ImpCache_{};
  core::VertexDeclSnapshot cachedDeclSnapshot_{};
  bool cachedDeclPreTransformed_ = false;
  std::uint32_t cachedConsumedStreams_ = 1u;
  core::Handle cachedLastDeclLayoutHandle_{};
  std::uint32_t cachedLastDeclLayoutFvf_ = 0u;
  std::array<std::uint32_t, core::kMaxStreams> cachedLastDeclLayoutStrides_{};
  std::uint64_t cachedLastDeclLayoutHash_ = 0u;
  bool cachedLastDeclLayoutValid_ = false;
  core::IndexType cachedIbType_ = core::IndexType::UInt16;
  metal_base::MtlBufferRef cachedIbBuffer_{};
  std::uint64_t cachedIbOffset_ = 0;
  std::uint64_t cachedIbSize_ = 0;
  std::uint64_t cachedIbGpuAddr_ = 0;
  const std::byte* cachedIbContents_ = nullptr;
  bool cachedIbViewValid_ = false;
  bool cachedStageInValid_ = false;
  bool cachedStageInUse_ = false;
  bool cachedStageInUp_ = false;
  bool cachedStageInIndexed_ = false;
  bool cachedStageInBaseVertexNeg_ = false;
  bool cachedStageInIsProg_ = false;
  std::uint32_t cachedStageInStride_ = 0u;
  std::uint32_t cachedStageInStream0Freq_ = 1u;
  core::Handle cachedStageInDecl_{};
  core::Handle cachedStageInVs_{};
  std::uint32_t cachedStageInFvf_ = 0u;
  std::uint64_t cachedStageInHash_ = 0u;
  std::uint64_t cachedStageInFfpLayoutHash_ = 0u;
  shaders::VertexDescriptorSpec cachedStageInSpec_{};
  shaders::ProgrammableVertexDclSemantics cachedStageInVsSem_{};
  std::array<std::uint32_t, core::kMaxStreams> cachedStreamFrequencies_{};
  std::uint32_t cachedInstances_ = 1u;
  bool cachedStreamFreqValid_ = false;
  std::array<std::uint32_t, 20> cachedBoundSamplerLod_{};
  std::uint32_t cachedBoundSamplerLodValidMask_ = 0u;
  std::uint32_t cachedBoundSamplerDepthCompareMask_ = 0u;
  std::uint32_t cachedVsBoolMask_ = 0u;
  std::uint32_t cachedPsBoolMask_ = 0u;
  bool cachedVsBoolValid_ = false;
  bool cachedPsBoolValid_ = false;
  std::array<core::Handle, core::kMaxTextures> cachedTexLodHandles_{};
  std::array<std::uint32_t, core::kMaxTextures> cachedTexLods_{};
  std::array<std::uint8_t, core::kMaxTextures> boundTexShapes_{};
  std::uint64_t boundTexShapesFfpGen_ = 0u;
  std::array<std::uint8_t, core::kMaxTextures> boundTexSuppressedSwizzle_{};
  std::uint32_t boundWritableTexMask_ = 0u;
  std::uint32_t suppressedAliasTexMask_ = 0u;
  std::uint32_t passTexRevalidateMask_ = 0u;
  std::uint32_t passDeferredTexHazardMask_ = 0u;
  std::uint32_t deferredTexBindMask_ = 0u;
  std::uint32_t deferredSampBindMask_ = 0u;
  std::uint32_t deferredSampStateOnlyMask_ = 0u;
  bool tableTexInvalidated_ = true;
  bool tableBufInvalidated_ = true;
  metal_base::MtlBufferHandle directVsBankDummyBuffer_{};
  std::uint64_t directVsBankDummyGpuAddr_ = 0u;
  bool ensureDirectVsBankDummy();
  void resetPerPassEncoderBindings() noexcept;

  [[gnu::noinline]] const core::FfpVertexKey& resolveCachedFfpVertexKey(
      const DirectEncodeState& s) noexcept;
  [[gnu::noinline]] const core::FfpPixelKey& resolveCachedFfpPixelKey(const DirectEncodeState& s,
                                                                      bool isPointPrim) noexcept;
  [[gnu::noinline]] bool resolveDrawPipelineSlow(
      const DirectEncodeState& s, const D9CCommandChunkWireDrawHeader& draw,
      const std::array<std::uint32_t, 4>& formats, const shaders::VertexDescriptorSpec& stageInSpec,
      bool useStageIn, std::uint64_t stageInHash, bool isPointPrim, bool up, bool useDirectVsBanks,
      bool useDirectPsBanks, std::uint8_t meshEmulationMode,
      metal_base::MtlRenderPipelineRef& outPso, bool& outLodBiasBecameActive,
      bool& outSamplerLodBias, bool& outFragmentlessDepthOnly);
  [[gnu::noinline]] bool prepareFfpVertexConstantsSlow(const DirectEncodeState& s,
                                                       bool forceUpload) noexcept;
  [[gnu::noinline]] bool prepareFfpPixelConstantsSlow(const DirectEncodeState& s, bool forceUpload,
                                                      bool preTransformed) noexcept;
  [[gnu::noinline]] metal_base::MtlDepthStencilRef resolveNoStencilDssSlow(
      std::uint8_t fastIdx, bool depthEnable, bool depthWrite, std::uint32_t canonFunc) noexcept;
  [[gnu::noinline]] bool resolveStencilDssSlow(const DirectEncodeState& s, bool hasDepthFmt,
                                               metal_base::MtlDepthStencilRef& outDss,
                                               bool& outDepthChanged) noexcept;
  [[gnu::noinline]] bool resolveSamplerMissSlow(const DirectEncodeState& s, unsigned slot,
                                                std::uint64_t packedKey, std::uint32_t lod,
                                                bool depthCompare,
                                                metal_base::MtlSamplerRef& outSampler,
                                                std::uint64_t& outGpuId) noexcept;

  // Canonical 64-bit sampler key matching every Metal-observable field of
  // `pipeline::Cache::samplerStateFor` (`makeSamplerInfo`), reflected from
  // `SamplerSemantics.lean` (R-VERIF-24.4).
  static constexpr std::uint64_t packDirectSamplerKey(const std::array<std::uint32_t, 14>& states,
                                                      std::uint32_t lod, bool depthCompare,
                                                      std::int32_t overrideAniso = -1) noexcept {
    const std::uint32_t rawMin = states[core::SAMP_MIN_FILTER];
    const std::uint32_t rawMag = states[core::SAMP_MAG_FILTER];
    const std::uint64_t minF = static_cast<std::uint64_t>(convert::toSamplerMinMagFilter(rawMin));
    const std::uint64_t magF = static_cast<std::uint64_t>(convert::toSamplerMinMagFilter(rawMag));
    const auto mipMode = convert::toSamplerMipFilter(states[core::SAMP_MIP_FILTER]);
    const std::uint64_t mipF = static_cast<std::uint64_t>(mipMode);
    const auto addrUMode = convert::toSamplerAddressMode(states[core::SAMP_ADDRESS_U]);
    const auto addrVMode = convert::toSamplerAddressMode(states[core::SAMP_ADDRESS_V]);
    const auto addrWMode = convert::toSamplerAddressMode(states[core::SAMP_ADDRESS_W]);
    const std::uint64_t addrU = static_cast<std::uint64_t>(addrUMode);
    const std::uint64_t addrV = static_cast<std::uint64_t>(addrVMode);
    const std::uint64_t addrW = static_cast<std::uint64_t>(addrWMode);
    std::uint64_t border = 0ull;
    if (addrUMode == metal_base::SamplerAddressMode::ClampToBorderColor ||
        addrVMode == metal_base::SamplerAddressMode::ClampToBorderColor ||
        addrWMode == metal_base::SamplerAddressMode::ClampToBorderColor) {
      border = static_cast<std::uint64_t>(
          convert::toSamplerBorderColor(states[core::SAMP_BORDER_COLOR]));
    }
    const std::uint64_t cmp = depthCompare ? 1ull : 0ull;
    const bool isFetch4 = convert::generated::isFetch4Sentinel(states[core::SAMP_MIPMAP_LOD_BIAS]);
    const std::uint64_t aniso = convert::toEffectiveMaxAnisotropyWithOverride(
        rawMin, rawMag, states[core::SAMP_MAX_ANISOTROPY], depthCompare, isFetch4, overrideAniso);
    const std::uint32_t effLod = (mipMode == metal_base::SamplerMipFilter::NotMipmapped)
                                     ? lod
                                     : std::max(lod, states[core::SAMP_MAX_MIP_LEVEL]);
    return minF | (magF << 1u) | (mipF << 2u) | (addrU << 4u) | (addrV << 7u) | (addrW << 10u) |
           (border << 13u) | (cmp << 15u) | (aniso << 16u) |
           (static_cast<std::uint64_t>(effLod) << 32u);
  }
  struct DirectSamplerKeyHash {
    std::size_t operator()(std::uint64_t k) const noexcept {
      std::uint64_t h = k ^ (k >> 33u);
      h *= 0xff51afd7ed558ccdull;
      h ^= h >> 33u;
      return static_cast<std::size_t>(h);
    }
  };
  struct DirectCachedSampler {
    metal_base::MtlSamplerHandle state{};
    std::uint64_t gpuResourceId = 0u;
  };
  struct SamplerSlotL0 {
    std::uint64_t packedKey = 0u;
    obj_handle_t handle = kNullObjHandle;
    std::uint64_t gpuResourceId = 0u;
  };
  static constexpr std::size_t kFastPsoL0Slots = 64u;
  struct FastPsoL0Entry {
    pipeline::ShaderVariantKey key{};
    obj_handle_t psoHandle = kNullObjHandle;
  };
  std::array<FastPsoL0Entry, kFastPsoL0Slots> fastPsoL0_{};
  FlatOpenHashCache<pipeline::ShaderVariantKey, metal_base::MtlRenderPipelineHandle,
                    pipeline::ShaderVariantKeyHash, 16u>
      localPsoCache_{};
  DirectPsoMemo psoMemo_{};
  bool psoMemoEnabled_ = false;
  core::FfpVertexKey cachedFfpVsKey_{};
  bool cachedFfpVsKeyValid_ = false;
  std::uint64_t cachedFfpVsKeyResetGen_ = 0u;
  std::uint64_t cachedFfpVsKeyRsVer_ = 0u;
  std::uint64_t cachedFfpVsKeyTssVer_ = 0u;
  std::uint64_t cachedFfpVsKeyLightVer_ = 0u;
  core::FfpPixelKey cachedFfpPsKey_{};
  bool cachedFfpPsKeyValid_ = false;
  std::uint64_t cachedFfpPsKeyResetGen_ = 0u;
  std::uint64_t cachedFfpPsKeyRsVer_ = 0u;
  std::uint64_t cachedFfpPsKeyTssVer_ = 0u;
  std::uint64_t cachedFfpPsKeyShapeGen_ = 0u;
  bool cachedFfpPsKeyIsPoint_ = false;
  bool cachedFfpPsKeyProgVs_ = false;
  FlatOpenHashCache<std::uint64_t, DirectCachedSampler, DirectSamplerKeyHash, 16u>
      localSamplerCache_{};
  std::array<SamplerSlotL0, core::kMaxTextures> samplerSlotL0_{};
  std::uint32_t samplerSlotL0ValidMask_ = 0u;
  // O(1) direct-indexed table for all 32 no-stencil depth states:
  // idx = (depthEnable << 4) | (depthWrite << 3) | (canonDepthFunc - 1).
  std::array<metal_base::MtlDepthStencilHandle, 32> fastNoStencilDss_{};
  FlatOpenHashCache<pipeline::DepthStencilKey, metal_base::MtlDepthStencilHandle,
                    pipeline::DepthStencilKeyHash, 16u>
      localDepthStencilCache_{};
  DirectShaderHandleCache<ResolvedDirectShader, 64u> resolvedVsCache_{};
  DirectShaderHandleCache<ResolvedDirectShader, 64u> resolvedPsCache_{};
  std::array<TexLodL0Entry, 64u> texLodL0_{};

  DirectBindingShadow bindingShadow_{};
  bool lastDrawUsedStageIn_ = false;
  bool lastDrawWasPointPrim_ = false;
  std::uint8_t lastDrawMeshEmulationMode_ = 0u;
  std::uint64_t lastDrawStageInHash_ = 0u;
  std::uint64_t lastDrawRawPullStridesHash_ = 0u;
  std::uint64_t lastDrawFfpLayoutHash_ = 0u;
  bool hasBoundDepthState_ = false;
  std::uint8_t lastBoundNoStencilIdx_ = 0xffu;
  pipeline::DepthStencilKey lastDepthKey_{};
  std::uint8_t lastStencilRef_ = 0;
  bool hasBoundLodBias_ = false;
  state::SamplerLodBias lastLodBias_{};
  bool lastBoundSamplerLodBias_ = false;
  bool lastBoundFragmentlessDepthOnly_ = false;
  bool deferredLodBiasDirty_ = false;
  bool deferredFsVolatileDirty_ = false;
  bool hasBoundFfpVs_ = false;
  bool lastFfpVsWasCompact_ = false;
  std::array<std::byte, (sizeof(state::FfpVsConsts) + 15u) & ~std::size_t{15u}> lastFfpVsUpload_{};
  bool hasBoundFfpPs_ = false;
  bool lastFfpPsPreTransformed_ = false;
  std::array<std::byte, (sizeof(state::FfpPsConsts) + 15u) & ~std::size_t{15u}> lastFfpPsUpload_{};
  bool hasBoundVsVolatile_ = false;
  bool hasBoundFsVolatile_ = false;
  state::DrawVolatile lastDrawVolatile_{};
  state::FsVolatile lastFsVolatile_{};
  metal4::Metal4ActiveRecording activeMetal4_{};
  std::uint64_t lastCommittedMetal4Seq_ = 0;
  metal_base::RetainedObjC<metal_base::Mtl4RenderEncoderTag> activeMetal4RenderEncoder_{};
  bool renderPassOpen_ = false;
  std::uint8_t activeColorStorePendingMask_ = 0u;
  std::uint8_t activeColorDiscardMask_ = 0u;
  std::uint8_t activeColorResolveMask_ = 0u;
  bool activeDepthStorePending_ = false;
  bool activeStencilStorePending_ = false;
  std::uint32_t deferredUnwrittenStencilElided_ = 0u;
  bool activeDepthEagerDiscard_ = false;
  bool activeStencilEagerDiscard_ = false;
  bool activeStencilUndefinedAtOpen_ = false;
  bool activePassWroteStencil_ = false;
  bool activeUnwrittenStencilElided_ = false;
  std::uint8_t activeColorAttachmentMask_ = 0u;
  bool activeColorIsSrgb_ = false;
  bool activeColorHasMixedSrgb_ = false;
  static constexpr std::size_t kVisibilitySlotsPerBuffer = 512u;
  struct VisibilityBufferSlice {
    metal_base::MtlBufferHandle buffer;
    std::uint64_t* ptr = nullptr;
  };
  struct VisibilityBufferPool {
    std::mutex mutex;
    std::vector<VisibilityBufferSlice> freeList;
    ResidencySetTracker* residencySet = nullptr;
  };
  struct OcclusionContribution {
    query::OcclusionScopeRef scope;
    std::uint64_t* samples = nullptr;
  };
  std::shared_ptr<VisibilityBufferPool> visibilityPool_ = std::make_shared<VisibilityBufferPool>();
  bool deviceUsesOcclusionQueries_ = false;
  VisibilityBufferSlice activeCbVisibility_{};
  std::size_t activeCbVisibilityNextSlot_ = 0;
  bool activePassHasVisibilityBuffer_ = false;
  bool activePassVisibilityCounting_ = false;
  bool activePassMeshArgTableBound_ = false;
  obj_handle_t activePassVisibilityBufferHandle_ = kNullObjHandle;
  query::OcclusionScopeRef deferredOcclusionScope_{};
  std::vector<VisibilityBufferSlice> cbVisibilityBuffers_;
  std::vector<OcclusionContribution> occlusionContributions_;
  bool armDeferredOcclusionScopeForDraw() noexcept;
  static void resolveOcclusionContributions(const std::vector<OcclusionContribution>& contributions,
                                            bool completedOk) noexcept;
  static void returnVisibilityBuffersToPool(const std::shared_ptr<VisibilityBufferPool>& pool,
                                            std::vector<VisibilityBufferSlice>&& buffers) noexcept;

  static constexpr std::size_t kTimestampSlotsPerHeap = 256u;
  static constexpr std::size_t kMaxStageBoundarySamples = 128u;
  struct TimestampHeapPool {
    std::mutex mutex;
    std::vector<metal_base::RetainedObjC<metal_base::Mtl4CounterHeapTag>> freeList;
    ~TimestampHeapPool();
  };
  struct TimestampContribution {
    query::TimestampResultRef result;
    void* heap = nullptr;  // borrowed from cbTimestampHeaps_ for this CB
    std::size_t slot = 0u;
    std::uint64_t fallbackSeq = 0u;
  };
  struct StageBoundarySample {
    void* heap = nullptr;  // borrowed from cbTimestampHeaps_ for this CB
    std::size_t startSlot = 0u;
    std::size_t endSlot = 0u;
    std::uint64_t stageId = 0u;
    std::uint32_t stageKind = 1u;  // 1=RenderPass, 2=BlitCompute, 3=AuxRenderPass, 4=FusedSubpass
  };
  std::shared_ptr<TimestampHeapPool> timestampHeapPool_ = std::make_shared<TimestampHeapPool>();
  void* activeCbTimestampHeap_ = nullptr;  // non-owning pointer into cbTimestampHeaps_
  std::size_t activeCbTimestampNextSlot_ = 0u;
  std::vector<metal_base::RetainedObjC<metal_base::Mtl4CounterHeapTag>> cbTimestampHeaps_;
  std::vector<TimestampContribution> timestampContributions_;
  std::vector<StageBoundarySample> stageBoundarySamples_;
  void* activePassStageHeap_ = nullptr;
  std::size_t activePassStageStartSlot_ = 0u;
  std::uint64_t activePassStageId_ = 0u;
  void* activeComputeStageHeap_ = nullptr;
  std::size_t activeComputeStageStartSlot_ = 0u;
  std::uint64_t activeComputeStageId_ = 0u;
  std::uint64_t activeCbTraceId_ = 0u;
  std::uint64_t activeCbLastMemberSeq_ = 0u;
  bool ensureCbTimestampHeap();
  void recordTimestampQuery(query::TimestampResultRef result, bool inPass,
                            std::uint64_t fallbackSeq) noexcept;
  void beginStageBoundaryTimestamp(void* renderEncoder4, std::uint32_t stageKind) noexcept;
  void endStageBoundaryTimestamp(void* renderEncoder4, std::uint32_t stageKind) noexcept;
  void beginComputeStageBoundaryTimestamp(void* computeEncoder4) noexcept;
  void endComputeStageBoundaryTimestamp(void* computeEncoder4) noexcept;
  static void resolveTimestampContributions(
      const std::shared_ptr<TimestampHeapPool>& pool,
      std::vector<metal_base::RetainedObjC<metal_base::Mtl4CounterHeapTag>>&& heaps,
      const std::vector<TimestampContribution>& contributions,
      const std::vector<StageBoundarySample>& stageSamples, std::uint64_t queueOwner,
      std::uint64_t seq, std::uint64_t cbTraceId, std::uint64_t traceGeneration,
      const trace::gpu::Calibration& calibration, bool completedOk, double gpuStartSec = 0.0,
      double gpuEndSec = 0.0) noexcept;
  std::uint64_t ensureActiveCbTraceId() noexcept;
  void recordActiveCbMember(std::uint64_t seq) noexcept;
  static void pinInlineStagingResidency(ResidencySetTracker& residency,
                                        const resources::Pool::StagingCopy& sc) noexcept;
  static void unpinInlineStagingResidency(
      ResidencySetTracker& residency, std::vector<resources::Pool::StagingCopy>& copies) noexcept;
  ActivePassWriteTextures activeWriteTextures_{};
  ActivePassWriteTextures activeHazardWrites_{};
  std::array<std::uint64_t, 5> activeHazardWriteSubMasks_{};
  std::array<std::uint64_t, kMaxPhysicalColorAttachments + 1u> activeFusedHazardWrites_{};
  std::array<std::uint64_t, kMaxPhysicalColorAttachments + 1u> activeFusedHazardWriteSubMasks_{};
  std::uint8_t activeFusedHazardWriteCount_ = 0u;
  std::uint64_t activeHazardDsReadId_ = 0u;
  std::array<metal_base::MtlDepthStencilHandle, 4> clearDepthStencilStates_{};
  struct InPassClearPsoEntry {
    std::array<std::uint32_t, 4> colorFormats{};
    std::uint32_t sampleCount = 0u;
    std::uint8_t colorWriteMask = 0u;
    bool writeDepth = false;
    bool writeStencil = false;
    metal_base::MtlRenderPipelineHandle pso{};
  };
  std::array<InPassClearPsoEntry, 16> inPassClearPsoCache_{};
  std::size_t inPassClearPsoNextSlot_ = 0u;
  metal_base::MtlDepthStencilRef ensureClearDepthStencilState(bool writeDepth, bool writeStencil);
  metal_base::MtlRenderPipelineRef resolveInPassClearPipeline(
      const std::array<std::uint32_t, 4>& colorFormats, std::uint32_t sampleCount,
      std::uint8_t colorWriteMask, bool writeDepth, bool writeStencil);
  std::array<metal_base::MtlSamplerHandle, 2> stretchSamplers_{};
  std::array<metal_base::PixelFormat, 4> activeColorFormats_{};
  std::array<metal_base::PixelFormat, kMaxPhysicalColorAttachments> activePhysicalColorFormats_{};
  bool activeFusedSubpassActive_ = false;
  std::array<std::uint8_t, kMaxTileReadsPerSubpass> activeSubpassFusedTileSamplers_{0xffu, 0xffu,
                                                                                    0xffu, 0xffu};
  std::array<std::uint8_t, kMaxTileReadsPerSubpass> activeSubpassFusedTileLogicalSlots_{
      0xffu, 0xffu, 0xffu, 0xffu};
  std::array<std::uint32_t, kMaxTileReadsPerSubpass> activeSubpassFusedTileFormats_{};
  std::uint32_t activeSubpassFusedSamplerMask_ = 0u;
  metal_base::PixelFormat activeDepthFormat_ = metal_base::PixelFormat::Invalid;
  metal_base::PixelFormat activeStencilFormat_ = metal_base::PixelFormat::Invalid;
  std::uint32_t activeSampleCount_ = 1;
  std::uint32_t activeWidth_ = 0, activeHeight_ = 0;
  std::array<core::Handle, 4> activeRts_{};
  core::Handle activeDs_{};

  void* ensureFenceAt(std::uint8_t slot) noexcept;
  void waitMetal4RenderBarrierPlan(void* enc4, const CbBarrierPlan& plan) noexcept;
  void waitMetal4ComputeBarrierPlan(void* comp4, const CbBarrierPlan& plan) noexcept;
  void updateMetal4RenderFence(void* enc4, const CbFenceUpdate& upd) noexcept;
  void updateMetal4ComputeFence(void* comp4, const CbFenceUpdate& upd) noexcept;
  void* ensureActiveComputeEncoder(
      const CbBarrierPlan& plan, std::uint64_t readTexId, std::uint64_t destTexId,
      std::uint64_t readSubMask = CbHazardTracker::kAllSubresourcesMask,
      std::uint64_t destSubMask = CbHazardTracker::kAllSubresourcesMask) noexcept;
  void closeComputeEncoder() noexcept;
  bool drainPendingInitializerOpsInline();
  void onCommandBufferCommitted() noexcept {
    const std::uint64_t prevCompletedEpoch = cbHazardTracker_.gpuCompletedEpoch();
    const std::uint64_t completedSeq =
        queue_.metal4() ? queue_.metal4()->completedSeqLockFree() : 0u;
    cbHazardTracker_.onCommandBufferCommitted(lastCommittedMetal4Seq_, completedSeq);
    if (loweringTrace_ && cbHazardTracker_.gpuCompletedEpoch() > prevCompletedEpoch) {
      loweringTrace_->recordBarrier(cb_stage::All, cb_stage::All, true);
    }
    clearAuxPassDesc4Attachments();
  }
  void resetQueueHazardState() noexcept { cbHazardTracker_.reset(); }
  bool copySurfaceWithFence(core::Handle srcH, core::Handle dstH,
                            const resources::SurfaceRecord& src,
                            const resources::SurfaceRecord& dst, const core::Rect& from,
                            const core::Rect& to, bool resolve = false);

  struct ComputeSubresourceAccess {
    std::uint64_t id = 0u;
    std::uint64_t subMask = CbHazardTracker::kAllSubresourcesMask;
  };
  metal_base::RetainedObjC<metal_base::Mtl4ComputeEncoderTag> activeMetal4ComputeEncoder_{};
  std::vector<ComputeSubresourceAccess> activeComputeWrittenTextures_;
  std::vector<ComputeSubresourceAccess> activeComputeReadTextures_;
  std::array<metal_base::RetainedObjC<metal_base::MtlFenceTag>, CbHazardTracker::kFencePoolSize>
      fencePool_{};
  metal_base::RetainedObjC<metal_base::Mtl4RenderPassDescTag> reusablePassDesc4_{};
  metal_base::RetainedObjC<metal_base::Mtl4RenderPassDescTag> reusableAuxPassDesc4_{};
  void* acquireFreshAuxPassDesc4() noexcept;
  void clearAuxPassDesc4Attachments() noexcept;
  struct SamplerMaskCacheEntry {
    std::uint64_t taggedHandle = 0u;  // (handle << 1) | (isVs ? 1 : 0)
    std::uint32_t samplerMask = 0u;
    std::uint16_t psValidTileCoordMask = 0xffffu;
    std::uint16_t psVPosTileCoordMask = 0xffffu;
    bool psHasAnySampler = true;
    bool vsPosTransformValid = true;
  };
  static constexpr std::size_t kSamplerMaskCacheSize = 64u;
  std::array<SamplerMaskCacheEntry, kSamplerMaskCacheSize> shaderSamplerMaskCache_{};
  std::uint64_t lastTableTexEpoch_ = 0;
  std::uint64_t lastTableBufEpoch_ = 0;
  std::uint64_t lastPrefetchedChunkSeq_ = 0;

  CbHazardTracker cbHazardTracker_{};
  PassDagHints activePassHints_{};
  struct PrefixFailLatch {
    std::atomic<bool> failed{false};
    std::atomic<std::uint32_t> refs{0u};
    std::int32_t poolIndex = -1;  // >= 0: pooled slot; -1: heap fallback
  };
  static constexpr std::size_t kPrefixFailLatchPoolSize = 64u;
  std::array<PrefixFailLatch, kPrefixFailLatchPoolSize> prefixFailLatchPool_{};
  std::atomic<std::uint64_t> prefixFailLatchFreeMask_{~0ull};
  PrefixFailLatch* acquirePrefixFailLatch() noexcept;
  static void retainPrefixFailLatch(PrefixFailLatch* latch) noexcept;
  void releasePrefixFailLatch(PrefixFailLatch* latch) noexcept;

  struct ActiveCbInlineBufferPatch {
    core::Handle buffer{};
    std::uint64_t metalHandle = 0u;
    std::uint64_t baseOffset = 0u;
  };
  std::vector<core::Handle> activeCbInlineTextures_;
  std::vector<ActiveCbInlineBufferPatch> activeCbInlineBufferPatches_;
  void stampActiveCbInlineResources(std::uint64_t seq) noexcept;
  void retireRingCbSpansForOrphan(SharedBumpRingState& ring, std::uint64_t orphanId) noexcept;
  void retireCbRingSpansForOrphan(std::uint64_t orphanId) noexcept;

  std::vector<resources::Pool::StagingCopy> cbInlineStagingCopies_;
  std::vector<std::shared_ptr<void>> cbCompletionTokens_;
  PrefixFailLatch* chunkPrefixFailed_ = nullptr;
  bool activeCbHasEncodedWork_ = false;
  bool deferTailCommit_ = false;
  std::uint64_t deferredTailSeq_ = 0;
  std::uint64_t lastSubmittedRealTailSeq_ = 0;
  std::uint64_t pendingZeroWorkElideSeq_ = 0u;
  std::uint64_t pendingZeroWorkElideDepSeq_ = 0u;
  std::uint32_t committedSubCbs_ = 0;
  [[nodiscard]] bool hasPendingRingSpans() const noexcept {
    auto ringBusy = [](const SharedBumpRingState& r) noexcept {
      return r.cbHasSpan || r.cbReusedSpanCount != 0u || !r.currentCbSpans.empty() ||
             !r.currentCbRetired.empty();
    };
    return ringBusy(constRing_) || ringBusy(texUploadRing_) || activeCbMaxUmaConstCursor_ != 0u ||
           (activeEncodeState_ &&
            activeEncodeState_->umaConstRingHighWater > umaConstRingHighWater_);
  }
  std::uint64_t activeSeqId_ = 0;
  bool activeChunkHasPresent_ = false;
  bool stagedPresentPending_ = false;
  // Owned decoded present descriptor, never a borrowed wire payload span.
  core::SwapDesc stagedPresentPayload_{};
  bool failed_ = false;
  bool countersEnabled_ = false;
  bool psoCacheDiagnosticsEnabled_ = false;
  perf::PresentWork* const presentWork_;
  perf::DrawCounters drawCounters_{};
  PassLoweringMode passLoweringMode_ = PassLoweringMode::Tbdr;

  // Lock-free 64-slot pooled CB completion payloads: eliminates per-CB
  // `std::function` and `std::shared_ptr<std::vector<StagingCopy>>` heap
  // allocations while retaining vector capacities across CB submissions.
  enum class CbCompletionKind : std::uint8_t { OrphanBlit = 0, MidChunk = 1, TailChunk = 2 };
  struct CbCompletionPayload {
    MetalDirectBackendOps* owner = nullptr;
    CommandQueue* queue = nullptr;
    std::int32_t poolIndex = -1;  // >= 0: pooled slot; -1: heap fallback
    CbCompletionKind kind = CbCompletionKind::TailChunk;
    bool present = false;
    bool recordPerf = false;
    std::uint64_t seq = 0u;
    std::uint64_t ordinal = 0u;
    std::uint64_t cbTraceId = 0u;
    std::uint64_t gpuTraceGeneration = 0u;
    std::uint64_t gpuTraceQueueOwner = 0u;
    bool hasGpuTraceAnchor = false;
    trace::gpu::ClockAnchor gpuTraceAnchor{};
    PrefixFailLatch* prefixFailed = nullptr;
    std::shared_ptr<VisibilityBufferPool> visPool;
    std::shared_ptr<TimestampHeapPool> tsPool;
    std::vector<OcclusionContribution> contributions;
    std::vector<VisibilityBufferSlice> visBuffers;
    std::vector<TimestampContribution> tsContributions;
    std::vector<StageBoundarySample> stageSamples;
    std::vector<metal_base::RetainedObjC<metal_base::Mtl4CounterHeapTag>> tsHeaps;
    std::vector<resources::Pool::StagingCopy> inlineCopies;
    std::vector<std::shared_ptr<void>> completionTokens;
    D9CSharedConstRingHeader* umaConstRingHeader = nullptr;
    std::uint64_t umaConstRingReleaseCursor = 0u;
    std::shared_ptr<AsyncLatestFrameRingState> asyncPresentRing{};
    std::size_t asyncPresentSlot = AsyncLatestFrameRingState::kInvalidSlot;
    std::uint64_t asyncPresentSerial = 0u;
    std::uint64_t asyncPresentGeneration = 0u;
  };
  void retireUmaConstRingAtCbCommit(CbCompletionPayload* payload) noexcept;
  static constexpr std::size_t kCbCompletionPoolSize = 64u;
  std::array<CbCompletionPayload, kCbCompletionPoolSize> cbCompletionPool_{};
  std::atomic<std::uint64_t> cbCompletionFreeMask_{~0ull};

  CbCompletionPayload* acquireCbCompletionPayload(CbCompletionKind kind) noexcept;
  void releaseCbCompletionPayload(CbCompletionPayload* payload) noexcept;
  void prepareGpuTrace(CbCompletionPayload* payload, std::uint64_t seq) noexcept;
  void abandonGpuTrace(CbCompletionPayload* payload) noexcept;
  static void onCbCompleted(void* userData, bool ok, double gpuStart, double gpuEnd) noexcept;
  static constexpr std::uint32_t kMaxPhysicalColorAttachments = 8u;
  struct Metal4ColorAttachSpec {
    void* tex = nullptr;
    void* resolveTex = nullptr;
    std::uint64_t owningId = 0u;
    std::uint64_t subMask = 0u;
    std::uint32_t loadAction = 0u;   // MTLLoadAction
    std::uint32_t storeAction = 1u;  // MTLStoreAction
    std::uint8_t logicalSlot = 0u;
    std::uint8_t descIndex = 0u;
    bool clearing = false;
    bool isMemoryless = false;
    std::uint32_t pixelFormat = 0u;
    bool isSrgb = false;
    double clearR = 0.0, clearG = 0.0, clearB = 0.0, clearA = 0.0;
    std::uint64_t clearOpId = 0u;
    std::uint32_t clearTag = 0u;
  };
  struct Metal4DsAttachSpec {
    void* tex = nullptr;
    std::uint64_t owningId = 0u;
    std::uint64_t subMask = 0u;
    bool hasDepth = false;
    std::uint32_t dLoadAction = 0u;
    std::uint32_t dStoreAction = 1u;
    double clearDepth = 1.0;
    std::uint64_t dClearOpId = 0u;
    std::uint32_t dClearTag = 0u;
    bool hasStencil = false;
    std::uint32_t sLoadAction = 0u;
    std::uint32_t sStoreAction = 1u;
    std::uint32_t clearStencil = 0u;
    std::uint64_t sClearOpId = 0u;
    std::uint32_t sClearTag = 0u;
    bool isMemoryless = false;
  };
  struct Metal4PassOpenSpec {
    std::array<Metal4ColorAttachSpec, kMaxPhysicalColorAttachments> colors{};
    std::uint8_t colorCount = 0u;
    bool hasDs = false;
    Metal4DsAttachSpec ds{};
    std::array<std::uint8_t, 8> initialLogToPhys{255u, 255u, 255u, 255u, 255u, 255u, 255u, 255u};
    bool supportColorAttachmentMapping = false;
    std::uint32_t renderTargetWidth = 0u;
    std::uint32_t renderTargetHeight = 0u;
    bool clearUnboundColorSlots = true;
    const PassVisibility* visibility = nullptr;
    CbBarrierPlan barrierPlan{};
  };
  struct Metal4PassCloseSpec {
    std::array<std::uint32_t, kMaxPhysicalColorAttachments> colorStoreActions{};
    std::array<std::uint8_t, kMaxPhysicalColorAttachments> colorDescIndices{0u, 1u, 2u, 3u,
                                                                            4u, 5u, 6u, 7u};
    std::array<bool, kMaxPhysicalColorAttachments> applyColorStore{};
    std::uint8_t colorCount = 0u;
    bool hasDepth = false;
    bool applyDepthStore = false;
    std::uint32_t depthStoreAction = 0u;
    bool hasStencil = false;
    bool applyStencilStore = false;
    std::uint32_t stencilStoreAction = 0u;
    CbFenceUpdate fenceUpdate{};
    bool hasStageTimestamp = false;
    std::uint32_t stageTimestampBucket = 1u;
  };

  struct OpenedPassCommitData;
  bool commitOpenMetal4Pass(
      Metal4PassOpenSpec& openSpec, PassVisibility& visibility, const OpenedPassCommitData& commit,
      const std::array<std::uint8_t, kMaxPhysicalColorAttachments>* initialColorMap);
  bool promoteMemorylessSurfaceChecked(core::Handle surface);
  void* beginMetal4RenderPassFromSpec(void* desc4, const Metal4PassOpenSpec& spec);
  void finalizeMetal4RenderPassClose(void* enc4, const Metal4PassCloseSpec& spec) noexcept;
  bool applyMetal4SubpassMapAndRecord(
      void* enc4, std::uint8_t subpassIndex, const MultiSubpassFusionPlan& plan,
      const std::array<std::uint8_t, kMaxTileReadsPerSubpass>& tileInputSamplers);
  void resolveReadableBufferForGeometryProof(
      core::Handle h, std::span<const DirectWireBufferSnapshot> bufferSnapshots,
      std::uint64_t byteOffset, const std::byte*& outPtr, std::size_t& outSize,
      std::span<const DirectInStreamUpload> pendingUploads = {}) const noexcept;
  std::uint8_t computeFullscreenOpaqueOverwriteMaskImpl(
      const DirectEncodeState& state, std::uint32_t recordType,
      const D9CCommandChunkWireDrawHeader& drawHeader,
      std::span<const DirectWireBufferSnapshot> bufferSnapshots,
      std::span<const std::byte> upVertexBytes, std::span<const std::byte> upIndexBytes,
      const PendingClearState* pendingClear, TbdrFullscreenWitness* outWitness,
      std::span<const DirectInStreamUpload> pendingUploads = {});

  void emitTraceBarrierPlan(const CbBarrierPlan& plan) noexcept;
  void recordTracedDraw(const DirectEncodeState& state, std::uint32_t recordType,
                        const D9CCommandChunkWireDrawHeader& drawHeader,
                        std::span<const DirectWireBufferSnapshot> bufferSnapshots,
                        const DirectUpData& upData) noexcept;

  TbdrLoweringTrace* loweringTrace_ = nullptr;
  RuntimeCrossCertifyCapture* crossCertifyCapture_ = nullptr;
  std::array<std::uint8_t, 8> activeTraceLogToPhys_{255u, 255u, 255u, 255u, 255u, 255u, 255u, 255u};
  std::vector<std::uint8_t> activeTraceTileReadPhys_{};
  struct CrossMemoEntry {
    drawshader::ShaderSourceContext ctx{};
    bool fastMath = true;
  };
  std::unordered_map<std::uint64_t, CrossMemoEntry> crossMemoCtxByPso_{};
  drawshader::ShaderSourceContext lastBoundCrossShaderCtx_{};
  bool lastBoundCrossShaderCtxValid_ = false;
  bool lastBoundCrossFastMath_ = true;
  std::uint64_t activeTraceOpId_ = 0u;
  std::uint8_t activeTracePhysColorCount_ = 0u;
  std::array<std::uint8_t, 8> activeTracePhysColorLogicalSlot_{};
  std::array<std::uint8_t, 8> activeTracePhysColorDescIdx_{0u, 1u, 2u, 3u, 4u, 5u, 6u, 7u};
  std::array<std::uint8_t, 8> activeTracePhysColorEagerStores_{};
  bool activeTraceDsHasDepth_ = false;
  bool activeTraceDsHasStencil_ = false;
  std::uint8_t activeTraceDepthEagerStore_ = 0u;
  std::uint8_t activeTraceStencilEagerStore_ = 0u;
  std::uint8_t activeTraceSubpassTileReadCount_ = 0u;
  std::array<std::uint64_t, kMaxTileReadsPerSubpass> activeTraceSubpassTileReadIds_{};
  std::array<std::uint8_t, kMaxTileReadsPerSubpass> activeBoundPsoTileSamplers_{0xffu, 0xffu, 0xffu,
                                                                                0xffu};
  std::array<std::uint8_t, kMaxTileReadsPerSubpass> activeBoundPsoTileLogicalSlots_{0xffu, 0xffu,
                                                                                    0xffu, 0xffu};
  std::uint64_t stagedPresentOpId_ = 0u;
  std::uint64_t stagedPresentAutoDs_ = 0u;
  bool stagedPresentDiscardBb_ = false;
  bool stagedPresentDiscardDs_ = false;

  // Bounded multi-CB commit batch: stages consecutive non-present sub-CBs and
  // submits them in a single Metal 4 `[q commit:cbs count:N options:opts]`
  // call (strictly below the 16-slot allocator ring cap, and always flushed
  // before any Present CB so drawable sync never wraps scene work).
  static constexpr std::size_t kMaxBatchedSubCbs = 4u;
  struct PendingBatchCb {
    metal4::Metal4ActiveRecording recording{};
    CbCompletionPayload* payload = nullptr;
  };
  std::array<PendingBatchCb, kMaxBatchedSubCbs> pendingCommitBatch_{};
  std::size_t pendingCommitBatchCount_ = 0u;
  bool flushPendingCommitBatch() noexcept;
  void abortPendingCommitBatch() noexcept;
};

}  // namespace dxmt9::direct_wire
