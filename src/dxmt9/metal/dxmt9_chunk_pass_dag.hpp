#pragma once

#include "device_c_chunk_schema.hpp"
#include "dxmt9_direct_encode_state.hpp"
#include "dxmt9_direct_wire_predicates.hpp"
#include "dxmt9_direct_wire_storage.hpp"

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>

namespace dxmt9::direct_wire {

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
    std::uint8_t sampledTexCount = 0u;
    std::uint8_t pendingClearAspects = 0u;
    std::uint8_t colorWrittenMask = 0u;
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
    bool hasSharedUp = false;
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

  bool valid() const noexcept { return valid_; }
  std::uint32_t eventCount() const noexcept { return eventCount_; }
  std::span<const DagEvent> events() const noexcept {
    return std::span<const DagEvent>(events_.data(), eventCount_);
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
            typename ResolveSampledTexIsWritableFn = std::nullptr_t>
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
             bool inPassQuerySupported = false, bool initialOcclusionQueryActive = false) noexcept {
    reset();
    if (slab.size() < sizeof(D9CCommandChunkWireHeader) || recordCount == 0u) {
      return false;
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

    // Track virtual state matching encodeWireChunk's pass-open/close transitions.
    std::array<core::Handle, 4> rts = initialState.renderTargets;
    core::Handle ds = initialState.depthStencil;
    D9CViewport vp = initialState.viewport;
    D9CRect sc = initialState.scissorRect;
    bool scissorEnabled = initialState.renderStates[core::RS_SCISSOR_TEST_ENABLE] != 0u;
    bool srgbWriteEnable = initialState.renderStates[core::RS_SRGB_WRITE_ENABLE] != 0u;
    bool zEnable = initialState.renderStates[core::RS_Z_ENABLE] != 0u;
    bool zWriteEnable = initialState.renderStates[core::RS_Z_WRITE_ENABLE] != 0u;
    std::uint32_t zFunc = initialState.renderStates[core::RS_Z_FUNC];
    bool stencilEnable = initialState.renderStates[core::RS_STENCIL_ENABLE] != 0u;
    std::uint32_t stencilWriteMask = initialState.renderStates[core::RS_STENCIL_WRITEMASK];
    std::uint32_t stencilFail = initialState.renderStates[core::RS_STENCIL_FAIL];
    std::uint32_t stencilZFail = initialState.renderStates[core::RS_STENCIL_ZFAIL];
    std::uint32_t stencilPass = initialState.renderStates[core::RS_STENCIL_PASS];
    bool twoSidedStencil = initialState.renderStates[core::RS_TWO_SIDED_STENCIL_MODE] != 0u;
    std::uint32_t ccwStencilFail = initialState.renderStates[core::RS_STENCIL_CCW_FAIL];
    std::uint32_t ccwStencilZFail = initialState.renderStates[core::RS_STENCIL_CCW_ZFAIL];
    std::uint32_t ccwStencilPass = initialState.renderStates[core::RS_STENCIL_CCW_PASS];
    std::array<std::uint32_t, 4> colorWriteEnable{
        initialState.renderStates[core::RS_COLOR_WRITE_ENABLE],
        initialState.renderStates[core::RS_COLOR_WRITE_ENABLE1],
        initialState.renderStates[core::RS_COLOR_WRITE_ENABLE2],
        initialState.renderStates[core::RS_COLOR_WRITE_ENABLE3],
    };
    bool occlusionQueryUnknown = initialOcclusionQueryActive;
    std::array<std::uint64_t, 8> activeOccQueries{};
    std::uint8_t activeOccCount = 0u;
    auto hasActiveOcclusion = [&]() noexcept -> bool {
      return occlusionQueryUnknown || activeOccCount > 0u;
    };
    auto drawActuallyUsesDepth = [&]() noexcept -> bool {
      return zEnable &&
             (zWriteEnable || zFunc != static_cast<std::uint32_t>(core::CompareFunc::Always));
    };
    auto drawWritesStencil = [&]() noexcept -> bool {
      return drawWritesStencilState(stencilEnable, stencilWriteMask, stencilFail, stencilZFail,
                                    stencilPass, twoSidedStencil, ccwStencilFail, ccwStencilZFail,
                                    ccwStencilPass);
    };
    core::Handle vs = initialState.vertexShader;
    core::Handle ps = initialState.pixelShader;
    std::array<core::Handle, 20> textures = initialState.textures;
    std::uint32_t nonNullTexMask = initialState.nonNullTextureMask;
    std::array<std::uint32_t, 8> tssColorOp{};
    auto computeFfpStageMask = [&]() noexcept -> std::uint32_t {
      std::uint32_t mask = 0u;
      for (unsigned stage = 0u; stage < 8u; ++stage) {
        if (tssColorOp[stage] == static_cast<std::uint32_t>(core::TextureOp::Disable)) {
          break;
        }
        mask |= (1u << stage);
      }
      return mask;
    };
    for (unsigned stage = 0u; stage < 8u; ++stage) {
      tssColorOp[stage] = initialState.textureStageStates[stage][core::TSS_COLOR_OP];
    }
    std::uint32_t ffpStageMask = computeFfpStageMask();

    PendingClearState pendingClear = initialState.pendingClear;
    bool passOpen = initialState.passOpen;
    bool preexistingOpen = initialState.passOpen;
    std::array<core::Handle, 4> openRts = initialState.openRts;
    core::Handle openDs = initialState.openDs;
    bool openSrgbWrite = initialState.openPassSrgbWrite;
    ActivePassWriteTextures openWrites = initialState.activeWriteTextures;
    std::uint32_t activePassEventIndex = kInvalidIndex;
    std::uint32_t nextSegmentStart = 0u;
    std::uint32_t lastQueryEnd = 0u;
    std::uint32_t lastUmaConstEnd = 0u;
    bool hasPresent = false;
    bool hasReadback = false;

    if (initialState.passOpen) {
      DagEvent preEv{};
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
      if (eventCount_ < kMaxEvents) {
        preexistingPassEventIndex_ = eventCount_;
        activePassEventIndex = eventCount_;
        events_[eventCount_++] = preEv;
      }
    }

    auto closeVirtualPass = [&](bool splitPerN, bool hitQuery) noexcept {
      if (activePassEventIndex != kInvalidIndex) {
        auto& passEv = events_[activePassEventIndex];
        passEv.splitByPerN = passEv.splitByPerN || splitPerN;
        passEv.hitQuery = passEv.hitQuery || hitQuery;
        if (!passEv.isLookahead && passEv.endSegmentRecordIndex > nextSegmentStart) {
          nextSegmentStart = passEv.endSegmentRecordIndex;
        }
      }
      passOpen = false;
      preexistingOpen = false;
      openRts = {};
      openDs = {};
      openSrgbWrite = false;
      openWrites = {};
      activePassEventIndex = kInvalidIndex;
    };

    auto pushEvent = [&](const DagEvent& ev) noexcept -> std::uint32_t {
      if (eventCount_ >= kMaxEvents) {
        return kInvalidIndex;
      }
      const std::uint32_t idx = eventCount_++;
      events_[idx] = ev;
      return idx;
    };

    auto flushPendingClearEvent = [&](std::uint32_t triggerRecIdx,
                                      bool inLookahead) noexcept -> bool {
      if (!pendingClear.aspects) return true;
      const core::Handle flushDs = (omitUnusedDsPass && (pendingClear.aspects & (2u | 4u)) == 0u)
                                       ? core::Handle{}
                                       : pendingClear.depthStencil;
      DagEvent flushEv{};
      flushEv.kind = EventKind::PendingClearFlush;
      flushEv.firstDrawRecordIndex = kInvalidIndex;
      flushEv.flushTriggerRecordIndex = triggerRecIdx;
      flushEv.pendingClearAspects = pendingClear.aspects;
      flushEv.usesDepth = (pendingClear.aspects & 2u) != 0u;
      flushEv.usesStencil = (pendingClear.aspects & 4u) != 0u;
      flushEv.writesDepth = flushEv.usesDepth;
      flushEv.writesStencil = flushEv.usesStencil;
      flushEv.colorWrittenMask = (pendingClear.aspects & 1u) != 0u ? 0xfu : 0u;
      flushEv.isLookahead = inLookahead;
      for (std::size_t s = 0u; s < pendingClear.renderTargets.size(); ++s) {
        if (!pendingClear.renderTargets[s]) continue;
        const std::uint64_t id = resolveOwningTexId(pendingClear.renderTargets[s]);
        if (id == 0u) continue;
        flushEv.rtHandles[s] = pendingClear.renderTargets[s].value;
        flushEv.rtOwningTex[s] = id;
        if (!trackSurface(pendingClear.renderTargets[s].value, id,
                          surfaceDiscardMask(pendingClear.renderTargets[s])))
          return false;
      }
      if (flushDs) {
        const std::uint64_t dsId = resolveOwningTexId(flushDs);
        flushEv.dsHandle = flushDs.value;
        flushEv.dsOwningTex = dsId;
        if (!trackSurface(flushDs.value, dsId, surfaceDiscardMask(flushDs))) return false;
      }
      pendingClear.reset();
      return pushEvent(flushEv) != kInvalidIndex;
    };

    auto recordSampledTextures = [&](DagEvent& passEv, std::uint32_t sampledMask) noexcept -> bool {
      auto m = sampledMask;
      while (m != 0u) {
        const unsigned slot = static_cast<unsigned>(std::countr_zero(m));
        m &= (m - 1u);
        if (slot >= textures.size() || !textures[slot]) continue;
        if (slot >= core::kMaxFragmentSamplers) {
          passEv.hasVertexSampledTex = true;
        }
        const std::uint64_t texId = resolveSampledTexOwningId(textures[slot]);
        // Track sampled textures either written earlier in this DAG or backed
        // by a writable RT/DS attachment (which may have been written in a
        // prior chunk); read-only static asset textures never alias attachments.
        if (!isTrackedOwningId(texId) && !sampledTexIsWritable(textures[slot])) continue;
        bool already = false;
        for (std::uint8_t k = 0u; k < passEv.sampledTexCount; ++k) {
          if (passEv.sampledTexIds[k] == texId) {
            already = true;
            break;
          }
        }
        if (!already) {
          if (passEv.sampledTexCount >= kMaxPassSampledTex) {
            passEv.readsAllTextures = true;
          } else {
            passEv.sampledTexIds[passEv.sampledTexCount++] = texId;
          }
        }
      }
      return true;
    };

    auto scanChunk = [&](std::span<const std::byte> curSlab,
                         std::span<const DirectWireHandleRef> curHandles,
                         std::uint32_t curRecordCount, bool inLookahead) noexcept -> bool {
      if (curSlab.size() < sizeof(D9CCommandChunkWireHeader) || curRecordCount == 0u) {
        return false;
      }
      D9CCommandChunkWireHeader header{};
      std::memcpy(&header, curSlab.data(), sizeof(header));
      if (curRecordCount > header.recordCount) {
        return false;
      }

      auto validHandleEntry = [&](unsigned validFlag, unsigned index) noexcept -> bool {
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
        if (recOff + sizeof(D9CCommandChunkWireRecordHeader) > curSlab.size()) {
          return false;
        }
        D9CCommandChunkWireRecordHeader rec{};
        std::memcpy(&rec, curSlab.data() + recOff, sizeof(rec));
        const std::size_t payOff =
            static_cast<std::size_t>(header.payloadArenaOffset) + rec.payloadOffset;
        if (payOff > curSlab.size() || rec.payloadSize > curSlab.size() - payOff) {
          return false;
        }
        const std::span<const std::byte> payload(curSlab.data() + payOff, rec.payloadSize);
        const auto kind = classifyDirectWireOpcode(rec.type);

        if (kind == DirectWireOpcodeClass::ConstantUpload) {
          continue;
        }
        if (kind == DirectWireOpcodeClass::UploadCommit &&
            rec.type != D9C_COMMAND_RECORD_UPLOAD_TEXTURE_SUBRESOURCE) {
          // A buffer UploadCommit after the last draw of the preceding pass
          // must not be swallowed into the next pass's segment span; advance
          // `nextSegmentStart` past the upload whenever no pending clear is
          // buffered so the following pass starts cleanly after the upload.
          // If a later draw continues the already-open pass, that pass's
          // `endSegmentRecordIndex` will advance past `i` and `hasUploadInRange`
          // will exclude it from pass-island hoisting/fusion.
          if (!inLookahead && pendingClear.aspects == 0u && (i + 1u) > nextSegmentStart) {
            nextSegmentStart = i + 1u;
          }
          continue;
        }

        if (kind == DirectWireOpcodeClass::ApplyState || kind == DirectWireOpcodeClass::Draw) {
          if (payload.size() < sizeof(D9CCommandChunkWireDrawHeader)) {
            return false;
          }
          D9CCommandChunkWireDrawHeader drawHdr{};
          std::memcpy(&drawHdr, payload.data(), sizeof(drawHdr));
          const std::uint64_t tableEnd = static_cast<std::uint64_t>(drawHdr.sectionTableOffset) +
                                         static_cast<std::uint64_t>(drawHdr.sectionCount) *
                                             sizeof(D9CCommandChunkWireSectionDesc);
          if (drawHdr.reserved0 || drawHdr.sectionCount > D9C_COMMAND_CHUNK_SECTION_COUNT ||
              drawHdr.sectionTableOffset < sizeof(drawHdr) || drawHdr.sectionTableOffset % 4u ||
              tableEnd > payload.size() || drawHdr.sectionPayloadOffset < tableEnd ||
              drawHdr.sectionPayloadOffset % 4u || drawHdr.sectionPayloadOffset > payload.size()) {
            return false;
          }

          bool sharedUp = false;
          for (unsigned sec = 0u; sec < drawHdr.sectionCount; ++sec) {
            D9CCommandChunkWireSectionDesc desc{};
            std::memcpy(&desc, payload.data() + drawHdr.sectionTableOffset + sec * sizeof(desc),
                        sizeof(desc));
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
            const auto secBytes = payload.subspan(desc.payloadOffset, desc.byteSize);
            switch (desc.kind) {
              case D9C_COMMAND_CHUNK_SECTION_UMA_CONST_BANK:
                if (!inLookahead) lastUmaConstEnd = i + 1u;
                break;
              case D9C_COMMAND_CHUNK_SECTION_UMA_UP:
                sharedUp = true;
                break;
              case D9C_COMMAND_CHUNK_SECTION_RENDER_STATE: {
                for (unsigned e = 0u; e < desc.count; ++e) {
                  D9CCommandChunkWireRenderState rs{};
                  std::memcpy(&rs, secBytes.data() + e * desc.elementSize, sizeof(rs));
                  if (rs.state == core::RS_Z_ENABLE) {
                    zEnable = (rs.value != 0u);
                  } else if (rs.state == core::RS_Z_WRITE_ENABLE) {
                    zWriteEnable = (rs.value != 0u);
                  } else if (rs.state == core::RS_Z_FUNC) {
                    zFunc = rs.value;
                  } else if (rs.state == core::RS_STENCIL_ENABLE) {
                    stencilEnable = (rs.value != 0u);
                  } else if (rs.state == core::RS_STENCIL_WRITEMASK) {
                    stencilWriteMask = rs.value;
                  } else if (rs.state == core::RS_STENCIL_FAIL) {
                    stencilFail = rs.value;
                  } else if (rs.state == core::RS_STENCIL_ZFAIL) {
                    stencilZFail = rs.value;
                  } else if (rs.state == core::RS_STENCIL_PASS) {
                    stencilPass = rs.value;
                  } else if (rs.state == core::RS_TWO_SIDED_STENCIL_MODE) {
                    twoSidedStencil = (rs.value != 0u);
                  } else if (rs.state == core::RS_STENCIL_CCW_FAIL) {
                    ccwStencilFail = rs.value;
                  } else if (rs.state == core::RS_STENCIL_CCW_ZFAIL) {
                    ccwStencilZFail = rs.value;
                  } else if (rs.state == core::RS_STENCIL_CCW_PASS) {
                    ccwStencilPass = rs.value;
                  } else if (rs.state == core::RS_SCISSOR_TEST_ENABLE) {
                    scissorEnabled = (rs.value != 0u);
                  } else if (rs.state == core::RS_SRGB_WRITE_ENABLE) {
                    srgbWriteEnable = (rs.value != 0u);
                  } else if (rs.state == core::RS_COLOR_WRITE_ENABLE) {
                    colorWriteEnable[0] = rs.value;
                  } else if (rs.state == core::RS_COLOR_WRITE_ENABLE1) {
                    colorWriteEnable[1] = rs.value;
                  } else if (rs.state == core::RS_COLOR_WRITE_ENABLE2) {
                    colorWriteEnable[2] = rs.value;
                  } else if (rs.state == core::RS_COLOR_WRITE_ENABLE3) {
                    colorWriteEnable[3] = rs.value;
                  }
                }
                break;
              }
              case D9C_COMMAND_CHUNK_SECTION_TEXTURE: {
                for (unsigned e = 0u; e < desc.count; ++e) {
                  D9CCommandChunkWireTextureBinding tb{};
                  std::memcpy(&tb, secBytes.data() + e * desc.elementSize, sizeof(tb));
                  if (tb.slot >= textures.size() || tb.reserved0 ||
                      !validHandleEntry(tb.valid, tb.handleIndex)) {
                    return false;
                  }
                  if (!tb.valid) continue;
                  const auto h = decodeHandle(tb.valid, tb.handleIndex);
                  textures[tb.slot] = h;
                  if (h)
                    nonNullTexMask |= (1u << tb.slot);
                  else
                    nonNullTexMask &= ~(1u << tb.slot);
                }
                break;
              }
              case D9C_COMMAND_CHUNK_SECTION_SHADER: {
                for (unsigned e = 0u; e < desc.count; ++e) {
                  D9CCommandChunkWireShaderBinding sb{};
                  std::memcpy(&sb, secBytes.data() + e * desc.elementSize, sizeof(sb));
                  if (sb.stage > 1u || sb.reserved0 ||
                      !validHandleEntry(sb.valid, sb.handleIndex)) {
                    return false;
                  }
                  if (!sb.valid) continue;
                  const auto h = decodeHandle(sb.valid, sb.handleIndex);
                  if (sb.stage == 0u)
                    vs = h;
                  else
                    ps = h;
                }
                break;
              }
              case D9C_COMMAND_CHUNK_SECTION_RENDER_TARGET: {
                for (unsigned e = 0u; e < desc.count; ++e) {
                  D9CCommandChunkWireRenderTargetBinding rtb{};
                  std::memcpy(&rtb, secBytes.data() + e * desc.elementSize, sizeof(rtb));
                  if (rtb.slot >= rts.size() || rtb.reserved0 ||
                      !validHandleEntry(rtb.valid, rtb.handleIndex)) {
                    return false;
                  }
                  if (!rtb.valid) continue;
                  rts[rtb.slot] = decodeHandle(rtb.valid, rtb.handleIndex);
                }
                break;
              }
              case D9C_COMMAND_CHUNK_SECTION_DEPTH_STENCIL: {
                for (unsigned e = 0u; e < desc.count; ++e) {
                  D9CCommandChunkWireDepthStencilBinding dsb{};
                  std::memcpy(&dsb, secBytes.data() + e * desc.elementSize, sizeof(dsb));
                  if (!validHandleEntry(dsb.valid, dsb.handleIndex)) {
                    return false;
                  }
                  if (!dsb.valid) continue;
                  ds = decodeHandle(dsb.valid, dsb.handleIndex);
                }
                break;
              }
              case D9C_COMMAND_CHUNK_SECTION_VIEWPORT: {
                std::memcpy(&vp, secBytes.data() + (desc.count - 1u) * desc.elementSize,
                            sizeof(vp));
                break;
              }
              case D9C_COMMAND_CHUNK_SECTION_SCISSOR: {
                std::memcpy(&sc, secBytes.data() + (desc.count - 1u) * desc.elementSize,
                            sizeof(sc));
                break;
              }
              case D9C_COMMAND_CHUNK_SECTION_TEXTURE_STAGE_STATE: {
                for (unsigned e = 0u; e < desc.count; ++e) {
                  D9CDrawPacketTextureStageState tss{};
                  std::memcpy(&tss, secBytes.data() + e * desc.elementSize, sizeof(tss));
                  if (tss.stage >= 8u || tss.type != core::TSS_COLOR_OP) continue;
                  tssColorOp[tss.stage] = tss.value;
                }
                ffpStageMask = computeFfpStageMask();
                break;
              }
              default:
                break;
            }
          }

          if (kind == DirectWireOpcodeClass::Draw) {
            std::uint8_t boundRtMask = 0u;
            for (std::size_t s = 0u; s < rts.size(); ++s) {
              if (rts[s]) boundRtMask |= static_cast<std::uint8_t>(1u << s);
            }
            const std::uint8_t drawColorMask =
                computeDrawColorWriteMask(boundRtMask, colorWriteEnable[0], colorWriteEnable[1],
                                          colorWriteEnable[2], colorWriteEnable[3]);
            const bool writesStencilNow = drawWritesStencil();
            if (isDeadDrawState(true, boundRtMask, static_cast<bool>(ds), drawColorMask, zEnable,
                                zWriteEnable, writesStencilNow, hasActiveOcclusion())) {
              continue;
            }
            const std::uint32_t sampledMask =
                nonNullTexMask & resolveSampledMaskForShaders(vs, ps, ffpStageMask);
            bool hazard = false;
            if (passOpen && openWrites.count != 0u && sampledMask != 0u) {
              auto mask = sampledMask;
              while (mask != 0u && !hazard) {
                const unsigned slot = static_cast<unsigned>(std::countr_zero(mask));
                mask &= (mask - 1u);
                hazard =
                    hasActivePassRawHazard(openWrites, resolveSampledTexOwningId(textures[slot]));
              }
            }
            const bool drawUsesDepth = drawActuallyUsesDepth();
            const bool needsReopen =
                preexistingOpen && (initialState.needsDsReopen(drawUsesDepth, stencilEnable) ||
                                    initialState.needsColorReopen(drawColorMask));
            const bool needDs = !omitUnusedDsPass || drawUsesDepth || stencilEnable;
            const bool dsIncompatible =
                openDs ? (openDs != ds || needsReopen) : (needDs && static_cast<bool>(ds));
            const bool changed =
                passOpen && (openRts != rts || dsIncompatible ||
                             (preexistingOpen && initialState.needsColorReopen(drawColorMask)) ||
                             openSrgbWrite != srgbWriteEnable);
            if (hazard || changed) {
              closeVirtualPass(false, false);
              if (perNRecordsEnabled && perNMidChunkCap && drawsInWindow >= perNMidChunkCap) {
                if (!flushPendingClearEvent(i, inLookahead)) return false;
                drawsInWindow = 0u;
              }
            }
            bool pendingClearHazard = false;
            if (pendingClear.aspects && sampledMask != 0u) {
              ActivePassWriteTextures clearWrites{};
              if (pendingClear.aspects & 1u) {
                for (auto rt : pendingClear.renderTargets) {
                  if (rt && clearWrites.count < clearWrites.owningTextures.size()) {
                    clearWrites.owningTextures[clearWrites.count++] = resolveOwningTexId(rt);
                  }
                }
              }
              if ((pendingClear.aspects & (2u | 4u)) && pendingClear.depthStencil &&
                  clearWrites.count < clearWrites.owningTextures.size()) {
                clearWrites.owningTextures[clearWrites.count++] =
                    resolveOwningTexId(pendingClear.depthStencil);
              }
              if (clearWrites.count != 0u) {
                auto mask = sampledMask;
                while (mask != 0u && !pendingClearHazard) {
                  const unsigned slot = static_cast<unsigned>(std::countr_zero(mask));
                  mask &= (mask - 1u);
                  pendingClearHazard = hasActivePassRawHazard(
                      clearWrites, resolveSampledTexOwningId(textures[slot]));
                }
              }
            }
            if (pendingClear.aspects && (pendingClear.renderTargets != rts ||
                                         pendingClear.depthStencil != ds || pendingClearHazard)) {
              if (!flushPendingClearEvent(i, inLookahead)) return false;
            }
            if (!passOpen) {
              core::Handle passDs = ds;
              const bool pendingNeedsDs =
                  pendingClear.aspects != 0u && ((pendingClear.aspects & (2u | 4u)) != 0u);
              if (passDs && !needDs && !pendingNeedsDs) {
                bool hasAnyRtHandle = false;
                for (auto rt : rts) {
                  if (rt) {
                    hasAnyRtHandle = true;
                    break;
                  }
                }
                if (hasAnyRtHandle) {
                  const auto colorFacts = resolveClearFacts(rts, {}, 1u, vp, sc, false);
                  if ((colorFacts.backingPresentAspects & 1u) != 0u) {
                    passDs = {};
                  }
                }
              }

              DagEvent passEv{};
              passEv.kind = EventKind::Pass;
              passEv.firstDrawRecordIndex = i;
              if (!inLookahead) {
                passEv.firstSegmentRecordIndex = nextSegmentStart;
                passEv.endSegmentRecordIndex = i + 1u;
                passEv.hasPrefixQuery = lastQueryEnd > nextSegmentStart;
                passEv.hasUmaConstBank = lastUmaConstEnd > nextSegmentStart;
              }
              passEv.pendingClearAspects = pendingClear.aspects;
              passEv.colorWrittenMask = drawColorMask;
              passEv.usesDepth = drawActuallyUsesDepth() || ((pendingClear.aspects & 2u) != 0u);
              passEv.usesStencil = stencilEnable || ((pendingClear.aspects & 4u) != 0u);
              passEv.writesDepth = (zEnable && zWriteEnable) || ((pendingClear.aspects & 2u) != 0u);
              passEv.writesStencil = writesStencilNow || ((pendingClear.aspects & 4u) != 0u);
              passEv.srgbWriteEnable = srgbWriteEnable;
              passEv.isLookahead = inLookahead;

              ActivePassWriteTextures writes{};
              for (std::size_t s = 0u; s < rts.size(); ++s) {
                if (!rts[s]) continue;
                const std::uint64_t id = resolveOwningTexId(rts[s]);
                if (id == 0u) continue;
                passEv.rtHandles[s] = rts[s].value;
                passEv.rtOwningTex[s] = id;
                if (!trackSurface(rts[s].value, id, surfaceDiscardMask(rts[s]))) return false;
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

              const std::uint32_t evIdx = pushEvent(passEv);
              if (evIdx == kInvalidIndex) return false;
              activePassEventIndex = evIdx;
              preexistingOpen = false;
              passOpen = true;
              openRts = rts;
              openDs = passDs;
              openSrgbWrite = srgbWriteEnable;
              openWrites = writes;
              pendingClear.reset();
            } else if (activePassEventIndex != kInvalidIndex) {
              auto& passEv = events_[activePassEventIndex];
              if (!inLookahead && !passEv.isLookahead) {
                passEv.endSegmentRecordIndex = i + 1u;
                passEv.hasUmaConstBank = lastUmaConstEnd > passEv.firstSegmentRecordIndex;
              } else if (!passEv.isLookahead) {
                passEv.continuesInLookahead = true;
              }
              // Handled queries also count toward a physical record limit.
              // Even a query in an earlier pass can move a split between
              // otherwise compatible draws in the current pass.
              const bool shiftedLimit = perNRecordsEnabled && !inLookahead && lastQueryEnd != 0u;
              passEv.continuesAfterQuery |= passEv.hitQuery || shiftedLimit;
              passEv.colorWrittenMask |= drawColorMask;
              passEv.usesDepth = passEv.usesDepth || drawUsesDepth;
              passEv.usesStencil = passEv.usesStencil || stencilEnable;
              passEv.writesDepth = passEv.writesDepth || (zEnable && zWriteEnable);
              passEv.writesStencil = passEv.writesStencil || writesStencilNow;
            }

            if (activePassEventIndex != kInvalidIndex) {
              events_[activePassEventIndex].hasSharedUp |= sharedUp;
              if (!recordSampledTextures(events_[activePassEventIndex], sampledMask)) {
                return false;
              }
            } else if (preexistingOpen && sampledMask != 0u) {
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
          auto facts = resolveClearFacts(rts, ds, clear.flags, vp, sc, scissorEnabled);
          facts.rectCount = clear.rectCount;
          facts.activePassOpen = false;
          const bool wasOpen = passOpen;
          closeVirtualPass(false, false);
          const bool more = (i + 1u) < curRecordCount;
          if (wasOpen && more && perNRecordsEnabled && perNMidChunkCap &&
              drawsInWindow >= perNMidChunkCap) {
            if (!flushPendingClearEvent(i, inLookahead)) return false;
            drawsInWindow = 0u;
          }

          const bool coalescable = canCoalescePendingClear(facts);
          if (!coalescable || !pendingClear.canCoalesce(facts, rts, ds)) {
            if (!flushPendingClearEvent(i, inLookahead)) return false;
          }
          if (coalescable) {
            (void)pendingClear.coalesce(facts, clear, rts, ds);
            continue;
          }

          DagEvent clearEv{};
          clearEv.kind = EventKind::Clear;
          clearEv.isLookahead = inLookahead;
          if (!inLookahead) {
            clearEv.firstSegmentRecordIndex = nextSegmentStart;
            clearEv.endSegmentRecordIndex = i + 1u;
            nextSegmentStart = i + 1u;
          }
          for (std::size_t s = 0u; s < rts.size(); ++s) {
            if (!rts[s]) continue;
            const std::uint64_t id = resolveOwningTexId(rts[s]);
            clearEv.rtHandles[s] = rts[s].value;
            clearEv.rtOwningTex[s] = id;
            if (!trackSurface(rts[s].value, id, surfaceDiscardMask(rts[s]))) return false;
          }
          if (ds) {
            const std::uint64_t dsId = resolveOwningTexId(ds);
            clearEv.dsHandle = ds.value;
            clearEv.dsOwningTex = dsId;
            if (!trackSurface(ds.value, dsId, surfaceDiscardMask(ds))) return false;
          }
          const std::uint8_t fullDiscardable = static_cast<std::uint8_t>(
              (facts.requestedAspects & facts.backingPresentAspects) & 7u);
          const bool fullCover = clear.rectCount == 0u && facts.viewportCoversAttachment &&
                                 (!facts.scissorEnabled || facts.scissorCoversAttachment) &&
                                 facts.preservesUnclearedAspects;
          if (fullCover) {
            clearEv.clearFullCoverageMask = fullDiscardable;
          } else {
            clearEv.clearPartialReadMask = static_cast<std::uint8_t>(clear.flags & 7u);
          }
          if (pushEvent(clearEv) == kInvalidIndex) return false;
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
                occlusionQueryUnknown = true;
              } else {
                bool found = false;
                for (std::uint8_t k = 0u; k < activeOccCount; ++k) {
                  if (activeOccQueries[k] == qh) {
                    found = true;
                    break;
                  }
                }
                if (!found) {
                  if (activeOccCount < activeOccQueries.size()) {
                    activeOccQueries[activeOccCount++] = qh;
                  } else {
                    occlusionQueryUnknown = true;
                  }
                }
              }
            } else if ((qi.flags & 1u) != 0u && qh != 0u) {
              for (std::uint8_t k = 0u; k < activeOccCount; ++k) {
                if (activeOccQueries[k] == qh) {
                  activeOccQueries[k] = activeOccQueries[--activeOccCount];
                  break;
                }
              }
            }
          } else {
            occlusionQueryUnknown = true;
          }
          // A query after the last draw can belong to the preceding physical
          // pass yet fall inside the next segment's pre-draw record range.
          if (!inLookahead) lastQueryEnd = i + 1u;
          // The query itself never reads attachment data. A later compatible
          // draw can still reload it if visibility setup forces a physical close.
          if (inPassQuerySupported && passOpen && activePassEventIndex != kInvalidIndex) {
            events_[activePassEventIndex].hitQuery = true;
            continue;
          }
          const bool boundary = passOpen || pendingClear.aspects != 0u;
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
          if (!inLookahead) hasPresent = true;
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
          if (presentSrcOwningId != 0u) {
            DagEvent presEv{};
            presEv.kind = EventKind::Present;
            presEv.presentSourceOwningTex = presentSrcOwningId;
            presEv.presentSourceHandle = presentSrcHandle;
            presEv.presentSourceIsMsaa = presentSrcMsaa;
            presEv.autoDsHandle = initialState.autoDepthStencilHandle.value;
            presEv.discardDepthStencilOnPresent = initialState.discardDepthStencilOnPresent;
            presEv.discardBackbufferOnPresent = initialState.discardBackbufferOnPresent;
            presEv.isLookahead = inLookahead;
            if (!inLookahead) {
              presEv.firstSegmentRecordIndex = nextSegmentStart;
              presEv.endSegmentRecordIndex = i + 1u;
              nextSegmentStart = i + 1u;
            }
            if (pushEvent(presEv) == kInvalidIndex) return false;
          } else {
            DagEvent barrier{};
            barrier.kind = EventKind::Barrier;
            barrier.isLookahead = inLookahead;
            if (!inLookahead) {
              barrier.firstSegmentRecordIndex = nextSegmentStart;
              barrier.endSegmentRecordIndex = i + 1u;
              nextSegmentStart = i + 1u;
            }
            if (pushEvent(barrier) == kInvalidIndex) return false;
          }
          continue;
        }

        if (!inLookahead && kind == DirectWireOpcodeClass::Readback) {
          hasReadback = true;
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
            DagEvent surfEv{};
            surfEv.kind = EventKind::SurfaceOp;
            surfEv.surfSrcOwningTex = srcId;
            surfEv.surfDstOwningTex = dstId;
            surfEv.surfDstHandle = dstHandle;
            surfEv.surfDstFullOverwrite = dstFullOverwrite;
            surfEv.surfSrcIsMsaaResolve = srcIsMsaaResolve;
            surfEv.isLookahead = inLookahead;
            if (!inLookahead) {
              surfEv.firstSegmentRecordIndex = nextSegmentStart;
              surfEv.endSegmentRecordIndex = i + 1u;
              nextSegmentStart = i + 1u;
            }
            if (pushEvent(surfEv) == kInvalidIndex) return false;
            emittedTargetedSurfaceOp = true;
          }
        }
        if (!emittedTargetedSurfaceOp) {
          DagEvent barrier{};
          barrier.kind = EventKind::Barrier;
          barrier.isLookahead = inLookahead;
          if (!inLookahead) {
            barrier.firstSegmentRecordIndex = nextSegmentStart;
            barrier.endSegmentRecordIndex = i + 1u;
            nextSegmentStart = i + 1u;
          }
          if (pushEvent(barrier) == kInvalidIndex) return false;
        }
      }
      return true;
    };

    if (!scanChunk(slab, handles, recordCount, /*inLookahead=*/false)) {
      return false;
    }

    const bool keepOpenAcrossChunkEnd = chunkEndCanDefer && !hasPresent && !hasReadback;
    if (activePassEventIndex != kInvalidIndex) {
      preexistingAtLocalEnd_ = activePassEventIndex == preexistingPassEventIndex_;
      events_[activePassEventIndex].openAtChunkEnd = keepOpenAcrossChunkEnd;
    }
    if (!keepOpenAcrossChunkEnd) {
      closeVirtualPass(false, false);
    }
    if (!keepOpenAcrossChunkEnd || lookaheadChunks.empty()) {
      if (!flushPendingClearEvent(kChunkEndFlushTrigger, /*inLookahead=*/false)) return false;
    }

    if (!hasReadback && trackedCount_ > 0u && !lookaheadChunks.empty()) {
      bool sawLookaheadPresent = hasPresent;
      for (const auto& la : lookaheadChunks) {
        if (la.slab.size() < sizeof(D9CCommandChunkWireHeader) || la.recordCount == 0u) {
          break;
        }
        if (eventCount_ + 4u >= kMaxEvents) {
          break;
        }
        if (!scanChunk(la.slab, la.handles, la.recordCount, /*inLookahead=*/true)) {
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
    }

    runBackwardLiveness();
    valid_ = true;
    return true;
  }

private:
  struct TrackedSurface {
    std::uint64_t handle = 0u;
    std::uint64_t owningId = 0u;
    std::uint8_t liveMask = 0x7u;
    std::uint8_t crossFrameDiscardMask = 0u;
  };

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
    tracked_[trackedCount_++] = TrackedSurface{handleVal, owningId, 0x7u, crossFrameDiscardMask};
    return true;
  }

  std::uint8_t getLiveByHandle(std::uint64_t handleVal) const noexcept {
    if (handleVal == 0u) return 0x7u;
    for (std::uint32_t i = 0u; i < trackedCount_; ++i) {
      if (tracked_[i].handle == handleVal) return tracked_[i].liveMask;
    }
    return 0x7u;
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
      tracked_[i].liveMask = 0x7u;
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
          clearLiveByHandle(ev.surfDstHandle, 1u);
        } else if (ev.surfDstOwningTex != 0u) {
          setLiveByOwningId(ev.surfDstOwningTex, 0x7u);
        }
        // StretchRect from an MSAA color surface reads its 1x resolveTexture,
        // NOT the raw 4x MSAA sample buffer — keep MSAA sample store elidable
        // (MTLStoreActionMultisampleResolve + Memoryless) when no other pass reads it.
        if (ev.surfSrcOwningTex != 0u && !ev.surfSrcIsMsaaResolve) {
          setLiveByOwningId(ev.surfSrcOwningTex, 0x7u);
        }
        continue;
      }
      if (ev.kind == EventKind::Clear) {
        for (std::size_t s = 0u; s < ev.rtHandles.size(); ++s) {
          if (ev.rtHandles[s] == 0u) continue;
          if (ev.clearPartialReadMask & 1u) {
            setLiveByOwningId(ev.rtOwningTex[s], 1u);
          } else if (ev.clearFullCoverageMask & 1u) {
            clearLiveByHandle(ev.rtHandles[s], 1u);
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
          if (isAliasedAttachment(ev, rtId) || (getLiveByHandle(rtH) & 1u) != 0u) {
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
            if (ev.rtHandles[s] != 0u) clearLiveByHandle(ev.rtHandles[s], 1u);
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
        if ((ev.pendingClearAspects & 1u) != 0u) {
          clearLiveByHandle(ev.rtHandles[s], 1u);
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
        if ((ev.pendingClearAspects & 2u) != 0u) {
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
};

}  // namespace dxmt9::direct_wire
