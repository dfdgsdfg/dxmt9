#include "dxmt9_direct_metal_encoder.hpp"
#include "dxmt9_pass_store_elision.hpp"
#include "dxmt9_tbdr_subpass_fusion.hpp"
#include "dxmt9/copy_materialization_ledger.hpp"

#include <bit>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <source_location>
#include <vector>
#include "../../util/config/config.hpp"
#include "../../util/log/log.hpp"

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
  const bool signpostsEnabled = options.signpostsEnabled;
  (void)countersEnabled;
  (void)signpostsEnabled;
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
  auto close = [&](std::uint8_t discardAspects = 0u, std::uint8_t colorDiscardMask = 0u) {
    if (state_.passOpen) {
      if (discardAspects != 0u || colorDiscardMask != 0u) {
        ops.closeRenderPassWithDiscard(discardAspects, colorDiscardMask);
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
      } else {
        ops.closeRenderPass();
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
    close();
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
    ops.closeRenderPass();
    pending.reset();
    state_.encoderDirty = state_.encoderDirty | encoderDirtyAfterMetal4PassClose();
    return true;
  };
  auto split = [&](bool more, bool passBoundary) {
    const bool perPass = options.midChunkPolicy == MidChunkCommitPolicy::PerRenderPass &&
                         passBoundary && result.committedSubCbs < options.midChunkCap;
    const bool perN = options.midChunkPolicy == MidChunkCommitPolicy::PerNRecords &&
                      options.midChunkCap && recordsInWindow >= options.midChunkCap;
    if (!more || (!perPass && !perN)) return true;
    close();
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
  const auto header = load<D9CCommandChunkWireHeader>(chunk.slab.data());
  passDag_.reset();
  if (chunkPassDagEnabled()) {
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
      if (upload.totalBytes != 0u) {
        if (auto* ledger = dxmt9::core::activeCopyMaterializationLedger(
                dxmt9::core::CopyMaterializationOwner::Unix)) {
          dxmt9::core::CopyMaterializationEvent uploadEvent(
              ledger, dxmt9::core::CopyMaterializationClass::GpuUploadCopy,
              static_cast<std::size_t>(upload.totalBytes));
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
        close(closeDsDiscard, closeColorDiscard);
        if (!flushClear()) return false;
        if (!ops.encodeUmaTextureUploads(upload)) return false;
      }
      if (!upload.deferConsumerAdvanceToGpu && upload.advanceConsumerOffset < upload.ringCapacity &&
          upload.ringHeader) {
        __atomic_store_n(&upload.ringHeader->consumerOffset, upload.advanceConsumerOffset,
                         __ATOMIC_RELEASE);
      }
    } else if (kind == DirectWireOpcodeClass::ApplyState || kind == DirectWireOpcodeClass::Draw) {
      const auto draw = load<D9CCommandChunkWireDrawHeader>(payload.data());
      const auto oldVs = state_.vertexShader, oldPs = state_.pixelShader;
      const auto oldDecl = state_.vertexDeclaration;
      const auto oldFvf = state_.fvf;
      if (!state_.applyValidatedSparseSections(
              payload, std::span<const DirectWireHandleRef>(chunk.handles),
              (draw.flags & D9C_COMMAND_CHUNK_DRAW_FLAG_FULL_SNAPSHOT) != 0))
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
        const bool changed =
            state_.passOpen && (state_.openRts != state_.renderTargets || dsIncompatible);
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
          close(deferredDsDiscard, deferredColorDiscard);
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
        if (!state_.passOpen) {
          ActivePassWriteTextures writes;
          auto* pending = state_.pendingClear.aspects ? &state_.pendingClear : nullptr;
          core::Handle passDs = state_.depthStencil;
          const bool pendingNeedsDs = pending && ((pending->aspects & (2u | 4u)) != 0u);
          if (passDs && !needDs && !pendingNeedsDs) {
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
          } else if (passDs) {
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
          }
          if ((effHints.dsDiscardMask & 2u) != 0u) ++result.discardedDepthStores;
          if ((effHints.dsDiscardMask & 4u) != 0u) ++result.discardedStencilStores;
          if (pending) ++result.pendingClearsFlushed;
          state_.pendingClear.reset();
          state_.onRenderPassOpened(state_.renderTargets, passDs, writes, stencilAttached,
                                    ops.preservesMetal4TablesOnPassOpen(), depthAttached);
          ++result.openedPasses;
        }
        std::span<const std::byte> vertex, index;
        if (record.type == D9C_COMMAND_RECORD_DRAW_PRIMITIVE_UP ||
            record.type == D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE_UP) {
          for (unsigned section = 0; section < draw.sectionCount; ++section) {
            const auto desc = load<D9CCommandChunkWireSectionDesc>(
                payload.data() + draw.sectionTableOffset +
                section * sizeof(D9CCommandChunkWireSectionDesc));
            if (desc.kind == D9C_COMMAND_CHUNK_SECTION_UP_VERTEX_DATA)
              vertex = payload.subspan(desc.payloadOffset, desc.byteSize);
            else if (desc.kind == D9C_COMMAND_CHUNK_SECTION_UP_INDEX_DATA)
              index = payload.subspan(desc.payloadOffset, desc.byteSize);
          }
        }
        if (!ops.flushDirtyBindingsAndDraw(state_, record.type, draw, chunk.handles,
                                           chunk.bufferSnapshots, vertex, index))
          return false;
        ++result.encodedDraws;
        ++recordsInWindow;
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
          wasOpen ? computePassCloseDiscardAspects(state_.openDs.value, state_.depthStencil.value,
                                                   facts, clear.rectCount)
                  : 0u;
      std::uint8_t colorDiscardMask = 0u;
      if (wasOpen && (clear.flags & 1u) != 0u && clear.rectCount == 0u &&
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
      close(discardAspects, colorDiscardMask);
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
        close();
        if (!flushClear()) return false;
        if (!split(more, boundary)) return false;
        if (!ops.emitQueryIssue(payload, chunk.handles, chunk.chunkSeqId)) return false;
      }
    } else {
      const bool boundary = state_.passOpen || state_.pendingClear.aspects;
      std::uint8_t closeDsDiscard = 0u;
      std::uint8_t closeColorDiscard = 0u;
      if (state_.passOpen) {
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
      close(closeDsDiscard, closeColorDiscard);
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

  bool executedHoisted = false;
  if (passDag_.valid() && !state_.passOpen && state_.pendingClear.aspects == 0u &&
      chunk.inStreamUploads.empty() && !chunk.hasPresent && !chunk.hasReadback &&
      options.midChunkPolicy != MidChunkCommitPolicy::PerNRecords) {
    const auto allEvents = passDag_.events();
    std::uint32_t chunkEvCount = 0u;
    while (chunkEvCount < allEvents.size() && !allEvents[chunkEvCount].isLookahead) {
      ++chunkEvCount;
    }
    bool segmentsPartitionChunk = (chunkEvCount >= 2u);
    std::uint32_t expectedStart = 0u;
    for (std::uint32_t e = 0u; e < chunkEvCount && segmentsPartitionChunk; ++e) {
      const auto& ev = allEvents[e];
      if (ev.kind != ChunkPassDag::EventKind::Pass || ev.hitQuery || ev.splitByPerN ||
          ev.firstSegmentRecordIndex != expectedStart ||
          ev.endSegmentRecordIndex <= ev.firstSegmentRecordIndex ||
          ev.endSegmentRecordIndex > header.recordCount) {
        segmentsPartitionChunk = false;
        break;
      }
      expectedStart = ev.endSegmentRecordIndex;
    }
    if (segmentsPartitionChunk && expectedStart == header.recordCount) {
      const auto chunkEvents = allEvents.subspan(0u, chunkEvCount);
      const PassReorderPlan hoistPlan = planShadowPassHoist(chunkEvents);
      if (hoistPlan.hoistedPassCount > 0u && verifyPassReorderSafety(chunkEvents, hoistPlan)) {
        std::vector<std::unique_ptr<DirectEncodeState>> entryStates;
        entryStates.reserve(chunkEvCount);
        DirectEncodeState scratch;
        scratch.bindToCurrentThread();
        scratch.copyLogicalStateFrom(state_);
        bool dryRunOk = true;
        for (std::uint32_t e = 0u; e < chunkEvCount && dryRunOk; ++e) {
          auto snap = std::make_unique<DirectEncodeState>();
          snap->bindToCurrentThread();
          snap->copyLogicalStateFrom(scratch);
          entryStates.push_back(std::move(snap));
          const auto& ev = chunkEvents[e];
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
              const auto dr = load<D9CCommandChunkWireDrawHeader>(pay.data());
              if (!scratch.applyValidatedSparseSections(
                      pay, std::span<const DirectWireHandleRef>(chunk.handles),
                      (dr.flags & D9C_COMMAND_CHUNK_DRAW_FLAG_FULL_SNAPSHOT) != 0)) {
                dryRunOk = false;
                break;
              }
              if (rKind == DirectWireOpcodeClass::Draw) {
                scratch.pendingClear.reset();
              }
            } else if (rKind == DirectWireOpcodeClass::Clear) {
              // Coalesced clear inside this pass segment is replayed cleanly from
              // the segment's own Clear record; no cross-segment state carry.
            } else {
              dryRunOk = false;
              break;
            }
          }
        }
        if (dryRunOk) {
          for (std::uint32_t pos = 0u; pos < chunkEvCount; ++pos) {
            const std::uint16_t origIdx = hoistPlan.order[pos];
            state_.copyLogicalStateFrom(*entryStates[origIdx]);
            state_.pendingClear.reset();
            const auto& ev = chunkEvents[origIdx];
            for (std::uint32_t r = ev.firstSegmentRecordIndex; r < ev.endSegmentRecordIndex; ++r) {
              const bool more = (pos + 1u < chunkEvCount) || (r + 1u < ev.endSegmentRecordIndex);
              if (!encodeSingleRecord(r, more, /*anyOrderHints=*/true)) {
                return fail();
              }
            }
          }
          state_.copyLogicalStateFrom(scratch);
          state_.pendingClear.reset();
          result.hoistedShadowPasses += hoistPlan.hoistedPassCount;
          result.coalescedSplitPasses += hoistPlan.coalescedSplitCount;
          executedHoisted = true;
        }
      }
    }
  }

  if (!executedHoisted) {
    for (std::uint32_t recIdx = 0u; recIdx < header.recordCount; ++recIdx) {
      const bool more = recIdx + 1u < header.recordCount;
      if (!encodeSingleRecord(recIdx, more, /*anyOrderHints=*/false)) {
        return fail();
      }
    }
  }
  if (!options.deferEndOfChunkClose || chunk.hasPresent || chunk.hasReadback) {
    close();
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

bool DirectMetalEncoder::finishDeferredPass(DirectMetalBackendOps& ops) {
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
    ops.closeRenderPass();
    state_.pendingClear.reset();
    state_.encoderDirty = kAllEncoderDirtyBits;
  }
  return true;
}

}  // namespace dxmt9::direct_wire
