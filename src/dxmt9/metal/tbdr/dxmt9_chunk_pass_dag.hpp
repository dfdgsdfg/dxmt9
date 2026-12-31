#pragma once

// @formal-binding: domain=pass_lowering lean=Dxmt9TbdrValidator.DagValidator tla=formal/tla/direct_wire/PassStoreElisionRefinement.tla
// @formal-binding: domain=pass_lowering lean=Dxmt9TbdrValidator.DagValidator tla=formal/tla/direct_wire/CrossChunkRenderGraph.tla

#include "device_c_chunk_schema.hpp"
#include "metal/state/dxmt9_direct_encode_state.hpp"
#include "metal/abi/dxmt9_direct_wire_predicates.hpp"
#include "metal/state/dxmt9_direct_wire_storage.hpp"

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>

namespace dxmt9::direct_wire {

namespace detail {
constexpr std::array<std::uint64_t, 4> makeDagRelevantRsMask() noexcept {
  constexpr std::array<std::uint32_t, 19> kRelevantStates{
      core::RS_Z_ENABLE,
      core::RS_Z_WRITE_ENABLE,
      core::RS_Z_FUNC,
      core::RS_CULL_MODE,
      core::RS_STENCIL_ENABLE,
      core::RS_STENCIL_WRITEMASK,
      core::RS_STENCIL_FAIL,
      core::RS_STENCIL_ZFAIL,
      core::RS_STENCIL_PASS,
      core::RS_TWO_SIDED_STENCIL_MODE,
      core::RS_STENCIL_CCW_FAIL,
      core::RS_STENCIL_CCW_ZFAIL,
      core::RS_STENCIL_CCW_PASS,
      core::RS_SCISSOR_TEST_ENABLE,
      core::RS_SRGB_WRITE_ENABLE,
      core::RS_COLOR_WRITE_ENABLE,
      core::RS_COLOR_WRITE_ENABLE1,
      core::RS_COLOR_WRITE_ENABLE2,
      core::RS_COLOR_WRITE_ENABLE3,
  };
  std::array<std::uint64_t, 4> mask{};
  for (const auto state : kRelevantStates) {
    mask[state >> 6u] |= (1ull << (state & 63u));
  }
  return mask;
}

static_assert(D9C_COMMAND_CHUNK_SECTION_COUNT < 32u,
              "kDagRelevantSectionMask requires < 32 section kinds");
inline constexpr std::uint32_t kDagRelevantSectionMask =
    (1u << D9C_COMMAND_CHUNK_SECTION_UMA_CONST_BANK) | (1u << D9C_COMMAND_CHUNK_SECTION_UMA_UP) |
    (1u << D9C_COMMAND_CHUNK_SECTION_RENDER_STATE) | (1u << D9C_COMMAND_CHUNK_SECTION_TEXTURE) |
    (1u << D9C_COMMAND_CHUNK_SECTION_SHADER) | (1u << D9C_COMMAND_CHUNK_SECTION_RENDER_TARGET) |
    (1u << D9C_COMMAND_CHUNK_SECTION_DEPTH_STENCIL) | (1u << D9C_COMMAND_CHUNK_SECTION_VIEWPORT) |
    (1u << D9C_COMMAND_CHUNK_SECTION_SCISSOR) |
    (1u << D9C_COMMAND_CHUNK_SECTION_TEXTURE_STAGE_STATE);
}  // namespace detail

struct FusionConsumerShaderPreInfo {
  std::uint8_t wholePassPreReject = 0u;   // 0=none, 1=RejectPsCoord, 2=RejectVsNotPassthrough
  std::uint16_t badPsCoordSlotMask = 0u;  // bits 0..15
  std::uint32_t badVsSlotMask = 0u;       // bits 0..19
};

struct PassDagHints {
  std::uint8_t colorDiscardMask = 0u;     // bits 0..3 -> RT0..RT3 MTLStoreActionDontCare
  std::uint8_t deferColorStoreMask = 0u;  // bits 0..3 -> RT0..RT3 MTLStoreActionUnknown
  std::uint8_t colorLoadDontCareMask =
      0u;  // bits 0..3 -> RT0..RT3 MTLLoadActionDontCare (proven fullscreen opaque overwrite)
  std::uint8_t colorWrittenMask =
      0xfu;  // bits 0..3 -> RT0..RT3 written by at least one live draw in pass (Rule H)
  bool depthLoadDontCare =
      false;  // Depth MTLLoadActionDontCare (proven fullscreen depth overwrite)
  std::uint8_t dsDiscardMask = 0u;  // bit 1 (2u) = Depth, bit 2 (4u) = Stencil
  bool deferDsStore = false;
  bool passUsesDepth = true;
  bool passUsesStencil = true;
  bool passWritesDepth = true;
  bool passWritesStencil = true;
  bool readsAllTextures = false;
  bool hasVertexSampledTex = false;
  bool hasQuery = false;
  bool openAtChunkEnd = false;
  bool srgbWriteEnable = false;
  std::uint8_t sampledTexCount = 0u;
  std::array<std::uint64_t, 20> sampledTexIds{};
  bool valid = false;
};

// Zero-allocation per-chunk and cross-chunk render-pass DAG and backward TBDR liveness analyzer.
// One instance lives on DirectMetalEncoder so chunk decoding stays heap-free.
class ChunkPassDag {
public:
  static constexpr std::size_t kMaxEvents = 256u;
  static constexpr std::size_t kMaxTrackedTextures = 64u;
  static constexpr std::size_t kMaxPassSampledTex = 20u;
  static_assert(kMaxPassSampledTex <= 32u, "sampledTexReject* masks require <= 32 entries");

  template <std::size_t N>
  static std::uint8_t insertSampledTextureId(std::array<std::uint64_t, N>& ids, std::uint8_t& count,
                                             bool& readsAllTextures, std::uint64_t tid) noexcept {
    if (tid == 0u) return 0xffu;
    for (std::uint8_t k = 0u; k < count && k < ids.size(); ++k) {
      if (ids[k] == tid) return k;
    }
    if (count >= ids.size()) {
      readsAllTextures = true;
      return 0xffu;
    }
    const std::uint8_t idx = count++;
    ids[idx] = tid;
    return idx;
  }

  static constexpr std::uint32_t kInvalidIndex = 0xffffffffu;
  static constexpr std::uint32_t kChunkEndFlushTrigger = 0xfffffffeu;

  enum class EventKind : std::uint8_t {
    Pass = 0,
    Clear = 1,
    Barrier = 2,
    Present = 3,
    SurfaceOp = 4,
    PendingClearFlush = 5,
  };

  struct PendingClearFlushInfo {
    bool valid = false;
    std::uint8_t expectedAspects = 0u;
    std::uint8_t liveAspects = 0x7u;
    std::uint8_t liveColorMask = 0xfu;
    std::array<std::uint64_t, 4> expectedRtHandles{};
    std::uint64_t expectedDsHandle = 0u;
  };

  struct DagEvent {
    EventKind kind = EventKind::Barrier;
    std::uint32_t firstDrawRecordIndex = 0u;
    std::uint32_t firstSegmentRecordIndex = kInvalidIndex;
    std::uint32_t endSegmentRecordIndex = 0u;
    std::array<std::uint64_t, 4> rtHandles{};
    // Preserves raw bound RT handles (including Format::NullRt where owningTex == 0)
    // solely for target-equality checks in pass scheduling/coalescing.
    std::array<std::uint64_t, 4> boundRtHandles{};
    std::array<std::uint64_t, 4> rtOwningTex{};
    std::uint64_t dsHandle = 0u;
    std::uint64_t dsOwningTex = 0u;
    std::uint64_t presentSourceOwningTex = 0u;
    std::uint64_t presentSourceHandle = 0u;
    std::uint64_t autoDsHandle = 0u;
    std::uint64_t surfSrcOwningTex = 0u;
    std::uint64_t surfDstOwningTex = 0u;
    std::uint64_t surfDstHandle = 0u;
    bool surfDstFullOverwrite = false;
    bool surfSrcIsMsaaResolve = false;
    bool presentSourceIsMsaa = false;
    bool discardDepthStencilOnPresent = false;
    bool discardBackbufferOnPresent = true;
    std::array<std::uint64_t, kMaxPassSampledTex> sampledTexIds{};
    std::uint32_t sampledTexRejectPsCoordMask = 0u;
    std::uint32_t sampledTexRejectVsMask = 0u;
    std::uint8_t sampledTexCount = 0u;
    std::uint8_t pendingClearAspects = 0u;
    std::uint8_t colorWrittenMask = 0u;
    std::uint8_t fullOverwriteColorMask = 0u;
    bool fullOverwriteDepth = false;
    std::uint32_t flushTriggerRecordIndex = kInvalidIndex;
    std::uint8_t flushLiveAspects = 0x7u;
    std::uint8_t flushLiveColorMask = 0xfu;
    std::uint8_t clearFullCoverageMask = 0u;
    std::uint8_t clearPartialReadMask = 0u;
    bool usesDepth = false;
    bool usesStencil = false;
    bool writesDepth = false;
    bool writesStencil = false;
    bool splitByPerN = false;
    bool hitQuery = false;
    bool hasInPassClear = false;
    bool hasSharedUp = false;
    std::uint8_t consumerShaderPreReject = 0u;
    bool readsAllTextures = false;
    bool hasVertexSampledTex = false;
    bool openAtChunkEnd = false;
    bool srgbWriteEnable = false;
    bool isLookahead = false;
    bool continuesInLookahead = false;
    bool continuesAfterQuery = false;
    // Only the local record span participates in speculative replay.
    bool hasPrefixQuery = false;
    bool hasUmaConstBank = false;
    // Bit i is 1 iff tracked_[i] has color aspect (bit 0) live immediately AFTER this event.
    std::uint64_t postEventLiveColorBitset = ~0ull;
    PassDagHints hints{};
  };

  void reset() noexcept {
    eventCount_ = 0u;
    trackedCount_ = 0u;
    lookupCursor_ = 0u;
    flushLookupCursor_ = 0u;
    preexistingPassEventIndex_ = kInvalidIndex;
    preexistingAtLocalEnd_ = false;
    valid_ = false;
  }

  struct TrackedSurfaceView {
    std::uint64_t handle = 0u;
    std::uint64_t owningId = 0u;
    std::uint8_t crossFrameDiscardMask = 0u;
  };

  bool valid() const noexcept { return valid_; }
  std::uint32_t eventCount() const noexcept { return eventCount_; }
  std::span<const DagEvent> events() const noexcept {
    return std::span<const DagEvent>(events_.data(), eventCount_);
  }
  std::uint32_t trackedSurfaceCount() const noexcept { return trackedCount_; }
  TrackedSurfaceView trackedSurfaceAt(std::uint32_t i) const noexcept {
    if (i >= trackedCount_) return {};
    return {tracked_[i].handle, tracked_[i].owningId, tracked_[i].crossFrameDiscardMask};
  }

  const PassDagHints* getPreexistingPassHints() const noexcept {
    if (!valid_ || preexistingPassEventIndex_ >= eventCount_) return nullptr;
    return &events_[preexistingPassEventIndex_].hints;
  }

  // QueuedPassContinuation.FreshClearElided: only the carried event that
  // survived the local scan can resolve a pending store at this chunk's tail.
  bool preexistingPassAtLocalEnd() const noexcept { return valid_ && preexistingAtLocalEnd_; }

  // O(1) amortized monotonic lookup by chunk record index.
  const PassDagHints* findHintsForDrawRecord(std::uint32_t recordIndex) noexcept {
    if (!valid_) return nullptr;
    while (lookupCursor_ < eventCount_) {
      const auto& ev = events_[lookupCursor_];
      if (ev.kind == EventKind::Pass && !ev.isLookahead &&
          ev.firstDrawRecordIndex != kInvalidIndex) {
        if (ev.firstDrawRecordIndex == recordIndex) {
          ++lookupCursor_;
          return &ev.hints;
        }
        if (ev.firstDrawRecordIndex > recordIndex) {
          return nullptr;
        }
      }
      ++lookupCursor_;
    }
    return nullptr;
  }

  // O(1) amortized monotonic lookup for local pending-clear flushes (Rules F & I).
  PendingClearFlushInfo findPendingClearFlushInfo(std::uint32_t triggerRecordIndex) noexcept {
    if (!valid_) return {};
    while (flushLookupCursor_ < eventCount_) {
      const auto& ev = events_[flushLookupCursor_];
      if (ev.kind == EventKind::PendingClearFlush && !ev.isLookahead) {
        if (ev.flushTriggerRecordIndex == triggerRecordIndex) {
          ++flushLookupCursor_;
          return {true,
                  ev.pendingClearAspects,
                  ev.flushLiveAspects,
                  ev.flushLiveColorMask,
                  ev.rtHandles,
                  ev.dsHandle};
        }
        if (ev.flushTriggerRecordIndex > triggerRecordIndex) {
          return {};
        }
      }
      ++flushLookupCursor_;
    }
    return {};
  }

  bool lookupCachedShaderSampledMask(core::Handle vs, core::Handle ps,
                                     std::uint32_t& outMask) const noexcept {
    if (!valid_ || !ps) return false;
    const auto& sme =
        dagShaderMaskCache_[((vs.value * 17ull) ^ ps.value) & (kDagShaderMaskSlots - 1u)];
    if (sme.gen == dagCacheGen_ && sme.vs == vs.value && sme.ps == ps.value) {
      outMask = sme.mask;
      return true;
    }
    return false;
  }

  bool lookupCachedTexOwningId(core::Handle tex, std::uint64_t& outOwningId) const noexcept {
    if (!valid_ || !tex) return false;
    const auto& e = dagTexInfoCache_[tex.value & (kDagTexInfoSlots - 1u)];
    if (e.gen == dagCacheGen_ && e.handle == tex.value) {
      outOwningId = e.owningId;
      return true;
    }
    return false;
  }

  // Random-access lookup by chunk draw record index (used by live hoisted replay).
  const PassDagHints* findHintsForDrawRecordAnyOrder(std::uint32_t recordIndex) const noexcept {
    if (!valid_) return nullptr;
    for (std::uint32_t idx = 0u; idx < eventCount_; ++idx) {
      const auto& ev = events_[idx];
      if (ev.kind == EventKind::Pass && !ev.isLookahead && ev.firstDrawRecordIndex == recordIndex) {
        return &ev.hints;
      }
    }
    return nullptr;
  }

  // Returns true if the color aspect of `owningId` may be read after `eventIndex`.
  // Conservatively returns true if the DAG is invalid, out-of-range, or untracked.
  bool isColorLiveAfterEvent(std::uint32_t eventIndex, std::uint64_t owningId) const noexcept {
    if (!valid_ || eventIndex >= eventCount_ || owningId == 0u) return true;
    const std::uint64_t liveBits = events_[eventIndex].postEventLiveColorBitset;
    bool found = false;
    for (std::uint32_t i = 0u; i < trackedCount_; ++i) {
      if (tracked_[i].owningId == owningId) {
        found = true;
        if ((liveBits & (1ull << i)) != 0u) return true;
      }
    }
    return !found;
  }

  // Bitmask of aspects (1=Color, 2=Depth, 4=Stencil) proven dead at the start
  // of the analyzed chunk (valid only for resolving a deferred pass from the
  // preceding chunk before any draw/clear in the current chunk executes).
  std::uint8_t getDeadAspectsAtStartByHandle(std::uint64_t handleVal) const noexcept {
    if (!valid_ || handleVal == 0u) return 0u;
    for (std::uint32_t i = 0u; i < trackedCount_; ++i) {
      if (tracked_[i].handle == handleVal) {
        return static_cast<std::uint8_t>(~tracked_[i].liveMask & 0x7u);
      }
    }
    return 0u;
  }

  template <typename ResolveOwningTexIdFn, typename ResolveSampledTexOwningIdFn,
            typename ResolveSampledMaskFn, typename ResolveClearFactsFn,
            typename ResolveSurfaceIsMsaaFn = std::nullptr_t,
            typename ResolveSurfaceIsDiscardableFn = std::nullptr_t,
            typename ResolveSampledTexIsWritableFn = std::nullptr_t,
            typename ResolveClearRectsCoverFn = std::nullptr_t,
            typename ResolveFullscreenOverwriteFn = std::nullptr_t,
            typename ResolveSharedUpFn = std::nullptr_t,
            typename ResolveShaderConsumerPreInfoFn = std::nullptr_t>
  bool build(std::span<const std::byte> slab, std::span<const DirectWireHandleRef> handles,
             std::uint32_t recordCount, const DirectEncodeState& initialState,
             bool omitUnusedDsPass, bool perNRecordsEnabled, std::uint32_t perNMidChunkCap,
             bool chunkEndCanDefer, ResolveOwningTexIdFn&& resolveOwningTexId,
             ResolveSampledTexOwningIdFn&& resolveSampledTexOwningId,
             ResolveSampledMaskFn&& resolveSampledMaskForShaders,
             ResolveClearFactsFn&& resolveClearFacts,
             std::span<const ChunkLookaheadView> lookaheadChunks = {},
             ResolveSurfaceIsMsaaFn&& resolveSurfaceIsMsaa = nullptr,
             ResolveSurfaceIsDiscardableFn&& resolveSurfaceIsDiscardable = nullptr,
             ResolveSampledTexIsWritableFn&& resolveSampledTexIsWritable = nullptr,
             bool inPassQuerySupported = false, bool initialOcclusionQueryActive = false,
             bool localPrevalidated = false, bool inPassClearSupported = false,
             ResolveClearRectsCoverFn&& resolveClearRectsCover = nullptr,
             ResolveFullscreenOverwriteFn&& resolveFullscreenOverwrite = nullptr,
             DirectEncodeState* fsScratch = nullptr,
             std::span<const DirectWireBufferSnapshot> localBufferSnapshots = {},
             std::span<const DirectInStreamUpload> localInStreamUploads = {},
             ResolveSharedUpFn&& resolveSharedUp = nullptr,
             ResolveShaderConsumerPreInfoFn&& resolveShaderConsumerPreInfo = nullptr) noexcept {
    reset();
    const bool lookaheadOnly =
        (recordCount == 0u && initialState.passOpen && !lookaheadChunks.empty());
    if (!lookaheadOnly && (slab.size() < sizeof(D9CCommandChunkWireHeader) || recordCount == 0u)) {
      return false;
    }
    ++dagCacheGen_;
    if (dagCacheGen_ == 0u) {
      dagShaderMaskCache_.fill({});
      dagTexInfoCache_.fill({});
      dagCacheGen_ = 1u;
    }
    const std::uint32_t curGen = dagCacheGen_;
    constexpr bool kHasFullscreenOverwriteFn =
        !std::is_same_v<std::decay_t<ResolveFullscreenOverwriteFn>, std::nullptr_t>;
    constexpr bool kHasResolveSharedUpFn =
        !std::is_same_v<std::decay_t<ResolveSharedUpFn>, std::nullptr_t>;
    constexpr bool kHasResolveShaderConsumerPreInfoFn =
        !std::is_same_v<std::decay_t<ResolveShaderConsumerPreInfoFn>, std::nullptr_t>;
    bool useFsScratch = false;
    static constexpr std::size_t kMaxTrackedUploadedBuffers = 32u;
    std::array<core::Handle, kMaxTrackedUploadedBuffers> uploadedBuffers{};
    std::size_t uploadedBufferCount = 0u;
    bool uploadedBufferOverflow = false;
    auto noteUploadedBuffer = [&](core::Handle h) noexcept {
      if (uploadedBufferOverflow) return;
      if (!h) {
        uploadedBufferOverflow = true;
        return;
      }
      for (std::size_t k = 0u; k < uploadedBufferCount; ++k) {
        if (uploadedBuffers[k] == h) return;
      }
      if (uploadedBufferCount >= kMaxTrackedUploadedBuffers) {
        uploadedBufferOverflow = true;
        return;
      }
      uploadedBuffers[uploadedBufferCount++] = h;
    };
    auto isBufferUploaded = [&](core::Handle h) noexcept -> bool {
      if (!h) return false;
      for (std::size_t k = 0u; k < uploadedBufferCount; ++k) {
        if (uploadedBuffers[k] == h) return true;
      }
      return false;
    };
    if constexpr (kHasFullscreenOverwriteFn) {
      if (fsScratch != nullptr) {
        fsScratch->setUmaConstRing(initialState.umaConstRingCpuData,
                                   initialState.umaConstRingCapacity);
        fsScratch->copyLogicalStateFrom(initialState);
        useFsScratch = true;
      }
    }

    auto surfaceDiscardMask = [&](core::Handle h) noexcept -> std::uint8_t {
      if constexpr (!std::is_same_v<std::decay_t<ResolveSurfaceIsDiscardableFn>, std::nullptr_t>) {
        if (!h) return 0u;
        using Ret = std::invoke_result_t<ResolveSurfaceIsDiscardableFn&, core::Handle>;
        if constexpr (std::is_same_v<Ret, bool>) {
          return resolveSurfaceIsDiscardable(h) ? static_cast<std::uint8_t>(2u | 4u) : 0u;
        } else {
          return static_cast<std::uint8_t>(resolveSurfaceIsDiscardable(h));
        }
      } else {
        (void)h;
        return 0u;
      }
    };
    auto sampledTexIsWritable = [&](core::Handle h) noexcept -> bool {
      if constexpr (!std::is_same_v<std::decay_t<ResolveSampledTexIsWritableFn>, std::nullptr_t>) {
        return h && resolveSampledTexIsWritable(h);
      } else {
        (void)h;
        return false;
      }
    };

    auto resolveDagTexOwningId = [&](core::Handle h) noexcept -> std::uint64_t {
      auto& e = dagTexInfoCache_[h.value & (kDagTexInfoSlots - 1u)];
      if (e.gen == curGen && e.handle == h.value) {
        return e.owningId;
      }
      const std::uint64_t owningId = resolveSampledTexOwningId(h);
      e = {.handle = h.value, .owningId = owningId, .gen = curGen, .writableState = 0u};
      return owningId;
    };
    auto isDagTexWritable = [&](core::Handle h, std::uint64_t knownOwningId) noexcept -> bool {
      auto& e = dagTexInfoCache_[h.value & (kDagTexInfoSlots - 1u)];
      if (e.gen == curGen && e.handle == h.value && e.writableState != 0u) {
        return e.writableState == 2u;
      }
      const bool w = sampledTexIsWritable(h);
      e = {.handle = h.value,
           .owningId = knownOwningId,
           .gen = curGen,
           .writableState = static_cast<std::uint8_t>(w ? 2u : 1u)};
      return w;
    };
    // inside a single stack struct to avoid 30+ separate lambda reference captures.
    struct ScanState {
      std::array<core::Handle, 4> rts{};
      core::Handle ds{};
      D9CViewport vp{};
      D9CRect sc{};
      bool scissorEnabled = false;
      bool srgbWriteEnable = false;
      bool zEnable = false;
      bool zWriteEnable = false;
      std::uint32_t zFunc = 0u;
      std::uint32_t cullMode = 0u;
      bool stencilEnable = false;
      std::uint32_t stencilWriteMask = 0u;
      std::uint32_t stencilFail = 0u;
      std::uint32_t stencilZFail = 0u;
      std::uint32_t stencilPass = 0u;
      bool twoSidedStencil = false;
      std::uint32_t ccwStencilFail = 0u;
      std::uint32_t ccwStencilZFail = 0u;
      std::uint32_t ccwStencilPass = 0u;
      std::array<std::uint32_t, 4> colorWriteEnable{};
      bool occlusionQueryUnknown = false;
      std::array<std::uint64_t, 8> activeOccQueries{};
      std::uint8_t activeOccCount = 0u;
      core::Handle vs{};
      core::Handle ps{};
      std::array<core::Handle, 20> textures{};
      std::uint32_t nonNullTexMask = 0u;
      std::array<std::uint32_t, 8> tssColorOp{};
      std::uint32_t ffpStageMask = 0u;
      PendingClearState pendingClear{};
      bool passOpen = false;
      bool preexistingOpen = false;
      std::array<core::Handle, 4> openRts{};
      core::Handle openDs{};
      bool openSrgbWrite = false;
      ActivePassWriteTextures openWrites{};
      std::uint32_t activePassEventIndex = kInvalidIndex;
      std::uint32_t nextSegmentStart = 0u;
      std::uint32_t lastQueryEnd = 0u;
      std::uint32_t lastUmaConstEnd = 0u;
      bool hasPresent = false;
      bool hasReadback = false;
      core::Handle lastMaskVs{};
      core::Handle lastMaskPs{};
      std::uint32_t lastMaskFfp = 0u;
      std::uint32_t lastShaderSampledMask = 0u;
      FusionConsumerShaderPreInfo lastShaderPreInfo{};
      bool hasLastShaderSampledMask = false;
      std::uint32_t passHazardCheckedSlotMask = 0u;
      std::uint32_t passRecordedTexSlotMask = 0u;
      std::uint32_t passSlotPreRejectCheckedMask = 0u;
      std::uint8_t boundRtMask = 0u;
      std::uint8_t drawColorMask = 0u;
      bool writesStencilNow = false;
      bool rtsMatchOpen = false;
    };

    ScanState st{};
    st.rts = initialState.renderTargets;
    st.ds = initialState.depthStencil;
    st.vp = initialState.viewport;
    st.sc = initialState.scissorRect;
    st.scissorEnabled = initialState.renderStates[core::RS_SCISSOR_TEST_ENABLE] != 0u;
    st.srgbWriteEnable = initialState.renderStates[core::RS_SRGB_WRITE_ENABLE] != 0u;
    st.zEnable = initialState.renderStates[core::RS_Z_ENABLE] != 0u;
    st.zWriteEnable = initialState.renderStates[core::RS_Z_WRITE_ENABLE] != 0u;
    st.zFunc = initialState.renderStates[core::RS_Z_FUNC];
    st.cullMode = initialState.renderStates[core::RS_CULL_MODE];
    st.stencilEnable = initialState.renderStates[core::RS_STENCIL_ENABLE] != 0u;
    st.stencilWriteMask = initialState.renderStates[core::RS_STENCIL_WRITEMASK];
    st.stencilFail = initialState.renderStates[core::RS_STENCIL_FAIL];
    st.stencilZFail = initialState.renderStates[core::RS_STENCIL_ZFAIL];
    st.stencilPass = initialState.renderStates[core::RS_STENCIL_PASS];
    st.twoSidedStencil = initialState.renderStates[core::RS_TWO_SIDED_STENCIL_MODE] != 0u;
    st.ccwStencilFail = initialState.renderStates[core::RS_STENCIL_CCW_FAIL];
    st.ccwStencilZFail = initialState.renderStates[core::RS_STENCIL_CCW_ZFAIL];
    st.ccwStencilPass = initialState.renderStates[core::RS_STENCIL_CCW_PASS];
    st.colorWriteEnable = {
        initialState.renderStates[core::RS_COLOR_WRITE_ENABLE],
        initialState.renderStates[core::RS_COLOR_WRITE_ENABLE1],
        initialState.renderStates[core::RS_COLOR_WRITE_ENABLE2],
        initialState.renderStates[core::RS_COLOR_WRITE_ENABLE3],
    };
    st.occlusionQueryUnknown = initialOcclusionQueryActive;
    st.vs = initialState.vertexShader;
    st.ps = initialState.pixelShader;
    st.textures = initialState.textures;
    st.nonNullTexMask = initialState.nonNullTextureMask;

    auto computeFfpStageMask = [&]() noexcept -> std::uint32_t {
      std::uint32_t mask = 0u;
      for (unsigned stage = 0u; stage < 8u; ++stage) {
        if (st.tssColorOp[stage] == static_cast<std::uint32_t>(core::TextureOp::Disable)) {
          break;
        }
        mask |= (1u << stage);
      }
      return mask;
    };
    for (unsigned stage = 0u; stage < 8u; ++stage) {
      st.tssColorOp[stage] = initialState.textureStageStates[stage][core::TSS_COLOR_OP];
    }
    st.ffpStageMask = computeFfpStageMask();

    st.pendingClear = initialState.pendingClear;
    st.passOpen = initialState.passOpen;
    st.preexistingOpen = initialState.passOpen;
    st.openRts = initialState.openRts;
    st.openDs = initialState.openDs;
    st.openSrgbWrite = initialState.openPassSrgbWrite;
    st.openWrites = initialState.activeWriteTextures;

    auto hasActiveOcclusion = [&]() noexcept -> bool {
      return st.occlusionQueryUnknown || st.activeOccCount > 0u;
    };
    auto drawActuallyUsesDepth = [&]() noexcept -> bool {
      return st.zEnable &&
             (st.zWriteEnable || st.zFunc != static_cast<std::uint32_t>(core::CompareFunc::Always));
    };
    auto drawWritesStencil = [&]() noexcept -> bool {
      return drawWritesStencilState(st.stencilEnable, st.stencilWriteMask, st.stencilFail,
                                    st.stencilZFail, st.stencilPass, st.twoSidedStencil,
                                    st.ccwStencilFail, st.ccwStencilZFail, st.ccwStencilPass,
                                    st.cullMode);
    };
    auto computeBoundRtMask = [&]() noexcept -> std::uint8_t {
      std::uint8_t mask = 0u;
      for (std::size_t s = 0u; s < st.rts.size(); ++s) {
        if (st.rts[s]) mask |= static_cast<std::uint8_t>(1u << s);
      }
      return mask;
    };
    auto recomputeDrawColorMask = [&]() noexcept {
      st.drawColorMask =
          computeDrawColorWriteMask(st.boundRtMask, st.colorWriteEnable[0], st.colorWriteEnable[1],
                                    st.colorWriteEnable[2], st.colorWriteEnable[3]);
    };
    st.boundRtMask = computeBoundRtMask();
    recomputeDrawColorMask();
    st.writesStencilNow = drawWritesStencil();
    st.rtsMatchOpen = st.passOpen && (st.openRts == st.rts);
    auto allocEvent = [&]() noexcept -> std::uint32_t {
      if (eventCount_ >= kMaxEvents) {
        return kInvalidIndex;
      }
      const std::uint32_t idx = eventCount_++;
      events_[idx] = DagEvent{};
      return idx;
    };

    if (initialState.passOpen && eventCount_ < kMaxEvents) {
      const std::uint32_t preIdx = allocEvent();
      DagEvent& preEv = events_[preIdx];
      preEv.kind = EventKind::Pass;
      preEv.firstDrawRecordIndex = kInvalidIndex;
      preEv.usesDepth = initialState.openDs && initialState.openDsHasDepth;
      preEv.usesStencil = initialState.openDs && initialState.openDsHasStencil;
      preEv.writesDepth = preEv.usesDepth;
      preEv.writesStencil = preEv.usesStencil;
      preEv.colorWrittenMask = static_cast<std::uint8_t>(~initialState.openColorOmittedMask & 0xfu);
      for (std::size_t s = 0u; s < initialState.openRts.size(); ++s) {
        const auto openRt = initialState.openRts[s];
        if (!openRt) continue;
        preEv.boundRtHandles[s] = openRt.value;
        const std::uint64_t id = resolveOwningTexId(openRt);
        if (id == 0u) continue;
        preEv.rtHandles[s] = openRt.value;
        preEv.rtOwningTex[s] = id;
        if (!trackSurface(openRt.value, id, surfaceDiscardMask(openRt))) {
          return false;
        }
      }
      if (initialState.openDs) {
        const std::uint64_t dsId = resolveOwningTexId(initialState.openDs);
        preEv.dsHandle = initialState.openDs.value;
        preEv.dsOwningTex = dsId;
        if (!trackSurface(initialState.openDs.value, dsId,
                          surfaceDiscardMask(initialState.openDs))) {
          return false;
        }
      }
      preexistingPassEventIndex_ = preIdx;
      st.activePassEventIndex = preIdx;
    }

    auto closeVirtualPass = [&](bool splitPerN, bool hitQuery) noexcept {
      if (st.activePassEventIndex != kInvalidIndex) {
        auto& passEv = events_[st.activePassEventIndex];
        passEv.splitByPerN = passEv.splitByPerN || splitPerN;
        passEv.hitQuery = passEv.hitQuery || hitQuery;
        if (!passEv.isLookahead && passEv.endSegmentRecordIndex > st.nextSegmentStart) {
          st.nextSegmentStart = passEv.endSegmentRecordIndex;
        }
      }
      st.passOpen = false;
      st.rtsMatchOpen = false;
      st.preexistingOpen = false;
      st.openRts = {};
      st.openDs = {};
      st.openSrgbWrite = false;
      st.openWrites = {};
      st.activePassEventIndex = kInvalidIndex;
      st.passHazardCheckedSlotMask = 0u;
      st.passRecordedTexSlotMask = 0u;
      st.passSlotPreRejectCheckedMask = 0u;
    };

    auto flushPendingClearEvent = [&](std::uint32_t triggerRecIdx,
                                      bool inLookahead) noexcept -> bool {
      if (!st.pendingClear.aspects) return true;
      const core::Handle flushDs = (omitUnusedDsPass && (st.pendingClear.aspects & (2u | 4u)) == 0u)
                                       ? core::Handle{}
                                       : st.pendingClear.depthStencil;
      const std::uint32_t evIdx = allocEvent();
      if (evIdx == kInvalidIndex) return false;
      DagEvent& flushEv = events_[evIdx];
      flushEv.kind = EventKind::PendingClearFlush;
      flushEv.firstDrawRecordIndex = kInvalidIndex;
      flushEv.flushTriggerRecordIndex = triggerRecIdx;
      flushEv.pendingClearAspects = st.pendingClear.aspects;
      flushEv.usesDepth = (st.pendingClear.aspects & 2u) != 0u;
      flushEv.usesStencil = (st.pendingClear.aspects & 4u) != 0u;
      flushEv.writesDepth = flushEv.usesDepth;
      flushEv.writesStencil = flushEv.usesStencil;
      flushEv.colorWrittenMask = (st.pendingClear.aspects & 1u) != 0u ? 0xfu : 0u;
      flushEv.isLookahead = inLookahead;
      for (std::size_t s = 0u; s < st.pendingClear.renderTargets.size(); ++s) {
        if (!st.pendingClear.renderTargets[s]) continue;
        const std::uint64_t id = resolveOwningTexId(st.pendingClear.renderTargets[s]);
        if (id == 0u) continue;
        flushEv.rtHandles[s] = st.pendingClear.renderTargets[s].value;
        flushEv.rtOwningTex[s] = id;
        if (!trackSurface(st.pendingClear.renderTargets[s].value, id,
                          surfaceDiscardMask(st.pendingClear.renderTargets[s])))
          return false;
      }
      if (flushDs) {
        const std::uint64_t dsId = resolveOwningTexId(flushDs);
        flushEv.dsHandle = flushDs.value;
        flushEv.dsOwningTex = dsId;
        if (!trackSurface(flushDs.value, dsId, surfaceDiscardMask(flushDs))) return false;
      }
      st.pendingClear.reset();
      return true;
    };

    auto recordSampledTextures = [&](DagEvent& passEv, std::uint32_t slotsMask,
                                     std::uint16_t badPsCoordSlotMask,
                                     std::uint32_t badVsSlotMask) noexcept -> bool {
      auto m = slotsMask;
      while (m != 0u) {
        const unsigned slot = static_cast<unsigned>(std::countr_zero(m));
        m &= (m - 1u);
        if (slot >= st.textures.size() || !st.textures[slot]) continue;
        if (slot >= core::kMaxFragmentSamplers) {
          passEv.hasVertexSampledTex = true;
        }
        const std::uint64_t texId = resolveDagTexOwningId(st.textures[slot]);
        // Track sampled textures either written earlier in this DAG or backed
        // by a writable RT/DS attachment (which may have been written in a
        // prior chunk); read-only static asset textures never alias attachments.
        if (!isTrackedOwningId(texId) && !isDagTexWritable(st.textures[slot], texId)) continue;
        const std::uint8_t texIdx = ChunkPassDag::insertSampledTextureId(
            passEv.sampledTexIds, passEv.sampledTexCount, passEv.readsAllTextures, texId);
        if (texIdx < kMaxPassSampledTex) {
          if (slot < core::kMaxFragmentSamplers && (badPsCoordSlotMask & (1u << slot)) != 0u) {
            passEv.sampledTexRejectPsCoordMask |= (1u << texIdx);
          }
          if ((badVsSlotMask & (1u << slot)) != 0u) {
            passEv.sampledTexRejectVsMask |= (1u << texIdx);
          }
        }
      }
      return true;
    };

    auto scanChunk = [&](std::span<const std::byte> curSlab,
                         std::span<const DirectWireHandleRef> curHandles,
                         std::uint32_t curRecordCount,
                         std::span<const DirectWireBufferSnapshot> curBufferSnapshots,
                         std::span<const DirectInStreamUpload> curInStreamUploads, bool inLookahead,
                         bool validated) noexcept -> bool {
      std::size_t uploadCursor = 0u;
      if (curSlab.size() < sizeof(D9CCommandChunkWireHeader) || curRecordCount == 0u) {
        return false;
      }
      D9CCommandChunkWireHeader header{};
      std::memcpy(&header, curSlab.data(), sizeof(header));
      if (curRecordCount > header.recordCount) {
        return false;
      }

      auto validHandleEntry = [&](unsigned validFlag, unsigned index) noexcept -> bool {
        if (validated) {
          (void)validFlag;
          (void)index;
          return true;
        }
        return validFlag <= 1u &&
               (index == D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX || index < curHandles.size()) &&
               (validFlag || index == D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX);
      };
      auto decodeHandle = [&](unsigned validFlag, unsigned index) noexcept -> core::Handle {
        if (!validHandleEntry(validFlag, index) || index == D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX) {
          return {};
        }
        return curHandles[index].handle;
      };

      std::uint32_t drawsInWindow = 0u;
      for (std::uint32_t i = 0u; i < curRecordCount; ++i) {
        const std::size_t recOff =
            static_cast<std::size_t>(header.recordTableOffset) +
            static_cast<std::size_t>(i) * sizeof(D9CCommandChunkWireRecordHeader);
        if (!validated && recOff + sizeof(D9CCommandChunkWireRecordHeader) > curSlab.size()) {
          return false;
        }
        D9CCommandChunkWireRecordHeader rec{};
        std::memcpy(&rec, curSlab.data() + recOff, sizeof(rec));
        const std::size_t payOff =
            static_cast<std::size_t>(header.payloadArenaOffset) + rec.payloadOffset;
        if (!validated && (payOff > curSlab.size() || rec.payloadSize > curSlab.size() - payOff)) {
          return false;
        }
        const std::span<const std::byte> payload(curSlab.data() + payOff, rec.payloadSize);
        const auto kind = classifyDirectWireOpcode(rec.type);

        if (kind == DirectWireOpcodeClass::ConstantUpload) {
          if constexpr (kHasFullscreenOverwriteFn) {
            if (useFsScratch && !fsScratch->applyConstantRecord(rec.type, payload)) {
              useFsScratch = false;
            }
          }
          continue;
        }
        if (kind == DirectWireOpcodeClass::UploadCommit &&
            rec.type != D9C_COMMAND_RECORD_UPLOAD_TEXTURE_SUBRESOURCE) {
          while (uploadCursor < curInStreamUploads.size() &&
                 curInStreamUploads[uploadCursor].recordIndex < i) {
            ++uploadCursor;
          }
          if (uploadCursor >= curInStreamUploads.size() ||
              curInStreamUploads[uploadCursor].recordIndex != i) {
            uploadedBufferOverflow = true;
          } else {
            const auto& up = curInStreamUploads[uploadCursor++];
            if (up.touchedBuffers.empty() && up.overrides.empty()) {
              uploadedBufferOverflow = true;
            } else {
              for (const core::Handle bh : up.touchedBuffers) {
                noteUploadedBuffer(bh);
              }
              for (const auto& ov : up.overrides) {
                noteUploadedBuffer(ov.buffer);
              }
            }
          }
          // A buffer UploadCommit after the last draw of the preceding pass
          // must not be swallowed into the next pass's segment span; advance
          // `nextSegmentStart` past the upload whenever no pending clear is
          // buffered so the following pass starts cleanly after the upload.
          // If a later draw continues the already-open pass, that pass's
          // `endSegmentRecordIndex` will advance past `i` and `hasUploadInRange`
          // will exclude it from pass-island hoisting/fusion.
          if (!inLookahead && st.pendingClear.aspects == 0u && (i + 1u) > st.nextSegmentStart) {
            st.nextSegmentStart = i + 1u;
          }
          continue;
        }

        if (kind == DirectWireOpcodeClass::ApplyState || kind == DirectWireOpcodeClass::Draw) {
          if (!validated && payload.size() < sizeof(D9CCommandChunkWireDrawHeader)) {
            return false;
          }
          D9CCommandChunkWireDrawHeader drawHdr{};
          std::memcpy(&drawHdr, payload.data(), sizeof(drawHdr));
          if (!validated) {
            const std::uint64_t tableEnd = static_cast<std::uint64_t>(drawHdr.sectionTableOffset) +
                                           static_cast<std::uint64_t>(drawHdr.sectionCount) *
                                               sizeof(D9CCommandChunkWireSectionDesc);
            if (drawHdr.reserved0 || drawHdr.sectionCount > D9C_COMMAND_CHUNK_SECTION_COUNT ||
                drawHdr.sectionTableOffset < sizeof(drawHdr) || drawHdr.sectionTableOffset % 4u ||
                tableEnd > payload.size() || drawHdr.sectionPayloadOffset < tableEnd ||
                drawHdr.sectionPayloadOffset % 4u ||
                drawHdr.sectionPayloadOffset > payload.size()) {
              return false;
            }
          }

          bool sharedUp = false;
          const auto* secDescs = reinterpret_cast<const D9CCommandChunkWireSectionDesc*>(
              payload.data() + drawHdr.sectionTableOffset);
          for (unsigned sec = 0u; sec < drawHdr.sectionCount; ++sec) {
            D9CCommandChunkWireSectionDesc desc{};
            if (validated) {
              desc = secDescs[sec];
              if (desc.kind >= 32u || (detail::kDagRelevantSectionMask & (1u << desc.kind)) == 0u) {
                continue;
              }
            } else {
              std::memcpy(&desc, secDescs + sec, sizeof(desc));
              const auto* rule = d3d9::sectionRule(desc.kind);
              if (!rule || desc.elementSize != rule->elementSize || desc.count > rule->maxCount ||
                  !desc.count || desc.payloadOffset > payload.size() ||
                  desc.byteSize > payload.size() - desc.payloadOffset) {
                return false;
              }
              if (rule->ruleFlags & (d3d9::SectionRuleConstantRange | d3d9::SectionRuleRawBytes)) {
                continue;
              }
              if (desc.byteSize != static_cast<std::uint64_t>(desc.count) * desc.elementSize) {
                return false;
              }
              if (desc.kind >= 32u || (detail::kDagRelevantSectionMask & (1u << desc.kind)) == 0u) {
                continue;
              }
            }
            const std::byte* const secData = payload.data() + desc.payloadOffset;
            switch (desc.kind) {
              case D9C_COMMAND_CHUNK_SECTION_UMA_CONST_BANK:
                if (!inLookahead) st.lastUmaConstEnd = i + 1u;
                break;
              case D9C_COMMAND_CHUNK_SECTION_UMA_UP:
                sharedUp = true;
                break;
              case D9C_COMMAND_CHUNK_SECTION_RENDER_STATE: {
                bool colorWriteChanged = false;
                bool stencilChanged = false;
                for (unsigned e = 0u; e < desc.count; ++e) {
                  D9CCommandChunkWireRenderState rs{};
                  std::memcpy(&rs, secData + e * sizeof(rs), sizeof(rs));
                  if (rs.state >= 256u ||
                      (kRelevantRsMask[rs.state >> 6u] & (1ull << (rs.state & 63u))) == 0u) {
                    continue;
                  }
                  switch (rs.state) {
                    case core::RS_Z_ENABLE:
                      st.zEnable = (rs.value != 0u);
                      break;
                    case core::RS_Z_WRITE_ENABLE:
                      st.zWriteEnable = (rs.value != 0u);
                      break;
                    case core::RS_Z_FUNC:
                      st.zFunc = rs.value;
                      break;
                    case core::RS_CULL_MODE:
                      st.cullMode = rs.value;
                      stencilChanged = true;
                      break;
                    case core::RS_STENCIL_ENABLE:
                      st.stencilEnable = (rs.value != 0u);
                      stencilChanged = true;
                      break;
                    case core::RS_STENCIL_WRITEMASK:
                      st.stencilWriteMask = rs.value;
                      stencilChanged = true;
                      break;
                    case core::RS_STENCIL_FAIL:
                      st.stencilFail = rs.value;
                      stencilChanged = true;
                      break;
                    case core::RS_STENCIL_ZFAIL:
                      st.stencilZFail = rs.value;
                      stencilChanged = true;
                      break;
                    case core::RS_STENCIL_PASS:
                      st.stencilPass = rs.value;
                      stencilChanged = true;
                      break;
                    case core::RS_TWO_SIDED_STENCIL_MODE:
                      st.twoSidedStencil = (rs.value != 0u);
                      stencilChanged = true;
                      break;
                    case core::RS_STENCIL_CCW_FAIL:
                      st.ccwStencilFail = rs.value;
                      stencilChanged = true;
                      break;
                    case core::RS_STENCIL_CCW_ZFAIL:
                      st.ccwStencilZFail = rs.value;
                      stencilChanged = true;
                      break;
                    case core::RS_STENCIL_CCW_PASS:
                      st.ccwStencilPass = rs.value;
                      stencilChanged = true;
                      break;
                    case core::RS_SCISSOR_TEST_ENABLE:
                      st.scissorEnabled = (rs.value != 0u);
                      break;
                    case core::RS_SRGB_WRITE_ENABLE:
                      st.srgbWriteEnable = (rs.value != 0u);
                      break;
                    case core::RS_COLOR_WRITE_ENABLE:
                      st.colorWriteEnable[0] = rs.value;
                      colorWriteChanged = true;
                      break;
                    case core::RS_COLOR_WRITE_ENABLE1:
                      st.colorWriteEnable[1] = rs.value;
                      colorWriteChanged = true;
                      break;
                    case core::RS_COLOR_WRITE_ENABLE2:
                      st.colorWriteEnable[2] = rs.value;
                      colorWriteChanged = true;
                      break;
                    case core::RS_COLOR_WRITE_ENABLE3:
                      st.colorWriteEnable[3] = rs.value;
                      colorWriteChanged = true;
                      break;
                    default:
                      break;
                  }
                }
                if (colorWriteChanged) recomputeDrawColorMask();
                if (stencilChanged) st.writesStencilNow = drawWritesStencil();
                break;
              }
              case D9C_COMMAND_CHUNK_SECTION_TEXTURE: {
                for (unsigned e = 0u; e < desc.count; ++e) {
                  D9CCommandChunkWireTextureBinding tb{};
                  std::memcpy(&tb, secData + e * sizeof(tb), sizeof(tb));
                  if (!validated && (tb.slot >= st.textures.size() || tb.reserved0 ||
                                     !validHandleEntry(tb.valid, tb.handleIndex))) {
                    return false;
                  }
                  if (!tb.valid) continue;
                  const auto h = decodeHandle(tb.valid, tb.handleIndex);
                  const std::uint32_t bit = 1u << tb.slot;
                  if (st.textures[tb.slot] != h) {
                    st.textures[tb.slot] = h;
                    st.passHazardCheckedSlotMask &= ~bit;
                    st.passRecordedTexSlotMask &= ~bit;
                    st.passSlotPreRejectCheckedMask &= ~bit;
                  }
                  if (h)
                    st.nonNullTexMask |= bit;
                  else
                    st.nonNullTexMask &= ~bit;
                }
                break;
              }
              case D9C_COMMAND_CHUNK_SECTION_SHADER: {
                for (unsigned e = 0u; e < desc.count; ++e) {
                  D9CCommandChunkWireShaderBinding sb{};
                  std::memcpy(&sb, secData + e * sizeof(sb), sizeof(sb));
                  if (!validated && (sb.stage > 1u || sb.reserved0 ||
                                     !validHandleEntry(sb.valid, sb.handleIndex))) {
                    return false;
                  }
                  if (!sb.valid) continue;
                  const auto h = decodeHandle(sb.valid, sb.handleIndex);
                  if (sb.stage == 0u) {
                    if (st.vs != h) {
                      st.vs = h;
                      st.passSlotPreRejectCheckedMask = 0u;
                    }
                  } else {
                    if (st.ps != h) {
                      st.ps = h;
                      st.passSlotPreRejectCheckedMask = 0u;
                    }
                  }
                }
                break;
              }
              case D9C_COMMAND_CHUNK_SECTION_RENDER_TARGET: {
                for (unsigned e = 0u; e < desc.count; ++e) {
                  D9CCommandChunkWireRenderTargetBinding rtb{};
                  std::memcpy(&rtb, secData + e * sizeof(rtb), sizeof(rtb));
                  if (!validated && (rtb.slot >= st.rts.size() || rtb.reserved0 ||
                                     !validHandleEntry(rtb.valid, rtb.handleIndex))) {
                    return false;
                  }
                  if (!rtb.valid) continue;
                  const auto h = decodeHandle(rtb.valid, rtb.handleIndex);
                  st.rts[rtb.slot] = h;
                  if (h)
                    st.boundRtMask |= static_cast<std::uint8_t>(1u << rtb.slot);
                  else
                    st.boundRtMask &= static_cast<std::uint8_t>(~(1u << rtb.slot));
                }
                recomputeDrawColorMask();
                st.rtsMatchOpen = st.passOpen && (st.openRts == st.rts);
                break;
              }
              case D9C_COMMAND_CHUNK_SECTION_DEPTH_STENCIL: {
                for (unsigned e = 0u; e < desc.count; ++e) {
                  D9CCommandChunkWireDepthStencilBinding dsb{};
                  std::memcpy(&dsb, secData + e * sizeof(dsb), sizeof(dsb));
                  if (!validated && !validHandleEntry(dsb.valid, dsb.handleIndex)) {
                    return false;
                  }
                  if (!dsb.valid) continue;
                  st.ds = decodeHandle(dsb.valid, dsb.handleIndex);
                }
                break;
              }
              case D9C_COMMAND_CHUNK_SECTION_VIEWPORT: {
                std::memcpy(&st.vp, secData + (desc.count - 1u) * sizeof(st.vp), sizeof(st.vp));
                break;
              }
              case D9C_COMMAND_CHUNK_SECTION_SCISSOR: {
                std::memcpy(&st.sc, secData + (desc.count - 1u) * sizeof(st.sc), sizeof(st.sc));
                break;
              }
              case D9C_COMMAND_CHUNK_SECTION_TEXTURE_STAGE_STATE: {
                for (unsigned e = 0u; e < desc.count; ++e) {
                  D9CDrawPacketTextureStageState tss{};
                  std::memcpy(&tss, secData + e * sizeof(tss), sizeof(tss));
                  if (tss.stage >= 8u || tss.type != core::TSS_COLOR_OP) continue;
                  st.tssColorOp[tss.stage] = tss.value;
                }
                st.ffpStageMask = computeFfpStageMask();
                break;
              }
              default:
                break;
            }
          }

          if (kind == DirectWireOpcodeClass::ApplyState || kind == DirectWireOpcodeClass::Draw) {
            if constexpr (kHasFullscreenOverwriteFn) {
              if (useFsScratch) {
                const bool applied =
                    validated ? fsScratch->applyValidatedSparseSections(payload, curHandles)
                              : fsScratch->applySparseSections(payload, curHandles);
                if (!applied) useFsScratch = false;
              }
            }
          }

          if (kind == DirectWireOpcodeClass::Draw) {
            const std::uint8_t boundRtMask = st.boundRtMask;
            const std::uint8_t drawColorMask = st.drawColorMask;
            const bool writesStencilNow = st.writesStencilNow;
            if (isDeadDrawState(true, boundRtMask, static_cast<bool>(st.ds), drawColorMask,
                                st.zEnable, st.zWriteEnable, writesStencilNow,
                                hasActiveOcclusion())) {
              continue;
            }
            const std::uint32_t ffpKey = st.ps ? 0u : st.ffpStageMask;
            if (!st.hasLastShaderSampledMask || st.vs != st.lastMaskVs || st.ps != st.lastMaskPs ||
                ffpKey != st.lastMaskFfp) {
              st.lastMaskVs = st.vs;
              st.lastMaskPs = st.ps;
              st.lastMaskFfp = ffpKey;
              if (st.ps) {
                auto& sme = dagShaderMaskCache_[((st.vs.value * 17ull) ^ st.ps.value) &
                                                (kDagShaderMaskSlots - 1u)];
                if (sme.gen == curGen && sme.vs == st.vs.value && sme.ps == st.ps.value) {
                  st.lastShaderSampledMask = sme.mask;
                  st.lastShaderPreInfo = sme.preInfo;
                } else {
                  const std::uint32_t m =
                      resolveSampledMaskForShaders(st.vs, st.ps, st.ffpStageMask);
                  FusionConsumerShaderPreInfo pi{};
                  if constexpr (kHasResolveShaderConsumerPreInfoFn) {
                    pi = resolveShaderConsumerPreInfo(st.vs, st.ps);
                  }
                  sme = {.vs = st.vs.value,
                         .ps = st.ps.value,
                         .mask = m,
                         .gen = curGen,
                         .preInfo = pi};
                  st.lastShaderSampledMask = m;
                  st.lastShaderPreInfo = pi;
                }
              } else {
                st.lastShaderSampledMask =
                    resolveSampledMaskForShaders(st.vs, st.ps, st.ffpStageMask);
                if constexpr (kHasResolveShaderConsumerPreInfoFn) {
                  st.lastShaderPreInfo = resolveShaderConsumerPreInfo(st.vs, st.ps);
                } else {
                  st.lastShaderPreInfo = {};
                }
              }
              st.hasLastShaderSampledMask = true;
            }
            const std::uint32_t sampledMask = st.nonNullTexMask & st.lastShaderSampledMask;
            bool hazard = false;
            if (st.passOpen && st.openWrites.count != 0u && sampledMask != 0u) {
              auto mask = sampledMask & ~st.passHazardCheckedSlotMask;
              while (mask != 0u && !hazard) {
                const unsigned slot = static_cast<unsigned>(std::countr_zero(mask));
                mask &= (mask - 1u);
                hazard =
                    hasActivePassRawHazard(st.openWrites, resolveDagTexOwningId(st.textures[slot]));
              }
              if (!hazard) {
                st.passHazardCheckedSlotMask |= sampledMask;
              }
            }
            const bool drawUsesDepth = drawActuallyUsesDepth();
            const bool needsReopen = st.preexistingOpen &&
                                     (initialState.needsDsReopen(drawUsesDepth, st.stencilEnable) ||
                                      initialState.needsColorReopen(drawColorMask));
            const bool needDs = !omitUnusedDsPass || drawUsesDepth || st.stencilEnable;
            const bool dsIncompatible = st.openDs ? (st.openDs != st.ds || needsReopen)
                                                  : (needDs && static_cast<bool>(st.ds));
            const bool changed =
                st.passOpen &&
                (!st.rtsMatchOpen || dsIncompatible ||
                 (st.preexistingOpen && initialState.needsColorReopen(drawColorMask)) ||
                 st.openSrgbWrite != st.srgbWriteEnable);
            if (hazard || changed) {
              closeVirtualPass(false, false);
              if (perNRecordsEnabled && perNMidChunkCap && drawsInWindow >= perNMidChunkCap) {
                if (!flushPendingClearEvent(i, inLookahead)) return false;
                drawsInWindow = 0u;
              }
            }
            bool pendingClearHazard = false;
            if (st.pendingClear.aspects && sampledMask != 0u) {
              ActivePassWriteTextures clearWrites{};
              if (st.pendingClear.aspects & 1u) {
                for (auto rt : st.pendingClear.renderTargets) {
                  if (rt && clearWrites.count < clearWrites.owningTextures.size()) {
                    clearWrites.owningTextures[clearWrites.count++] = resolveOwningTexId(rt);
                  }
                }
              }
              if ((st.pendingClear.aspects & (2u | 4u)) && st.pendingClear.depthStencil &&
                  clearWrites.count < clearWrites.owningTextures.size()) {
                clearWrites.owningTextures[clearWrites.count++] =
                    resolveOwningTexId(st.pendingClear.depthStencil);
              }
              if (clearWrites.count != 0u) {
                auto mask = sampledMask;
                while (mask != 0u && !pendingClearHazard) {
                  const unsigned slot = static_cast<unsigned>(std::countr_zero(mask));
                  mask &= (mask - 1u);
                  pendingClearHazard =
                      hasActivePassRawHazard(clearWrites, resolveDagTexOwningId(st.textures[slot]));
                }
              }
            }
            if (st.pendingClear.aspects &&
                (st.pendingClear.renderTargets != st.rts || st.pendingClear.depthStencil != st.ds ||
                 pendingClearHazard)) {
              if (!flushPendingClearEvent(i, inLookahead)) return false;
            }
            if (!st.passOpen) {
              core::Handle passDs = st.ds;
              const bool pendingNeedsDs =
                  st.pendingClear.aspects != 0u && ((st.pendingClear.aspects & (2u | 4u)) != 0u);
              if (passDs && !needDs && !pendingNeedsDs && boundRtMask != 0u) {
                const auto colorFacts = resolveClearFacts(st.rts, {}, 1u, st.vp, st.sc, false);
                if ((colorFacts.backingPresentAspects & 1u) != 0u) {
                  passDs = {};
                }
              }

              const std::uint32_t evIdx = allocEvent();
              if (evIdx == kInvalidIndex) return false;
              DagEvent& passEv = events_[evIdx];
              passEv.kind = EventKind::Pass;
              passEv.firstDrawRecordIndex = i;
              if (!inLookahead) {
                passEv.firstSegmentRecordIndex = st.nextSegmentStart;
                passEv.endSegmentRecordIndex = i + 1u;
                passEv.hasPrefixQuery = st.lastQueryEnd > st.nextSegmentStart;
                passEv.hasUmaConstBank = st.lastUmaConstEnd > st.nextSegmentStart;
              }
              passEv.pendingClearAspects = st.pendingClear.aspects;
              passEv.colorWrittenMask = drawColorMask;
              passEv.usesDepth = drawUsesDepth || ((st.pendingClear.aspects & 2u) != 0u);
              passEv.usesStencil = st.stencilEnable || ((st.pendingClear.aspects & 4u) != 0u);
              passEv.writesDepth =
                  (st.zEnable && st.zWriteEnable) || ((st.pendingClear.aspects & 2u) != 0u);
              passEv.writesStencil = writesStencilNow || ((st.pendingClear.aspects & 4u) != 0u);
              passEv.srgbWriteEnable = st.srgbWriteEnable;
              passEv.isLookahead = inLookahead;

              ActivePassWriteTextures writes{};
              for (std::size_t s = 0u; s < st.rts.size(); ++s) {
                if (!st.rts[s]) continue;
                passEv.boundRtHandles[s] = st.rts[s].value;
                const std::uint64_t id = resolveOwningTexId(st.rts[s]);
                if (id == 0u) continue;
                passEv.rtHandles[s] = st.rts[s].value;
                passEv.rtOwningTex[s] = id;
                if (!trackSurface(st.rts[s].value, id, surfaceDiscardMask(st.rts[s]))) return false;
                if (writes.count < writes.owningTextures.size()) {
                  writes.owningTextures[writes.count++] = id;
                }
              }
              if (passDs) {
                const std::uint64_t dsId = resolveOwningTexId(passDs);
                passEv.dsHandle = passDs.value;
                passEv.dsOwningTex = dsId;
                if (!trackSurface(passDs.value, dsId, surfaceDiscardMask(passDs))) return false;
                if (writes.count < writes.owningTextures.size()) {
                  writes.owningTextures[writes.count++] = dsId;
                }
              }
              if constexpr (kHasFullscreenOverwriteFn) {
                const bool isUpDraw = (rec.type == D9C_COMMAND_RECORD_DRAW_PRIMITIVE_UP ||
                                       rec.type == D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE_UP);
                const bool isIndexedVbDraw =
                    (rec.type == D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE);
                const bool geomUntouched =
                    isUpDraw ||
                    (!uploadedBufferOverflow && !isBufferUploaded(fsScratch->streams[0].handle) &&
                     (!isIndexedVbDraw || !isBufferUploaded(fsScratch->indexBuffer)));
                if (useFsScratch && geomUntouched &&
                    (drawHdr.primitiveType == 4u || drawHdr.primitiveType == 5u) &&
                    (drawHdr.primitiveCount == 1u || drawHdr.primitiveCount == 2u)) {
                  std::span<const std::byte> upV{};
                  std::span<const std::byte> upI{};
                  if (isUpDraw) {
                    bool upOk = true;
                    std::span<const std::byte> candV{};
                    std::span<const std::byte> candI{};
                    for (unsigned sec = 0u; sec < drawHdr.sectionCount; ++sec) {
                      D9CCommandChunkWireSectionDesc desc{};
                      std::memcpy(&desc, secDescs + sec, sizeof(desc));
                      if (desc.kind == D9C_COMMAND_CHUNK_SECTION_UP_VERTEX_DATA) {
                        candV = payload.subspan(desc.payloadOffset, desc.byteSize);
                      } else if (desc.kind == D9C_COMMAND_CHUNK_SECTION_UP_INDEX_DATA) {
                        candI = payload.subspan(desc.payloadOffset, desc.byteSize);
                      } else if (desc.kind == D9C_COMMAND_CHUNK_SECTION_UMA_UP) {
                        if constexpr (kHasResolveSharedUpFn) {
                          D9CCommandChunkWireUmaUp up{};
                          if (desc.byteSize < sizeof(up)) {
                            upOk = false;
                            break;
                          }
                          std::memcpy(&up, payload.data() + desc.payloadOffset, sizeof(up));
                          if (!resolveSharedUp(up, candV, candI)) {
                            upOk = false;
                            break;
                          }
                        } else {
                          upOk = false;
                          break;
                        }
                      }
                    }
                    if (upOk) {
                      upV = candV;
                      upI = candI;
                    }
                  }
                  const PendingClearState* pendingPtr =
                      st.pendingClear.aspects != 0u ? &st.pendingClear : nullptr;
                  const std::uint8_t ov = resolveFullscreenOverwrite(
                      *fsScratch, rec.type, drawHdr, curBufferSnapshots, upV, upI, pendingPtr);
                  std::uint8_t presentMask = 0u;
                  for (std::size_t s = 0u; s < passEv.rtHandles.size(); ++s) {
                    if (passEv.rtHandles[s] != 0u &&
                        !isAliasedAttachment(passEv, passEv.rtOwningTex[s])) {
                      presentMask |= static_cast<std::uint8_t>(1u << s);
                    }
                  }
                  passEv.fullOverwriteColorMask = static_cast<std::uint8_t>(ov & presentMask);
                  passEv.fullOverwriteDepth =
                      (passDs && !isAliasedAttachment(passEv, passEv.dsOwningTex) &&
                       (ov & 0x10u) != 0u);
                }
              }

              st.activePassEventIndex = evIdx;
              st.preexistingOpen = false;
              st.passOpen = true;
              st.rtsMatchOpen = true;
              st.openRts = st.rts;
              st.openDs = passDs;
              st.openSrgbWrite = st.srgbWriteEnable;
              st.openWrites = writes;
              st.passHazardCheckedSlotMask = 0u;
              st.passRecordedTexSlotMask = 0u;
              st.passSlotPreRejectCheckedMask = 0u;
              st.pendingClear.reset();
            } else if (st.activePassEventIndex != kInvalidIndex) {
              auto& passEv = events_[st.activePassEventIndex];
              if (!inLookahead && !passEv.isLookahead) {
                passEv.endSegmentRecordIndex = i + 1u;
                passEv.hasUmaConstBank = st.lastUmaConstEnd > passEv.firstSegmentRecordIndex;
              } else if (!passEv.isLookahead) {
                passEv.continuesInLookahead = true;
              }
              // Handled queries also count toward a physical record limit.
              // Even a query in an earlier pass can move a split between
              // otherwise compatible draws in the current pass.
              const bool shiftedLimit = perNRecordsEnabled && !inLookahead && st.lastQueryEnd != 0u;
              passEv.continuesAfterQuery |= passEv.hitQuery || shiftedLimit;
              passEv.colorWrittenMask |= drawColorMask;
              passEv.usesDepth = passEv.usesDepth || drawUsesDepth;
              passEv.usesStencil = passEv.usesStencil || st.stencilEnable;
              passEv.writesDepth = passEv.writesDepth || (st.zEnable && st.zWriteEnable);
              passEv.writesStencil = passEv.writesStencil || writesStencilNow;
            }

            if (st.activePassEventIndex != kInvalidIndex) {
              auto& passEv = events_[st.activePassEventIndex];
              passEv.hasSharedUp |= sharedUp;
              if constexpr (kHasResolveShaderConsumerPreInfoFn) {
                passEv.consumerShaderPreReject = generated::tbdrCombineConsumerPreRejectOrd(
                    passEv.consumerShaderPreReject, st.lastShaderPreInfo.wholePassPreReject == 1u,
                    st.lastShaderPreInfo.wholePassPreReject == 2u);
              }
              const std::uint32_t badAnySlotMask =
                  static_cast<std::uint32_t>(st.lastShaderPreInfo.badPsCoordSlotMask) |
                  st.lastShaderPreInfo.badVsSlotMask;
              const std::uint32_t slotsToVisit =
                  (sampledMask & ~st.passRecordedTexSlotMask) |
                  ((sampledMask & badAnySlotMask) & ~st.passSlotPreRejectCheckedMask);
              if (slotsToVisit != 0u) {
                if (!recordSampledTextures(passEv, slotsToVisit,
                                           st.lastShaderPreInfo.badPsCoordSlotMask,
                                           st.lastShaderPreInfo.badVsSlotMask)) {
                  return false;
                }
                st.passRecordedTexSlotMask |= slotsToVisit;
              }
              st.passSlotPreRejectCheckedMask |= sampledMask;
            } else if (st.preexistingOpen && sampledMask != 0u) {
              // Continuing an already-open pass from a previous chunk.
            }

            ++drawsInWindow;
            const bool more = (i + 1u) < curRecordCount;
            if (more && perNRecordsEnabled && perNMidChunkCap && drawsInWindow >= perNMidChunkCap) {
              closeVirtualPass(true, false);
              if (!flushPendingClearEvent(i, inLookahead)) return false;
              drawsInWindow = 0u;
            }
          }
          continue;
        }

        if (kind == DirectWireOpcodeClass::Clear) {
          if (payload.size() < sizeof(D9CCommandChunkWireClear)) return false;
          D9CCommandChunkWireClear clear{};
          std::memcpy(&clear, payload.data(), sizeof(clear));
          if (clear.rectOffset > payload.size() ||
              clear.rectCount > (payload.size() - clear.rectOffset) / sizeof(D9CRect)) {
            return false;
          }
          const std::span<const D9CRect> clearRects(
              reinterpret_cast<const D9CRect*>(payload.data() + clear.rectOffset), clear.rectCount);
          const std::array<core::Handle, 4> clearRts =
              (clear.flags & 1u) == 0u ? std::array<core::Handle, 4>{} : st.rts;
          const core::Handle clearDs = (clear.flags & (2u | 4u)) == 0u ? core::Handle{} : st.ds;
          auto facts =
              resolveClearFacts(st.rts, st.ds, clear.flags, st.vp, st.sc, st.scissorEnabled);
          bool anyRectCoversFull = false;
          if constexpr (!std::is_same_v<std::decay_t<ResolveClearRectsCoverFn>, std::nullptr_t>) {
            if (clear.rectCount > 0u) {
              anyRectCoversFull = resolveClearRectsCover(clearRts, clearDs, clear.flags, st.vp,
                                                         st.sc, st.scissorEnabled, clearRects);
            }
          }
          facts.rectCount = clear.rectCount;
          facts.anyRectCoversFull = anyRectCoversFull;
          facts.activePassOpen = false;
          const bool fullCover = generated::clearCoversFullAttachment(
              clear.rectCount, anyRectCoversFull, facts.viewportCoversAttachment,
              facts.scissorEnabled, facts.scissorCoversAttachment);
          const bool wantColor = (clear.flags & 1u) != 0u;
          const bool wantDepth = (clear.flags & 2u) != 0u;
          const bool wantStencil = (clear.flags & 4u) != 0u;
          std::uint8_t openLiveAspects = 0u;
          if (st.passOpen && st.activePassEventIndex != kInvalidIndex) {
            const auto& openEv = events_[st.activePassEventIndex];
            for (std::size_t s = 0u; s < st.openRts.size(); ++s) {
              if (!st.openRts[s]) continue;
              const std::uint8_t bit = static_cast<std::uint8_t>(1u << s);
              const bool omitted = st.preexistingOpen
                                       ? ((initialState.openColorOmittedMask & bit) != 0u)
                                       : ((openEv.colorWrittenMask & bit) == 0u &&
                                          (openEv.pendingClearAspects & 1u) == 0u &&
                                          (st.openDs || (st.openRts.size() > 1u)));
              if (!omitted) openLiveAspects |= 1u;
            }
            if (st.openDs) {
              if (st.preexistingOpen ? initialState.openDsHasDepth : openEv.usesDepth) {
                openLiveAspects |= 2u;
              }
              if (st.preexistingOpen ? initialState.openDsHasStencil : openEv.usesStencil) {
                openLiveAspects |= 4u;
              }
            }
          }
          const bool colorOk =
              !wantColor ||
              (st.rtsMatchOpen && (facts.backingPresentAspects & 1u) != 0u &&
               (!st.preexistingOpen || !initialState.needsColorReopen(st.boundRtMask)));
          const bool depthOk = !wantDepth || (st.openDs && st.openDs == st.ds &&
                                              (facts.backingPresentAspects & 2u) != 0u &&
                                              facts.preservesUnclearedAspects &&
                                              (!st.preexistingOpen || initialState.openDsHasDepth));
          const bool stencilOk =
              !wantStencil ||
              (st.openDs && st.openDs == st.ds && (facts.backingPresentAspects & 4u) != 0u &&
               facts.preservesUnclearedAspects &&
               (!st.preexistingOpen ||
                (initialState.openDsHasStencil && !initialState.openUnwrittenStencilElided)));
          const bool noReadOnlyDs = !(wantDepth || wantStencil) ||
                                    (!st.preexistingOpen || !initialState.openDsHazardReadOnly);
          const bool noMixedSrgb =
              !wantColor ||
              !(st.openSrgbWrite && (st.preexistingOpen ? initialState.openColorHasMixedSrgb
                                                        : facts.hasMixedSrgbCapability));
          const bool canInPass =
              generated::canEmitInPassClearGuard(generated::InPassClearGuardInput{
                  .tbdr = inPassClearSupported,
                  .passOpen = st.passOpen && st.activePassEventIndex != kInvalidIndex,
                  .fusedSubpassActive = false,
                  .hasActiveOcclusion = hasActiveOcclusion(),
                  .validAspectMask = clear.flags != 0u && (clear.flags & ~7u) == 0u,
                  .colorOk = colorOk,
                  .depthOk = depthOk,
                  .stencilOk = stencilOk,
                  .noReadOnlyDsConflict = noReadOnlyDs,
                  .noMixedSrgbConflict = noMixedSrgb,
              });
          const auto action = generated::decideClearLoweringAction(generated::ClearLoweringInput{
              .tbdr = inPassClearSupported,
              .passOpen = st.passOpen,
              .fullCover = fullCover,
              .preservesUncleared = facts.preservesUnclearedAspects,
              .requestedAspects = facts.requestedAspects,
              .backingPresentAspects = facts.backingPresentAspects,
              .openLiveAspects = openLiveAspects,
              .canInPassDraw = canInPass,
          });
          if (action == generated::ClearLoweringAction::InPassClearDraw) {
            auto& passEv = events_[st.activePassEventIndex];
            passEv.hasInPassClear = true;
            if (!inLookahead && !passEv.isLookahead) {
              passEv.endSegmentRecordIndex = i + 1u;
            } else if (!passEv.isLookahead) {
              passEv.continuesInLookahead = true;
            }
            if (wantColor) {
              passEv.colorWrittenMask |= st.boundRtMask;
            }
            if (wantDepth) {
              passEv.usesDepth = true;
              passEv.writesDepth = true;
            }
            if (wantStencil) {
              passEv.usesStencil = true;
              passEv.writesStencil = true;
            }
            continue;
          }
          const bool wasOpen = st.passOpen;
          closeVirtualPass(false, false);
          const bool more = (i + 1u) < curRecordCount;
          if (wasOpen && more && perNRecordsEnabled && perNMidChunkCap &&
              drawsInWindow >= perNMidChunkCap) {
            if (!flushPendingClearEvent(i, inLookahead)) return false;
            drawsInWindow = 0u;
          }

          const bool coalescable = canCoalescePendingClear(facts);
          if (!coalescable || !st.pendingClear.canCoalesce(facts, st.rts, st.ds)) {
            if (!flushPendingClearEvent(i, inLookahead)) return false;
          }
          if (coalescable) {
            (void)st.pendingClear.coalesce(facts, clear, st.rts, st.ds);
            continue;
          }

          const std::uint32_t evIdx = allocEvent();
          if (evIdx == kInvalidIndex) return false;
          DagEvent& clearEv = events_[evIdx];
          clearEv.kind = EventKind::Clear;
          clearEv.isLookahead = inLookahead;
          if (!inLookahead) {
            clearEv.firstSegmentRecordIndex = st.nextSegmentStart;
            clearEv.endSegmentRecordIndex = i + 1u;
            st.nextSegmentStart = i + 1u;
          }
          for (std::size_t s = 0u; s < st.rts.size(); ++s) {
            if (!st.rts[s]) continue;
            const std::uint64_t id = resolveOwningTexId(st.rts[s]);
            clearEv.rtHandles[s] = st.rts[s].value;
            clearEv.rtOwningTex[s] = id;
            if (!trackSurface(st.rts[s].value, id, surfaceDiscardMask(st.rts[s]))) return false;
          }
          if (st.ds) {
            const std::uint64_t dsId = resolveOwningTexId(st.ds);
            clearEv.dsHandle = st.ds.value;
            clearEv.dsOwningTex = dsId;
            if (!trackSurface(st.ds.value, dsId, surfaceDiscardMask(st.ds))) return false;
          }
          const std::uint8_t fullDiscardable = static_cast<std::uint8_t>(
              (facts.requestedAspects & facts.backingPresentAspects) & 7u);
          if (fullCover && facts.preservesUnclearedAspects) {
            clearEv.clearFullCoverageMask = fullDiscardable;
          } else {
            clearEv.clearPartialReadMask = static_cast<std::uint8_t>(clear.flags & 7u);
          }
          continue;
        }

        if (kind == DirectWireOpcodeClass::Query) {
          // Track BEGIN(2) / END(1) query scopes conservatively for Gate 3 dead-draw
          // gating so occlusion-counted draws are never skipped.
          if (payload.size() >= sizeof(D9CCommandChunkWireQueryIssue)) {
            D9CCommandChunkWireQueryIssue qi{};
            std::memcpy(&qi, payload.data(), sizeof(qi));
            const std::uint64_t qh = (!curHandles.empty() &&
                                      qi.queryHandleIndex != D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX &&
                                      qi.queryHandleIndex < curHandles.size())
                                         ? curHandles[qi.queryHandleIndex].handle.value
                                         : 0u;
            if ((qi.flags & 2u) != 0u) {
              if (qh == 0u) {
                st.occlusionQueryUnknown = true;
              } else {
                bool found = false;
                for (std::uint8_t k = 0u; k < st.activeOccCount; ++k) {
                  if (st.activeOccQueries[k] == qh) {
                    found = true;
                    break;
                  }
                }
                if (!found) {
                  if (st.activeOccCount < st.activeOccQueries.size()) {
                    st.activeOccQueries[st.activeOccCount++] = qh;
                  } else {
                    st.occlusionQueryUnknown = true;
                  }
                }
              }
            } else if ((qi.flags & 1u) != 0u && qh != 0u) {
              for (std::uint8_t k = 0u; k < st.activeOccCount; ++k) {
                if (st.activeOccQueries[k] == qh) {
                  st.activeOccQueries[k] = st.activeOccQueries[--st.activeOccCount];
                  break;
                }
              }
            }
          } else {
            st.occlusionQueryUnknown = true;
          }
          // A query after the last draw can belong to the preceding physical
          // pass yet fall inside the next segment's pre-draw record range.
          if (!inLookahead) st.lastQueryEnd = i + 1u;
          // The query itself never reads attachment data. A later compatible
          // draw can still reload it if visibility setup forces a physical close.
          if (inPassQuerySupported && st.passOpen && st.activePassEventIndex != kInvalidIndex) {
            events_[st.activePassEventIndex].hitQuery = true;
            continue;
          }
          const bool boundary = st.passOpen || st.pendingClear.aspects != 0u;
          closeVirtualPass(false, true);
          if (!flushPendingClearEvent(i, inLookahead)) return false;
          const bool more = (i + 1u) < curRecordCount;
          if (more && boundary && perNRecordsEnabled && perNMidChunkCap &&
              drawsInWindow >= perNMidChunkCap) {
            drawsInWindow = 0u;
          }
          continue;
        }

        if (kind == DirectWireOpcodeClass::Present) {
          if (!inLookahead) st.hasPresent = true;
          closeVirtualPass(false, false);
          if (!flushPendingClearEvent(i, inLookahead)) return false;
          const bool more = (i + 1u) < curRecordCount;
          if (more && perNRecordsEnabled && perNMidChunkCap && drawsInWindow >= perNMidChunkCap) {
            drawsInWindow = 0u;
          }
          std::uint64_t presentSrcOwningId = 0u;
          std::uint64_t presentSrcHandle = 0u;
          bool presentSrcMsaa = false;
          if (payload.size() >= sizeof(D9CCommandChunkWirePresent)) {
            D9CCommandChunkWirePresent wirePresent{};
            std::memcpy(&wirePresent, payload.data(), sizeof(wirePresent));
            if (!curHandles.empty() &&
                wirePresent.sourceHandleIndex != D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX &&
                wirePresent.sourceHandleIndex < curHandles.size()) {
              const core::Handle srcH = curHandles[wirePresent.sourceHandleIndex].handle;
              if (srcH) {
                presentSrcHandle = srcH.value;
                presentSrcOwningId = resolveOwningTexId(srcH);
                if constexpr (!std::is_same_v<std::decay_t<ResolveSurfaceIsMsaaFn>,
                                              std::nullptr_t>) {
                  presentSrcMsaa = resolveSurfaceIsMsaa(srcH);
                }
              }
            }
          }
          const std::uint32_t evIdx = allocEvent();
          if (evIdx == kInvalidIndex) return false;
          if (presentSrcOwningId != 0u) {
            DagEvent& presEv = events_[evIdx];
            presEv.kind = EventKind::Present;
            presEv.presentSourceOwningTex = presentSrcOwningId;
            presEv.presentSourceHandle = presentSrcHandle;
            presEv.presentSourceIsMsaa = presentSrcMsaa;
            presEv.autoDsHandle = initialState.autoDepthStencilHandle.value;
            presEv.discardDepthStencilOnPresent = initialState.discardDepthStencilOnPresent;
            presEv.discardBackbufferOnPresent = initialState.discardBackbufferOnPresent;
            presEv.isLookahead = inLookahead;
            if (!inLookahead) {
              presEv.firstSegmentRecordIndex = st.nextSegmentStart;
              presEv.endSegmentRecordIndex = i + 1u;
              st.nextSegmentStart = i + 1u;
            }
          } else {
            DagEvent& barrier = events_[evIdx];
            barrier.kind = EventKind::Barrier;
            barrier.isLookahead = inLookahead;
            if (!inLookahead) {
              barrier.firstSegmentRecordIndex = st.nextSegmentStart;
              barrier.endSegmentRecordIndex = i + 1u;
              st.nextSegmentStart = i + 1u;
            }
          }
          continue;
        }

        if (!inLookahead && kind == DirectWireOpcodeClass::Readback) {
          st.hasReadback = true;
        }
        closeVirtualPass(false, false);
        if (!flushPendingClearEvent(i, inLookahead)) return false;
        const bool more = (i + 1u) < curRecordCount;
        if (more && perNRecordsEnabled && perNMidChunkCap && drawsInWindow >= perNMidChunkCap) {
          drawsInWindow = 0u;
        }
        // For decodable SurfaceOp / texture-subresource upload records, track only
        // the touched source and destination owning textures instead of emitting a
        // global Barrier that nukes TBDR DontCare/Memoryless liveness on unrelated targets.
        bool emittedTargetedSurfaceOp = false;
        if ((kind == DirectWireOpcodeClass::SurfaceOp ||
             rec.type == D9C_COMMAND_RECORD_UPLOAD_TEXTURE_SUBRESOURCE) &&
            !curHandles.empty()) {
          auto resolveSurfaceIdx = [&](std::uint32_t idx) noexcept -> std::uint64_t {
            if (idx == D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX || idx >= curHandles.size()) return 0u;
            const core::Handle h = curHandles[idx].handle;
            return h ? resolveOwningTexId(h) : 0u;
          };
          auto resolveTexIdx = [&](std::uint32_t idx) noexcept -> std::uint64_t {
            if (idx == D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX || idx >= curHandles.size()) return 0u;
            const core::Handle h = curHandles[idx].handle;
            return h ? resolveSampledTexOwningId(h) : 0u;
          };
          auto resolveSurfaceHandle = [&](std::uint32_t idx) noexcept -> std::uint64_t {
            if (idx == D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX || idx >= curHandles.size()) return 0u;
            return curHandles[idx].handle.value;
          };
          std::uint64_t srcId = 0u;
          std::uint64_t dstId = 0u;
          std::uint64_t dstHandle = 0u;
          bool dstFullOverwrite = false;
          bool srcIsMsaaResolve = false;
          bool decoded = false;
          if (rec.type == D9C_COMMAND_RECORD_UPLOAD_TEXTURE_SUBRESOURCE &&
              payload.size() >= sizeof(D9CCommandRecordUploadTextureSubresource)) {
            D9CCommandRecordUploadTextureSubresource w{};
            std::memcpy(&w, payload.data(), sizeof(w));
            dstId = resolveTexIdx(w.textureHandleIndex);
            srcId = dstId;
            decoded = (dstId != 0u);
          } else if (rec.type == D9C_COMMAND_RECORD_STRETCH_RECT &&
                     payload.size() >= sizeof(D9CCommandChunkWireStretchRect)) {
            D9CCommandChunkWireStretchRect w{};
            std::memcpy(&w, payload.data(), sizeof(w));
            srcId = resolveSurfaceIdx(w.srcHandleIndex);
            dstId = resolveSurfaceIdx(w.dstHandleIndex);
            dstHandle = resolveSurfaceHandle(w.dstHandleIndex);
            dstFullOverwrite = (!w.hasDstRect && dstHandle != 0u && srcId != dstId);
            if constexpr (!std::is_same_v<std::decay_t<ResolveSurfaceIsMsaaFn>, std::nullptr_t>) {
              if (w.srcHandleIndex != D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX &&
                  w.srcHandleIndex < curHandles.size() && curHandles[w.srcHandleIndex].handle) {
                srcIsMsaaResolve = resolveSurfaceIsMsaa(curHandles[w.srcHandleIndex].handle);
              }
            }
            decoded = (srcId != 0u || dstId != 0u);
          } else if (rec.type == D9C_COMMAND_RECORD_COLOR_FILL &&
                     payload.size() >= sizeof(D9CCommandChunkWireColorFill)) {
            D9CCommandChunkWireColorFill w{};
            std::memcpy(&w, payload.data(), sizeof(w));
            dstId = resolveSurfaceIdx(w.surfaceHandleIndex);
            dstHandle = resolveSurfaceHandle(w.surfaceHandleIndex);
            dstFullOverwrite = (!w.hasRect && dstHandle != 0u);
            decoded = (dstId != 0u);
          } else if (rec.type == D9C_COMMAND_RECORD_UPDATE_SURFACE &&
                     payload.size() >= sizeof(D9CCommandChunkWireUpdateSurface)) {
            D9CCommandChunkWireUpdateSurface w{};
            std::memcpy(&w, payload.data(), sizeof(w));
            srcId = resolveSurfaceIdx(w.srcHandleIndex);
            dstId = resolveSurfaceIdx(w.dstHandleIndex);
            decoded = (srcId != 0u || dstId != 0u);
          } else if (rec.type == D9C_COMMAND_RECORD_UPDATE_TEXTURE &&
                     payload.size() >= sizeof(D9CCommandChunkWireUpdateTexture)) {
            D9CCommandChunkWireUpdateTexture w{};
            std::memcpy(&w, payload.data(), sizeof(w));
            srcId = resolveTexIdx(w.srcHandleIndex);
            dstId = resolveTexIdx(w.dstHandleIndex);
            decoded = (srcId != 0u || dstId != 0u);
          } else if (rec.type == D9C_COMMAND_RECORD_GENERATE_MIPMAPS &&
                     payload.size() >= sizeof(D9CCommandChunkWireGenerateMipmaps)) {
            D9CCommandChunkWireGenerateMipmaps w{};
            std::memcpy(&w, payload.data(), sizeof(w));
            srcId = resolveTexIdx(w.textureHandleIndex);
            dstId = srcId;
            decoded = (srcId != 0u);
          } else if (rec.type == D9C_COMMAND_RECORD_RESZ_DEPTH_RESOLVE &&
                     payload.size() >= sizeof(D9CCommandChunkWireReszDepthResolve)) {
            D9CCommandChunkWireReszDepthResolve w{};
            std::memcpy(&w, payload.data(), sizeof(w));
            srcId = resolveSurfaceIdx(w.msaaDepthHandleIndex);
            dstId = resolveTexIdx(w.intzDestHandleIndex);
            decoded = (srcId != 0u || dstId != 0u);
          }
          if (decoded) {
            if ((rec.type == D9C_COMMAND_RECORD_UPLOAD_TEXTURE_SUBRESOURCE ||
                 rec.type == D9C_COMMAND_RECORD_UPDATE_TEXTURE ||
                 rec.type == D9C_COMMAND_RECORD_UPDATE_SURFACE ||
                 rec.type == D9C_COMMAND_RECORD_STRETCH_RECT ||
                 rec.type == D9C_COMMAND_RECORD_COLOR_FILL ||
                 rec.type == D9C_COMMAND_RECORD_GENERATE_MIPMAPS ||
                 rec.type == D9C_COMMAND_RECORD_RESZ_DEPTH_RESOLVE) &&
                dstId != 0u) {
              if (!trackSurface(0u, dstId, 0u)) return false;
            }
            const std::uint32_t evIdx = allocEvent();
            if (evIdx == kInvalidIndex) return false;
            DagEvent& surfEv = events_[evIdx];
            surfEv.kind = EventKind::SurfaceOp;
            surfEv.surfSrcOwningTex = srcId;
            surfEv.surfDstOwningTex = dstId;
            surfEv.surfDstHandle = dstHandle;
            surfEv.surfDstFullOverwrite = dstFullOverwrite;
            surfEv.surfSrcIsMsaaResolve = srcIsMsaaResolve;
            surfEv.isLookahead = inLookahead;
            if (!inLookahead) {
              surfEv.firstSegmentRecordIndex = st.nextSegmentStart;
              surfEv.endSegmentRecordIndex = i + 1u;
              st.nextSegmentStart = i + 1u;
            }
            emittedTargetedSurfaceOp = true;
          }
        }
        if (!emittedTargetedSurfaceOp) {
          const std::uint32_t evIdx = allocEvent();
          if (evIdx == kInvalidIndex) return false;
          DagEvent& barrier = events_[evIdx];
          barrier.kind = EventKind::Barrier;
          barrier.isLookahead = inLookahead;
          if (!inLookahead) {
            barrier.firstSegmentRecordIndex = st.nextSegmentStart;
            barrier.endSegmentRecordIndex = i + 1u;
            st.nextSegmentStart = i + 1u;
          }
        }
      }
      return true;
    };

    if (!lookaheadOnly &&
        !scanChunk(slab, handles, recordCount, localBufferSnapshots, localInStreamUploads,
                   /*inLookahead=*/false, localPrevalidated)) {
      return false;
    }

    const bool keepOpenAcrossChunkEnd = chunkEndCanDefer && !st.hasPresent && !st.hasReadback;
    if (st.activePassEventIndex != kInvalidIndex) {
      preexistingAtLocalEnd_ = st.activePassEventIndex == preexistingPassEventIndex_;
      events_[st.activePassEventIndex].openAtChunkEnd = keepOpenAcrossChunkEnd;
    }
    if (!keepOpenAcrossChunkEnd) {
      closeVirtualPass(false, false);
    }
    if (!keepOpenAcrossChunkEnd || lookaheadChunks.empty()) {
      if (!flushPendingClearEvent(kChunkEndFlushTrigger, /*inLookahead=*/false)) return false;
    }

    if (!st.hasReadback && trackedCount_ > 0u && !lookaheadChunks.empty()) {
      bool sawLookaheadPresent = st.hasPresent;
      for (const auto& la : lookaheadChunks) {
        if (la.slab.size() < sizeof(D9CCommandChunkWireHeader) || la.recordCount == 0u) {
          break;
        }
        if (eventCount_ + 4u >= kMaxEvents) {
          break;
        }
        const std::uint32_t prevEventCount = eventCount_;
        const PendingClearState prevPendingClear = st.pendingClear;
        if (!scanChunk(la.slab, la.handles, la.recordCount, la.bufferSnapshots, la.inStreamUploads,
                       /*inLookahead=*/true, la.sectionsValidated)) {
          eventCount_ = prevEventCount;
          st.pendingClear = prevPendingClear;
          break;
        }
        if (la.hasReadback) {
          break;
        }
        if (la.hasPresent) {
          if (sawLookaheadPresent) {
            break;
          }
          sawLookaheadPresent = true;
        }
      }
      if (generated::lookaheadTailShouldFlushPendingClear(st.pendingClear.aspects, true)) {
        (void)flushPendingClearEvent(kChunkEndFlushTrigger, /*inLookahead=*/true);
      }
    }

    runBackwardLiveness();
    valid_ = true;
    return true;
  }

  template <typename ResolveOwningTexIdFn, typename ResolveSampledTexOwningIdFn,
            typename ResolveSampledMaskFn, typename ResolveClearFactsFn,
            typename ResolveSurfaceIsMsaaFn = std::nullptr_t,
            typename ResolveSurfaceIsDiscardableFn = std::nullptr_t,
            typename ResolveSampledTexIsWritableFn = std::nullptr_t,
            typename ResolveClearRectsCoverFn = std::nullptr_t,
            typename ResolveFullscreenOverwriteFn = std::nullptr_t>
  bool analyzeDeferredCloseLookahead(
      const DirectEncodeState& initialState, ResolveOwningTexIdFn&& resolveOwningTexId,
      ResolveSampledTexOwningIdFn&& resolveSampledTexOwningId,
      ResolveSampledMaskFn&& resolveSampledMaskForShaders, ResolveClearFactsFn&& resolveClearFacts,
      std::span<const ChunkLookaheadView> lookaheadChunks,
      ResolveSurfaceIsMsaaFn&& resolveSurfaceIsMsaa = nullptr,
      ResolveSurfaceIsDiscardableFn&& resolveSurfaceIsDiscardable = nullptr,
      ResolveSampledTexIsWritableFn&& resolveSampledTexIsWritable = nullptr,
      bool inPassQuerySupported = false, bool initialOcclusionQueryActive = false,
      bool inPassClearSupported = false,
      ResolveClearRectsCoverFn&& resolveClearRectsCover = nullptr,
      ResolveFullscreenOverwriteFn&& resolveFullscreenOverwrite = nullptr,
      DirectEncodeState* fsScratch = nullptr) noexcept {
    if (!initialState.passOpen || lookaheadChunks.empty()) {
      reset();
      return false;
    }
    return build({}, {}, 0u, initialState, /*omitUnusedDsPass=*/true,
                 /*perNRecordsEnabled=*/false, /*perNMidChunkCap=*/0u,
                 /*chunkEndCanDefer=*/false, std::forward<ResolveOwningTexIdFn>(resolveOwningTexId),
                 std::forward<ResolveSampledTexOwningIdFn>(resolveSampledTexOwningId),
                 std::forward<ResolveSampledMaskFn>(resolveSampledMaskForShaders),
                 std::forward<ResolveClearFactsFn>(resolveClearFacts), lookaheadChunks,
                 std::forward<ResolveSurfaceIsMsaaFn>(resolveSurfaceIsMsaa),
                 std::forward<ResolveSurfaceIsDiscardableFn>(resolveSurfaceIsDiscardable),
                 std::forward<ResolveSampledTexIsWritableFn>(resolveSampledTexIsWritable),
                 inPassQuerySupported, initialOcclusionQueryActive, /*localPrevalidated=*/true,
                 inPassClearSupported,
                 std::forward<ResolveClearRectsCoverFn>(resolveClearRectsCover),
                 std::forward<ResolveFullscreenOverwriteFn>(resolveFullscreenOverwrite), fsScratch);
  }

private:
  struct TrackedSurface {
    std::uint64_t handle = 0u;
    std::uint64_t owningId = 0u;
    std::uint8_t liveMask = 0x7u;
    std::uint8_t crossFrameDiscardMask = 0u;
  };

  static_assert(core::RS_Z_ENABLE < 256u && core::RS_Z_WRITE_ENABLE < 256u &&
                core::RS_Z_FUNC < 256u && core::RS_CULL_MODE < 256u &&
                core::RS_STENCIL_ENABLE < 256u &&
                core::RS_STENCIL_WRITEMASK < 256u && core::RS_STENCIL_FAIL < 256u &&
                core::RS_STENCIL_ZFAIL < 256u && core::RS_STENCIL_PASS < 256u &&
                core::RS_TWO_SIDED_STENCIL_MODE < 256u && core::RS_STENCIL_CCW_FAIL < 256u &&
                core::RS_STENCIL_CCW_ZFAIL < 256u && core::RS_STENCIL_CCW_PASS < 256u &&
                core::RS_SCISSOR_TEST_ENABLE < 256u && core::RS_SRGB_WRITE_ENABLE < 256u &&
                core::RS_COLOR_WRITE_ENABLE < 256u && core::RS_COLOR_WRITE_ENABLE1 < 256u &&
                core::RS_COLOR_WRITE_ENABLE2 < 256u && core::RS_COLOR_WRITE_ENABLE3 < 256u);
  static constexpr std::array<std::uint64_t, 4> kRelevantRsMask = detail::makeDagRelevantRsMask();

  bool isTrackedOwningId(std::uint64_t owningId) const noexcept {
    if (owningId == 0u) return false;
    for (std::uint32_t i = 0u; i < trackedCount_; ++i) {
      if (tracked_[i].owningId == owningId) return true;
    }
    return false;
  }

  bool trackSurface(std::uint64_t handleVal, std::uint64_t owningId,
                    std::uint8_t crossFrameDiscardMask = 0u) noexcept {
    if (handleVal == 0u && owningId == 0u) return true;
    for (std::uint32_t i = 0u; i < trackedCount_; ++i) {
      if (tracked_[i].handle == handleVal && tracked_[i].owningId == owningId) {
        tracked_[i].crossFrameDiscardMask |= crossFrameDiscardMask;
        return true;
      }
    }
    if (trackedCount_ >= kMaxTrackedTextures) return false;
    tracked_[trackedCount_++] = TrackedSurface{handleVal, owningId, 0xfu, crossFrameDiscardMask};
    return true;
  }

  std::uint8_t getLiveByHandle(std::uint64_t handleVal) const noexcept {
    if (handleVal == 0u) return 0xfu;
    for (std::uint32_t i = 0u; i < trackedCount_; ++i) {
      if (tracked_[i].handle == handleVal) return tracked_[i].liveMask;
    }
    return 0xfu;
  }

  void setLiveByOwningId(std::uint64_t owningId, std::uint8_t mask) noexcept {
    if (owningId == 0u) return;
    for (std::uint32_t i = 0u; i < trackedCount_; ++i) {
      if (tracked_[i].owningId == owningId) {
        tracked_[i].liveMask |= mask;
      }
    }
  }

  void clearLiveByHandle(std::uint64_t handleVal, std::uint8_t mask) noexcept {
    if (handleVal == 0u) return;
    for (std::uint32_t i = 0u; i < trackedCount_; ++i) {
      if (tracked_[i].handle == handleVal) {
        tracked_[i].liveMask &= static_cast<std::uint8_t>(~mask);
      }
    }
  }

  void setAllLive() noexcept {
    for (std::uint32_t i = 0u; i < trackedCount_; ++i) {
      tracked_[i].liveMask = 0xfu;
    }
  }

  static bool isAliasedAttachment(const DagEvent& passEv, std::uint64_t id) noexcept {
    if (id == 0u) return false;
    unsigned count = 0u;
    for (std::uint64_t rtId : passEv.rtOwningTex) {
      if (rtId == id) ++count;
    }
    if (passEv.dsOwningTex == id) ++count;
    return count > 1u;
  }

  void runBackwardLiveness() noexcept {
    setAllLive();
    for (std::uint32_t rev = eventCount_; rev > 0u; --rev) {
      DagEvent& ev = events_[rev - 1u];
      if (ev.kind == EventKind::Present) {
        if (!ev.presentSourceIsMsaa) {
          setLiveByOwningId(ev.presentSourceOwningTex, 1u);
        } else if (ev.discardBackbufferOnPresent && ev.presentSourceHandle != 0u) {
          // Present reads the 1x resolveTexture; 4x MSAA samples are dead after Present.
          clearLiveByHandle(ev.presentSourceHandle, 1u);
        }
        if (ev.discardDepthStencilOnPresent && ev.autoDsHandle != 0u) {
          clearLiveByHandle(ev.autoDsHandle, 2u | 4u);
        }
        if (ev.presentSourceIsMsaa) {
          setLiveByOwningId(ev.presentSourceOwningTex, 0x8u);
        }
        for (std::uint32_t ti = 0u; ti < trackedCount_; ++ti) {
          std::uint8_t mask = tracked_[ti].crossFrameDiscardMask;
          if (mask == 0u) continue;
          if (!ev.presentSourceIsMsaa && ev.presentSourceOwningTex != 0u &&
              tracked_[ti].owningId == ev.presentSourceOwningTex) {
            mask &= static_cast<std::uint8_t>(~1u);
          }
          tracked_[ti].liveMask &= static_cast<std::uint8_t>(~mask);
        }
        continue;
      }
      if (ev.kind == EventKind::Barrier) {
        setAllLive();
        continue;
      }
      if (ev.kind == EventKind::SurfaceOp) {
        if (ev.surfDstFullOverwrite && ev.surfDstHandle != 0u) {
          clearLiveByHandle(ev.surfDstHandle, 9u);
        } else if (ev.surfDstOwningTex != 0u) {
          setLiveByOwningId(ev.surfDstOwningTex, 0x7u);
        }
        // StretchRect from an MSAA color surface reads its 1x resolveTexture,
        // NOT the raw 4x MSAA sample buffer — keep MSAA sample store elidable
        // (MTLStoreActionMultisampleResolve + Memoryless) when no other pass reads it.
        if (ev.surfSrcOwningTex != 0u) {
          setLiveByOwningId(ev.surfSrcOwningTex, ev.surfSrcIsMsaaResolve ? 0x8u : 0x7u);
        }
        continue;
      }
      if (ev.kind == EventKind::Clear) {
        for (std::size_t s = 0u; s < ev.rtHandles.size(); ++s) {
          if (ev.rtHandles[s] == 0u) continue;
          if (ev.clearPartialReadMask & 1u) {
            setLiveByOwningId(ev.rtOwningTex[s], 1u);
          } else if (ev.clearFullCoverageMask & 1u) {
            clearLiveByHandle(ev.rtHandles[s], 9u);
          }
        }
        if (ev.dsHandle != 0u) {
          if (ev.clearPartialReadMask & 2u)
            setLiveByOwningId(ev.dsOwningTex, 2u);
          else if (ev.clearFullCoverageMask & 2u)
            clearLiveByHandle(ev.dsHandle, 2u);
          if (ev.clearPartialReadMask & 4u)
            setLiveByOwningId(ev.dsOwningTex, 4u);
          else if (ev.clearFullCoverageMask & 4u)
            clearLiveByHandle(ev.dsHandle, 4u);
        }
        continue;
      }

      if (ev.kind == EventKind::PendingClearFlush) {
        std::uint8_t postLiveAspects = 0u;
        std::uint8_t postLiveColorMask = 0u;
        for (std::size_t s = 0u; s < ev.rtHandles.size(); ++s) {
          const std::uint64_t rtH = ev.rtHandles[s];
          const std::uint64_t rtId = ev.rtOwningTex[s];
          if (rtH == 0u) continue;
          if (isAliasedAttachment(ev, rtId) || (getLiveByHandle(rtH) & 9u) != 0u) {
            postLiveColorMask |= static_cast<std::uint8_t>(1u << s);
            postLiveAspects |= 1u;
          }
        }
        if (ev.dsHandle != 0u) {
          const bool aliased = isAliasedAttachment(ev, ev.dsOwningTex);
          const std::uint8_t dsLive = getLiveByHandle(ev.dsHandle);
          if (aliased || (dsLive & 2u) != 0u) postLiveAspects |= 2u;
          if (aliased || (dsLive & 4u) != 0u) postLiveAspects |= 4u;
        }
        ev.flushLiveAspects = postLiveAspects;
        ev.flushLiveColorMask = (postLiveAspects & 1u) ? postLiveColorMask : 0u;
        // Clear-only flush overwrites its cleared aspects and never reads uncleared ones.
        if ((ev.pendingClearAspects & 1u) != 0u) {
          for (std::size_t s = 0u; s < ev.rtHandles.size(); ++s) {
            if (ev.rtHandles[s] != 0u) clearLiveByHandle(ev.rtHandles[s], 9u);
          }
        }
        if (ev.dsHandle != 0u) {
          if ((ev.pendingClearAspects & 2u) != 0u) clearLiveByHandle(ev.dsHandle, 2u);
          if ((ev.pendingClearAspects & 4u) != 0u) clearLiveByHandle(ev.dsHandle, 4u);
        }
        continue;
      }

      // QueuedPassContinuation.NoDiscardedRead and PhysicalPassHints.NoLostReload.
      // A queue flush or a query fallback can end a physical encoder before
      // the logical pass ends. A later clear cannot kill that earlier reload.
      // A still-open encoder can resolve Unknown at the actual clear.
      if (ev.continuesInLookahead || ev.continuesAfterQuery) {
        for (const auto owner : ev.rtOwningTex) {
          if (owner) setLiveByOwningId(owner, 1u);
        }
        if (ev.dsOwningTex) setLiveByOwningId(ev.dsOwningTex, 6u);
      }
      std::uint64_t postColorLive = 0u;
      for (std::uint32_t ti = 0u; ti < trackedCount_; ++ti) {
        if ((tracked_[ti].liveMask & 1u) != 0u) {
          postColorLive |= (1ull << ti);
        }
      }
      ev.postEventLiveColorBitset = postColorLive;
      ev.hints.valid = true;
      ev.hints.colorWrittenMask = ev.colorWrittenMask;
      ev.hints.passUsesDepth = ev.usesDepth;
      ev.hints.passUsesStencil = ev.usesStencil;
      ev.hints.passWritesDepth = ev.writesDepth;
      ev.hints.passWritesStencil = ev.writesStencil;
      ev.hints.readsAllTextures = ev.readsAllTextures;
      ev.hints.hasVertexSampledTex = ev.hasVertexSampledTex;
      ev.hints.hasQuery = ev.hitQuery;
      ev.hints.openAtChunkEnd = ev.openAtChunkEnd;
      ev.hints.srgbWriteEnable = ev.srgbWriteEnable;
      ev.hints.sampledTexCount = ev.sampledTexCount;
      ev.hints.sampledTexIds = ev.sampledTexIds;

      std::uint8_t presentColorMask = 0u;
      for (std::size_t s = 0u; s < ev.rtHandles.size(); ++s) {
        if (ev.rtHandles[s] != 0u) presentColorMask |= static_cast<std::uint8_t>(1u << s);
      }
      const bool dsAttachedInPass =
          ev.dsHandle != 0u &&
          (ev.usesDepth || ev.usesStencil || (ev.pendingClearAspects & (2u | 4u)) != 0u);
      const std::uint8_t strippedColorMask = computePassColorStripMask(
          true, true, presentColorMask, ev.colorWrittenMask,
          (ev.pendingClearAspects & 1u) != 0u ? presentColorMask : 0u, dsAttachedInPass);

      if (!ev.splitByPerN) {
        for (std::size_t s = 0u; s < ev.rtHandles.size(); ++s) {
          const std::uint64_t rtH = ev.rtHandles[s];
          const std::uint64_t rtId = ev.rtOwningTex[s];
          if (rtH == 0u || (strippedColorMask & (1u << s)) != 0u || isAliasedAttachment(ev, rtId))
            continue;
          if ((getLiveByHandle(rtH) & 1u) == 0u) {
            ev.hints.colorDiscardMask |= static_cast<std::uint8_t>(1u << s);
          }
        }
        if (ev.dsHandle != 0u && !isAliasedAttachment(ev, ev.dsOwningTex)) {
          const std::uint8_t dsLive = getLiveByHandle(ev.dsHandle);
          if ((dsLive & 2u) == 0u) ev.hints.dsDiscardMask |= 2u;
          if ((dsLive & 4u) == 0u) ev.hints.dsDiscardMask |= 4u;
        }
      }

      if (!ev.splitByPerN && ev.dsHandle != 0u &&
          (ev.hints.dsDiscardMask & (2u | 4u)) != (2u | 4u) && (ev.hitQuery || ev.openAtChunkEnd)) {
        ev.hints.deferDsStore = true;
      }
      if (!ev.splitByPerN && (ev.openAtChunkEnd || ev.hitQuery)) {
        for (std::size_t s = 0u; s < ev.rtHandles.size(); ++s) {
          const std::uint64_t rtH = ev.rtHandles[s];
          const std::uint64_t rtId = ev.rtOwningTex[s];
          if (rtH == 0u || (strippedColorMask & (1u << s)) != 0u || isAliasedAttachment(ev, rtId))
            continue;
          if ((ev.hints.colorDiscardMask & (1u << s)) == 0u) {
            ev.hints.deferColorStoreMask |= static_cast<std::uint8_t>(1u << s);
          }
        }
      }

      // Pre-pass liveness propagation (reads/loads + sampled textures):
      for (std::size_t s = 0u; s < ev.rtHandles.size(); ++s) {
        if (ev.rtHandles[s] == 0u) continue;
        if ((ev.pendingClearAspects & 1u) != 0u || (ev.fullOverwriteColorMask & (1u << s)) != 0u) {
          clearLiveByHandle(ev.rtHandles[s], 9u);
        } else if ((strippedColorMask & (1u << s)) == 0u || ev.openAtChunkEnd) {
          setLiveByOwningId(ev.rtOwningTex[s], 1u);
        }
      }
      bool hasColorRt = false;
      for (std::uint64_t rtH : ev.rtHandles) {
        if (rtH != 0u) {
          hasColorRt = true;
          break;
        }
      }
      if (ev.dsHandle != 0u) {
        const bool passMayReadDepth = !hasColorRt || ev.openAtChunkEnd || ev.usesDepth;
        const bool passMayReadStencil =
            (!hasColorRt && !ev.usesDepth) || ev.openAtChunkEnd || ev.usesStencil;
        if ((ev.pendingClearAspects & 2u) != 0u || ev.fullOverwriteDepth) {
          clearLiveByHandle(ev.dsHandle, 2u);
        } else if (passMayReadDepth) {
          setLiveByOwningId(ev.dsOwningTex, 2u);
        }
        if ((ev.pendingClearAspects & 4u) != 0u) {
          clearLiveByHandle(ev.dsHandle, 4u);
        } else if (passMayReadStencil) {
          setLiveByOwningId(ev.dsOwningTex, 4u);
        }
      }
      if (ev.readsAllTextures) {
        setAllLive();
      } else {
        for (std::uint8_t k = 0u; k < ev.sampledTexCount; ++k) {
          setLiveByOwningId(ev.sampledTexIds[k], 0x7u);
        }
      }
    }
  }

  std::array<DagEvent, kMaxEvents> events_{};
  std::array<TrackedSurface, kMaxTrackedTextures> tracked_{};
  std::uint32_t eventCount_ = 0u;
  std::uint32_t trackedCount_ = 0u;
  std::uint32_t lookupCursor_ = 0u;
  std::uint32_t flushLookupCursor_ = 0u;
  std::uint32_t preexistingPassEventIndex_ = kInvalidIndex;
  bool preexistingAtLocalEnd_ = false;
  bool valid_ = false;
  struct DagShaderMaskEntry {
    std::uint64_t vs = 0u;
    std::uint64_t ps = 0u;
    std::uint32_t mask = 0u;
    std::uint32_t gen = 0u;
    FusionConsumerShaderPreInfo preInfo{};
  };
  struct DagTexInfoEntry {
    std::uint64_t handle = 0u;
    std::uint64_t owningId = 0u;
    std::uint32_t gen = 0u;
    std::uint8_t writableState = 0u;  // 0=unknown, 1=false, 2=true
  };
  static constexpr std::size_t kDagShaderMaskSlots = 128u;
  static constexpr std::size_t kDagTexInfoSlots = 64u;
  std::array<DagShaderMaskEntry, kDagShaderMaskSlots> dagShaderMaskCache_{};
  std::array<DagTexInfoEntry, kDagTexInfoSlots> dagTexInfoCache_{};
  std::uint32_t dagCacheGen_ = 0u;
};

}  // namespace dxmt9::direct_wire
