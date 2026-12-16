#include "dxmt9_direct_metal_encoder.hpp"
#include "dxmt9_pass_store_elision.hpp"
#include "dxmt9_tbdr_subpass_fusion.hpp"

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
bool drawNeedsDepthStencil(const DirectEncodeState& state) noexcept {
  return drawActuallyUsesDepth(state) || state.renderStates[core::RS_STENCIL_ENABLE] != 0u;
}
}  // namespace

DirectEncodeChunkResult DirectMetalEncoder::encodeWireChunk(
    ValidatedWireChunk& chunk, DirectMetalBackendOps& ops,
    const DirectEncodeChunkOptions& options) {
  const bool countersEnabled = options.countersEnabled;
  (void)countersEnabled;
  DirectEncodeChunkResult result;
  // Both ownership-checked paths assert affinity even for empty chunks;
  // the read-only hazard check preserves an already-open pass.
  if (!state_.passOpen)
    state_.onRenderPassClosed();
  else
    (void)state_.checkActivePassRawHazard(0);
  std::uint32_t recordsInWindow = 0;
  bool passHazardFree = false;
  std::uint8_t activePassEagerDiscard = 0u;
  std::uint8_t activePassEagerColorDiscard = 0u;
  using Split = perf::EncoderSplitReason;
  auto close = [&](Split reason, std::uint8_t discardAspects = 0u,
                   std::uint8_t colorDiscardMask = 0u) {
    if (state_.passOpen) {
      ops.closeRenderPassWithDiscard(discardAspects, colorDiscardMask, reason);
      if (discardAspects != 0u || colorDiscardMask != 0u) {
        const std::uint8_t uncounted =
            static_cast<std::uint8_t>(discardAspects & ~activePassEagerDiscard);
        if ((uncounted & 2u) != 0u) ++result.discardedDepthStores;
        if ((uncounted & 4u) != 0u) ++result.discardedStencilStores;
        for (std::size_t rtIdx = 0u; rtIdx < 4u; ++rtIdx) {
          if ((colorDiscardMask & (1u << rtIdx)) != 0u &&
              (activePassEagerColorDiscard & (1u << rtIdx)) == 0u) {
            ++result.discardedColorStores;
          }
        }
      }
    }
    activePassEagerDiscard = 0u;
    activePassEagerColorDiscard = 0u;
    state_.onRenderPassClosed();
    state_.encoderDirty = encoderDirtyAfterMetal4PassClose();
    passHazardFree = false;
  };
  std::uint32_t i = 0;
  auto fail = [&](std::source_location where = std::source_location::current()) {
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
    state_.pendingClear.reset();
    result.terminalFailure = true;
    if (requiresPostEffectPrefixDrain(result.committedSubCbs, true))
      result.prefixDrained = ops.drainCommittedPrefixFence();
    return result;
  };
  auto flushClear = [&] {
    auto& pending = state_.pendingClear;
    if (!pending.aspects) return true;
    ActivePassWriteTextures writes;
    const core::Handle flushDs =
        (pending.aspects & (2u | 4u)) == 0u ? core::Handle{} : pending.depthStencil;
    PassDagHints clearHints{};
    clearHints.valid = true;
    clearHints.passUsesDepth = (pending.aspects & 2u) != 0u;
    clearHints.passUsesStencil = (pending.aspects & 4u) != 0u;
    clearHints.passWritesDepth = clearHints.passUsesDepth;
    clearHints.passWritesStencil = clearHints.passUsesStencil;
    clearHints.readsAllTextures = false;
    clearHints.sampledTexCount = 0u;
    bool ignoredStencil = false;
    if (!ops.openRenderPassWithHints(pending.renderTargets, flushDs, &pending, writes, clearHints,
                                     ignoredStencil))
      return false;
    ++result.openedPasses;
    ++result.pendingClearsFlushed;
    ops.closeRenderPassWithDiscard(0u, 0u, Split::ClearBarrier);
    pending.reset();
    state_.encoderDirty = state_.encoderDirty | encoderDirtyAfterMetal4PassClose();
    return true;
  };
  auto split = [&](bool more, bool passBoundary) {
    if (__builtin_expect(options.midChunkPolicy == MidChunkCommitPolicy::Off, 1) || !more) {
      return true;
    }
    const bool perPass = options.midChunkPolicy == MidChunkCommitPolicy::PerRenderPass &&
                         passBoundary && result.committedSubCbs < options.midChunkCap;
    const bool perN = options.midChunkPolicy == MidChunkCommitPolicy::PerNRecords &&
                      options.midChunkCap && recordsInWindow >= options.midChunkCap;
    if (!perPass && !perN) return true;
    close(Split::OrderedControl);
    if (!flushClear()) return false;
    if (!ops.commitSubCommandBuffer(false, chunk.chunkSeqId, false, 0)) return false;
    ++result.committedSubCbs;
    recordsInWindow = 0;
    return true;
  };
  if (chunk.slab.size() < sizeof(D9CCommandChunkWireHeader)) return fail();
  if (!chunk.sectionsValidated) {
    if (!chunk.deferredValidateFn ||
        !chunk.deferredValidateFn(std::span<const std::byte>(chunk.slab.data(), chunk.slab.size()),
                                  chunk.recordCount, chunk.handleCount, chunk.producerIdentity)) {
      return fail();
    }
    chunk.sectionsValidated = true;
  }
  const bool tbdr = options.passLoweringMode == PassLoweringMode::Tbdr;
  const auto header = load<D9CCommandChunkWireHeader>(chunk.slab.data());
  passDag_.reset();
  if (tbdr && chunkPassDagEnabled()) {
    const bool perNEnabled =
        options.midChunkPolicy == MidChunkCommitPolicy::PerNRecords && options.midChunkCap != 0u;
    const bool chunkEndCanDefer =
        options.deferEndOfChunkClose && !chunk.hasPresent && !chunk.hasReadback;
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
        ops.supportsInPassQueries());
  }
  bool deferredPassFromPrevChunk = state_.passOpen;
  ops.prefetchLookaheadShaders(std::span<const std::byte>(chunk.slab.data(), chunk.slab.size()),
                               std::span<const DirectWireHandleRef>(chunk.handles),
                               header.recordCount, state_, options.lookaheadChunks);
  // Local to a single validated chunk. A non-draw consumes its own record
  // index, so a query, upload or state record always breaks adjacency.
  const bool repeatIndexed = options.midChunkPolicy == MidChunkCommitPolicy::Off;
  std::uint32_t nextRepeatIndex = UINT32_MAX;
  std::size_t nextInStreamUploadIdx = 0u;
  auto encodeSingleRecord = [&](std::uint32_t recIdx, bool more, bool anyOrderHints) -> bool {
    i = recIdx;
    const auto record = load<D9CCommandChunkWireRecordHeader>(
        chunk.slab.data() + header.recordTableOffset + i * sizeof(D9CCommandChunkWireRecordHeader));
    const std::span<const std::byte> payload(
        chunk.slab.data() + header.payloadArenaOffset + record.payloadOffset, record.payloadSize);
    const auto kind = classifyDirectWireOpcode(record.type);
    if (kind == DirectWireOpcodeClass::ConstantUpload) {
      if (!state_.applyConstantRecord(record.type, payload)) return false;
    } else if (kind == DirectWireOpcodeClass::UploadCommit) {
      if (nextInStreamUploadIdx >= chunk.inStreamUploads.size() ||
          chunk.inStreamUploads[nextInStreamUploadIdx].recordIndex != i) {
        return false;
      }
      const auto& upload = chunk.inStreamUploads[nextInStreamUploadIdx++];
      for (const auto& c : upload.copies) {
        if (c.size != 0u) {
          std::memcpy(c.dst, upload.ringData + c.srcOffset, c.size);
        }
      }
      if (!upload.overrides.empty()) {
        ops.applyInStreamBufferOverrides(upload.overrides, state_);
      }
      if (!upload.textureUploads.empty()) {
        std::uint8_t closeDsDiscard = 0u;
        std::uint8_t closeColorDiscard = 0u;
        if (deferredPassFromPrevChunk && passDag_.valid()) {
          if (const PassDagHints* preHints = passDag_.getPreexistingPassHints();
              preHints && preHints->valid) {
            closeDsDiscard |= preHints->dsDiscardMask;
            closeColorDiscard |= preHints->colorDiscardMask;
          }
        }
        deferredPassFromPrevChunk = false;
        close(Split::Upload, closeDsDiscard, closeColorDiscard);
        if (!flushClear()) return false;
        if (!ops.encodeUmaTextureUploads(upload)) return false;
      }
      if (upload.deferConsumerAdvanceToGpu &&
          upload.advanceConsumerCursor != d3d9::kSharedUploadNoAdvance && upload.consumerTracker) {
        upload.consumerTracker->noteDeferredUpload(upload.advanceConsumerCursor);
      } else if (!upload.deferConsumerAdvanceToGpu &&
                 upload.advanceConsumerCursor != d3d9::kSharedUploadNoAdvance &&
                 upload.ringHeader) {
        if (upload.consumerTracker) {
          upload.consumerTracker->completeNonDeferredUpload(upload.advanceConsumerCursor,
                                                            upload.ringHeader);
        } else {
          std::uint64_t prev =
              __atomic_load_n(&upload.ringHeader->consumerCursor, __ATOMIC_RELAXED);
          while (upload.advanceConsumerCursor > prev &&
                 !__atomic_compare_exchange_n(&upload.ringHeader->consumerCursor, &prev,
                                              upload.advanceConsumerCursor, /*weak=*/true,
                                              __ATOMIC_RELEASE, __ATOMIC_RELAXED)) {
          }
        }
      }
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
      if (oldDecl != state_.vertexDeclaration || oldFvf != state_.fvf) {
        state_.stateDirty = state_.stateDirty | DirectDirtyMask::Streams;
        state_.dirtyStreamMask = 0xffff;
      }
      if (oldVs != state_.vertexShader && !state_.vertexShader)
        state_.stateDirty = state_.stateDirty | DirectDirtyMask::FfpVs;
      if (oldPs != state_.pixelShader && !state_.pixelShader)
        state_.stateDirty = state_.stateDirty | DirectDirtyMask::FfpPs;
      if (kind == DirectWireOpcodeClass::Draw) {
        bool hazard = false;
        const bool mayIntroduceHazard =
            ((state_.stateDirty | state_.encoderDirty) &
             (DirectDirtyMask::Textures | DirectDirtyMask::Pipeline | DirectDirtyMask::FfpPs)) !=
            DirectDirtyMask::None;
        if (state_.passOpen && state_.activeWriteTextures.count != 0 &&
            state_.nonNullTextureMask != 0 && (!passHazardFree || mayIntroduceHazard)) {
          auto mask = state_.nonNullTextureMask & ops.resolveSampledTextureMask(state_);
          while (mask && !hazard) {
            const auto slot = std::countr_zero(mask);
            mask &= mask - 1;
            hazard = state_.checkActivePassRawHazard(
                ops.resolveSampledTextureOwningId(state_.textures[slot]));
          }
          passHazardFree = !hazard;
        }
        const bool depthIncompatible =
            state_.openDs && !state_.openDsHasDepth && drawActuallyUsesDepth(state_);
        const bool stencilIncompatible = state_.openDs && !state_.openDsHasStencil &&
                                         (state_.renderStates[core::RS_STENCIL_ENABLE] != 0u);
        const bool needDs = drawNeedsDepthStencil(state_);
        const bool dsIncompatible =
            state_.openDs
                ? (state_.openDs != state_.depthStencil || depthIncompatible || stencilIncompatible)
                : (needDs && static_cast<bool>(state_.depthStencil));
        const bool drawSrgbWrite = (state_.renderStates[core::RS_SRGB_WRITE_ENABLE] != 0u);
        const bool changed =
            state_.passOpen && (state_.openRts != state_.renderTargets || dsIncompatible ||
                                state_.openPassSrgbWrite != drawSrgbWrite);
        if (hazard || changed) {
          std::uint8_t deferredDsDiscard = 0u;
          std::uint8_t deferredColorDiscard = 0u;
          if (deferredPassFromPrevChunk && passDag_.valid()) {
            // Pre-existing deferred pass closing before or after continuation draws in this chunk:
            // resolve MTLStoreActionUnknown using the preexisting pass's backward liveness hints.
            if (const PassDagHints* preHints = passDag_.getPreexistingPassHints();
                preHints && preHints->valid) {
              deferredDsDiscard = preHints->dsDiscardMask;
              deferredColorDiscard = preHints->colorDiscardMask;
            }
          }
          deferredPassFromPrevChunk = false;
          close(hazard ? Split::Hazard : Split::RenderTargetChange, deferredDsDiscard,
                deferredColorDiscard);
          if (hazard) ++result.rawHazardSplits;
          if (!split(true, true)) return false;
        }
        auto pendingClearSampleHazard = [&]() -> bool {
          if (!state_.pendingClear.aspects || !state_.nonNullTextureMask) return false;
          auto mask = state_.nonNullTextureMask & ops.resolveSampledTextureMask(state_);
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
                                       ops.resolveSampledTextureOwningId(state_.textures[slot]))) {
              return true;
            }
          }
          return false;
        };
        if (state_.pendingClear.aspects &&
            (state_.pendingClear.renderTargets != state_.renderTargets ||
             state_.pendingClear.depthStencil != state_.depthStencil || pendingClearSampleHazard()))
          if (!flushClear()) return false;
        DirectUpData upData{};
        if (record.type == D9C_COMMAND_RECORD_DRAW_PRIMITIVE_UP ||
            record.type == D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE_UP) {
          for (unsigned section = 0; section < draw.sectionCount; ++section) {
            const auto desc = load<D9CCommandChunkWireSectionDesc>(
                payload.data() + draw.sectionTableOffset +
                section * sizeof(D9CCommandChunkWireSectionDesc));
            if (desc.kind == D9C_COMMAND_CHUNK_SECTION_UP_VERTEX_DATA) {
              upData.vertex = payload.subspan(desc.payloadOffset, desc.byteSize);
            } else if (desc.kind == D9C_COMMAND_CHUNK_SECTION_UP_INDEX_DATA) {
              upData.index = payload.subspan(desc.payloadOffset, desc.byteSize);
            } else if (desc.kind == D9C_COMMAND_CHUNK_SECTION_UMA_UP) {
              const auto up = load<D9CCommandChunkWireUmaUp>(payload.data() + desc.payloadOffset);
              if (!ops.resolveSharedUp(up, upData)) return false;
            }
          }
        }
        if (!state_.passOpen) {
          ActivePassWriteTextures writes;
          auto* pending = state_.pendingClear.aspects ? &state_.pendingClear : nullptr;
          core::Handle passDs = state_.depthStencil;
          const bool pendingNeedsDs = pending && ((pending->aspects & (2u | 4u)) != 0u);
          if (tbdr && passDs && !needDs && !pendingNeedsDs) {
            bool hasAnyRtHandle = false;
            for (auto rt : state_.renderTargets) {
              if (rt) {
                hasAnyRtHandle = true;
                break;
              }
            }
            if (hasAnyRtHandle) {
              const auto colorFacts =
                  ops.resolveAttachmentClearFacts(state_.renderTargets, core::Handle{}, 1u,
                                                  state_.viewport, state_.scissorRect, false);
              if ((colorFacts.backingPresentAspects & 1u) != 0u) {
                passDs = core::Handle{};
              }
            }
          }
          PassDagHints effHints{};
          const PassDagHints* dagHints = anyOrderHints ? passDag_.findHintsForDrawRecordAnyOrder(i)
                                                       : passDag_.findHintsForDrawRecord(i);
          if (dagHints && dagHints->valid) {
            effHints = *dagHints;
            if (!passDs) {
              effHints.dsDiscardMask = 0u;
              effHints.deferDsStore = false;
            }
          } else if (tbdr && passDs) {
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
                state_.renderStates[core::RS_SCISSOR_TEST_ENABLE] != 0u, state_.textures,
                perNEnabled, perNRemaining, chunkEndCanDefer,
                [&](core::Handle h) { return ops.resolveOwningTextureId(h); },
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
          bool stencilAttached = static_cast<bool>(passDs);
          bool depthAttached = static_cast<bool>(passDs);
          if (!ops.openRenderPassWithHints(state_.renderTargets, passDs, pending, writes, effHints,
                                           stencilAttached, &depthAttached))
            return false;
          activePassEagerDiscard = effHints.dsDiscardMask;
          activePassEagerColorDiscard = effHints.colorDiscardMask;
          for (std::size_t rtIdx = 0u; rtIdx < state_.renderTargets.size(); ++rtIdx) {
            if (state_.renderTargets[rtIdx] && (effHints.colorDiscardMask & (1u << rtIdx)) != 0u) {
              ++result.discardedColorStores;
            }
            if (state_.renderTargets[rtIdx] &&
                (effHints.colorLoadDontCareMask & (1u << rtIdx)) != 0u) {
              ++result.fullscreenOverwriteDontCareLoads;
            }
          }
          if (passDs && depthAttached && effHints.depthLoadDontCare) {
            ++result.fullscreenOverwriteDontCareLoads;
          }
          if ((effHints.dsDiscardMask & 2u) != 0u) ++result.discardedDepthStores;
          if ((effHints.dsDiscardMask & 4u) != 0u) ++result.discardedStencilStores;
          if (pending) ++result.pendingClearsFlushed;
          state_.pendingClear.reset();
          state_.onRenderPassOpened(state_.renderTargets, passDs, writes, stencilAttached,
                                    ops.preservesMetal4TablesOnPassOpen(), depthAttached,
                                    drawSrgbWrite);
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
      auto facts =
          ops.resolveAttachmentClearFacts(state_.renderTargets, state_.depthStencil, clear.flags,
                                          state_.viewport, state_.scissorRect, scissorEnabled);
      facts.rectCount = clear.rectCount;
      facts.activePassOpen = false;
      const bool wasOpen = state_.passOpen;
      std::uint8_t discardAspects =
          (tbdr && wasOpen)
              ? computePassCloseDiscardAspects(state_.openDs.value, state_.depthStencil.value,
                                               facts, clear.rectCount)
              : 0u;
      std::uint8_t colorDiscardMask = 0u;
      if (tbdr && wasOpen && (clear.flags & 1u) != 0u && clear.rectCount == 0u &&
          facts.viewportCoversAttachment &&
          (!facts.scissorEnabled || facts.scissorCoversAttachment) &&
          facts.preservesUnclearedAspects && (facts.backingPresentAspects & 1u) != 0u) {
        for (std::size_t rtIdx = 0u; rtIdx < state_.openRts.size(); ++rtIdx) {
          if (state_.openRts[rtIdx] && state_.openRts[rtIdx] == state_.renderTargets[rtIdx]) {
            colorDiscardMask |= static_cast<std::uint8_t>(1u << rtIdx);
          }
        }
      }
      if (deferredPassFromPrevChunk && passDag_.valid()) {
        if (const PassDagHints* preHints = passDag_.getPreexistingPassHints();
            preHints && preHints->valid) {
          discardAspects |= preHints->dsDiscardMask;
          colorDiscardMask |= preHints->colorDiscardMask;
        }
      }
      deferredPassFromPrevChunk = false;
      close(Split::ClearBarrier, discardAspects, colorDiscardMask);
      if (wasOpen && !split(more, true)) return false;
      if (canCoalescePendingClear(facts)) {
        if (!state_.pendingClear.canCoalesce(facts, state_.renderTargets, state_.depthStencil))
          if (!flushClear()) return false;
        if (!state_.pendingClear.coalesce(facts, clear, state_.renderTargets, state_.depthStencil))
          return false;
        ++result.pendingClearsFused;
      } else {
        if (!flushClear() ||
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
        close(Split::Query);
        if (!flushClear()) return false;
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
      if (deferredPassFromPrevChunk && passDag_.valid()) {
        if (const PassDagHints* preHints = passDag_.getPreexistingPassHints();
            preHints && preHints->valid) {
          closeDsDiscard |= preHints->dsDiscardMask;
          closeColorDiscard |= preHints->colorDiscardMask;
        }
      }
      deferredPassFromPrevChunk = false;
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
      close(reason, closeDsDiscard, closeColorDiscard);
      if (!flushClear()) return false;
      if (!split(more, boundary)) return false;
      bool ok = false;
      switch (kind) {
        case DirectWireOpcodeClass::SurfaceOp:
          ok = ops.emitSurfaceOp(record.type, payload, chunk.handles);
          break;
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
  };

  auto hasUploadInRange = [&](std::uint32_t beginRec, std::uint32_t endRec) noexcept -> bool {
    if (chunk.inStreamUploads.empty() || beginRec >= endRec) return false;
    auto it = std::lower_bound(chunk.inStreamUploads.begin(), chunk.inStreamUploads.end(), beginRec,
                               [](const DirectInStreamUpload& u, std::uint32_t target) noexcept {
                                 return u.recordIndex < target;
                               });
    return it != chunk.inStreamUploads.end() && it->recordIndex < endRec;
  };
  const bool scanIslands = tbdr && passDag_.valid() && !chunk.hasReadback &&
                           options.midChunkPolicy != MidChunkCommitPolicy::PerNRecords;
  const bool diagFusion = countersEnabled && tbdr && ops.supportsSubpassFusion();
  if (diagFusion && passDag_.valid()) {
    using Reason = SubpassFusionDiagReason;
    const auto evs = passDag_.events();
    // One publication per nonempty bucket, regardless of the number of draws.
    std::array<std::uint32_t, static_cast<std::size_t>(Reason::PairReady) + 1u> counts{};
    for (std::size_t i = 1u; i < evs.size(); ++i) {
      const auto& a = evs[i - 1u];
      const auto& b = evs[i];
      if (a.isLookahead || b.isLookahead) break;
      if (a.kind != ChunkPassDag::EventKind::Pass || b.kind != ChunkPassDag::EventKind::Pass ||
          !subpassFeedsTexture(a, b))
        continue;
      ++counts[static_cast<std::size_t>(Reason::AdjacentPairs)];
      const bool upload = a.firstSegmentRecordIndex != ChunkPassDag::kInvalidIndex &&
                          b.firstSegmentRecordIndex != ChunkPassDag::kInvalidIndex &&
                          hasUploadInRange(a.firstSegmentRecordIndex, b.endSegmentRecordIndex);
      // Preserve the historical overlapping upload count for older reports.
      if (upload) ++counts[static_cast<std::size_t>(Reason::ChunkSkipInStreamUpload)];
      const auto gate = subpassPairGate(a, b, header.recordCount, scanIslands, upload);
      ++counts[static_cast<std::size_t>(gate)];
    }
    for (std::size_t i = 0u; i < counts.size(); ++i)
      if (counts[i]) ops.noteSubpassFusionDiag(static_cast<Reason>(i), counts[i]);
  }

  auto extractUpSpans = [](const D9CCommandChunkWireDrawHeader& dr, std::span<const std::byte> pay,
                           std::span<const std::byte>& outVertex,
                           std::span<const std::byte>& outIndex) {
    outVertex = {};
    outIndex = {};
    for (unsigned sec = 0u; sec < dr.sectionCount; ++sec) {
      const auto desc = load<D9CCommandChunkWireSectionDesc>(
          pay.data() + dr.sectionTableOffset + sec * sizeof(D9CCommandChunkWireSectionDesc));
      if (desc.kind == D9C_COMMAND_CHUNK_SECTION_UP_VERTEX_DATA) {
        outVertex = pay.subspan(desc.payloadOffset, desc.byteSize);
      } else if (desc.kind == D9C_COMMAND_CHUNK_SECTION_UP_INDEX_DATA) {
        outIndex = pay.subspan(desc.payloadOffset, desc.byteSize);
      }
    }
  };

  // Unified Pass-Only Island Scanner: scans ALL contiguous self-contained,
  // upload-free pass islands `[islandBegin, islandEnd)` across the entire chunk
  // (including after a preexisting deferred pass from the prior chunk, or after
  // mid-chunk UploadCommit / Clear / SurfaceOp / Query events), applying
  // shadow-pass hoisting and Metal 4 TBDR Subpass Fusion per island with
  // zero-overhead linear replay everywhere else.
  std::uint32_t recCursor = 0u;
  bool usedAnyIslandReplay = false;
  if (scanIslands) {
    const auto allEvents = passDag_.events();
    std::uint32_t chunkEvCount = 0u;
    while (chunkEvCount < allEvents.size() && !allEvents[chunkEvCount].isLookahead) {
      ++chunkEvCount;
    }
    const bool canFuse = ops.supportsSubpassFusion();

    auto isSelfContainedPass = [&](const ChunkPassDag::DagEvent& ev) noexcept -> bool {
      // Shared UP snapshots must retire in producer order. Never speculate
      // across such a pass or submit a later slice ahead of an earlier use.
      return ev.kind == ChunkPassDag::EventKind::Pass && !ev.hitQuery && !ev.splitByPerN &&
             !ev.hasSharedUp && boundedSubpassSegment(ev, header.recordCount) &&
             !hasUploadInRange(ev.firstSegmentRecordIndex, ev.endSegmentRecordIndex);
    };

    std::uint32_t evCursor = 0u;
    while (evCursor < chunkEvCount) {
      if (!isSelfContainedPass(allEvents[evCursor]) ||
          allEvents[evCursor].firstSegmentRecordIndex < recCursor) {
        ++evCursor;
        continue;
      }
      const std::uint32_t islandBegin = evCursor;
      const std::uint32_t islandStartRec = allEvents[islandBegin].firstSegmentRecordIndex;
      std::uint32_t expectedRec = islandStartRec;
      while (evCursor < chunkEvCount && isSelfContainedPass(allEvents[evCursor]) &&
             allEvents[evCursor].firstSegmentRecordIndex == expectedRec) {
        expectedRec = allEvents[evCursor].endSegmentRecordIndex;
        ++evCursor;
      }
      const std::uint32_t islandLen = evCursor - islandBegin;
      const std::uint32_t islandEndRec = expectedRec;
      if (islandLen < 2u) continue;

      const auto islandEvents = allEvents.subspan(islandBegin, islandLen);
      const PassReorderPlan rawHoistPlan = planShadowPassHoist(islandEvents);
      const bool useHoist =
          rawHoistPlan.hoistedPassCount > 0u && verifyPassReorderSafety(islandEvents, rawHoistPlan);
      PassReorderPlan activeOrder{};
      activeOrder.count = islandLen;
      if (useHoist) {
        activeOrder = rawHoistPlan;
      } else {
        for (std::uint32_t k = 0u; k < islandLen; ++k) {
          activeOrder.order[k] = static_cast<std::uint16_t>(k);
        }
      }

      bool hasFusionCandidate = false;
      if (canFuse) {
        for (std::uint32_t pos = 0u; pos + 1u < islandLen && !hasFusionCandidate; ++pos) {
          const auto& prodEv = islandEvents[activeOrder.order[pos]];
          const auto& consEv = islandEvents[activeOrder.order[pos + 1u]];
          hasFusionCandidate = subpassFeedsTexture(prodEv, consEv);
        }
      }
      if (!useHoist && !hasFusionCandidate) continue;

      // Replay all preceding records `[recCursor, islandStartRec)` linearly so
      // `state_` reflects the exact logical state at `islandStartRec`.
      for (std::uint32_t r = recCursor; r < islandStartRec; ++r) {
        const bool more = (r + 1u < header.recordCount);
        if (!encodeSingleRecord(r, more, /*anyOrderHints=*/usedAnyIslandReplay)) {
          return fail();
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

      if (!dryRunScratchState_) {
        dryRunScratchState_ = std::make_unique<DirectEncodeState>();
      }
      auto& scratch = *dryRunScratchState_;
      scratch.bindToCurrentThread();
      scratch.copyLogicalStateFrom(state_);
      if (passEntryStatePool_.size() < islandLen) {
        passEntryStatePool_.reserve(islandLen);
        while (passEntryStatePool_.size() < islandLen) {
          passEntryStatePool_.push_back(std::make_unique<DirectEncodeState>());
        }
      }

      struct SegmentClearInfo {
        std::optional<PendingClearState> clear{};
        std::uint32_t clearRecordIndex = 0xffffffffu;
        bool complexClear = false;
        bool hasSrgbWrite = false;
      };
      std::array<SegmentClearInfo, ChunkPassDag::kMaxEvents> segInfo{};

      bool dryRunOk = true;
      for (std::uint32_t e = 0u; e < islandLen && dryRunOk; ++e) {
        auto& snap = *passEntryStatePool_[e];
        snap.bindToCurrentThread();
        snap.copyLogicalStateFrom(scratch);
        const auto& ev = islandEvents[e];
        bool sawDrawInSeg = false;
        for (std::uint32_t r = ev.firstSegmentRecordIndex; r < ev.endSegmentRecordIndex; ++r) {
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
          } else if (rKind == DirectWireOpcodeClass::ApplyState ||
                     rKind == DirectWireOpcodeClass::Draw) {
            if (!scratch.applyValidatedSparseSections(
                    pay, std::span<const DirectWireHandleRef>(chunk.handles))) {
              dryRunOk = false;
              break;
            }
            if (rKind == DirectWireOpcodeClass::Draw) {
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
            if (!sawDrawInSeg && !segInfo[e].clear.has_value() && cl.rectCount == 0u &&
                canCoalescePendingClear(facts)) {
              PendingClearState pc{};
              if (pc.coalesce(facts, cl, scratch.renderTargets, scratch.depthStencil)) {
                segInfo[e].clear = pc;
                segInfo[e].clearRecordIndex = r;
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
      if (!dryRunOk) {
        if (diagFusion) ops.noteSubpassFusionDiag(SubpassFusionDiagReason::DryRunFailedIslands);
        continue;
      }
      if (diagFusion)
        ops.noteSubpassFusionDiag(SubpassFusionDiagReason::DryRunRecords,
                                  islandEndRec - islandStartRec);

      // Close any preceding open pass (including a deferred pass from the prior chunk)
      // before entering structured replay of this self-contained pass island.
      if (state_.passOpen) {
        std::uint8_t closeDsDiscard = 0u;
        std::uint8_t closeColorDiscard = 0u;
        if (deferredPassFromPrevChunk) {
          if (const PassDagHints* preHints = passDag_.getPreexistingPassHints();
              preHints && preHints->valid) {
            closeDsDiscard = preHints->dsDiscardMask;
            closeColorDiscard = preHints->colorDiscardMask;
          }
        }
        deferredPassFromPrevChunk = false;
        close(Split::Island, closeDsDiscard, closeColorDiscard);
        if (!split(true, true)) return fail();
      }
      deferredPassFromPrevChunk = false;

      if (!inspectScratchState_) {
        inspectScratchState_ = std::make_unique<DirectEncodeState>();
        inspectScratchState_->bindToCurrentThread();
      }
      DirectEncodeState& inspectState = *inspectScratchState_;

      std::uint32_t pos = 0u;
      while (pos < islandLen) {
        // Try greedy Metal 4 TBDR Subpass Fusion starting at `pos`.
        bool fusedThisPos = false;
        if (canFuse && pos + 1u < islandLen) {
          const std::uint16_t orig0 = activeOrder.order[pos];
          const auto& ev0 = islandEvents[orig0];
          const auto& evNext = islandEvents[activeOrder.order[pos + 1u]];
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
              core::Handle chainDs = core::Handle{ev0.dsHandle};

              const std::uint8_t maxLen = static_cast<std::uint8_t>(
                  std::min<std::uint32_t>(kMaxFusedSubpasses, islandLen - pos));
              for (std::uint8_t len = 2u; len <= maxLen; ++len) {
                const std::uint8_t sp = static_cast<std::uint8_t>(len - 1u);
                const std::uint16_t candOrig = activeOrder.order[pos + sp];
                const auto& candEv = islandEvents[candOrig];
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
                for (std::uint32_t r = candEv.firstSegmentRecordIndex;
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
                      std::span<const std::byte> upV, upI;
                      if (rec.type == D9C_COMMAND_RECORD_DRAW_PRIMITIVE_UP ||
                          rec.type == D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE_UP) {
                        extractUpSpans(dr, pay, upV, upI);
                      }
                      const auto chk = ops.inspectSubpassDrawFusion(
                          inspectState, rec.type, dr,
                          std::span<const DirectWireHandleRef>(chunk.handles),
                          std::span<const DirectWireBufferSnapshot>(chunk.bufferSnapshots), upV,
                          upI,
                          std::span<const std::uint64_t>(earlierWrittenOwning.data(),
                                                         earlierWrittenCount),
                          refW, refH);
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
                    if (r != segInfo[candOrig].clearRecordIndex) {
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
                req.stageCount = len;

                // Compute exact post-chain color liveness from ChunkPassDag using the
                // GLOBAL event index `islandBegin + candOrig`. Fail conservatively live
                // if any hoisted event after the chain had an earlier original index.
                bool hasInvertedTail = false;
                for (std::uint32_t tp = pos + len; tp < islandLen; ++tp) {
                  if (activeOrder.order[tp] < candOrig) {
                    hasInvertedTail = true;
                    break;
                  }
                }
                const std::uint32_t globalCandEventIdx = islandBegin + candOrig;
                for (std::uint8_t stIdx = 0u; stIdx < len; ++stIdx) {
                  for (std::uint8_t s = 0u; s < 4u; ++s) {
                    if (req.stages[stIdx].pass.rtHandles[s] == 0u) continue;
                    const std::uint64_t own = req.stages[stIdx].rts[s].owningTex;
                    const bool live =
                        hasInvertedTail || passDag_.isColorLiveAfterEvent(globalCandEventIdx, own);
                    req.stages[stIdx].rts[s].liveAfterConsumer = live;
                  }
                }

                const MultiSubpassFusionPlan candPlan = planMultiSubpassTbdrFusion(req);
                if (candPlan.eligible && verifyMultiSubpassFusionPlan(req, candPlan)) {
                  bestPlan = candPlan;
                  bestLen = len;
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
                close(Split::Island);
                if (!split(true, true)) return fail();
              }
              // Merge DAG hints across fused subpasses for DS and external sampled reads.
              PassDagHints mergedHints{};
              mergedHints.valid = true;
              mergedHints.passUsesDepth = false;
              mergedHints.passUsesStencil = false;
              mergedHints.passWritesDepth = false;
              mergedHints.passWritesStencil = false;
              core::Handle sharedDs{};
              for (std::uint8_t sp = 0u; sp < bestLen; ++sp) {
                const auto& ev = islandEvents[activeOrder.order[pos + sp]];
                if (ev.dsHandle != 0u) {
                  sharedDs = core::Handle{ev.dsHandle};
                  mergedHints.passUsesDepth = mergedHints.passUsesDepth || ev.usesDepth;
                  mergedHints.passUsesStencil = mergedHints.passUsesStencil || ev.usesStencil;
                  mergedHints.passWritesDepth = mergedHints.passWritesDepth || ev.writesDepth;
                  mergedHints.passWritesStencil = mergedHints.passWritesStencil || ev.writesStencil;
                  mergedHints.dsDiscardMask = ev.hints.dsDiscardMask;
                }
                mergedHints.readsAllTextures = mergedHints.readsAllTextures || ev.readsAllTextures;
                mergedHints.hasVertexSampledTex =
                    mergedHints.hasVertexSampledTex || ev.hasVertexSampledTex;
                for (std::uint8_t k = 0u; k < ev.sampledTexCount && k < ev.sampledTexIds.size();
                     ++k) {
                  const std::uint64_t tid = ev.sampledTexIds[k];
                  bool seen = false;
                  for (std::uint8_t m = 0u; m < mergedHints.sampledTexCount; ++m) {
                    if (mergedHints.sampledTexIds[m] == tid) {
                      seen = true;
                      break;
                    }
                  }
                  if (!seen && mergedHints.sampledTexCount < mergedHints.sampledTexIds.size()) {
                    mergedHints.sampledTexIds[mergedHints.sampledTexCount++] = tid;
                  }
                }
              }

              // Compute proven fullscreen opaque overwrite masks per fused subpass so
              // physical attachments whose first writer overwrites 100% of pixels get
              // MTLLoadActionDontCare and feed CrossFrameTransientLedger::noteFullClear
              // instead of poisoning everReadBeforeClear via MTLLoadActionLoad.
              std::array<std::uint8_t, kMaxFusedSubpasses> stageOverwriteMasks{};
              for (std::uint8_t sp = 0u; sp < bestLen; ++sp) {
                const std::uint16_t origIdx = activeOrder.order[pos + sp];
                const auto& ev = islandEvents[origIdx];
                if (!passEntryStatePool_[origIdx]) continue;
                inspectState.copyLogicalStateFrom(*passEntryStatePool_[origIdx]);
                for (std::uint32_t r = ev.firstSegmentRecordIndex; r < ev.endSegmentRecordIndex;
                     ++r) {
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
                  if (rKind == DirectWireOpcodeClass::ApplyState ||
                      rKind == DirectWireOpcodeClass::Draw) {
                    const auto dr = load<D9CCommandChunkWireDrawHeader>(pay.data());
                    if (!inspectState.applyValidatedSparseSections(
                            pay, std::span<const DirectWireHandleRef>(chunk.handles)))
                      break;
                    if (rKind == DirectWireOpcodeClass::Draw) {
                      std::span<const std::byte> upV, upI;
                      if (rec.type == D9C_COMMAND_RECORD_DRAW_PRIMITIVE_UP ||
                          rec.type == D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE_UP) {
                        extractUpSpans(dr, pay, upV, upI);
                      }
                      stageOverwriteMasks[sp] = ops.computeFullscreenOpaqueOverwriteMask(
                          inspectState, rec.type, dr, chunk.bufferSnapshots, upV, upI,
                          bestClears[sp].has_value() ? &*bestClears[sp] : nullptr);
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
              if (ops.openFusedSubpassRenderPass(bestPlan, bestClears, sharedDs, mergedHints,
                                                 writes, stencilAttached, &depthAttached)) {
                result.fullscreenOverwriteDontCareLoads +=
                    static_cast<std::uint32_t>(std::popcount(physOverwriteMask));
                std::array<core::Handle, 4> sub0Rts{};
                for (std::uint8_t s = 0u; s < 4u; ++s) {
                  sub0Rts[s] = core::Handle{ev0.rtHandles[s]};
                }
                state_.onRenderPassOpened(sub0Rts, sharedDs, writes, stencilAttached,
                                          ops.preservesMetal4TablesOnPassOpen(), depthAttached);
                ++result.openedPasses;
                const std::uint32_t elidedCount =
                    static_cast<std::uint32_t>(std::popcount(bestPlan.elidedStorePhysicalMask));
                result.elidedSubpassStores += elidedCount;
                result.discardedColorStores += elidedCount;
                if (sharedDs && (mergedHints.dsDiscardMask & 2u) != 0u) {
                  ++result.discardedDepthStores;
                }
                if (sharedDs && (mergedHints.dsDiscardMask & 4u) != 0u) {
                  ++result.discardedStencilStores;
                }

                for (std::uint8_t sp = 0u; sp < bestLen; ++sp) {
                  const std::uint16_t origIdx = activeOrder.order[pos + sp];
                  const auto& ev = islandEvents[origIdx];
                  state_.copyLogicalStateFrom(*passEntryStatePool_[origIdx]);
                  state_.pendingClear.reset();
                  if (sp > 0u) {
                    std::array<core::Handle, 4> logicalRts{};
                    for (std::uint8_t s = 0u; s < 4u; ++s) {
                      logicalRts[s] = core::Handle{ev.rtHandles[s]};
                    }
                    if (!ops.advanceFusedSubpass(sp, bestPlan, logicalRts, bestSamplers[sp])) {
                      return fail();
                    }
                    state_.openRts = logicalRts;
                  }
                  for (std::uint32_t r = ev.firstSegmentRecordIndex; r < ev.endSegmentRecordIndex;
                       ++r) {
                    i = r;
                    const auto rec = load<D9CCommandChunkWireRecordHeader>(
                        chunk.slab.data() + header.recordTableOffset +
                        r * sizeof(D9CCommandChunkWireRecordHeader));
                    const std::span<const std::byte> pay(
                        chunk.slab.data() + header.payloadArenaOffset + rec.payloadOffset,
                        rec.payloadSize);
                    const auto rKind = classifyDirectWireOpcode(rec.type);
                    if (rKind == DirectWireOpcodeClass::ConstantUpload) {
                      if (!state_.applyConstantRecord(rec.type, pay)) return fail();
                    } else if (rKind == DirectWireOpcodeClass::Clear) {
                      if (r != segInfo[origIdx].clearRecordIndex) return fail();
                      ++result.pendingClearsFused;
                    } else if (rKind == DirectWireOpcodeClass::ApplyState ||
                               rKind == DirectWireOpcodeClass::Draw) {
                      const auto dr = load<D9CCommandChunkWireDrawHeader>(pay.data());
                      const auto oldVs = state_.vertexShader, oldPs = state_.pixelShader;
                      const auto oldDecl = state_.vertexDeclaration;
                      const auto oldFvf = state_.fvf;
                      if (!state_.applyValidatedSparseSections(
                              pay, std::span<const DirectWireHandleRef>(chunk.handles))) {
                        return fail();
                      }
                      if (oldDecl != state_.vertexDeclaration || oldFvf != state_.fvf) {
                        state_.stateDirty = state_.stateDirty | DirectDirtyMask::Streams;
                        state_.dirtyStreamMask = 0xffff;
                      }
                      if (oldVs != state_.vertexShader && !state_.vertexShader)
                        state_.stateDirty = state_.stateDirty | DirectDirtyMask::FfpVs;
                      if (oldPs != state_.pixelShader && !state_.pixelShader)
                        state_.stateDirty = state_.stateDirty | DirectDirtyMask::FfpPs;
                      if (rKind == DirectWireOpcodeClass::Draw) {
                        std::span<const std::byte> vertex, index;
                        if (rec.type == D9C_COMMAND_RECORD_DRAW_PRIMITIVE_UP ||
                            rec.type == D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE_UP) {
                          extractUpSpans(dr, pay, vertex, index);
                        }
                        if (!ops.flushDirtyBindingsAndDraw(state_, rec.type, dr, chunk.handles,
                                                           chunk.bufferSnapshots,
                                                           {vertex, index})) {
                          return fail();
                        }
                        ++result.encodedDraws;
                        ++recordsInWindow;
                        if (rec.type == D9C_COMMAND_RECORD_DRAW_PRIMITIVE_UP ||
                            rec.type == D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE_UP) {
                          state_.encoderDirty = state_.encoderDirty | DirectDirtyMask::Streams;
                          state_.dirtyStreamMask |= 1;
                          if (rec.type == D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE_UP) {
                            state_.encoderDirty =
                                state_.encoderDirty | DirectDirtyMask::IndexBuffer;
                          }
                        }
                      }
                    } else {
                      return fail();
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
                const bool moreAfterChain =
                    (pos + bestLen < islandLen) || (islandEndRec < header.recordCount);
                if (!split(moreAfterChain, true)) return fail();
                pos += bestLen;
                fusedThisPos = true;
              }
            }
          }
          if (diagFusion && pairFeedsRt) {
            // Each visited leading edge has exactly one outcome. An accepted
            // chain may include other edges that are never visited as leaders.
            ops.noteSubpassFusionDiag(SubpassFusionDiagReason::AttemptedPairs);
            if (fusedThisPos) {
              ops.noteSubpassFusionDiag(SubpassFusionDiagReason::AcceptedPairs);
            } else {
              ops.noteSubpassFusionDiag(pairRejectReason == SubpassFusionDiagReason::None
                                            ? SubpassFusionDiagReason::RejectPlannerOther
                                            : pairRejectReason);
            }
          }
        }

        if (fusedThisPos) continue;

        const std::uint16_t origIdx = activeOrder.order[pos];
        state_.copyLogicalStateFrom(*passEntryStatePool_[origIdx]);
        state_.pendingClear.reset();
        const auto& ev = islandEvents[origIdx];
        for (std::uint32_t r = ev.firstSegmentRecordIndex; r < ev.endSegmentRecordIndex; ++r) {
          const bool more = (pos + 1u < islandLen) || (r + 1u < ev.endSegmentRecordIndex) ||
                            (islandEndRec < header.recordCount);
          if (!encodeSingleRecord(r, more, /*anyOrderHints=*/true)) {
            return fail();
          }
        }
        ++pos;
      }

      if (islandEndRec < header.recordCount && state_.passOpen) {
        close(Split::Island);
        if (!split(true, true)) return fail();
      }
      state_.copyLogicalStateFrom(scratch);
      state_.pendingClear.reset();
      if (useHoist) {
        result.hoistedShadowPasses += activeOrder.hoistedPassCount;
        result.coalescedSplitPasses += activeOrder.coalescedSplitCount;
      }
      recCursor = islandEndRec;
      usedAnyIslandReplay = true;
    }
  }

  for (std::uint32_t recIdx = recCursor; recIdx < header.recordCount; ++recIdx) {
    const bool more = recIdx + 1u < header.recordCount;
    if (!encodeSingleRecord(recIdx, more, /*anyOrderHints=*/usedAnyIslandReplay)) {
      return fail();
    }
  }
  if (!options.deferEndOfChunkClose || chunk.hasPresent || chunk.hasReadback) {
    close(Split::Final);
    if (!flushClear()) return fail();
  }
  if (!ops.commitSubCommandBuffer(true, chunk.chunkSeqId, chunk.hasPresent, chunk.presentOrdinal))
    return fail();
  ++result.committedSubCbs;
  result.succeeded = true;
  return result;
}

void DirectMetalEncoder::noteExternalRenderPassClosed() noexcept {
  state_.onRenderPassClosed();
  state_.encoderDirty = kAllEncoderDirtyBits;
}

bool DirectMetalEncoder::finishDeferredPass(DirectMetalBackendOps& ops, bool* outOpenedPass) {
  if (outOpenedPass) *outOpenedPass = false;
  if (state_.passOpen) {
    ops.closeRenderPass();
    noteExternalRenderPassClosed();
  }
  if (state_.pendingClear.aspects) {
    ActivePassWriteTextures writes;
    const core::Handle flushDs = (state_.pendingClear.aspects & (2u | 4u)) == 0u
                                     ? core::Handle{}
                                     : state_.pendingClear.depthStencil;
    if (!ops.openRenderPass(state_.pendingClear.renderTargets, flushDs, &state_.pendingClear,
                            writes))
      return false;
    if (outOpenedPass) *outOpenedPass = true;
    ops.closeRenderPassWithDiscard(0u, 0u, perf::EncoderSplitReason::ClearBarrier);
    state_.pendingClear.reset();
    state_.encoderDirty = kAllEncoderDirtyBits;
  }
  return true;
}

}  // namespace dxmt9::direct_wire
