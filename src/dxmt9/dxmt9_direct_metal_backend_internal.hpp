#pragma once

// Unix-only Metal contract shared by the direct pass/draw/ops/decoder TUs.
// Never import this header into the pointer-free wire or PE boundary.
#include "dxmt9_direct_metal_encoder.hpp"
#include "dxmt9_direct_argbuf_cache.hpp"
#include "dxmt9_direct_binding_shadow.hpp"
#include "dxmt9_command_queue.hpp"
#include "dxmt9_format_convert.hpp"
#include "dxmt9_direct_wire_draw_adapter.hpp"
#include "dxmt9_draw_state.hpp"
#include "util/config/config.hpp"

#include <array>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace dxmt9::direct_wire {

inline bool inPassOcclusionEnabled() noexcept {
  static const bool enabled = []() {
    const char* env = std::getenv("DXMT9_IN_PASS_OCCLUSION");
    if (!env || !*env) {
      return true;
    }
    return dxmt9::util::getenvFlag("DXMT9_IN_PASS_OCCLUSION");
  }();
  return enabled;
}

class MetalDirectBackendOps final : public DirectMetalBackendOps {
public:
  explicit MetalDirectBackendOps(CommandQueue& queue) : queue_(queue) {
    localPsoCache_.reserve(256u);
    localSamplerCache_.reserve(64u);
    localDepthStencilCache_.reserve(64u);
    visibilityPool_->residencySet = &queue_.residencySet();
  }
  ~MetalDirectBackendOps() override;
  void beginChunk(std::uint64_t seq, bool counters, bool signposts);
  void setDeferTailCommit(bool defer) noexcept { deferTailCommit_ = defer; }
  bool hasOpenRenderPass() const noexcept { return renderPassOpen_; }
  bool flushDeferredTail(std::uint64_t seq);
  bool commitOrphanActiveCommandBuffer();
  bool hasDeferredTail() const noexcept { return deferredTailSeq_ != 0; }
  bool hasActiveCommandBuffer() const noexcept {
    return static_cast<bool>(activeCommandBuffer_);
  }
  bool encodeInlineTextureUpload(core::TextureHandle handle, std::uint32_t level,
      std::uint32_t width, std::uint32_t height, std::uint32_t depth,
      std::uint32_t pitch, std::uint32_t slicePitch,
      std::span<const std::uint8_t> bytes);


  bool openRenderPass(const std::array<core::Handle, 4>& rts, core::Handle ds,
      const PendingClearState* pendingClear, ActivePassWriteTextures& writesOut,
      std::uint8_t eagerDiscardAspects = 0u,
      bool deferDsStore = false) override;
  bool openRenderPassWithHints(const std::array<core::Handle, 4>& rts, core::Handle ds,
      const PendingClearState* pendingClear, ActivePassWriteTextures& writesOut,
      const PassDagHints& hints, bool& outStencilAttached) override;
  void closeRenderPass() override;
  void closeRenderPassWithDiscard(std::uint8_t discardAspects,
      std::uint8_t colorDiscardMask = 0u) override;
  bool emitImmediateClear(const D9CCommandChunkWireClear& clear,
      std::span<const D9CRect> clearRects,
      const std::array<core::Handle, 4>& rts, core::Handle ds,
      const D9CViewport& viewport, const D9CRect& scissor,
      bool scissorEnabled) override;
  std::uint64_t resolveOwningTextureId(core::Handle surfaceOrTex) const override;
  std::uint64_t resolveSampledTextureOwningId(core::Handle tex) const noexcept override {
    return tex.value;
  }
  std::uint32_t resolveSampledTextureMask(const DirectEncodeState& state) override;
  std::uint32_t resolveSampledTextureMaskForShaders(
      core::Handle vs, core::Handle ps, std::uint32_t ffpStageMask) override;
  PendingClearEligibilityInput resolveAttachmentClearFacts(
      const std::array<core::Handle, 4>& rts, core::Handle ds,
      std::uint32_t clearFlags, const D9CViewport& viewport,
      const D9CRect& scissor, bool scissorEnabled) const override;
  void prefetchLookaheadShaders(
      std::span<const std::byte> currentSlab,
      std::span<const DirectWireHandleRef> currentHandles,
      std::uint32_t currentRecordCount,
      const DirectEncodeState& currentState,
      std::span<const ChunkLookaheadView> lookaheadChunks) override;
  bool flushDirtyBindingsAndDraw(DirectEncodeState& state,
      std::uint32_t recordType,
      const D9CCommandChunkWireDrawHeader& drawHeader,
      std::span<const DirectWireHandleRef> resolvedHandles,
      std::span<const DirectWireBufferSnapshot> bufferSnapshots,
      std::span<const std::byte> upVertexBytes,
      std::span<const std::byte> upIndexBytes) override;
  bool emitSurfaceOp(std::uint32_t recordType, std::span<const std::byte> payload,
      std::span<const DirectWireHandleRef> resolvedHandles) override;
  bool emitQueryIssue(std::span<const std::byte> payload,
      std::span<const DirectWireHandleRef> resolvedHandles,
      std::uint64_t chunkSeqId) override;
  InPassQueryResult tryEmitInPassQueryIssue(std::span<const std::byte> payload,
      std::span<const DirectWireHandleRef> resolvedHandles,
      std::uint64_t chunkSeqId) override;
  bool emitReadback(std::span<const std::byte> payload,
      std::span<const DirectWireHandleRef> resolvedHandles) override;
  bool emitPresentTail(std::span<const std::byte> payload,
      std::span<const DirectWireHandleRef> resolvedHandles,
      std::uint64_t chunkSeqId, std::uint64_t presentOrdinal) override;
  bool commitSubCommandBuffer(bool isTail, std::uint64_t chunkSeqId,
      bool hasPresent, std::uint64_t presentOrdinal) override;
  bool drainCommittedPrefixFence() override;

  WMT::RenderCommandEncoder activeRenderEncoder() const noexcept { return activeRenderEncoder_; }
  WMTPixelFormat activeColorFormat(std::size_t i) const noexcept {
    return i < activeColorFormats_.size() ? activeColorFormats_[i] : WMTPixelFormatInvalid;
  }
  WMTPixelFormat activeDepthFormat() const noexcept { return activeDepthFormat_; }
  WMTPixelFormat activeStencilFormat() const noexcept { return activeStencilFormat_; }
  std::uint32_t activeSampleCount() const noexcept { return activeSampleCount_; }
  std::uint32_t activeWidth() const noexcept { return activeWidth_; }
  std::uint32_t activeHeight() const noexcept { return activeHeight_; }

private:
  // T11 owns allocation, initializer waits, submission, and failure drain.
  bool ensureActiveCommandBuffer();
  bool ensureCbVisibilityBuffer();
  bool openRenderPassImpl(const std::array<core::Handle, 4>& rts, core::Handle ds,
      const PendingClearState* pendingClear, ActivePassWriteTextures& writesOut,
      const PassDagHints& hints, bool& outStencilAttached);

  struct CachedShaderUsage {
    core::ShaderConstantUsageBounds constants{};
    std::array<std::uint64_t, 4> usedFloatMask{};
    std::uint32_t samplerMask = 0;
    bool readsFfpPs = false;
    bool hasNon2dOrHighSampler = false;
    bool hasPsLiveness = false;
    shaders::VSOutLayout psLivenessNoFog{};
    shaders::VSOutLayout psLivenessWithFog{};
  };
  CachedShaderUsage resolveShaderUsage(const core::ShaderRef& ref, bool vertex);
  core::ShaderConstantUsageBounds resolveShaderConstantUsage(
      const core::ShaderRef& ref, bool vertex);
  std::unordered_map<std::uint64_t, CachedShaderUsage> shaderUsageCache_;
  std::unordered_set<std::uint64_t> prefetchedShaderHandles_;
  std::unordered_set<pipeline::ShaderVariantKey, pipeline::ShaderVariantKeyHash>
      prefetchedPsoKeys_;
  std::uint64_t activeCbEpoch_ = 1u;
  std::uint64_t lastConstBoundPassGen_ = 0;
  std::uint64_t lastSeenResetGeneration_ = 0;
  std::array<std::uint64_t, 2> boundConstVersion_{}, boundConstBytes_{},
      uploadedConstVersion_{}, uploadedConstBytes_{}, uploadedConstSeq_{},
      absorbedConstVersion_{};
  std::array<std::array<std::uint64_t, 4>, 2> staleConstFloatMask_{};
  std::array<bool, 2> staleConstInt_{};
  // Non-owning slices: reuse only in the CB epoch that owns the reservation.
  std::array<WMT::Buffer, 2> uploadedConstBuffer_{};
  std::array<std::uint64_t, 2> uploadedConstOffset_{};
  std::array<std::uint64_t, 2> uploadedConstGpuAddr_{};
  std::array<WMT::Buffer, shaders::kArgbufVsBankCount> uploadedVsBankBuffer_{};
  std::array<std::uint64_t, shaders::kArgbufVsBankCount> uploadedVsBankOffset_{};
  std::array<std::uint64_t, shaders::kArgbufVsBankCount> uploadedVsBankGpuAddr_{};
  std::array<std::size_t, shaders::kArgbufVsBankCount> uploadedVsBankBytes_{};
  std::array<std::uint64_t, shaders::kArgbufVsBankCount> uploadedVsBankSeq_{};
  std::uint8_t everWrittenVsBankMask_ = 0u;
  // Persistent CB-watermark constant ring owned directly by DirectWire backend
  // ops so consecutive chunks/CBs suballocate constants with zero transient
  // arena churn while retaining validationTail bytes past each bound offset.
  struct ConstRingSpan {
    std::size_t begin = 0;
    std::size_t end = 0;
    std::uint64_t seqId = 0;
  };
  struct RetiredConstRing {
    WMT::Reference<WMT::Buffer> buffer{};
    std::uint64_t seqId = 0;
  };
  WMT::Reference<WMT::Buffer> constRingBuffer_{};
  std::byte* constRingContents_ = nullptr;
  std::uint64_t constRingGpuAddress_ = 0;
  std::size_t constRingCapacity_ = 0;
  std::size_t constRingCursor_ = 0;
  std::size_t constRingSafeEnd_ = 0;
  std::size_t constRingCbStart_ = 0;
  bool constRingCbHasSpan_ = false;
  std::uint64_t lastConstRingCommittedSeq_ = 0;
  std::vector<ConstRingSpan> constRingCurrentCbSpans_{};
  std::deque<ConstRingSpan> constRingInFlight_{};
  std::vector<WMT::Reference<WMT::Buffer>> constRingCurrentCbRetired_{};
  std::deque<RetiredConstRing> constRingRetired_{};
  void recomputeConstRingSafeEnd() noexcept;
  void retireConstRingCbSpans(std::uint64_t committedSeq,
      bool tailCommit, bool drainedCompleted) noexcept;
  bool reserveConstBump(std::size_t bytes, std::size_t align,
      std::size_t validationTail, WMT::Buffer& outBuffer,
      std::uint64_t& outOffset, std::byte*& outContents);

  // Lazy dummy backing objects and per-pass tracking for Metal 3 Direct
  // Argument Buffer binding at slot 30 (`DirectArgbufWriter`).
  bool ensureArgbufDummyResources();
  WMT::Reference<WMT::Buffer> argbufDummyBuffer_{};
  WMT::Reference<WMT::Texture> argbufDummyTexture_{};
  WMT::Reference<WMT::SamplerState> argbufDummySampler_{};
  std::uint64_t argbufDummyBufferGpuAddr_ = 0;
  std::uint64_t argbufDummyTexGpuId_ = 0;
  std::uint64_t argbufDummySampGpuId_ = 0;
  bool argbufTier2Checked_ = false;
  bool argbufTier2Supported_ = false;
  std::uint64_t uploadedFfpVsSeq_ = 0;
  WMT::Buffer uploadedFfpVsBuffer_{};
  std::uint64_t uploadedFfpVsOffset_ = 0;
  std::uint64_t uploadedFfpVsGpuAddr_ = 0;
  std::uint64_t uploadedFfpPsSeq_ = 0;
  WMT::Buffer uploadedFfpPsBuffer_{};
  std::uint64_t uploadedFfpPsOffset_ = 0;
  std::uint64_t uploadedFfpPsGpuAddr_ = 0;
  std::array<WMT::Texture, shaders::kArgbufResourceArrayStageCount> currentArgbufFragTex_{};
  std::array<std::uint64_t, shaders::kArgbufResourceArrayStageCount> currentArgbufFragTexGpuId_{};
  std::array<WMT::SamplerState, shaders::kArgbufResourceArrayStageCount> currentArgbufFragSamp_{};
  std::array<std::uint64_t, shaders::kArgbufResourceArrayStageCount> currentArgbufFragSampGpuId_{};
  DirectArgbufTableCache argbufTableCache_{};
  std::array<obj_handle_t, shaders::kArgbufHybridConstantBufferCount> lastArgbufCbufHandles_{};
  std::array<std::uint64_t, shaders::kArgbufHybridConstantBufferCount> lastArgbufCbufOffsets_{};
  std::array<obj_handle_t, shaders::kArgbufResourceArrayStageCount> lastArgbufTexHandles_{};
  std::array<obj_handle_t, shaders::kArgbufResourceArrayStageCount> lastArgbufSampHandles_{};
  std::uint32_t lastArgbufSlotCount_ = 0;
  bool hasBoundArgbuf_ = false;
  bool lastDrawUsedResourceArray_ = false;
  bool lastPsoArgbufResourceArray_ = false;
  obj_handle_t boundArgbufVsBuffer_ = NULL_OBJECT_HANDLE;
  obj_handle_t boundArgbufFsBuffer_ = NULL_OBJECT_HANDLE;
  std::vector<obj_handle_t> usedArgbufBuffers_{};
  std::vector<obj_handle_t> usedArgbufTextures_{};

  // Per-sequence sub-allocator carved from transientArena_ for UP
  // vertex/index uploads and overflow fan expansions.
  std::uint64_t upBumpSeq_ = 0;
  WMT::Buffer upBumpBuffer_{};
  std::uint64_t upBumpBaseOffset_ = 0;
  std::byte* upBumpContents_ = nullptr;
  std::size_t upBumpCursor_ = 0;
  std::size_t upBumpUsable_ = 0;
  std::size_t upBumpNextChunk_ = 16384u;
  bool reserveUpTransient(std::size_t bytes, std::size_t align,
      WMT::Buffer& outBuffer, std::uint64_t& outOffset, std::byte*& outContents);

  // Shared static triangle-fan index buffer for non-indexed draws up to
  // kStaticFanMaxU16Prims primitives, eliminating per-draw transient allocations
  // and CPU index generation.
  static constexpr std::uint32_t kStaticFanMaxU16Prims = 1024u;
  WMT::Reference<WMT::Buffer> staticFanIndexBuffer_{};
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
  DirectDrawResourceAdapter cachedDrawAdapter_{};
  void* lastMetadataUserdata_ = nullptr;
  std::uint64_t lastMetadataEpoch_ = 0u;
  bool chunkSnapshotsBound_ = false;
  core::Handle cachedVsHandle_{}, cachedPsHandle_{}, cachedDeclHandle_{}, cachedIbHandle_{};
  core::ShaderRef cachedVsRef_{}, cachedPsRef_{};
  CachedShaderUsage cachedVsUsage_{}, cachedPsUsage_{};
  bool cachedVsUsageValid_ = false;
  bool cachedPsUsageValid_ = false;
  core::VertexDeclSnapshot cachedDeclSnapshot_{};
  std::uint32_t cachedConsumedStreams_ = 1u;
  core::Handle cachedLastDeclLayoutHandle_{};
  std::uint32_t cachedLastDeclLayoutFvf_ = 0u;
  std::array<std::uint32_t, core::kMaxStreams> cachedLastDeclLayoutStrides_{};
  std::uint64_t cachedLastDeclLayoutHash_ = 0u;
  bool cachedLastDeclLayoutValid_ = false;
  core::IndexType cachedIbType_ = core::IndexType::UInt16;
  WMT::Buffer cachedIbBuffer_{};
  std::uint64_t cachedIbOffset_ = 0;
  std::uint64_t cachedIbSize_ = 0;
  const std::byte* cachedIbContents_ = nullptr;
  bool cachedIbViewValid_ = false;
  std::array<std::uint32_t, core::kMaxStreams> cachedStreamFrequencies_{};
  std::uint32_t cachedInstances_ = 1u;
  bool cachedStreamFreqValid_ = false;
  std::uint32_t cachedVsBoolMask_ = 0u;
  std::uint32_t cachedPsBoolMask_ = 0u;
  bool cachedVsBoolValid_ = false;
  bool cachedPsBoolValid_ = false;
  std::array<core::Handle, core::kMaxTextures> cachedTexLodHandles_{};
  std::array<std::uint32_t, core::kMaxTextures> cachedTexLods_{};
  std::array<std::uint8_t, core::kMaxTextures> boundTexShapes_{};
  void resetPerPassEncoderBindings() noexcept;

  struct DirectSamplerKey {
    std::array<std::uint32_t, 13> states{};
    std::uint32_t lodBits = 0;
    bool operator==(const DirectSamplerKey&) const = default;
  };
  static_assert(
      std::tuple_size_v<decltype(DirectEncodeState::samplerStates)::value_type> == 14u,
      "DirectSamplerKey assumes 13 sampler state indices (1..13)");
  struct DirectSamplerKeyHash {
    std::size_t operator()(const DirectSamplerKey& k) const noexcept {
      std::uint64_t h = 1469598103934665603ull;
      for (std::uint32_t v : k.states) {
        h ^= v;
        h *= 1099511628211ull;
      }
      h ^= k.lodBits;
      h *= 1099511628211ull;
      return static_cast<std::size_t>(h ^ (h >> 33));
    }
  };
  struct DirectCachedSampler {
    WMT::Reference<WMT::SamplerState> state{};
    std::uint64_t gpuResourceId = 0u;
  };
  std::unordered_map<pipeline::ShaderVariantKey, WMT::Reference<WMT::RenderPipelineState>,
      pipeline::ShaderVariantKeyHash> localPsoCache_;
  std::unordered_map<DirectSamplerKey, DirectCachedSampler, DirectSamplerKeyHash>
      localSamplerCache_;
  std::unordered_map<pipeline::DepthStencilKey, WMT::Reference<WMT::DepthStencilState>,
      pipeline::DepthStencilKeyHash> localDepthStencilCache_;

  DirectBindingShadow bindingShadow_{};
  bool hasLastPsoKey_ = false;
  pipeline::ShaderVariantKey lastPsoKey_{};
  bool hasBoundDepthState_ = false;
  pipeline::DepthStencilKey lastDepthKey_{};
  std::uint8_t lastStencilRef_ = 0;
  bool hasBoundLodBias_ = false;
  state::SamplerLodBias lastLodBias_{};
  bool lastBoundSamplerLodBias_ = false;
  bool hasBoundFfpVs_ = false;
  bool lastFfpVsWasCompact_ = false;
  std::array<std::byte, (sizeof(state::FfpVsConsts) + 15u) & ~std::size_t{15u}>
      lastFfpVsUpload_{};
  bool hasBoundFfpPs_ = false;
  std::array<std::byte, (sizeof(state::FfpPsConsts) + 15u) & ~std::size_t{15u}>
      lastFfpPsUpload_{};
  bool hasBoundVolatile_ = false;
  state::DrawVolatile lastDrawVolatile_{};
  state::FsVolatile lastFsVolatile_{};
  // Owning references accompany the cheap active views; T11 must reset both
  // on commit. No autorelease-pool lifetime is assumed across callbacks.
  WMT::Reference<WMT::CommandBuffer> activeCommandBufferOwner_{};
  WMT::CommandBuffer activeCommandBuffer_{};
  WMT::Reference<WMT::RenderCommandEncoder> activeRenderEncoderOwner_{};
  WMT::RenderCommandEncoder activeRenderEncoder_{};
  bool renderPassOpen_ = false;
  std::uint8_t activeColorStorePendingMask_ = 0u;
  bool activeDepthStorePending_ = false;
  bool activeStencilStorePending_ = false;
  bool activeDepthEagerDiscard_ = false;
  bool activeStencilEagerDiscard_ = false;
  static constexpr std::size_t kVisibilitySlotsPerBuffer = 512u;
  struct VisibilityBufferSlice {
    WMT::Reference<WMT::Buffer> buffer;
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
  std::shared_ptr<VisibilityBufferPool> visibilityPool_ =
      std::make_shared<VisibilityBufferPool>();
  bool deviceUsesOcclusionQueries_ = false;
  VisibilityBufferSlice activeCbVisibility_{};
  std::size_t activeCbVisibilityNextSlot_ = 0;
  bool activePassHasVisibilityBuffer_ = false;
  obj_handle_t activePassVisibilityBufferHandle_ = NULL_OBJECT_HANDLE;
  std::vector<VisibilityBufferSlice> cbVisibilityBuffers_;
  std::vector<OcclusionContribution> occlusionContributions_;
  static void resolveOcclusionContributions(
      const std::vector<OcclusionContribution>& contributions,
      bool completedOk) noexcept;
  static void returnVisibilityBuffersToPool(
      const std::shared_ptr<VisibilityBufferPool>& pool,
      std::vector<VisibilityBufferSlice>&& buffers) noexcept;
  ActivePassWriteTextures activeWriteTextures_{};
  std::array<WMT::Reference<WMT::DepthStencilState>, 4> clearDepthStencilStates_{};
  std::array<WMT::Reference<WMT::SamplerState>, 2> stretchSamplers_{};
  std::array<WMTPixelFormat, 4> activeColorFormats_{};
  WMTPixelFormat activeDepthFormat_ = WMTPixelFormatInvalid;
  WMTPixelFormat activeStencilFormat_ = WMTPixelFormatInvalid;
  std::uint32_t activeSampleCount_ = 1;
  std::uint32_t activeWidth_ = 0, activeHeight_ = 0;
  std::array<core::Handle, 4> activeRts_{};
  core::Handle activeDs_{};

  std::vector<resources::Pool::StagingCopy> cbInlineStagingCopies_;
  std::shared_ptr<std::atomic<bool>> chunkPrefixFailed_;
  bool activeCbHasEncodedWork_ = false;
  bool deferTailCommit_ = false;
  std::uint64_t deferredTailSeq_ = 0;
  std::uint32_t committedSubCbs_ = 0;
  WMT::Reference<WMT::CommandBuffer> committedPrefixFence_{};
  std::uint64_t activeSeqId_ = 0;
  bool activeChunkHasPresent_ = false;
  bool stagedPresentPending_ = false;
  // Owned decoded present descriptor, never a borrowed wire payload span.
  core::SwapDesc stagedPresentPayload_{};
  bool failed_ = false;
  bool countersEnabled_ = false;
  bool signpostsEnabled_ = false;
};

} // namespace dxmt9::direct_wire
