// @formal-binding: domain=pass_lowering lean=Dxmt9TbdrValidator.IslandComposeValidator tla=formal/tla/direct_wire/PassStoreElisionRefinement.tla
#include "metal/tbdr/dxmt9_direct_metal_encoder.hpp"
#include "metal/tbdr/dxmt9_pass_store_elision.hpp"
#include "metal/tbdr/dxmt9_tbdr_subpass_fusion.hpp"
#include "d3d9_uma_const_ring.hpp"
#include "metal/generated/dxmt9_tbdr_pass_tables.generated.hpp"

#include <bit>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <source_location>
#include <vector>
#include "config/config.hpp"
#include "log/log.hpp"

namespace dxmt9::direct_wire {
namespace {
template <class T>
T load(const std::byte* bytes) {
  T value;
  std::memcpy(&value, bytes, sizeof(value));
  return value;
}

constexpr bool chunkPassDagEnabled() noexcept {
  return true;
}
bool drawActuallyUsesDepth(const DirectEncodeState& state) noexcept {
  if (state.renderStates[core::RS_Z_ENABLE] == 0u) return false;
  if (state.renderStates[core::RS_Z_WRITE_ENABLE] != 0u) return true;
  return state.renderStates[core::RS_Z_FUNC] != 8u /* D3DCMP_ALWAYS */;
}
void applyDirectStateTransitionDirtyRules(DirectEncodeState& state, core::Handle oldVs,
                                          core::Handle oldPs, core::Handle oldDecl,
                                          std::uint32_t oldFvf) noexcept {
  const bool declOrFvfChanged = (oldDecl != state.vertexDeclaration || oldFvf != state.fvf);
  const bool vsChanged = (oldVs != state.vertexShader);
  const bool psChanged = (oldPs != state.pixelShader);
  const bool fogTableActive = (state.renderStates[core::RS_FOG_ENABLE] != 0u &&
                               state.renderStates[core::RS_FOG_TABLE_MODE] != 0u);
  const std::uint8_t bits = generated::tbdrStateChangeDirtyBits(
      declOrFvfChanged, vsChanged, static_cast<bool>(state.vertexShader), psChanged,
      static_cast<bool>(state.pixelShader), fogTableActive);
  if ((bits & 1u) != 0u) {
    state.stateDirty = state.stateDirty | DirectDirtyMask::Streams;
    state.dirtyStreamMask = 0xffff;
  }
  if ((bits & 2u) != 0u) {
    state.stateDirty = state.stateDirty | DirectDirtyMask::FfpVs;
  }
  if ((bits & 4u) != 0u) {
    state.stateDirty = state.stateDirty | DirectDirtyMask::FfpPs;
  }
}

void mergeFusedPassDagHints(PassDagHints& mergedHints, const ChunkPassDag::DagEvent& ev,
                            bool suppressDsDiscard) noexcept {
  if (ev.dsHandle != 0u) {
    mergedHints.passUsesDepth = mergedHints.passUsesDepth || ev.usesDepth;
    mergedHints.passUsesStencil = mergedHints.passUsesStencil || ev.usesStencil;
    mergedHints.passWritesDepth = mergedHints.passWritesDepth || ev.writesDepth;
    mergedHints.passWritesStencil = mergedHints.passWritesStencil || ev.writesStencil;
    mergedHints.dsDiscardMask =
        generated::mergedFusionDsDiscardMask(suppressDsDiscard, ev.hints.dsDiscardMask);
  }
  if (suppressDsDiscard) {
    mergedHints.dsDiscardMask = 0u;
  }
  mergedHints.readsAllTextures = mergedHints.readsAllTextures || ev.readsAllTextures;
  mergedHints.hasVertexSampledTex = mergedHints.hasVertexSampledTex || ev.hasVertexSampledTex;
  for (std::uint8_t k = 0u; k < ev.sampledTexCount && k < ev.sampledTexIds.size(); ++k) {
    ChunkPassDag::insertSampledTextureId(mergedHints.sampledTexIds, mergedHints.sampledTexCount,
                                         mergedHints.readsAllTextures, ev.sampledTexIds[k]);
  }
}
}  // namespace

struct DirectMetalEncoder::ChunkSession {
  using Split = perf::EncoderSplitReason;

  DirectMetalEncoder& enc;
  ValidatedWireChunk& chunk;
  DirectMetalBackendOps& ops;
  const DirectEncodeChunkOptions& options;
  DirectEncodeChunkResult result{};
  D9CCommandChunkWireHeader header{};
  bool countersEnabled = false;
  bool tbdr = false;
  bool repeatIndexed = false;
  bool scanIslands = false;
  bool diagFusion = false;
  bool chunkHadInitialOcclusion = false;
  std::uint32_t i = 0u;
  std::uint32_t recordsInWindow = 0u;
  std::uint32_t nextRepeatIndex = UINT32_MAX;
  std::size_t nextInStreamUploadIdx = 0u;
  std::uint32_t recCursor = 0u;
  bool passHazardFree = false;
  bool usedAnyIslandReplay = false;
  bool cachedOpenRtsMatch = false;
  std::uint8_t cachedBoundRtMask = 0u;
  std::uint8_t cachedDrawColorMask = 0u;
  bool cachedStencilEnable = false;
  bool cachedWritesStencil = false;

  void close(Split reason, std::uint8_t discardAspects = 0u, std::uint8_t colorDiscardMask = 0u) {
    auto& state = enc.state_;
    if (state.passOpen) {
      ops.closeRenderPassWithDiscard(discardAspects, colorDiscardMask, reason);
      // QueuedPassContinuation.CountOnce: eager discards were counted at
      // open. A close can change only the still-pending store actions.
      const auto delta =
          computeCarriedDiscardCloseDelta(state.passOpen, discardAspects, state.pendingDsStoreMask,
                                          colorDiscardMask, state.pendingColorStoreMask);
      result.discardedDepthStores += delta.depthCount;
      result.discardedStencilStores += delta.stencilCount;
      result.discardedColorStores += delta.colorCount;
    }
    state.onRenderPassClosed();
    state.encoderDirty = encoderDirtyAfterMetal4PassClose();
    passHazardFree = false;
    cachedOpenRtsMatch = false;
  }

  void closeWithCarriedHints(Split reason, std::uint8_t ds = 0u, std::uint8_t colors = 0u) {
    auto& state = enc.state_;
    const auto* hints = (state.passOpen && result.openedPasses == 0u)
                            ? enc.passDag_.getPreexistingPassHints()
                            : nullptr;
    const bool hintsValid = hints != nullptr && hints->valid;
    ds = generated::carriedHintsCloseMask(state.passOpen, result.openedPasses, hintsValid, ds,
                                          hintsValid ? hints->dsDiscardMask : 0u,
                                          state.pendingDsStoreMask);
    colors = generated::carriedHintsCloseMask(state.passOpen, result.openedPasses, hintsValid,
                                              colors, hintsValid ? hints->colorDiscardMask : 0u,
                                              state.pendingColorStoreMask);
    close(reason, ds, colors);
  }

  DirectEncodeChunkResult fail(std::source_location where = std::source_location::current()) {
    // Decode diagnostic context only on failure; no observer state per record.
    std::uint32_t opcode = 0;
    if (chunk.slab.size() >= sizeof(D9CCommandChunkWireHeader)) {
      const auto h = load<D9CCommandChunkWireHeader>(chunk.slab.data());
      if (i < h.recordCount)
        opcode = load<D9CCommandChunkWireRecordHeader>(chunk.slab.data() + h.recordTableOffset +
                                                       i * sizeof(D9CCommandChunkWireRecordHeader))
                     .type;
    }
    util::logf(util::LogLevel::Error, "dxmt9-direct-wire",
               "encode failed seq=%llu record=%u opcode=%u reason=%s:%u committed=%u",
               static_cast<unsigned long long>(chunk.chunkSeqId), i, opcode, where.file_name(),
               where.line(), result.committedSubCbs);
    close(Split::OrderedControl);
    enc.state_.pendingClear.reset();
    result.terminalFailure = true;
    if (requiresPostEffectPrefixDrain(result.committedSubCbs, true))
      result.prefixDrained = ops.drainCommittedPrefixFence();
    return result;
  }

  bool flushClear(std::uint32_t triggerRecIdx) {
    auto& state = enc.state_;
    auto& pending = state.pendingClear;
    if (!pending.aspects) return true;
    std::uint8_t liveColorMask = (pending.aspects & 1u) != 0u ? 0xfu : 0u;
    if (tbdr && ops.supportsDeadClearElision() && enc.passDag_.valid()) {
      const auto info = enc.passDag_.findPendingClearFlushInfo(triggerRecIdx);
      const core::Handle expectedDs =
          (pending.aspects & (2u | 4u)) == 0u ? core::Handle{} : pending.depthStencil;
      bool targetsMatch = info.valid && info.expectedAspects == pending.aspects &&
                          info.expectedDsHandle == expectedDs.value;
      if (targetsMatch) {
        for (std::size_t rtIdx = 0u; rtIdx < 4u; ++rtIdx) {
          const std::uint64_t expectedRt =
              pending.renderTargets[rtIdx] ? pending.renderTargets[rtIdx].value : 0u;
          if (info.expectedRtHandles[rtIdx] != expectedRt) {
            targetsMatch = false;
            break;
          }
        }
      }
      if (targetsMatch) {
        const std::uint8_t liveAspects =
            filterLivePendingClearAspects(tbdr, true, pending.aspects, info.liveAspects);
        if (liveAspects == 0u) {
          ++result.deadClearPassesCulled;
          pending.reset();
          return true;
        }
        pending.aspects = liveAspects;
        liveColorMask = (liveAspects & 1u) != 0u ? info.liveColorMask : 0u;
      }
    }
    ActivePassWriteTextures writes;
    const std::array<core::Handle, 4> flushRts =
        (pending.aspects & 1u) == 0u ? std::array<core::Handle, 4>{} : pending.renderTargets;
    const core::Handle flushDs =
        (pending.aspects & (2u | 4u)) == 0u ? core::Handle{} : pending.depthStencil;
    PassDagHints clearHints{};
    clearHints.valid = true;
    clearHints.colorWrittenMask = liveColorMask;
    clearHints.passUsesDepth = (pending.aspects & 2u) != 0u;
    clearHints.passUsesStencil = (pending.aspects & 4u) != 0u;
    clearHints.passWritesDepth = clearHints.passUsesDepth;
    clearHints.passWritesStencil = clearHints.passUsesStencil;
    clearHints.readsAllTextures = false;
    clearHints.sampledTexCount = 0u;
    OpenedPassAttachments attached{};
    if (!ops.openRenderPassWithHints(flushRts, flushDs, &pending, writes, clearHints, attached))
      return false;
    result.strippedColorAttachments +=
        static_cast<std::uint32_t>(std::popcount(static_cast<unsigned>(attached.omittedColorMask)));
    if (attached.unwrittenStencilElided) ++result.unwrittenStencilElided;
    ++result.openedPasses;
    ++result.pendingClearsFlushed;
    ops.closeRenderPassWithDiscard(0u, 0u, Split::ClearBarrier);
    pending.reset();
    state.encoderDirty = state.encoderDirty | encoderDirtyAfterMetal4PassClose();
    return true;
  }

  bool split(bool more, bool passBoundary) {
    if (__builtin_expect(!direct_wire::generated::shouldSplitMidChunkSubCb(
                             static_cast<std::uint8_t>(options.midChunkPolicy), more, passBoundary,
                             result.committedSubCbs, recordsInWindow, options.midChunkCap),
                         1)) {
      return true;
    }
    closeWithCarriedHints(Split::OrderedControl);
    if (!flushClear(i)) return false;
    if (!ops.commitSubCommandBuffer(false, chunk.chunkSeqId, false, 0)) return false;
    ++result.committedSubCbs;
    recordsInWindow = 0;
    return true;
  }

  std::span<const DirectInStreamUpload> subspanUploadsInRange(std::uint32_t beginRec,
                                                              std::uint32_t endRec) const noexcept {
    if (chunk.inStreamUploads.empty() || beginRec >= endRec) return {};
    auto cmp = [](const DirectInStreamUpload& u, std::uint32_t target) noexcept {
      return u.recordIndex < target;
    };
    auto first =
        std::lower_bound(chunk.inStreamUploads.begin(), chunk.inStreamUploads.end(), beginRec, cmp);
    if (first == chunk.inStreamUploads.end() || first->recordIndex >= endRec) return {};
    auto last = std::lower_bound(first, chunk.inStreamUploads.end(), endRec, cmp);
    if (first == last) return {};
    return std::span<const DirectInStreamUpload>(&*first, static_cast<std::size_t>(last - first));
  }

  bool allUploadsInRangeArePureBuffer(std::uint32_t beginRec, std::uint32_t endRec) const noexcept {
    const auto ups = subspanUploadsInRange(beginRec, endRec);
    for (const auto& u : ups) {
      if (!generated::tbdrIsPureBufferUpload(!u.textureUploads.empty())) return false;
    }
    return true;
  }

  bool gapOnlyStateOrPureBufferUpload(std::uint32_t beginRec, std::uint32_t endRec,
                                      bool& outHasUpload) const noexcept {
    outHasUpload = false;
    if (beginRec >= endRec || endRec > header.recordCount) return false;
    for (std::uint32_t r = beginRec; r < endRec; ++r) {
      const auto rec =
          load<D9CCommandChunkWireRecordHeader>(chunk.slab.data() + header.recordTableOffset +
                                                r * sizeof(D9CCommandChunkWireRecordHeader));
      const auto rKind = classifyDirectWireOpcode(rec.type);
      if (rKind == DirectWireOpcodeClass::ConstantUpload ||
          rKind == DirectWireOpcodeClass::ApplyState) {
        continue;
      }
      if (rKind == DirectWireOpcodeClass::UploadCommit &&
          rec.type != D9C_COMMAND_RECORD_UPLOAD_TEXTURE_SUBRESOURCE) {
        const auto ups = subspanUploadsInRange(r, r + 1u);
        if (ups.size() != 1u ||
            !generated::tbdrIsPureBufferUpload(!ups[0].textureUploads.empty())) {
          return false;
        }
        outHasUpload = true;
        continue;
      }
      return false;
    }
    return true;
  }

  bool applyBufferUploadCommit(std::uint32_t recIdx, const DirectInStreamUpload*& outUpload) {
    outUpload = nullptr;
    if (nextInStreamUploadIdx >= chunk.inStreamUploads.size() ||
        chunk.inStreamUploads[nextInStreamUploadIdx].recordIndex != recIdx) {
      return false;
    }
    const auto& upload = chunk.inStreamUploads[nextInStreamUploadIdx++];
    for (const auto& c : upload.copies) {
      if (c.size != 0u) {
        std::memcpy(c.dst, upload.ringData + c.srcOffset, c.size);
      }
    }
    if (!upload.overrides.empty()) {
      ops.applyInStreamBufferOverrides(upload.overrides, enc.state_);
    }
    outUpload = &upload;
    return true;
  }

  void finishUploadConsumerAdvance(const DirectInStreamUpload& upload) const noexcept {
    if (upload.deferConsumerAdvanceToGpu &&
        upload.advanceConsumerCursor != d3d9::kSharedUploadNoAdvance && upload.consumerTracker) {
      upload.consumerTracker->noteDeferredUpload(upload.advanceConsumerCursor);
    } else if (!upload.deferConsumerAdvanceToGpu &&
               upload.advanceConsumerCursor != d3d9::kSharedUploadNoAdvance && upload.ringHeader) {
      if (upload.consumerTracker) {
        upload.consumerTracker->completeNonDeferredUpload(upload.advanceConsumerCursor,
                                                          upload.ringHeader);
      } else {
        std::uint64_t prev = __atomic_load_n(&upload.ringHeader->consumerCursor, __ATOMIC_RELAXED);
        while (upload.advanceConsumerCursor > prev &&
               !__atomic_compare_exchange_n(&upload.ringHeader->consumerCursor, &prev,
                                            upload.advanceConsumerCursor, /*weak=*/true,
                                            __ATOMIC_RELEASE, __ATOMIC_RELAXED)) {
        }
      }
    }
  }

  bool resolveUpData(const D9CCommandChunkWireDrawHeader& dr, std::span<const std::byte> pay,
                     DirectUpData& outUpData) const {
    outUpData = {};
    for (unsigned sec = 0u; sec < dr.sectionCount; ++sec) {
      const auto desc = load<D9CCommandChunkWireSectionDesc>(
          pay.data() + dr.sectionTableOffset + sec * sizeof(D9CCommandChunkWireSectionDesc));
      if (desc.kind == D9C_COMMAND_CHUNK_SECTION_UP_VERTEX_DATA) {
        outUpData.vertex = pay.subspan(desc.payloadOffset, desc.byteSize);
      } else if (desc.kind == D9C_COMMAND_CHUNK_SECTION_UP_INDEX_DATA) {
        outUpData.index = pay.subspan(desc.payloadOffset, desc.byteSize);
      } else if (desc.kind == D9C_COMMAND_CHUNK_SECTION_UMA_UP) {
        const auto up = load<D9CCommandChunkWireUmaUp>(pay.data() + desc.payloadOffset);
        if (!ops.resolveSharedUp(up, outUpData)) return false;
      }
    }
    return true;
  }

  bool encodeSingleRecord(std::uint32_t recIdx, bool more, bool anyOrderHints,
                          const PassDagHints* certifiedHints = nullptr,
                          std::uint32_t certifiedHintDrawRec = ChunkPassDag::kInvalidIndex,
                          bool suppressFallbackDagLookup = false) {
    auto& state_ = enc.state_;
    auto& passDag_ = enc.passDag_;
    i = recIdx;
    if (options.traceLowering) {
      ops.noteActiveTraceOpId(options.traceOpIdBase + recIdx);
    }
    const auto record = load<D9CCommandChunkWireRecordHeader>(
        chunk.slab.data() + header.recordTableOffset + i * sizeof(D9CCommandChunkWireRecordHeader));
    const std::span<const std::byte> payload(
        chunk.slab.data() + header.payloadArenaOffset + record.payloadOffset, record.payloadSize);
    const auto kind = classifyDirectWireOpcode(record.type);
    if (kind == DirectWireOpcodeClass::ConstantUpload) {
      if (!state_.applyConstantRecord(record.type, payload)) return false;
    } else if (kind == DirectWireOpcodeClass::UploadCommit) {
      const DirectInStreamUpload* upload = nullptr;
      if (!applyBufferUploadCommit(i, upload)) return false;
      if (!upload->textureUploads.empty()) {
        closeWithCarriedHints(Split::Upload);
        if (!flushClear(i)) return false;
        if (!ops.encodeUmaTextureUploads(*upload)) return false;
      }
      finishUploadConsumerAdvance(*upload);
    } else if (kind == DirectWireOpcodeClass::ApplyState || kind == DirectWireOpcodeClass::Draw) {
      const auto draw = load<D9CCommandChunkWireDrawHeader>(payload.data());
      const bool indexedList = repeatIndexed && !anyOrderHints &&
                               record.type == D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE &&
                               draw.primitiveType == 4u;
      if (indexedList &&
          canRepeatIndexed(
              recIdx == nextRepeatIndex, state_.passOpen, state_.pendingClear.aspects != 0u,
              passHazardFree || !state_.activeWriteTextures.count || !state_.nonNullTextureMask,
              anyOrderHints, draw.sectionCount, record.handleCount, draw.baseVertex)) {
        const auto resultCode = ops.tryRepeatIndexed(state_, draw);
        if (resultCode == IndexedRepeatResult::Failed) return false;
        if (resultCode == IndexedRepeatResult::Encoded) {
          ++result.encodedDraws;
          ++recordsInWindow;
          nextRepeatIndex = recIdx + 1u;
          return true;
        }
      }
      const auto oldVs = state_.vertexShader, oldPs = state_.pixelShader;
      const auto oldDecl = state_.vertexDeclaration;
      const auto oldFvf = state_.fvf;
      if (!state_.applyValidatedSparseSections(payload,
                                               std::span<const DirectWireHandleRef>(chunk.handles)))
        return false;
      // Metal preserves resource bindings across pipeline switches. Only a
      // layout change can expose streams that were not previously consumed.
      applyDirectStateTransitionDirtyRules(state_, oldVs, oldPs, oldDecl, oldFvf);
      if (kind == DirectWireOpcodeClass::Draw) {
        if (state_.drawPredicatesDirty) {
          std::uint8_t rtMask = 0u;
          for (std::size_t rtIdx = 0u; rtIdx < state_.renderTargets.size(); ++rtIdx) {
            if (state_.renderTargets[rtIdx]) rtMask |= static_cast<std::uint8_t>(1u << rtIdx);
          }
          cachedBoundRtMask = rtMask;
          cachedDrawColorMask =
              computeDrawColorWriteMask(rtMask, state_.renderStates[core::RS_COLOR_WRITE_ENABLE],
                                        state_.renderStates[core::RS_COLOR_WRITE_ENABLE1],
                                        state_.renderStates[core::RS_COLOR_WRITE_ENABLE2],
                                        state_.renderStates[core::RS_COLOR_WRITE_ENABLE3]);
          cachedStencilEnable = state_.renderStates[core::RS_STENCIL_ENABLE] != 0u;
          cachedWritesStencil = drawWritesStencilState(
              cachedStencilEnable, state_.renderStates[core::RS_STENCIL_WRITEMASK],
              state_.renderStates[core::RS_STENCIL_FAIL],
              state_.renderStates[core::RS_STENCIL_ZFAIL],
              state_.renderStates[core::RS_STENCIL_PASS],
              state_.renderStates[core::RS_TWO_SIDED_STENCIL_MODE] != 0u,
              state_.renderStates[core::RS_STENCIL_CCW_FAIL],
              state_.renderStates[core::RS_STENCIL_CCW_ZFAIL],
              state_.renderStates[core::RS_STENCIL_CCW_PASS],
              state_.renderStates[core::RS_CULL_MODE]);
          cachedOpenRtsMatch = state_.passOpen && (state_.openRts == state_.renderTargets);
          state_.drawPredicatesDirty = false;
        }
        const std::uint8_t boundRtMask = cachedBoundRtMask;
        const std::uint8_t drawColorMask = cachedDrawColorMask;
        const bool zEnableNow = state_.renderStates[core::RS_Z_ENABLE] != 0u;
        const bool zWriteNow = state_.renderStates[core::RS_Z_WRITE_ENABLE] != 0u;
        const bool stencilEnableNow = cachedStencilEnable;
        const bool writesStencilNow = cachedWritesStencil;
        if (isDeadDrawState(tbdr, boundRtMask, static_cast<bool>(state_.depthStencil),
                            drawColorMask, zEnableNow, zWriteNow, writesStencilNow,
                            ops.hasActiveOcclusionQuery())) {
          ++result.deadDrawsSkipped;
          return true;
        }
        auto resolveDrawSampledMask = [&]() noexcept -> std::uint32_t {
          std::uint32_t m = 0u;
          if (passDag_.lookupCachedShaderSampledMask(state_.vertexShader, state_.pixelShader, m)) {
            return m;
          }
          return ops.resolveSampledTextureMask(state_);
        };
        auto resolveDrawTexOwningId = [&](core::Handle h) noexcept -> std::uint64_t {
          std::uint64_t oid = 0u;
          if (passDag_.lookupCachedTexOwningId(h, oid)) {
            return oid;
          }
          return ops.resolveSampledTextureOwningId(h);
        };
        bool hazard = false;
        const bool mayIntroduceHazard =
            ((state_.stateDirty | state_.encoderDirty) &
             (DirectDirtyMask::Textures | DirectDirtyMask::Pipeline | DirectDirtyMask::FfpPs)) !=
            DirectDirtyMask::None;
        if (state_.passOpen && state_.activeWriteTextures.count != 0 &&
            state_.nonNullTextureMask != 0 && (!passHazardFree || mayIntroduceHazard)) {
          auto mask = state_.nonNullTextureMask & resolveDrawSampledMask();
          while (mask && !hazard) {
            const auto slot = std::countr_zero(mask);
            mask &= mask - 1;
            hazard = state_.checkActivePassRawHazard(resolveDrawTexOwningId(state_.textures[slot]));
          }
          passHazardFree = !hazard;
        }
        const bool usesDepth = drawActuallyUsesDepth(state_);
        const bool usesStencil = stencilEnableNow;
        const bool needDs = usesDepth || usesStencil;
        const bool dsIncompatible = state_.openDs
                                        ? (state_.openDs != state_.depthStencil ||
                                           state_.needsDsReopen(usesDepth, usesStencil))
                                        : (needDs && static_cast<bool>(state_.depthStencil));
        const bool drawSrgbWrite = (state_.renderStates[core::RS_SRGB_WRITE_ENABLE] != 0u);
        const bool changed = state_.passOpen && (!cachedOpenRtsMatch || dsIncompatible ||
                                                 state_.needsColorReopen(drawColorMask) ||
                                                 state_.openPassSrgbWrite != drawSrgbWrite);
        if (hazard || changed) {
          closeWithCarriedHints(hazard ? Split::Hazard : Split::RenderTargetChange);
          if (hazard) ++result.rawHazardSplits;
          if (!split(true, true)) return false;
        }
        auto pendingClearSampleHazard = [&]() -> bool {
          if (!state_.pendingClear.aspects || !state_.nonNullTextureMask) return false;
          auto mask = state_.nonNullTextureMask & resolveDrawSampledMask();
          if (!mask) return false;
          ActivePassWriteTextures clearWrites{};
          if (state_.pendingClear.aspects & 1u) {
            for (auto rt : state_.pendingClear.renderTargets) {
              if (rt)
                clearWrites.owningTextures[clearWrites.count++] = ops.resolveOwningTextureId(rt);
            }
          }
          if ((state_.pendingClear.aspects & (2u | 4u)) && state_.pendingClear.depthStencil) {
            clearWrites.owningTextures[clearWrites.count++] =
                ops.resolveOwningTextureId(state_.pendingClear.depthStencil);
          }
          if (!clearWrites.count) return false;
          while (mask) {
            const auto slot = std::countr_zero(mask);
            mask &= mask - 1;
            if (hasActivePassRawHazard(clearWrites,
                                       resolveDrawTexOwningId(state_.textures[slot]))) {
              return true;
            }
          }
          return false;
        };
        if (state_.pendingClear.aspects &&
            (state_.pendingClear.renderTargets != state_.renderTargets ||
             state_.pendingClear.depthStencil != state_.depthStencil || pendingClearSampleHazard()))
          if (!flushClear(i)) return false;
        DirectUpData upData{};
        if (record.type == D9C_COMMAND_RECORD_DRAW_PRIMITIVE_UP ||
            record.type == D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE_UP) {
          if (!resolveUpData(draw, payload, upData)) return false;
        }
        if (!state_.passOpen) {
          ActivePassWriteTextures writes;
          auto* pending = state_.pendingClear.aspects ? &state_.pendingClear : nullptr;
          core::Handle passDs = state_.depthStencil;
          const bool pendingNeedsDs = pending && ((pending->aspects & (2u | 4u)) != 0u);
          const bool groupNeedsDs =
              (certifiedHints != nullptr && i == certifiedHintDrawRec) &&
              (certifiedHints->passUsesDepth || certifiedHints->passUsesStencil);
          if (tbdr && passDs && !needDs && !groupNeedsDs && !pendingNeedsDs && boundRtMask != 0u) {
            const auto colorFacts =
                ops.resolveAttachmentClearFacts(state_.renderTargets, core::Handle{}, 1u,
                                                state_.viewport, state_.scissorRect, false);
            if ((colorFacts.backingPresentAspects & 1u) != 0u) {
              passDs = core::Handle{};
            }
          }
          PassDagHints effHints{};
          const PassDagHints* dagHints = nullptr;
          if (certifiedHints != nullptr && i == certifiedHintDrawRec) {
            dagHints = certifiedHints;
          } else if (!suppressFallbackDagLookup) {
            dagHints = anyOrderHints ? passDag_.findHintsForDrawRecordAnyOrder(i)
                                     : passDag_.findHintsForDrawRecord(i);
          }
          if (dagHints && dagHints->valid) {
            effHints = *dagHints;
            if (!passDs) {
              effHints.dsDiscardMask = 0u;
              effHints.deferDsStore = false;
            }
          } else if (tbdr && passDs && !suppressFallbackDagLookup) {
            const bool perNEnabled = options.midChunkPolicy == MidChunkCommitPolicy::PerNRecords &&
                                     options.midChunkCap != 0u;
            const std::uint32_t perNRemaining = perNEnabled && options.midChunkCap > recordsInWindow
                                                    ? (options.midChunkCap - recordsInWindow)
                                                    : 0u;
            const bool chunkEndCanDefer =
                options.deferEndOfChunkClose && !chunk.hasPresent && !chunk.hasReadback;
            const auto prediction = predictEagerDsDiscardWithStatus(
                std::span<const std::byte>(chunk.slab.data(), chunk.slab.size()),
                std::span<const DirectWireHandleRef>(chunk.handles), header.recordCount, i + 1u,
                state_.renderTargets, passDs, state_.viewport, state_.scissorRect,
                state_.renderStates[core::RS_SCISSOR_TEST_ENABLE] != 0u, drawSrgbWrite,
                state_.textures, state_.nonNullTextureMask, perNEnabled, perNRemaining,
                chunkEndCanDefer, [&](core::Handle h) { return ops.resolveOwningTextureId(h); },
                [&](core::Handle h) { return ops.resolveSampledTextureOwningId(h); },
                [&](const std::array<core::Handle, 4>& rts, core::Handle ds,
                    std::uint32_t clearFlags, const D9CViewport& vp, const D9CRect& sc, bool scEn) {
                  return ops.resolveAttachmentClearFacts(rts, ds, clearFlags, vp, sc, scEn);
                });
            effHints.dsDiscardMask = prediction.discardMask;
            effHints.deferDsStore = prediction.undecided && prediction.discardMask == 0u;
            effHints.passUsesDepth = true;
            effHints.passUsesStencil = true;
          } else {
            effHints.passUsesDepth = true;
            effHints.passUsesStencil = true;
          }
          if (tbdr) {
            const std::uint8_t overwriteMask = ops.computeFullscreenOpaqueOverwriteMask(
                state_, record.type, draw, chunk.bufferSnapshots, upData.vertex, upData.index,
                pending);
            effHints.colorLoadDontCareMask = static_cast<std::uint8_t>(overwriteMask & 0x0fu);
            effHints.depthLoadDontCare = (overwriteMask & 0x10u) != 0u;
          }
          effHints.srgbWriteEnable = drawSrgbWrite;
          OpenedPassAttachments attached{};
          if (!ops.openRenderPassWithHints(state_.renderTargets, passDs, pending, writes, effHints,
                                           attached))
            return false;
          for (std::size_t rtIdx = 0u; rtIdx < state_.renderTargets.size(); ++rtIdx) {
            if (state_.renderTargets[rtIdx] && (attached.eagerColorMask & (1u << rtIdx)) != 0u) {
              ++result.discardedColorStores;
            }
            if (state_.renderTargets[rtIdx] &&
                (effHints.colorLoadDontCareMask & (1u << rtIdx)) != 0u) {
              ++result.fullscreenOverwriteDontCareLoads;
            }
          }
          if (passDs && attached.depth && effHints.depthLoadDontCare) {
            ++result.fullscreenOverwriteDontCareLoads;
          }
          if (attached.depth && (effHints.dsDiscardMask & 2u)) ++result.discardedDepthStores;
          if (attached.stencil && (effHints.dsDiscardMask & 4u)) ++result.discardedStencilStores;
          result.strippedColorAttachments += static_cast<std::uint32_t>(
              std::popcount(static_cast<unsigned>(attached.omittedColorMask)));
          if (attached.unwrittenStencilElided) ++result.unwrittenStencilElided;
          if (pending) ++result.pendingClearsFlushed;
          state_.pendingClear.reset();
          state_.onRenderPassOpened(state_.renderTargets, passDs, writes, attached,
                                    ops.preservesMetal4TablesOnPassOpen(), drawSrgbWrite);
          cachedOpenRtsMatch = true;
          state_.pendingDsStoreMask =
              effHints.deferDsStore ? (attached.attachedDsMask() & ~effHints.dsDiscardMask) : 0u;
          state_.pendingColorStoreMask = attached.pendingColorMask;
          ++result.openedPasses;
        }
        if (!ops.flushDirtyBindingsAndDraw(state_, record.type, draw, chunk.handles,
                                           chunk.bufferSnapshots, upData))
          return false;
        ++result.encodedDraws;
        ++recordsInWindow;
        if (indexedList) nextRepeatIndex = recIdx + 1u;
        if (record.type == D9C_COMMAND_RECORD_DRAW_PRIMITIVE_UP ||
            record.type == D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE_UP) {
          state_.encoderDirty = state_.encoderDirty | DirectDirtyMask::Streams;
          state_.dirtyStreamMask |= 1;
          if (record.type == D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE_UP)
            state_.encoderDirty = state_.encoderDirty | DirectDirtyMask::IndexBuffer;
        }
        if (!split(more, false)) return false;
      }
    } else if (kind == DirectWireOpcodeClass::Clear) {
      const auto clear = load<D9CCommandChunkWireClear>(payload.data());
      if (clear.rectOffset > payload.size() ||
          clear.rectCount > (payload.size() - clear.rectOffset) / sizeof(D9CRect))
        return false;
      const std::span<const D9CRect> clearRects(
          reinterpret_cast<const D9CRect*>(payload.data() + clear.rectOffset), clear.rectCount);
      const bool scissorEnabled = state_.renderStates[core::RS_SCISSOR_TEST_ENABLE] != 0;
      const std::array<core::Handle, 4> clearRts =
          (clear.flags & 1u) == 0u ? std::array<core::Handle, 4>{} : state_.renderTargets;
      const core::Handle clearDs =
          (clear.flags & (2u | 4u)) == 0u ? core::Handle{} : state_.depthStencil;
      auto facts =
          ops.resolveAttachmentClearFacts(state_.renderTargets, state_.depthStencil, clear.flags,
                                          state_.viewport, state_.scissorRect, scissorEnabled);
      const bool anyRectCoversFull =
          clear.rectCount > 0u &&
          ops.resolveClearRectsCoverAttachment(clearRts, clearDs, clear.flags, state_.viewport,
                                               state_.scissorRect, scissorEnabled, clearRects);
      facts.rectCount = clear.rectCount;
      facts.anyRectCoversFull = anyRectCoversFull;
      facts.activePassOpen = false;
      const bool fullCover = generated::clearCoversFullAttachment(
          clear.rectCount, anyRectCoversFull, facts.viewportCoversAttachment, facts.scissorEnabled,
          facts.scissorCoversAttachment);
      const bool perNEnabled =
          options.midChunkPolicy == MidChunkCommitPolicy::PerNRecords && options.midChunkCap != 0u;
      const bool inPassClearAllowed = tbdr && ops.supportsInPassClear() && !perNEnabled;
      if (inPassClearAllowed && state_.passOpen) {
        const bool wantColor = (clear.flags & 1u) != 0u;
        const bool wantDepth = (clear.flags & 2u) != 0u;
        const bool wantStencil = (clear.flags & 4u) != 0u;
        std::uint8_t boundRtMask = 0u;
        std::uint8_t openLiveAspects = 0u;
        for (std::size_t rtIdx = 0u; rtIdx < state_.renderTargets.size(); ++rtIdx) {
          if (state_.renderTargets[rtIdx]) boundRtMask |= static_cast<std::uint8_t>(1u << rtIdx);
        }
        for (std::size_t rtIdx = 0u; rtIdx < state_.openRts.size(); ++rtIdx) {
          if (state_.openRts[rtIdx] &&
              (state_.openColorOmittedMask & static_cast<std::uint8_t>(1u << rtIdx)) == 0u) {
            openLiveAspects |= 1u;
          }
        }
        if (state_.openDs) {
          if (state_.openDsHasDepth) openLiveAspects |= 2u;
          if (state_.openDsHasStencil) openLiveAspects |= 4u;
        }
        const bool colorOk = !wantColor || (state_.openRts == state_.renderTargets &&
                                            (facts.backingPresentAspects & 1u) != 0u &&
                                            !state_.needsColorReopen(boundRtMask));
        const bool depthOk =
            !wantDepth ||
            (state_.openDs && state_.openDs == state_.depthStencil && state_.openDsHasDepth &&
             (facts.backingPresentAspects & 2u) != 0u && facts.preservesUnclearedAspects);
        const bool stencilOk =
            !wantStencil ||
            (state_.openDs && state_.openDs == state_.depthStencil && state_.openDsHasStencil &&
             !state_.openUnwrittenStencilElided && (facts.backingPresentAspects & 4u) != 0u &&
             facts.preservesUnclearedAspects);
        const bool noReadOnlyDs = !(wantDepth || wantStencil) || !state_.openDsHazardReadOnly;
        const bool noMixedSrgb =
            !wantColor || !(state_.openPassSrgbWrite && state_.openColorHasMixedSrgb);
        const bool canInPass = generated::canEmitInPassClearGuard(generated::InPassClearGuardInput{
            .tbdr = inPassClearAllowed,
            .passOpen = state_.passOpen,
            .fusedSubpassActive = false,
            .hasActiveOcclusion = ops.hasActiveOcclusionQuery() || chunkHadInitialOcclusion,
            .validAspectMask = clear.flags != 0u && (clear.flags & ~7u) == 0u,
            .colorOk = colorOk,
            .depthOk = depthOk,
            .stencilOk = stencilOk,
            .noReadOnlyDsConflict = noReadOnlyDs,
            .noMixedSrgbConflict = noMixedSrgb,
        });
        const auto action = generated::decideClearLoweringAction(generated::ClearLoweringInput{
            .tbdr = inPassClearAllowed,
            .passOpen = state_.passOpen,
            .fullCover = fullCover,
            .preservesUncleared = facts.preservesUnclearedAspects,
            .requestedAspects = facts.requestedAspects,
            .backingPresentAspects = facts.backingPresentAspects,
            .openLiveAspects = openLiveAspects,
            .canInPassDraw = canInPass,
        });
        if (action == generated::ClearLoweringAction::InPassClearDraw) {
          const auto inPassRes = ops.tryEmitInPassClear(state_, clear, clearRects, scissorEnabled);
          if (inPassRes == InPassClearResult::Failed) return false;
          if (inPassRes == InPassClearResult::Handled) {
            ++result.inPassClears;
            nextRepeatIndex = UINT32_MAX;
            return true;
          }
        }
      }
      const bool wasOpen = state_.passOpen;
      std::uint8_t discardAspects =
          (tbdr && wasOpen)
              ? computePassCloseDiscardAspects(state_.openDs.value, state_.depthStencil.value,
                                               facts, clear.rectCount)
              : 0u;
      std::uint8_t colorDiscardMask = 0u;
      if (tbdr && wasOpen && (clear.flags & 1u) != 0u && fullCover &&
          facts.preservesUnclearedAspects && (facts.backingPresentAspects & 1u) != 0u) {
        for (std::size_t rtIdx = 0u; rtIdx < state_.openRts.size(); ++rtIdx) {
          if (state_.openRts[rtIdx] && state_.openRts[rtIdx] == state_.renderTargets[rtIdx]) {
            colorDiscardMask |= static_cast<std::uint8_t>(1u << rtIdx);
          }
        }
      }
      closeWithCarriedHints(Split::ClearBarrier, discardAspects, colorDiscardMask);
      if (wasOpen && !split(more, true)) return false;
      if (canCoalescePendingClear(facts)) {
        if (!state_.pendingClear.canCoalesce(facts, state_.renderTargets, state_.depthStencil))
          if (!flushClear(i)) return false;
        if (!state_.pendingClear.coalesce(facts, clear, state_.renderTargets, state_.depthStencil,
                                          options.traceLowering ? (options.traceOpIdBase + i) : 0u))
          return false;
        ++result.pendingClearsFused;
      } else {
        if (!flushClear(i) ||
            !ops.emitImmediateClear(clear, clearRects, state_.renderTargets, state_.depthStencil,
                                    state_.viewport, state_.scissorRect, scissorEnabled))
          return false;
      }
    } else if (kind == DirectWireOpcodeClass::Query && state_.passOpen &&
               !state_.pendingClear.aspects) {
      const auto inPass = ops.tryEmitInPassQueryIssue(payload, chunk.handles, chunk.chunkSeqId);
      if (inPass == InPassQueryResult::Failed) return false;
      if (inPass == InPassQueryResult::Handled) {
        ++result.inPassQueryIssues;
        ++recordsInWindow;
        if (!split(more, false)) return false;
      } else {
        const bool boundary = state_.passOpen || state_.pendingClear.aspects;
        closeWithCarriedHints(Split::Query);
        if (!flushClear(i)) return false;
        if (!split(more, boundary)) return false;
        if (!ops.emitQueryIssue(payload, chunk.handles, chunk.chunkSeqId)) return false;
      }
    } else {
      const bool boundary = state_.passOpen || state_.pendingClear.aspects;
      std::uint8_t closeDsDiscard = 0u;
      std::uint8_t closeColorDiscard = 0u;
      if (tbdr && state_.passOpen) {
        if (kind == DirectWireOpcodeClass::Present) {
          if (state_.openDs && ((state_.discardDepthStencilOnPresent &&
                                 state_.openDs == state_.autoDepthStencilHandle) ||
                                ops.resolveSurfaceIsDiscardable(state_.openDs))) {
            closeDsDiscard |= (2u | 4u);
          }
          if (state_.discardBackbufferOnPresent &&
              payload.size() >= sizeof(D9CCommandChunkWirePresent)) {
            const auto wirePresent = load<D9CCommandChunkWirePresent>(payload.data());
            if (wirePresent.sourceHandleIndex != D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX &&
                wirePresent.sourceHandleIndex < chunk.handles.size()) {
              const core::Handle srcH = chunk.handles[wirePresent.sourceHandleIndex].handle;
              if (srcH && ops.resolveSurfaceIsMsaa(srcH)) {
                for (std::size_t rtIdx = 0u; rtIdx < state_.openRts.size(); ++rtIdx) {
                  if (state_.openRts[rtIdx] == srcH) {
                    closeColorDiscard |= static_cast<std::uint8_t>(1u << rtIdx);
                  }
                }
              }
            }
          }
        } else if (kind == DirectWireOpcodeClass::SurfaceOp) {
          core::Handle fullOverwriteDst{};
          core::Handle srcRead{};
          if (record.type == D9C_COMMAND_RECORD_COLOR_FILL &&
              payload.size() >= sizeof(D9CCommandChunkWireColorFill)) {
            const auto w = load<D9CCommandChunkWireColorFill>(payload.data());
            if (!w.hasRect && w.surfaceHandleIndex != D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX &&
                w.surfaceHandleIndex < chunk.handles.size()) {
              fullOverwriteDst = chunk.handles[w.surfaceHandleIndex].handle;
            }
          } else if (record.type == D9C_COMMAND_RECORD_STRETCH_RECT &&
                     payload.size() >= sizeof(D9CCommandChunkWireStretchRect)) {
            const auto w = load<D9CCommandChunkWireStretchRect>(payload.data());
            if (!w.hasDstRect && w.dstHandleIndex != D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX &&
                w.dstHandleIndex < chunk.handles.size()) {
              fullOverwriteDst = chunk.handles[w.dstHandleIndex].handle;
              if (w.srcHandleIndex != D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX &&
                  w.srcHandleIndex < chunk.handles.size()) {
                srcRead = chunk.handles[w.srcHandleIndex].handle;
              }
            }
          }
          if (fullOverwriteDst && (!srcRead || ops.resolveOwningTextureId(srcRead) !=
                                                   ops.resolveOwningTextureId(fullOverwriteDst))) {
            for (std::size_t rtIdx = 0u; rtIdx < state_.openRts.size(); ++rtIdx) {
              if (state_.openRts[rtIdx] == fullOverwriteDst) {
                closeColorDiscard |= static_cast<std::uint8_t>(1u << rtIdx);
              }
            }
          }
        }
      }
      Split reason = Split::OrderedControl;
      if (kind == DirectWireOpcodeClass::Present)
        reason = Split::Present;
      else if (kind == DirectWireOpcodeClass::Readback)
        reason = Split::Readback;
      else if (kind == DirectWireOpcodeClass::Query)
        reason = Split::Query;
      else if (kind == DirectWireOpcodeClass::SurfaceOp) {
        if (record.type == D9C_COMMAND_RECORD_STRETCH_RECT)
          reason = Split::StretchRect;
        else if (record.type == D9C_COMMAND_RECORD_COLOR_FILL)
          reason = Split::ColorFill;
        else
          reason = Split::SurfaceCopy;
      }
      closeWithCarriedHints(reason, closeDsDiscard, closeColorDiscard);
      if (!flushClear(i)) return false;
      if (!split(more, boundary)) return false;
      bool ok = false;
      switch (kind) {
        case DirectWireOpcodeClass::SurfaceOp: {
          const DirectUpdateTextureDirtySnapshot* dirtySnap =
              record.type == D9C_COMMAND_RECORD_UPDATE_TEXTURE
                  ? findUpdateTextureDirtySnapshot(chunk.updateTextureDirtySnapshots, i)
                  : nullptr;
          ok = ops.emitSurfaceOp(record.type, payload, chunk.handles, dirtySnap);
          break;
        }
        case DirectWireOpcodeClass::Query:
          ok = ops.emitQueryIssue(payload, chunk.handles, chunk.chunkSeqId);
          break;
        case DirectWireOpcodeClass::Readback:
          ok = ops.emitReadback(payload, chunk.handles);
          break;
        case DirectWireOpcodeClass::Present:
          ok = ops.emitPresentTail(payload, chunk.handles, chunk.chunkSeqId, chunk.presentOrdinal);
          if (ok) {
            ops.notifyPresentDiscard(state_.autoDepthStencilHandle,
                                     state_.discardBackbufferOnPresent,
                                     state_.discardDepthStencilOnPresent);
          }
          break;
        default:
          break;
      }
      if (!ok) return false;
    }
    return true;
  }

  [[gnu::noinline]] bool replayPassIslands() {
    auto& state_ = enc.state_;
    auto& passDag_ = enc.passDag_;
    auto& dryRunScratchState_ = enc.dryRunScratchState_;
    auto& inspectScratchState_ = enc.inspectScratchState_;
    auto& passEntryStatePool_ = enc.passEntryStatePool_;
    const bool canFuse = ops.supportsSubpassFusion();
    const auto allEvents = passDag_.events();
    std::uint32_t chunkEvCount = 0u;
    while (chunkEvCount < allEvents.size() && !allEvents[chunkEvCount].isLookahead) {
      ++chunkEvCount;
    }

    auto isSelfContainedPass = [&](const ChunkPassDag::DagEvent& ev) noexcept -> bool {
      return ev.kind == ChunkPassDag::EventKind::Pass && !ev.hitQuery && !ev.hasInPassClear &&
             !ev.splitByPerN && boundedSubpassSegment(ev, header.recordCount) &&
             allUploadsInRangeArePureBuffer(ev.firstSegmentRecordIndex, ev.endSegmentRecordIndex);
    };

    std::uint32_t evCursor = 0u;
    while (evCursor < chunkEvCount) {
      if (!isSelfContainedPass(allEvents[evCursor]) ||
          allEvents[evCursor].firstSegmentRecordIndex < recCursor) {
        ++evCursor;
        continue;
      }
      const bool ev0HasUpload = !subspanUploadsInRange(allEvents[evCursor].firstSegmentRecordIndex,
                                                       allEvents[evCursor].endSegmentRecordIndex)
                                     .empty();
      if (ev0HasUpload) {
        bool feedsNext = false;
        if (evCursor + 1u < chunkEvCount && isSelfContainedPass(allEvents[evCursor + 1u]) &&
            subpassFeedsTexture(allEvents[evCursor], allEvents[evCursor + 1u])) {
          const std::uint32_t gapBegin = allEvents[evCursor].endSegmentRecordIndex;
          const std::uint32_t gapEnd = allEvents[evCursor + 1u].firstSegmentRecordIndex;
          if (gapEnd == gapBegin) {
            feedsNext = true;
          } else {
            bool gapHasUp = false;
            const bool gapSafe = gapOnlyStateOrPureBufferUpload(gapBegin, gapEnd, gapHasUp);
            feedsNext = generated::tbdrCanBridgeUploadGapInOrder(true, gapSafe && gapHasUp);
          }
        }
        if (!feedsNext) {
          ++evCursor;
          continue;
        }
      }
      std::array<std::uint32_t, ChunkPassDag::kMaxEvents> segBeginRec{};
      const std::uint32_t islandBegin = evCursor;
      const std::uint32_t islandStartRec = allEvents[islandBegin].firstSegmentRecordIndex;
      bool islandHasPureBufferUpload = ev0HasUpload;
      segBeginRec[0] = islandStartRec;
      std::uint32_t expectedRec = allEvents[islandBegin].endSegmentRecordIndex;
      ++evCursor;
      while (evCursor < chunkEvCount && isSelfContainedPass(allEvents[evCursor])) {
        const auto& prevEv = allEvents[evCursor - 1u];
        const auto& curEv = allEvents[evCursor];
        const bool curHasUpload =
            !subspanUploadsInRange(curEv.firstSegmentRecordIndex, curEv.endSegmentRecordIndex)
                 .empty();
        const std::uint32_t curLen = evCursor - islandBegin;
        if (curLen >= ChunkPassDag::kMaxEvents) break;
        const bool feeds = subpassFeedsTexture(prevEv, curEv);
        if (curEv.firstSegmentRecordIndex != expectedRec) {
          bool gapHasUp = false;
          const bool gapSafe =
              gapOnlyStateOrPureBufferUpload(expectedRec, curEv.firstSegmentRecordIndex, gapHasUp);
          if (!generated::tbdrCanBridgeUploadGapInOrder(feeds, gapSafe && gapHasUp)) {
            break;
          }
          segBeginRec[curLen] = expectedRec;
          islandHasPureBufferUpload = true;
        } else {
          if (curLen >= 2u && !islandHasPureBufferUpload && curHasUpload &&
              (!feeds ||
               isNonIdentityPlan(proposeTbdrPassSchedule(allEvents.subspan(islandBegin, curLen),
                                                         PassScheduleMode::Full, canFuse),
                                 curLen))) {
            break;
          }
          segBeginRec[curLen] = curEv.firstSegmentRecordIndex;
          islandHasPureBufferUpload = islandHasPureBufferUpload || curHasUpload;
        }
        expectedRec = curEv.endSegmentRecordIndex;
        ++evCursor;
      }
      const std::uint32_t islandLen = evCursor - islandBegin;
      const std::uint32_t islandEndRec = expectedRec;
      if (islandLen < 2u) continue;

      const auto islandEvents = allEvents.subspan(islandBegin, islandLen);
      const bool islandHasUma = islandHasUmaConstBank(islandEvents);
      const bool islandHasShUp = islandHasSharedUp(islandEvents);
      const bool hasUmaConstRing = state_.umaConstRingCpuData != nullptr &&
                                   d3d9::umaConstRingCapacityValid(state_.umaConstRingCapacity);
      const IslandSchedulePolicy schedPolicy{
          .hasUmaConst = islandHasUma,
          .hasSharedUp = islandHasShUp,
          .hasInOrderUpload = islandHasPureBufferUpload,
          .hasUmaRing = hasUmaConstRing,
          .atomicSingleCb = (options.midChunkPolicy == MidChunkCommitPolicy::Off),
      };
      auto proposal = proposeTbdrPassSchedule(islandEvents, PassScheduleMode::Full, canFuse);
      // Untrusted scheduler proposal enters the certified boundary before any
      // out-of-order replay: in-order pure-buffer uploads remain strictly serial;
      // UMA constant bank and shared UMA_UP islands require a live ring and
      // atomic single-CB retirement (F-BACK-46.12).
      auto certified = certifyPassOrder(islandEvents, proposal, schedPolicy);
      const bool useReorder = certified.isReordered;

      // Check whether this island contains any feeding pair before linearizing
      // preceding records or touching scratch state.
      bool hasFusionCandidate = false;
      if (canFuse) {
        for (std::uint32_t pos = 0u; pos + 1u < islandLen && !hasFusionCandidate; ++pos) {
          const auto& prodEv = islandEvents[certified.order[pos]];
          const auto& consEv = islandEvents[certified.order[pos + 1u]];
          hasFusionCandidate = subpassFeedsTexture(prodEv, consEv);
        }
      }
      if (!useReorder && !hasFusionCandidate) continue;

      // Replay all preceding records `[recCursor, islandStartRec)` linearly so
      // `state_` reflects the exact logical state at `islandStartRec`.
      for (std::uint32_t r = recCursor; r < islandStartRec; ++r) {
        const bool more = (r + 1u < header.recordCount);
        if (!encodeSingleRecord(r, more, /*anyOrderHints=*/usedAnyIslandReplay)) {
          return false;
        }
      }
      recCursor = islandStartRec;

      // Never disrupt a pending clear carried in from before the island.
      if (state_.pendingClear.aspects != 0u) {
        if (diagFusion) ops.noteSubpassFusionDiag(SubpassFusionDiagReason::PendingClearIslands);
        continue;
      }

      if (diagFusion) {
        ops.noteSubpassFusionDiag(SubpassFusionDiagReason::IslandsAnalyzed);
      }

      // Keep the same serial fallback, including recCursor and any carried
      // pass. Scratch replay may read the live UMA constant ring read-only when
      // bound, but never mutates ring ownership or release cursors.
      if (const auto reason = subpassReplayBlocker(islandEvents, hasUmaConstRing);
          reason != SubpassFusionDiagReason::None) {
        if (reason == SubpassFusionDiagReason::PreflightUmaConstIslands) {
          ++result.subpassBlockedUmaConstIslands;
        }
        if (diagFusion) {
          ops.noteSubpassFusionDiag(SubpassFusionDiagReason::DryRunFailedIslands);
          ops.noteSubpassFusionDiag(reason);
        }
        continue;
      }

      struct SegmentClearInfo {
        std::optional<PendingClearState> clear{};
        std::array<std::uint32_t, 4> clearRecordIndices{};
        std::uint8_t clearRecordCount = 0u;
        bool complexClear = false;
        bool hasSrgbWrite = false;
        bool isFusedClearRecord(std::uint32_t r) const noexcept {
          for (std::uint8_t k = 0u; k < clearRecordCount; ++k) {
            if (clearRecordIndices[k] == r) return true;
          }
          return false;
        }
      };
      std::array<SegmentClearInfo, ChunkPassDag::kMaxEvents> segInfo{};

      auto preFilterFusionPair = [&](const ChunkPassDag::DagEvent& prodEv,
                                     const ChunkPassDag::DagEvent& consEv,
                                     SubpassFusionDiagReason& outRejectReason) -> bool {
        outRejectReason = SubpassFusionDiagReason::None;
        const auto feed = summarizeSubpassFeed(prodEv, consEv);
        if (!feed.feedsRt) return false;
        const bool anySrgb = prodEv.srgbWriteEnable || consEv.srgbWriteEnable;
        const bool dsConflict =
            (prodEv.dsHandle != 0u && consEv.dsHandle != 0u && prodEv.dsHandle != consEv.dsHandle);
        bool surfacesCompatible = true;
        SubpassFusionDiagReason surfReject = SubpassFusionDiagReason::RejectSurfaceIneligible;
        std::uint32_t refW = 0u, refH = 0u;
        auto checkPassRts = [&](const ChunkPassDag::DagEvent& ev) {
          for (std::uint8_t s = 0u; s < 4u && surfacesCompatible; ++s) {
            if (ev.rtHandles[s] == 0u) continue;
            SubpassSurfaceMeta meta{};
            if (!ops.resolveSubpassSurfaceMeta(core::Handle{ev.rtHandles[s]}, meta)) {
              surfacesCompatible = false;
              surfReject = SubpassFusionDiagReason::RejectSurfaceIneligible;
              return;
            }
            if (refW == 0u) {
              refW = meta.width;
              refH = meta.height;
            } else if (meta.width != refW || meta.height != refH) {
              surfacesCompatible = false;
              surfReject = SubpassFusionDiagReason::RejectSizeMismatch;
              return;
            }
          }
        };
        checkPassRts(prodEv);
        checkPassRts(consEv);
        if (surfacesCompatible && (refW == 0u || refH == 0u)) {
          surfacesCompatible = false;
          surfReject = SubpassFusionDiagReason::RejectSurfaceIneligible;
        }
        const std::uint8_t effectiveConsumerPreReject = generated::tbdrCombineConsumerPreRejectOrd(
            consEv.consumerShaderPreReject, feed.fedRejectPsCoord, feed.fedRejectVs);
        const std::uint8_t ord = generated::tbdrFusionPairPreFilterOrd(
            feed.feedsRt, prodEv.openAtChunkEnd, anySrgb, dsConflict, surfacesCompatible,
            effectiveConsumerPreReject);
        switch (ord) {
          case 1u:
            outRejectReason = SubpassFusionDiagReason::RejectSrgb;
            return false;
          case 2u:
            outRejectReason = SubpassFusionDiagReason::RejectSurfaceIneligible;
            return false;
          case 3u:
            outRejectReason = SubpassFusionDiagReason::RejectDsMismatch;
            return false;
          case 4u:
            outRejectReason = surfReject;
            return false;
          case 5u:
            outRejectReason = SubpassFusionDiagReason::RejectPsCoord;
            return false;
          case 6u:
            outRejectReason = SubpassFusionDiagReason::RejectVsNotPassthrough;
            return false;
          case 7u:
            return true;
          default:
            return false;
        }
      };

      auto dryRunWindow = [&](std::span<const ChunkPassDag::DagEvent> winEvents,
                              std::span<const std::uint32_t> winSegBegin,
                              DirectEncodeState& scratch) -> bool {
        const std::uint32_t winLen = static_cast<std::uint32_t>(winEvents.size());
        scratch.bindToCurrentThread();
        scratch.setUmaConstRing(state_.umaConstRingCpuData, state_.umaConstRingCapacity);
        scratch.umaConstRingHighWater = state_.umaConstRingHighWater;
        scratch.copyLogicalStateFrom(state_);
        if (passEntryStatePool_.size() < winLen) {
          passEntryStatePool_.reserve(winLen);
          while (passEntryStatePool_.size() < winLen) {
            passEntryStatePool_.push_back(std::make_unique<DirectEncodeState>());
          }
        }
        for (std::uint32_t e = 0u; e < winLen; ++e) {
          segInfo[e] = {};
        }
        bool dryRunOk = true;
        for (std::uint32_t e = 0u; e < winLen && dryRunOk; ++e) {
          auto& snap = *passEntryStatePool_[e];
          snap.bindToCurrentThread();
          snap.copyLogicalStateFrom(scratch);
          const auto& ev = winEvents[e];
          bool sawDrawInSeg = false;
          for (std::uint32_t r = winSegBegin[e]; r < ev.endSegmentRecordIndex; ++r) {
            const auto rec =
                load<D9CCommandChunkWireRecordHeader>(chunk.slab.data() + header.recordTableOffset +
                                                      r * sizeof(D9CCommandChunkWireRecordHeader));
            const std::span<const std::byte> pay(
                chunk.slab.data() + header.payloadArenaOffset + rec.payloadOffset, rec.payloadSize);
            const auto rKind = classifyDirectWireOpcode(rec.type);
            if (rKind == DirectWireOpcodeClass::ConstantUpload) {
              if (!scratch.applyConstantRecord(rec.type, pay)) {
                dryRunOk = false;
                break;
              }
            } else if (rKind == DirectWireOpcodeClass::UploadCommit) {
              const auto ups = subspanUploadsInRange(r, r + 1u);
              if (rec.type == D9C_COMMAND_RECORD_UPLOAD_TEXTURE_SUBRESOURCE || ups.size() != 1u ||
                  !generated::tbdrIsPureBufferUpload(!ups[0].textureUploads.empty())) {
                dryRunOk = false;
                break;
              }
            } else if (rKind == DirectWireOpcodeClass::ApplyState ||
                       rKind == DirectWireOpcodeClass::Draw) {
              if (!scratch.applyValidatedSparseSections(
                      pay, std::span<const DirectWireHandleRef>(chunk.handles))) {
                dryRunOk = false;
                break;
              }
              if (rKind == DirectWireOpcodeClass::Draw) {
                if (islandHasShUp && (rec.type == D9C_COMMAND_RECORD_DRAW_PRIMITIVE_UP ||
                                      rec.type == D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE_UP)) {
                  const auto dr = load<D9CCommandChunkWireDrawHeader>(pay.data());
                  DirectUpData probe{};
                  if (!resolveUpData(dr, pay, probe)) {
                    dryRunOk = false;
                    break;
                  }
                }
                sawDrawInSeg = true;
                if (scratch.renderStates[core::RS_SRGB_WRITE_ENABLE] != 0u) {
                  segInfo[e].hasSrgbWrite = true;
                }
                scratch.pendingClear.reset();
              }
            } else if (rKind == DirectWireOpcodeClass::Clear) {
              const auto cl = load<D9CCommandChunkWireClear>(pay.data());
              const bool scEn = scratch.renderStates[core::RS_SCISSOR_TEST_ENABLE] != 0u;
              auto facts = ops.resolveAttachmentClearFacts(
                  scratch.renderTargets, scratch.depthStencil, cl.flags, scratch.viewport,
                  scratch.scissorRect, scEn);
              facts.rectCount = cl.rectCount;
              facts.activePassOpen = false;
              if (!sawDrawInSeg && cl.rectCount == 0u && canCoalescePendingClear(facts) &&
                  segInfo[e].clearRecordCount < segInfo[e].clearRecordIndices.size()) {
                PendingClearState pc = segInfo[e].clear.value_or(PendingClearState{});
                if (pc.canCoalesce(facts, scratch.renderTargets, scratch.depthStencil) &&
                    pc.coalesce(facts, cl, scratch.renderTargets, scratch.depthStencil,
                                options.traceLowering ? (options.traceOpIdBase + r) : 0u)) {
                  segInfo[e].clear = pc;
                  segInfo[e].clearRecordIndices[segInfo[e].clearRecordCount++] = r;
                } else {
                  segInfo[e].complexClear = true;
                }
              } else {
                segInfo[e].complexClear = true;
              }
            } else {
              dryRunOk = false;
              break;
            }
          }
        }
        for (std::uint32_t e = 0u; e < winLen; ++e) {
          if (!segInfo[e].clear.has_value()) continue;
          const auto& pc = *segInfo[e].clear;
          const auto& ev = winEvents[e];
          bool same =
              (pc.aspects & 6u) == 0u || !pc.depthStencil || pc.depthStencil.value == ev.dsHandle;
          for (std::size_t s = 0u; s < 4u && (pc.aspects & 1u) != 0u; ++s) {
            same = same && (!pc.renderTargets[s] || pc.renderTargets[s].value == ev.rtHandles[s]);
          }
          if (!same) segInfo[e].complexClear = true;
        }
        return dryRunOk;
      };

      auto tryFuseAt = [&](std::span<const ChunkPassDag::DagEvent> winEvents,
                           std::span<const std::uint32_t> winSegBegin,
                           std::span<const std::uint16_t> winOrder, std::uint32_t winGlobalBase,
                           std::uint32_t pos, bool& fusedThisPos, std::uint32_t& outFusedLen,
                           bool& outFatal) -> bool {
        fusedThisPos = false;
        outFusedLen = 0u;
        outFatal = false;
        const std::uint32_t winLen = static_cast<std::uint32_t>(winEvents.size());
        if (!canFuse || pos + 1u >= winLen) return true;
        if (!inspectScratchState_) {
          inspectScratchState_ = std::make_unique<DirectEncodeState>();
        }
        inspectScratchState_->bindToCurrentThread();
        DirectEncodeState& inspectState = *inspectScratchState_;
        inspectState.setUmaConstRing(state_.umaConstRingCpuData, state_.umaConstRingCapacity);

        const std::uint16_t orig0 = winOrder[pos];
        const auto& ev0 = winEvents[orig0];
        const auto& evNext = winEvents[winOrder[pos + 1u]];
        const bool pairFeedsRt = subpassFeedsTexture(ev0, evNext);
        SubpassFusionDiagReason pairRejectReason = SubpassFusionDiagReason::None;
        if (segInfo[orig0].complexClear || segInfo[orig0].hasSrgbWrite || ev0.openAtChunkEnd) {
          if (pairFeedsRt) {
            pairRejectReason = segInfo[orig0].hasSrgbWrite
                                   ? SubpassFusionDiagReason::RejectSrgb
                                   : (segInfo[orig0].complexClear
                                          ? SubpassFusionDiagReason::RejectComplexClear
                                          : SubpassFusionDiagReason::RejectSurfaceIneligible);
          }
        } else {
          MultiSubpassFusionPlan bestPlan{};
          std::uint8_t bestLen = 0u;
          bool bestHasInvertedTail = false;
          bool bestChainNonMonotonic = false;
          std::array<std::optional<PendingClearState>, kMaxFusedSubpasses> bestClears{};
          std::array<std::array<std::uint8_t, kMaxTileReadsPerSubpass>, kMaxFusedSubpasses>
              bestSamplers{};
          for (auto& row : bestSamplers)
            row.fill(0xffu);

          MultiSubpassFusionRequest req{};
          bool stage0Valid = true;
          SubpassFusionDiagReason stage0FailReason =
              SubpassFusionDiagReason::RejectSurfaceIneligible;
          std::uint32_t refW = 0u, refH = 0u;
          std::array<std::uint64_t, kMaxPhysicalColorAttachments> earlierWrittenOwning{};
          std::uint8_t earlierWrittenCount = 0u;
          auto addEarlierWritten = [&](std::uint64_t id) {
            if (id == 0u) return;
            for (std::uint8_t k = 0u; k < earlierWrittenCount; ++k) {
              if (earlierWrittenOwning[k] == id) return;
            }
            if (earlierWrittenCount < earlierWrittenOwning.size()) {
              earlierWrittenOwning[earlierWrittenCount++] = id;
            }
          };

          req.stages[0].pass = ev0;
          req.stages[0].hasSrgbWrite = segInfo[orig0].hasSrgbWrite;
          for (std::uint8_t s = 0u; s < 4u; ++s) {
            if (ev0.rtHandles[s] == 0u) continue;
            SubpassSurfaceMeta meta{};
            if (!ops.resolveSubpassSurfaceMeta(core::Handle{ev0.rtHandles[s]}, meta)) {
              stage0Valid = false;
              stage0FailReason = SubpassFusionDiagReason::RejectSurfaceIneligible;
              break;
            }
            if (refW == 0u) {
              refW = meta.width;
              refH = meta.height;
            } else if (meta.width != refW || meta.height != refH) {
              stage0Valid = false;
              stage0FailReason = SubpassFusionDiagReason::RejectSizeMismatch;
              break;
            }
            req.stages[0].rts[s] = meta;
            addEarlierWritten(meta.owningTex);
          }
          if (!stage0Valid && pairFeedsRt) {
            pairRejectReason = stage0FailReason;
          }
          if (stage0Valid && refW > 0u && refH > 0u && earlierWrittenCount > 0u) {
            std::array<std::optional<PendingClearState>, kMaxFusedSubpasses> curClears{};
            std::array<std::array<std::uint8_t, kMaxTileReadsPerSubpass>, kMaxFusedSubpasses>
                curSamplers{};
            for (auto& row : curSamplers)
              row.fill(0xffu);
            curClears[0] = segInfo[orig0].clear;
            req.stages[0].clearAspects = curClears[0].has_value() ? curClears[0]->aspects : 0u;
            core::Handle chainDs = core::Handle{ev0.dsHandle};

            const std::uint8_t maxLen = static_cast<std::uint8_t>(
                std::min<std::uint32_t>(kMaxFusedSubpasses, winLen - pos));
            for (std::uint8_t len = 2u; len <= maxLen; ++len) {
              const std::uint8_t sp = static_cast<std::uint8_t>(len - 1u);
              const std::uint16_t candOrig = winOrder[pos + sp];
              const auto& candEv = winEvents[candOrig];
              if (segInfo[candOrig].complexClear || segInfo[candOrig].hasSrgbWrite) {
                if (len == 2u && pairFeedsRt) {
                  pairRejectReason = segInfo[candOrig].hasSrgbWrite
                                         ? SubpassFusionDiagReason::RejectSrgb
                                         : SubpassFusionDiagReason::RejectComplexClear;
                }
                break;
              }
              if (candEv.dsHandle != 0u) {
                if (chainDs && chainDs.value != candEv.dsHandle) {
                  if (len == 2u && pairFeedsRt) {
                    pairRejectReason = SubpassFusionDiagReason::RejectDsMismatch;
                  }
                  break;
                }
                chainDs = core::Handle{candEv.dsHandle};
              }
              // Reject consumer clear on DS or on any RT already written by earlier subpasses.
              if (segInfo[candOrig].clear.has_value()) {
                const auto& pc = *segInfo[candOrig].clear;
                if ((pc.aspects & (2u | 4u)) != 0u) {
                  if (len == 2u && pairFeedsRt) {
                    pairRejectReason = SubpassFusionDiagReason::RejectDsMismatch;
                  }
                  break;
                }
                bool clearsEarlierRt = false;
                for (std::uint8_t s = 0u; s < 4u; ++s) {
                  if (!pc.renderTargets[s]) continue;
                  const std::uint64_t own = ops.resolveOwningTextureId(pc.renderTargets[s]);
                  for (std::uint8_t k = 0u; k < earlierWrittenCount; ++k) {
                    if (earlierWrittenOwning[k] == own) {
                      clearsEarlierRt = true;
                      break;
                    }
                  }
                }
                if (clearsEarlierRt) {
                  if (len == 2u && pairFeedsRt) {
                    pairRejectReason = SubpassFusionDiagReason::RejectComplexClear;
                  }
                  break;
                }
              }

              bool rtsValid = true;
              SubpassFusionDiagReason rtFailReason =
                  SubpassFusionDiagReason::RejectSurfaceIneligible;
              req.stages[sp] = {};
              req.stages[sp].pass = candEv;
              req.stages[sp].hasSrgbWrite = segInfo[candOrig].hasSrgbWrite;
              for (std::uint8_t s = 0u; s < 4u; ++s) {
                if (candEv.rtHandles[s] == 0u) continue;
                SubpassSurfaceMeta meta{};
                if (!ops.resolveSubpassSurfaceMeta(core::Handle{candEv.rtHandles[s]}, meta)) {
                  rtsValid = false;
                  rtFailReason = SubpassFusionDiagReason::RejectSurfaceIneligible;
                  break;
                }
                if (meta.width != refW || meta.height != refH) {
                  rtsValid = false;
                  rtFailReason = SubpassFusionDiagReason::RejectSizeMismatch;
                  break;
                }
                req.stages[sp].rts[s] = meta;
              }
              if (!rtsValid) {
                if (len == 2u && pairFeedsRt) {
                  pairRejectReason = rtFailReason;
                }
                break;
              }

              // Inspect EVERY draw in candidate consumer pass for exact 1:1 pixel alignment.
              inspectState.copyLogicalStateFrom(*passEntryStatePool_[candOrig]);
              bool allDrawsEligible = true;
              bool sawConsumerDraw = false;
              SubpassDrawFusionCheck stageCheck{};
              SubpassFusionDiagReason drawRejectReason = SubpassFusionDiagReason::None;
              for (std::uint32_t r = winSegBegin[candOrig];
                   r < candEv.endSegmentRecordIndex && allDrawsEligible; ++r) {
                const auto rec = load<D9CCommandChunkWireRecordHeader>(
                    chunk.slab.data() + header.recordTableOffset +
                    r * sizeof(D9CCommandChunkWireRecordHeader));
                const std::span<const std::byte> pay(
                    chunk.slab.data() + header.payloadArenaOffset + rec.payloadOffset,
                    rec.payloadSize);
                const auto rKind = classifyDirectWireOpcode(rec.type);
                if (rKind == DirectWireOpcodeClass::ConstantUpload) {
                  if (!inspectState.applyConstantRecord(rec.type, pay)) {
                    allDrawsEligible = false;
                    drawRejectReason = SubpassFusionDiagReason::RejectSurfaceIneligible;
                  }
                } else if (rKind == DirectWireOpcodeClass::UploadCommit) {
                  const auto ups = subspanUploadsInRange(r, r + 1u);
                  if (rec.type == D9C_COMMAND_RECORD_UPLOAD_TEXTURE_SUBRESOURCE ||
                      ups.size() != 1u ||
                      !generated::tbdrIsPureBufferUpload(!ups[0].textureUploads.empty())) {
                    allDrawsEligible = false;
                    drawRejectReason = SubpassFusionDiagReason::RejectSurfaceIneligible;
                  }
                } else if (rKind == DirectWireOpcodeClass::ApplyState ||
                           rKind == DirectWireOpcodeClass::Draw) {
                  const auto dr = load<D9CCommandChunkWireDrawHeader>(pay.data());
                  if (!inspectState.applyValidatedSparseSections(
                          pay, std::span<const DirectWireHandleRef>(chunk.handles))) {
                    allDrawsEligible = false;
                    drawRejectReason = SubpassFusionDiagReason::RejectSurfaceIneligible;
                    break;
                  }
                  if (rKind == DirectWireOpcodeClass::Draw) {
                    std::uint8_t inspectRtMask = 0u;
                    for (std::size_t rtIdx = 0u; rtIdx < inspectState.renderTargets.size();
                         ++rtIdx) {
                      if (inspectState.renderTargets[rtIdx]) {
                        inspectRtMask |= static_cast<std::uint8_t>(1u << rtIdx);
                      }
                    }
                    const std::uint8_t inspectColorMask = computeDrawColorWriteMask(
                        inspectRtMask, inspectState.renderStates[core::RS_COLOR_WRITE_ENABLE],
                        inspectState.renderStates[core::RS_COLOR_WRITE_ENABLE1],
                        inspectState.renderStates[core::RS_COLOR_WRITE_ENABLE2],
                        inspectState.renderStates[core::RS_COLOR_WRITE_ENABLE3]);
                    const bool inspectWritesStencil = drawWritesStencilState(
                        inspectState.renderStates[core::RS_STENCIL_ENABLE] != 0u,
                        inspectState.renderStates[core::RS_STENCIL_WRITEMASK],
                        inspectState.renderStates[core::RS_STENCIL_FAIL],
                        inspectState.renderStates[core::RS_STENCIL_ZFAIL],
                        inspectState.renderStates[core::RS_STENCIL_PASS],
                        inspectState.renderStates[core::RS_TWO_SIDED_STENCIL_MODE] != 0u,
                        inspectState.renderStates[core::RS_STENCIL_CCW_FAIL],
                        inspectState.renderStates[core::RS_STENCIL_CCW_ZFAIL],
                        inspectState.renderStates[core::RS_STENCIL_CCW_PASS],
                        inspectState.renderStates[core::RS_CULL_MODE]);
                    if (isDeadDrawState(
                            tbdr, inspectRtMask, static_cast<bool>(inspectState.depthStencil),
                            inspectColorMask, inspectState.renderStates[core::RS_Z_ENABLE] != 0u,
                            inspectState.renderStates[core::RS_Z_WRITE_ENABLE] != 0u,
                            inspectWritesStencil, ops.hasActiveOcclusionQuery())) {
                      continue;
                    }
                    if (islandHasUma) {
                      (void)inspectState.materializeAllUmaBanksToShadow(0u);
                      (void)inspectState.materializeAllUmaBanksToShadow(1u);
                    }
                    DirectUpData upData{};
                    if (rec.type == D9C_COMMAND_RECORD_DRAW_PRIMITIVE_UP ||
                        rec.type == D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE_UP) {
                      if (!resolveUpData(dr, pay, upData)) {
                        allDrawsEligible = false;
                        drawRejectReason = SubpassFusionDiagReason::RejectUnreadableBuffer;
                        break;
                      }
                    }
                    const auto pendingUps = islandHasPureBufferUpload
                                                ? subspanUploadsInRange(winSegBegin[0], r)
                                                : std::span<const DirectInStreamUpload>{};
                    const auto chk = ops.inspectSubpassDrawFusion(
                        inspectState, rec.type, dr,
                        std::span<const DirectWireHandleRef>(chunk.handles),
                        std::span<const DirectWireBufferSnapshot>(chunk.bufferSnapshots),
                        upData.vertex, upData.index,
                        std::span<const std::uint64_t>(earlierWrittenOwning.data(),
                                                       earlierWrittenCount),
                        refW, refH, pendingUps);
                    if (!chk.eligible || chk.tileInputCount == 0u) {
                      allDrawsEligible = false;
                      drawRejectReason = (chk.rejectReason != SubpassFusionDiagReason::None)
                                             ? chk.rejectReason
                                             : SubpassFusionDiagReason::RejectSurfaceIneligible;
                      break;
                    }
                    if (!sawConsumerDraw) {
                      stageCheck = chk;
                      sawConsumerDraw = true;
                    } else if (chk.tileInputCount != stageCheck.tileInputCount ||
                               chk.tileInputSamplers != stageCheck.tileInputSamplers ||
                               chk.tileInputOwningIds != stageCheck.tileInputOwningIds) {
                      allDrawsEligible = false;
                      drawRejectReason = SubpassFusionDiagReason::RejectMultiDrawMismatch;
                      break;
                    }
                  }
                } else if (rKind == DirectWireOpcodeClass::Clear) {
                  if (!segInfo[candOrig].isFusedClearRecord(r)) {
                    allDrawsEligible = false;
                    drawRejectReason = SubpassFusionDiagReason::RejectComplexClear;
                  }
                } else {
                  allDrawsEligible = false;
                  drawRejectReason = SubpassFusionDiagReason::RejectSurfaceIneligible;
                }
              }
              if (!allDrawsEligible || !sawConsumerDraw) {
                if (len == 2u && pairFeedsRt) {
                  pairRejectReason = (drawRejectReason != SubpassFusionDiagReason::None)
                                         ? drawRejectReason
                                         : SubpassFusionDiagReason::RejectSurfaceIneligible;
                }
                break;
              }

              req.stages[sp].tileReadCount = stageCheck.tileInputCount;
              req.stages[sp].tileReadOwningIds = stageCheck.tileInputOwningIds;
              req.stages[sp].readsOnlyPixelAligned1To1 = true;
              req.stages[sp].usesVertexSampleOnFused = false;
              curSamplers[sp] = stageCheck.tileInputSamplers;
              curClears[sp] = segInfo[candOrig].clear;
              req.stages[sp].clearAspects = curClears[sp].has_value() ? curClears[sp]->aspects : 0u;
              req.stageCount = len;

              std::uint16_t maxOrigInChain = winOrder[pos];
              bool chainNonMonotonic = false;
              for (std::uint8_t stIdx = 1u; stIdx < len; ++stIdx) {
                const std::uint16_t curOrig = winOrder[pos + stIdx];
                if (curOrig < winOrder[pos + stIdx - 1u]) {
                  chainNonMonotonic = true;
                }
                if (curOrig > maxOrigInChain) {
                  maxOrigInChain = curOrig;
                }
              }
              bool hasInvertedTail = false;
              for (std::uint32_t tp = pos + len; tp < winLen; ++tp) {
                if (winOrder[tp] < maxOrigInChain) {
                  hasInvertedTail = true;
                  break;
                }
              }
              const std::uint32_t globalMaxEventIdx = winGlobalBase + maxOrigInChain;
              for (std::uint8_t stIdx = 0u; stIdx < len; ++stIdx) {
                for (std::uint8_t s = 0u; s < 4u; ++s) {
                  if (req.stages[stIdx].pass.rtHandles[s] == 0u) continue;
                  const std::uint64_t own = req.stages[stIdx].rts[s].owningTex;
                  const bool live =
                      hasInvertedTail || passDag_.isColorLiveAfterEvent(globalMaxEventIdx, own);
                  req.stages[stIdx].rts[s].liveAfterConsumer = live;
                }
              }

              const MultiSubpassFusionPlan candPlan = planMultiSubpassTbdrFusion(req);
              if (candPlan.eligible && verifyMultiSubpassFusionPlan(req, candPlan)) {
                bestPlan = candPlan;
                bestLen = len;
                bestHasInvertedTail = hasInvertedTail;
                bestChainNonMonotonic = chainNonMonotonic;
                bestClears = curClears;
                bestSamplers = curSamplers;
                for (std::uint8_t s = 0u; s < 4u; ++s) {
                  if (candEv.rtHandles[s] != 0u) {
                    addEarlierWritten(req.stages[sp].rts[s].owningTex);
                  }
                }
              } else {
                if (len == 2u && pairFeedsRt) {
                  pairRejectReason = candPlan.rejectedByWarAlias
                                         ? SubpassFusionDiagReason::RejectWarAlias
                                         : SubpassFusionDiagReason::RejectPlannerOther;
                }
                break;
              }
            }
          }

          if (bestLen >= 2u) {
            if (state_.passOpen) {
              closeWithCarriedHints(Split::Island);
              if (!split(true, true)) {
                outFatal = true;
                return false;
              }
            }
            PassDagHints mergedHints{};
            mergedHints.valid = true;
            mergedHints.passUsesDepth = false;
            mergedHints.passUsesStencil = false;
            mergedHints.passWritesDepth = false;
            mergedHints.passWritesStencil = false;
            core::Handle sharedDs{};
            const bool suppressDsDiscard = bestHasInvertedTail || bestChainNonMonotonic;
            for (std::uint8_t sp = 0u; sp < bestLen; ++sp) {
              const auto& ev = winEvents[winOrder[pos + sp]];
              if (ev.dsHandle != 0u) {
                sharedDs = core::Handle{ev.dsHandle};
              }
              mergeFusedPassDagHints(mergedHints, ev, suppressDsDiscard);
            }

            std::array<std::uint8_t, kMaxFusedSubpasses> stageOverwriteMasks{};
            for (std::uint8_t sp = 0u; sp < bestLen; ++sp) {
              const std::uint16_t origIdx = winOrder[pos + sp];
              const auto& ev = winEvents[origIdx];
              if (!passEntryStatePool_[origIdx]) continue;
              inspectState.copyLogicalStateFrom(*passEntryStatePool_[origIdx]);
              for (std::uint32_t r = winSegBegin[origIdx]; r < ev.endSegmentRecordIndex; ++r) {
                const auto rec = load<D9CCommandChunkWireRecordHeader>(
                    chunk.slab.data() + header.recordTableOffset +
                    r * sizeof(D9CCommandChunkWireRecordHeader));
                const std::span<const std::byte> pay(
                    chunk.slab.data() + header.payloadArenaOffset + rec.payloadOffset,
                    rec.payloadSize);
                const auto rKind = classifyDirectWireOpcode(rec.type);
                if (rKind == DirectWireOpcodeClass::ConstantUpload) {
                  if (!inspectState.applyConstantRecord(rec.type, pay)) break;
                  continue;
                }
                if (rKind == DirectWireOpcodeClass::UploadCommit) {
                  continue;
                }
                if (rKind == DirectWireOpcodeClass::ApplyState ||
                    rKind == DirectWireOpcodeClass::Draw) {
                  const auto dr = load<D9CCommandChunkWireDrawHeader>(pay.data());
                  if (!inspectState.applyValidatedSparseSections(
                          pay, std::span<const DirectWireHandleRef>(chunk.handles)))
                    break;
                  if (rKind == DirectWireOpcodeClass::Draw) {
                    std::uint8_t inspectRtMask = 0u;
                    for (std::size_t rtIdx = 0u; rtIdx < inspectState.renderTargets.size();
                         ++rtIdx) {
                      if (inspectState.renderTargets[rtIdx]) {
                        inspectRtMask |= static_cast<std::uint8_t>(1u << rtIdx);
                      }
                    }
                    const std::uint8_t inspectColorMask = computeDrawColorWriteMask(
                        inspectRtMask, inspectState.renderStates[core::RS_COLOR_WRITE_ENABLE],
                        inspectState.renderStates[core::RS_COLOR_WRITE_ENABLE1],
                        inspectState.renderStates[core::RS_COLOR_WRITE_ENABLE2],
                        inspectState.renderStates[core::RS_COLOR_WRITE_ENABLE3]);
                    const bool inspectWritesStencil = drawWritesStencilState(
                        inspectState.renderStates[core::RS_STENCIL_ENABLE] != 0u,
                        inspectState.renderStates[core::RS_STENCIL_WRITEMASK],
                        inspectState.renderStates[core::RS_STENCIL_FAIL],
                        inspectState.renderStates[core::RS_STENCIL_ZFAIL],
                        inspectState.renderStates[core::RS_STENCIL_PASS],
                        inspectState.renderStates[core::RS_TWO_SIDED_STENCIL_MODE] != 0u,
                        inspectState.renderStates[core::RS_STENCIL_CCW_FAIL],
                        inspectState.renderStates[core::RS_STENCIL_CCW_ZFAIL],
                        inspectState.renderStates[core::RS_STENCIL_CCW_PASS],
                        inspectState.renderStates[core::RS_CULL_MODE]);
                    if (isDeadDrawState(
                            tbdr, inspectRtMask, static_cast<bool>(inspectState.depthStencil),
                            inspectColorMask, inspectState.renderStates[core::RS_Z_ENABLE] != 0u,
                            inspectState.renderStates[core::RS_Z_WRITE_ENABLE] != 0u,
                            inspectWritesStencil, ops.hasActiveOcclusionQuery())) {
                      continue;
                    }
                    if (islandHasUma) {
                      (void)inspectState.materializeAllUmaBanksToShadow(0u);
                      (void)inspectState.materializeAllUmaBanksToShadow(1u);
                    }
                    DirectUpData upData{};
                    if (rec.type == D9C_COMMAND_RECORD_DRAW_PRIMITIVE_UP ||
                        rec.type == D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE_UP) {
                      if (!resolveUpData(dr, pay, upData)) break;
                    }
                    const auto pendingUps = islandHasPureBufferUpload
                                                ? subspanUploadsInRange(winSegBegin[0], r)
                                                : std::span<const DirectInStreamUpload>{};
                    stageOverwriteMasks[sp] = ops.computeFullscreenOpaqueOverwriteMask(
                        inspectState, rec.type, dr, chunk.bufferSnapshots, upData.vertex,
                        upData.index, bestClears[sp].has_value() ? &*bestClears[sp] : nullptr,
                        pendingUps);
                    break;
                  }
                }
              }
            }
            std::uint8_t physOverwriteMask = 0u;
            for (std::uint8_t p = 0u; p < bestPlan.physicalColorCount; ++p) {
              for (std::uint8_t sp = 0u; sp < bestPlan.stageCount; ++sp) {
                bool writtenHere = false;
                for (std::uint8_t l = 0u; l < 4u; ++l) {
                  if (bestPlan.logicalToPhysical[sp][l] == p) {
                    writtenHere = true;
                    const bool stageClearing = bestClears[sp].has_value() &&
                                               (bestClears[sp]->aspects & 1u) != 0u &&
                                               bestClears[sp]->renderTargets[l] ==
                                                   core::Handle{bestPlan.physicalRtHandles[p]};
                    if (!stageClearing &&
                        (stageOverwriteMasks[sp] & static_cast<std::uint8_t>(1u << l)) != 0u) {
                      physOverwriteMask |= static_cast<std::uint8_t>(1u << p);
                    }
                    break;
                  }
                }
                if (writtenHere) break;
              }
            }
            mergedHints.colorLoadDontCareMask = physOverwriteMask;
            mergedHints.depthLoadDontCare =
                (stageOverwriteMasks[0] & 0x10u) != 0u &&
                !(bestClears[0].has_value() && (bestClears[0]->aspects & 2u) != 0u &&
                  bestClears[0]->depthStencil == sharedDs);

            ActivePassWriteTextures writes{};
            bool stencilAttached = false;
            bool depthAttached = false;
            if (ops.openFusedSubpassRenderPass(bestPlan, bestClears, sharedDs, mergedHints, writes,
                                               stencilAttached, &depthAttached)) {
              result.fullscreenOverwriteDontCareLoads +=
                  static_cast<std::uint32_t>(std::popcount(physOverwriteMask));
              std::array<core::Handle, 4> sub0Rts{};
              for (std::uint8_t s = 0u; s < 4u; ++s) {
                sub0Rts[s] = core::Handle{ev0.rtHandles[s]};
              }
              state_.onRenderPassOpened(sub0Rts, sharedDs, writes,
                                        {.depth = depthAttached, .stencil = stencilAttached},
                                        ops.preservesMetal4TablesOnPassOpen());
              cachedOpenRtsMatch = true;
              ++result.openedPasses;
              const std::uint32_t elidedCount =
                  static_cast<std::uint32_t>(std::popcount(bestPlan.elidedStorePhysicalMask));
              result.elidedSubpassStores += elidedCount;
              result.discardedColorStores += elidedCount;
              if (depthAttached && (mergedHints.dsDiscardMask & 2u) != 0u) {
                ++result.discardedDepthStores;
              }
              if (stencilAttached && (mergedHints.dsDiscardMask & 4u) != 0u) {
                ++result.discardedStencilStores;
              }

              for (std::uint8_t sp = 0u; sp < bestLen; ++sp) {
                const std::uint16_t origIdx = winOrder[pos + sp];
                const auto& ev = winEvents[origIdx];
                state_.copyLogicalStateFrom(*passEntryStatePool_[origIdx]);
                state_.pendingClear.reset();
                if (sp > 0u) {
                  std::array<core::Handle, 4> logicalRts{};
                  for (std::uint8_t s = 0u; s < 4u; ++s) {
                    logicalRts[s] = core::Handle{ev.rtHandles[s]};
                  }
                  if (!ops.advanceFusedSubpass(sp, bestPlan, logicalRts, bestSamplers[sp])) {
                    outFatal = true;
                    return false;
                  }
                  state_.openRts = logicalRts;
                  cachedOpenRtsMatch = (state_.openRts == state_.renderTargets);
                  state_.drawPredicatesDirty = true;
                  state_.encoderDirty = state_.encoderDirty | DirectDirtyMask::DepthStencil |
                                        DirectDirtyMask::Pipeline;
                  if (islandHasPureBufferUpload) {
                    state_.encoderDirty = state_.encoderDirty | DirectDirtyMask::Streams |
                                          DirectDirtyMask::IndexBuffer;
                    state_.dirtyStreamMask = 0xffffu;
                  }
                }
                for (std::uint32_t r = winSegBegin[origIdx]; r < ev.endSegmentRecordIndex; ++r) {
                  i = r;
                  const auto rec = load<D9CCommandChunkWireRecordHeader>(
                      chunk.slab.data() + header.recordTableOffset +
                      r * sizeof(D9CCommandChunkWireRecordHeader));
                  const std::span<const std::byte> pay(
                      chunk.slab.data() + header.payloadArenaOffset + rec.payloadOffset,
                      rec.payloadSize);
                  const auto rKind = classifyDirectWireOpcode(rec.type);
                  if (rKind == DirectWireOpcodeClass::ConstantUpload) {
                    if (!state_.applyConstantRecord(rec.type, pay)) {
                      outFatal = true;
                      return false;
                    }
                  } else if (rKind == DirectWireOpcodeClass::UploadCommit) {
                    const DirectInStreamUpload* upload = nullptr;
                    if (rec.type == D9C_COMMAND_RECORD_UPLOAD_TEXTURE_SUBRESOURCE ||
                        !applyBufferUploadCommit(r, upload)) {
                      outFatal = true;
                      return false;
                    }
                    if (!generated::tbdrIsPureBufferUpload(!upload->textureUploads.empty())) {
                      outFatal = true;
                      return false;
                    }
                    finishUploadConsumerAdvance(*upload);
                  } else if (rKind == DirectWireOpcodeClass::Clear) {
                    if (!segInfo[origIdx].isFusedClearRecord(r)) {
                      outFatal = true;
                      return false;
                    }
                    ++result.pendingClearsFused;
                  } else if (rKind == DirectWireOpcodeClass::ApplyState ||
                             rKind == DirectWireOpcodeClass::Draw) {
                    const auto dr = load<D9CCommandChunkWireDrawHeader>(pay.data());
                    const auto oldVs = state_.vertexShader, oldPs = state_.pixelShader;
                    const auto oldDecl = state_.vertexDeclaration;
                    const auto oldFvf = state_.fvf;
                    if (!state_.applyValidatedSparseSections(
                            pay, std::span<const DirectWireHandleRef>(chunk.handles))) {
                      outFatal = true;
                      return false;
                    }
                    applyDirectStateTransitionDirtyRules(state_, oldVs, oldPs, oldDecl, oldFvf);
                    if (rKind == DirectWireOpcodeClass::Draw) {
                      std::uint8_t fusedRtMask = 0u;
                      for (std::size_t rtIdx = 0u; rtIdx < state_.renderTargets.size(); ++rtIdx) {
                        if (state_.renderTargets[rtIdx])
                          fusedRtMask |= static_cast<std::uint8_t>(1u << rtIdx);
                      }
                      const std::uint8_t fusedColorMask = computeDrawColorWriteMask(
                          fusedRtMask, state_.renderStates[core::RS_COLOR_WRITE_ENABLE],
                          state_.renderStates[core::RS_COLOR_WRITE_ENABLE1],
                          state_.renderStates[core::RS_COLOR_WRITE_ENABLE2],
                          state_.renderStates[core::RS_COLOR_WRITE_ENABLE3]);
                      const bool fusedWritesStencil = drawWritesStencilState(
                          state_.renderStates[core::RS_STENCIL_ENABLE] != 0u,
                          state_.renderStates[core::RS_STENCIL_WRITEMASK],
                          state_.renderStates[core::RS_STENCIL_FAIL],
                          state_.renderStates[core::RS_STENCIL_ZFAIL],
                          state_.renderStates[core::RS_STENCIL_PASS],
                          state_.renderStates[core::RS_TWO_SIDED_STENCIL_MODE] != 0u,
                          state_.renderStates[core::RS_STENCIL_CCW_FAIL],
                          state_.renderStates[core::RS_STENCIL_CCW_ZFAIL],
                          state_.renderStates[core::RS_STENCIL_CCW_PASS],
                          state_.renderStates[core::RS_CULL_MODE]);
                      if (isDeadDrawState(tbdr, fusedRtMask, static_cast<bool>(state_.depthStencil),
                                          fusedColorMask,
                                          state_.renderStates[core::RS_Z_ENABLE] != 0u,
                                          state_.renderStates[core::RS_Z_WRITE_ENABLE] != 0u,
                                          fusedWritesStencil, ops.hasActiveOcclusionQuery())) {
                        ++result.deadDrawsSkipped;
                        continue;
                      }
                      DirectUpData upData{};
                      if (rec.type == D9C_COMMAND_RECORD_DRAW_PRIMITIVE_UP ||
                          rec.type == D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE_UP) {
                        if (!resolveUpData(dr, pay, upData)) {
                          outFatal = true;
                          return false;
                        }
                      }
                      if (options.traceLowering) {
                        ops.noteActiveTraceOpId(options.traceOpIdBase + r);
                      }
                      if (!ops.flushDirtyBindingsAndDraw(state_, rec.type, dr, chunk.handles,
                                                         chunk.bufferSnapshots, upData)) {
                        outFatal = true;
                        return false;
                      }
                      ++result.encodedDraws;
                      ++recordsInWindow;
                      if (rec.type == D9C_COMMAND_RECORD_DRAW_PRIMITIVE_UP ||
                          rec.type == D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE_UP) {
                        state_.encoderDirty = state_.encoderDirty | DirectDirtyMask::Streams;
                        state_.dirtyStreamMask |= 1;
                        if (rec.type == D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE_UP) {
                          state_.encoderDirty = state_.encoderDirty | DirectDirtyMask::IndexBuffer;
                        }
                      }
                    }
                  } else {
                    outFatal = true;
                    return false;
                  }
                }
              }

              close(Split::Island);
              const std::uint32_t fusedDelta = static_cast<std::uint32_t>(bestLen - 1u);
              result.fusedSubpasses += fusedDelta;
              if (diagFusion) {
                ops.noteSubpassFusionDiag(SubpassFusionDiagReason::FusedSubpasses, fusedDelta);
                ops.noteSubpassFusionDiag(SubpassFusionDiagReason::ElidedStores, elidedCount);
              }
              const std::uint32_t islandPos = (winGlobalBase - islandBegin) + pos;
              const bool moreAfterChain =
                  (islandPos + bestLen < islandLen) || (islandEndRec < header.recordCount);
              if (!split(moreAfterChain, true)) {
                outFatal = true;
                return false;
              }
              outFusedLen = bestLen;
              fusedThisPos = true;
            }
          }
        }
        if (diagFusion && pairFeedsRt) {
          ops.noteSubpassFusionDiag(SubpassFusionDiagReason::AttemptedPairs);
          if (fusedThisPos) {
            ops.noteSubpassFusionDiag(SubpassFusionDiagReason::AcceptedPairs);
          } else {
            ops.noteSubpassFusionDiag(pairRejectReason == SubpassFusionDiagReason::None
                                          ? SubpassFusionDiagReason::RejectPlannerOther
                                          : pairRejectReason);
          }
        }
        return true;
      };

      if (!dryRunScratchState_) {
        dryRunScratchState_ = std::make_unique<DirectEncodeState>();
      }
      auto& scratch = *dryRunScratchState_;

      if (!useReorder) {
        // Lazy in-order window: avoid whole-island dry-run, pre-island
        // Split::Island closes, and unfused state snapshots.
        std::array<std::uint16_t, kMaxFusedSubpasses> identityOrder{};
        for (std::uint16_t k = 0u; k < kMaxFusedSubpasses; ++k)
          identityOrder[k] = k;
        std::uint32_t pos = 0u;
        while (pos < islandLen) {
          SubpassFusionDiagReason preReject = SubpassFusionDiagReason::None;
          const bool pairFeedsRt = (pos + 1u < islandLen) &&
                                   subpassFeedsTexture(islandEvents[pos], islandEvents[pos + 1u]);
          const bool preOk =
              pairFeedsRt && state_.pendingClear.aspects == 0u &&
              preFilterFusionPair(islandEvents[pos], islandEvents[pos + 1u], preReject);
          if (!preOk) {
            if (diagFusion && pairFeedsRt && state_.pendingClear.aspects == 0u) {
              ops.noteSubpassFusionDiag(SubpassFusionDiagReason::AttemptedPairs);
              ops.noteSubpassFusionDiag(preReject == SubpassFusionDiagReason::None
                                            ? SubpassFusionDiagReason::RejectPlannerOther
                                            : preReject);
            }
            const auto& ev = islandEvents[pos];
            for (std::uint32_t r = segBeginRec[pos]; r < ev.endSegmentRecordIndex; ++r) {
              const bool more = (pos + 1u < islandLen) || (r + 1u < ev.endSegmentRecordIndex) ||
                                (islandEndRec < header.recordCount);
              if (!encodeSingleRecord(r, more, /*anyOrderHints=*/usedAnyIslandReplay)) {
                return false;
              }
            }
            ++pos;
            continue;
          }
          std::uint32_t winLen = 2u;
          const std::uint32_t maxWin = std::min<std::uint32_t>(kMaxFusedSubpasses, islandLen - pos);
          while (winLen < maxWin) {
            bool anyFeedsAndEligible = false;
            for (std::uint32_t k = 0u; k < winLen; ++k) {
              if (!subpassFeedsTexture(islandEvents[pos + k], islandEvents[pos + winLen])) {
                continue;
              }
              SubpassFusionDiagReason nextRej = SubpassFusionDiagReason::None;
              if (preFilterFusionPair(islandEvents[pos + k], islandEvents[pos + winLen], nextRej)) {
                anyFeedsAndEligible = true;
                break;
              }
            }
            if (!anyFeedsAndEligible) {
              break;
            }
            ++winLen;
          }
          const auto winEvents = islandEvents.subspan(pos, winLen);
          const auto winSegBegin = std::span<const std::uint32_t>(segBeginRec.data() + pos, winLen);
          if (!dryRunWindow(winEvents, winSegBegin, scratch)) {
            if (diagFusion) ops.noteSubpassFusionDiag(SubpassFusionDiagReason::DryRunFailedIslands);
          } else {
            if (diagFusion) {
              const std::uint32_t winRecs =
                  winEvents[winLen - 1u].endSegmentRecordIndex - winSegBegin[0];
              ops.noteSubpassFusionDiag(SubpassFusionDiagReason::DryRunRecords, winRecs);
            }
            bool fusedThisPos = false;
            std::uint32_t fusedLen = 0u;
            bool fatal = false;
            if (!tryFuseAt(winEvents, winSegBegin,
                           std::span<const std::uint16_t>(identityOrder.data(), winLen),
                           islandBegin + pos, 0u, fusedThisPos, fusedLen, fatal) ||
                fatal) {
              return false;
            }
            if (fusedThisPos) {
              pos += fusedLen;
              continue;
            }
          }
          const auto& ev = islandEvents[pos];
          for (std::uint32_t r = segBeginRec[pos]; r < ev.endSegmentRecordIndex; ++r) {
            const bool more = (pos + 1u < islandLen) || (r + 1u < ev.endSegmentRecordIndex) ||
                              (islandEndRec < header.recordCount);
            if (!encodeSingleRecord(r, more, /*anyOrderHints=*/usedAnyIslandReplay)) {
              return false;
            }
          }
          ++pos;
        }
        recCursor = islandEndRec;
        continue;
      }

      const auto islandSegBegin = std::span<const std::uint32_t>(segBeginRec.data(), islandLen);
      if (!dryRunWindow(islandEvents, islandSegBegin, scratch)) {
        if (diagFusion) ops.noteSubpassFusionDiag(SubpassFusionDiagReason::DryRunFailedIslands);
        continue;
      }
      if (diagFusion)
        ops.noteSubpassFusionDiag(SubpassFusionDiagReason::DryRunRecords,
                                  islandEndRec - islandStartRec);

      std::array<bool, ChunkPassDag::kMaxEvents> segHasClear{};
      for (std::uint32_t e = 0u; e < islandLen; ++e) {
        segHasClear[e] = segInfo[e].clear.has_value() || segInfo[e].complexClear;
      }
      certifyPassGroups(islandEvents, certified,
                        std::span<const bool>(segHasClear.data(), islandLen), canFuse);
      if (options.traceLowering) {
        ops.onCertifiedPassSchedule(islandEvents, certified);
      }

      if (generated::tbdrShouldClosePassBeforeIsland(certified.isReordered) && state_.passOpen) {
        closeWithCarriedHints(Split::Island);
        if (!split(true, true)) return false;
      }

      std::uint32_t pos = 0u;
      std::uint32_t gi = 0u;
      while (pos < islandLen) {
        while (gi < certified.groupCount && certified.groups[gi].endPos <= pos) {
          ++gi;
        }
        if (gi >= certified.groupCount) return false;
        const auto& grp = certified.groups[gi];
        const std::uint32_t gLen = grp.endPos - pos;
        if (gLen == 1u && grp.beginPos == pos) {
          bool fusedThisPos = false;
          std::uint32_t fusedLen = 0u;
          bool fatal = false;
          if (!tryFuseAt(islandEvents, islandSegBegin,
                         std::span<const std::uint16_t>(certified.order.data(), islandLen),
                         islandBegin, pos, fusedThisPos, fusedLen, fatal) ||
              fatal) {
            return false;
          }
          if (fusedThisPos) {
            pos += fusedLen;
            continue;
          }
        }

        const CertifiedPhysicalPassGroup effGrp =
            (pos == grp.beginPos)
                ? grp
                : synthesizePhysicalGroupHints(islandEvents, certified.order, islandLen, pos,
                                               grp.endPos);
        const bool useGroupSynthesis = certified.isReordered || (effGrp.endPos - pos) >= 2u;
        if (useGroupSynthesis && state_.passOpen) {
          closeWithCarriedHints(Split::Island);
          if (!split(true, true)) return false;
        }
        for (std::uint32_t p = pos; p < effGrp.endPos; ++p) {
          const std::uint16_t origIdx = certified.order[p];
          if (generated::tbdrShouldCopyStateBeforeUnfusedPass(certified.isReordered)) {
            state_.copyLogicalStateFrom(*passEntryStatePool_[origIdx]);
            state_.pendingClear.reset();
          }
          const auto& ev = islandEvents[origIdx];
          const bool isGroupHead = (p == pos);
          const PassDagHints* grpHints =
              (useGroupSynthesis && isGroupHead && effGrp.hints.valid) ? &effGrp.hints : nullptr;
          for (std::uint32_t r = islandSegBegin[origIdx]; r < ev.endSegmentRecordIndex; ++r) {
            const bool more = (p + 1u < islandLen) || (r + 1u < ev.endSegmentRecordIndex) ||
                              (islandEndRec < header.recordCount);
            if (!encodeSingleRecord(
                    r, more, /*anyOrderHints=*/true, grpHints,
                    (useGroupSynthesis && isGroupHead) ? ev.firstDrawRecordIndex
                                                       : ChunkPassDag::kInvalidIndex,
                    /*suppressFallbackDagLookup=*/useGroupSynthesis)) {
              return false;
            }
          }
        }
        if (useGroupSynthesis && state_.passOpen &&
            (effGrp.endPos < islandLen || islandEndRec < header.recordCount ||
             !effGrp.hints.openAtChunkEnd)) {
          closeWithCarriedHints(Split::Island);
          if (!split(true, true)) return false;
        }
        pos = effGrp.endPos;
      }

      if (islandEndRec < header.recordCount && state_.passOpen) {
        close(Split::Island);
        if (!split(true, true)) return false;
      }
      state_.copyLogicalStateFrom(scratch);
      if (scratch.umaConstRingHighWater > state_.umaConstRingHighWater) {
        state_.umaConstRingHighWater = scratch.umaConstRingHighWater;
      }
      state_.pendingClear.reset();
      if (certified.isReordered) {
        result.hoistedShadowPasses += certified.hoistedShadowPassCount;
        result.coalescedSplitPasses += certified.coalescedSplitCount;
        result.reorderedPasses += certified.reorderedPassCount;
      }
      recCursor = islandEndRec;
      usedAnyIslandReplay = true;
    }
    return true;
  }

  DirectEncodeChunkResult run() {
    auto& state_ = enc.state_;
    auto& passDag_ = enc.passDag_;
    // Both ownership-checked paths assert affinity even for empty chunks;
    // the read-only hazard check preserves an already-open pass.
    if (!state_.passOpen)
      state_.onRenderPassClosed();
    else
      (void)state_.checkActivePassRawHazard(0);
    state_.drawPredicatesDirty = true;
    if (chunk.slab.size() < sizeof(D9CCommandChunkWireHeader)) return fail();
    if (!chunk.sectionsValidated) {
      if (!chunk.deferredValidateFn ||
          !chunk.deferredValidateFn(
              std::span<const std::byte>(chunk.slab.data(), chunk.slab.size()), chunk.recordCount,
              chunk.handleCount, chunk.producerIdentity)) {
        return fail();
      }
      chunk.sectionsValidated = true;
    }
    header = load<D9CCommandChunkWireHeader>(chunk.slab.data());
    chunkHadInitialOcclusion = ops.hasActiveOcclusionQuery();
    passDag_.reset();
    if (tbdr && chunkPassDagEnabled()) {
      const bool perNEnabled =
          options.midChunkPolicy == MidChunkCommitPolicy::PerNRecords && options.midChunkCap != 0u;
      const bool chunkEndCanDefer =
          options.deferEndOfChunkClose && !chunk.hasPresent && !chunk.hasReadback;
      if (!enc.inspectScratchState_) {
        enc.inspectScratchState_ = std::make_unique<DirectEncodeState>();
      }
      enc.inspectScratchState_->bindToCurrentThread();
      (void)passDag_.build(
          std::span<const std::byte>(chunk.slab.data(), chunk.slab.size()),
          std::span<const DirectWireHandleRef>(chunk.handles), header.recordCount, state_, true,
          perNEnabled, options.midChunkCap, chunkEndCanDefer,
          [&](core::Handle h) { return ops.resolveOwningTextureId(h); },
          [&](core::Handle h) { return ops.resolveSampledTextureOwningId(h); },
          [&](core::Handle vs, core::Handle ps, std::uint32_t ffpStageMask) {
            return ops.resolveSampledTextureMaskForShaders(vs, ps, ffpStageMask);
          },
          [&](const std::array<core::Handle, 4>& rts, core::Handle ds, std::uint32_t clearFlags,
              const D9CViewport& vp, const D9CRect& sc, bool scEn) {
            return ops.resolveAttachmentClearFacts(rts, ds, clearFlags, vp, sc, scEn);
          },
          options.lookaheadChunks, [&](core::Handle h) { return ops.resolveSurfaceIsMsaa(h); },
          [&](core::Handle h) { return ops.resolveSurfaceCrossFrameDiscardMask(h); },
          [&](core::Handle h) { return ops.resolveSampledTextureIsWritable(h); },
          ops.supportsInPassQueries(), chunkHadInitialOcclusion, /*localPrevalidated=*/true,
          ops.supportsInPassClear() && !perNEnabled,
          [&](const std::array<core::Handle, 4>& rts, core::Handle ds, std::uint32_t clearFlags,
              const D9CViewport& vp, const D9CRect& sc, bool scEn, std::span<const D9CRect> rects) {
            return ops.resolveClearRectsCoverAttachment(rts, ds, clearFlags, vp, sc, scEn, rects);
          },
          [&](const DirectEncodeState& fsState, std::uint32_t recType,
              const D9CCommandChunkWireDrawHeader& drawHdr,
              std::span<const DirectWireBufferSnapshot> snaps, std::span<const std::byte> upV,
              std::span<const std::byte> upI, const PendingClearState* pend) {
            return ops.computeFullscreenOpaqueOverwriteMask(fsState, recType, drawHdr, snaps, upV,
                                                            upI, pend);
          },
          enc.inspectScratchState_.get(), chunk.bufferSnapshots, chunk.inStreamUploads,
          [&](const D9CCommandChunkWireUmaUp& up, std::span<const std::byte>& outV,
              std::span<const std::byte>& outI) {
            DirectUpData tmp{};
            if (!ops.resolveSharedUp(up, tmp)) return false;
            outV = tmp.vertex;
            outI = tmp.index;
            return true;
          },
          [&](core::Handle vs, core::Handle ps) {
            return ops.resolveShadersFusionConsumerPreInfo(vs, ps);
          });
    }
    ops.prefetchLookaheadShaders(std::span<const std::byte>(chunk.slab.data(), chunk.slab.size()),
                                 std::span<const DirectWireHandleRef>(chunk.handles),
                                 header.recordCount, state_, options.lookaheadChunks);
    scanIslands = tbdr && passDag_.valid() && !chunk.hasReadback &&
                  options.midChunkPolicy != MidChunkCommitPolicy::PerNRecords;
    diagFusion =
        countersEnabled && options.fusionDiagnosticsEnabled && tbdr && ops.supportsSubpassFusion();
    if (diagFusion && passDag_.valid()) {
      using Reason = SubpassFusionDiagReason;
      const auto evs = passDag_.events();
      // One publication per nonempty bucket, regardless of the number of draws.
      std::array<std::uint32_t, static_cast<std::size_t>(Reason::PairReady) + 1u> counts{};
      const bool hasUmaConstRing = state_.umaConstRingCpuData != nullptr &&
                                   d3d9::umaConstRingCapacityValid(state_.umaConstRingCapacity);
      for (std::size_t idx = 1u; idx < evs.size(); ++idx) {
        const auto& a = evs[idx - 1u];
        const auto& b = evs[idx];
        if (a.isLookahead || b.isLookahead) break;
        if (a.kind != ChunkPassDag::EventKind::Pass || b.kind != ChunkPassDag::EventKind::Pass ||
            !subpassFeedsTexture(a, b))
          continue;
        ++counts[static_cast<std::size_t>(Reason::AdjacentPairs)];
        const bool bounded = a.firstSegmentRecordIndex != ChunkPassDag::kInvalidIndex &&
                             b.firstSegmentRecordIndex != ChunkPassDag::kInvalidIndex;
        bool gapHasUp = false;
        const bool gapContiguous =
            bounded && a.endSegmentRecordIndex < b.firstSegmentRecordIndex &&
            generated::tbdrCanBridgeUploadGapInOrder(
                true, gapOnlyStateOrPureBufferUpload(a.endSegmentRecordIndex,
                                                     b.firstSegmentRecordIndex, gapHasUp) &&
                          gapHasUp);
        const bool anyUp =
            bounded &&
            !subspanUploadsInRange(a.firstSegmentRecordIndex, b.endSegmentRecordIndex).empty();
        const bool blockingUpload =
            bounded &&
            !allUploadsInRangeArePureBuffer(a.firstSegmentRecordIndex, b.endSegmentRecordIndex);
        // Preserve the historical overlapping upload count for older reports.
        if (anyUp || blockingUpload) {
          ++counts[static_cast<std::size_t>(Reason::ChunkSkipInStreamUpload)];
        }
        const auto gate = subpassPairGate(a, b, header.recordCount, scanIslands, blockingUpload,
                                          hasUmaConstRing, gapContiguous);
        ++counts[static_cast<std::size_t>(gate)];
      }
      for (std::size_t idx = 0u; idx < counts.size(); ++idx)
        if (counts[idx]) ops.noteSubpassFusionDiag(static_cast<Reason>(idx), counts[idx]);
    }

    if (scanIslands && passDag_.eventCount() >= 2u && !replayPassIslands()) {
      return fail();
    }

    for (std::uint32_t recIdx = recCursor; recIdx < header.recordCount; ++recIdx) {
      const bool more = recIdx + 1u < header.recordCount;
      if (!encodeSingleRecord(recIdx, more, /*anyOrderHints=*/usedAnyIslandReplay)) {
        return fail();
      }
    }
    if (!options.deferEndOfChunkClose || chunk.hasPresent || chunk.hasReadback) {
      // A scheduled middle close has a fresh view of the queued suffix.
      // Late external flushes have no such proof and keep unresolved stores.
      if (!chunk.hasPresent && !chunk.hasReadback && !options.lookaheadChunks.empty() &&
          passDag_.preexistingPassAtLocalEnd()) {
        closeWithCarriedHints(Split::Final);
      } else {
        close(Split::Final);
      }
      if (!flushClear(ChunkPassDag::kChunkEndFlushTrigger)) return fail();
    }
    if (!ops.commitSubCommandBuffer(true, chunk.chunkSeqId, chunk.hasPresent, chunk.presentOrdinal))
      return fail();
    ++result.committedSubCbs;
    result.succeeded = true;
    return result;
  }
};

DirectEncodeChunkResult DirectMetalEncoder::encodeWireChunk(
    ValidatedWireChunk& chunk, DirectMetalBackendOps& ops,
    const DirectEncodeChunkOptions& options) {
  ChunkSession session{
      .enc = *this,
      .chunk = chunk,
      .ops = ops,
      .options = options,
      .countersEnabled = options.countersEnabled,
      .tbdr = (options.passLoweringMode == PassLoweringMode::Tbdr),
      .repeatIndexed = direct_wire::generated::repeatIndexedAllowedForMidChunkPolicy(
          static_cast<std::uint8_t>(options.midChunkPolicy)),
  };
  return session.run();
}

void DirectMetalEncoder::noteExternalRenderPassClosed() noexcept {
  state_.onRenderPassClosed();
  state_.encoderDirty = kAllEncoderDirtyBits;
}

bool DirectMetalEncoder::finishDeferredPass(DirectMetalBackendOps& ops, bool* outOpenedPass) {
  return finishDeferredPass(ops,
                            DirectDeferredCloseRequest{.reason = DeferredCloseReason::Conservative},
                            outOpenedPass, nullptr);
}

bool DirectMetalEncoder::finishDeferredPass(DirectMetalBackendOps& ops,
                                            const DirectDeferredCloseRequest& request,
                                            bool* outOpenedPass,
                                            DirectDeferredCloseStats* outStats) {
  if (outOpenedPass) *outOpenedPass = false;
  if (outStats) *outStats = {};
  if (state_.passOpen) {
    bool closedWithHints = false;
    if (canApplyDeferredCloseLookahead(request, chunkPassDagEnabled(), state_)) {
      if (!inspectScratchState_) {
        inspectScratchState_ = std::make_unique<DirectEncodeState>();
      }
      inspectScratchState_->bindToCurrentThread();
      const bool built = passDag_.analyzeDeferredCloseLookahead(
          state_, [&](core::Handle h) { return ops.resolveOwningTextureId(h); },
          [&](core::Handle h) { return ops.resolveSampledTextureOwningId(h); },
          [&](core::Handle vs, core::Handle ps, std::uint32_t ffpStageMask) {
            return ops.resolveSampledTextureMaskForShaders(vs, ps, ffpStageMask);
          },
          [&](const std::array<core::Handle, 4>& rts, core::Handle ds, std::uint32_t clearFlags,
              const D9CViewport& vp, const D9CRect& sc, bool scEn) {
            return ops.resolveAttachmentClearFacts(rts, ds, clearFlags, vp, sc, scEn);
          },
          request.freshLookaheadChunks, [&](core::Handle h) { return ops.resolveSurfaceIsMsaa(h); },
          [&](core::Handle h) { return ops.resolveSurfaceCrossFrameDiscardMask(h); },
          [&](core::Handle h) { return ops.resolveSampledTextureIsWritable(h); },
          ops.supportsInPassQueries(), ops.hasActiveOcclusionQuery(), ops.supportsInPassClear(),
          [&](const std::array<core::Handle, 4>& rts, core::Handle ds, std::uint32_t clearFlags,
              const D9CViewport& vp, const D9CRect& sc, bool scEn, std::span<const D9CRect> rects) {
            return ops.resolveClearRectsCoverAttachment(rts, ds, clearFlags, vp, sc, scEn, rects);
          },
          [&](const DirectEncodeState& fsState, std::uint32_t recType,
              const D9CCommandChunkWireDrawHeader& drawHdr,
              std::span<const DirectWireBufferSnapshot> snaps, std::span<const std::byte> upV,
              std::span<const std::byte> upI, const PendingClearState* pend) {
            return ops.computeFullscreenOpaqueOverwriteMask(fsState, recType, drawHdr, snaps, upV,
                                                            upI, pend);
          },
          inspectScratchState_.get());
      if (built) {
        const auto* hints = passDag_.getPreexistingPassHints();
        const bool hintsValid = hints != nullptr && hints->valid;
        const std::uint8_t dsDiscard = generated::carriedHintsCloseMask(
            state_.passOpen, 0u, hintsValid, 0u, hintsValid ? hints->dsDiscardMask : 0u,
            state_.pendingDsStoreMask);
        const std::uint8_t colorDiscard = generated::carriedHintsCloseMask(
            state_.passOpen, 0u, hintsValid, 0u, hintsValid ? hints->colorDiscardMask : 0u,
            state_.pendingColorStoreMask);
        ops.closeRenderPassWithDiscard(dsDiscard, colorDiscard, perf::EncoderSplitReason::Final);
        if (outStats) {
          const auto delta =
              computeCarriedDiscardCloseDelta(state_.passOpen, dsDiscard, state_.pendingDsStoreMask,
                                              colorDiscard, state_.pendingColorStoreMask);
          outStats->discardedColorStores += delta.colorCount;
          outStats->discardedDepthStores += delta.depthCount;
          outStats->discardedStencilStores += delta.stencilCount;
        }
        closedWithHints = true;
      }
    }
    if (!closedWithHints) {
      ops.closeRenderPass();
    }
    noteExternalRenderPassClosed();
  }
  if (state_.pendingClear.aspects) {
    ActivePassWriteTextures writes;
    const std::array<core::Handle, 4> flushRts = (state_.pendingClear.aspects & 1u) == 0u
                                                     ? std::array<core::Handle, 4>{}
                                                     : state_.pendingClear.renderTargets;
    const core::Handle flushDs = (state_.pendingClear.aspects & (2u | 4u)) == 0u
                                     ? core::Handle{}
                                     : state_.pendingClear.depthStencil;
    PassDagHints clearHints{};
    clearHints.valid = true;
    clearHints.colorWrittenMask = (state_.pendingClear.aspects & 1u) != 0u ? 0xfu : 0u;
    clearHints.passUsesDepth = (state_.pendingClear.aspects & 2u) != 0u;
    clearHints.passUsesStencil = (state_.pendingClear.aspects & 4u) != 0u;
    clearHints.passWritesDepth = clearHints.passUsesDepth;
    clearHints.passWritesStencil = clearHints.passUsesStencil;
    clearHints.readsAllTextures = false;
    clearHints.sampledTexCount = 0u;
    OpenedPassAttachments ignored{};
    if (!ops.openRenderPassWithHints(flushRts, flushDs, &state_.pendingClear, writes, clearHints,
                                     ignored))
      return false;
    if (outOpenedPass) *outOpenedPass = true;
    ops.closeRenderPassWithDiscard(0u, 0u, perf::EncoderSplitReason::ClearBarrier);
    state_.pendingClear.reset();
    state_.encoderDirty = kAllEncoderDirtyBits;
  }
  return true;
}

}  // namespace dxmt9::direct_wire
