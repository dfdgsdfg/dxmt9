// @formal-binding: domain=pass_lowering lean=Dxmt9TbdrValidator.LoweringValidator
#include "dxmt9_tbdr_lowering_trace.hpp"

#include "dxmt9_direct_metal_encoder.hpp"
#include "dxmt9_direct_wire_predicates.hpp"

#include <algorithm>
#include <bit>
#include <cstring>
#include <sstream>

namespace dxmt9::direct_wire {
namespace {

template <class T>
T loadPod(const std::byte* bytes) {
  T v{};
  std::memcpy(&v, bytes, sizeof(v));
  return v;
}

void extractUpSpansLocal(const D9CCommandChunkWireDrawHeader& dr,
                         std::span<const std::byte> payload, std::span<const std::byte>& outVertex,
                         std::span<const std::byte>& outIndex) {
  outVertex = {};
  outIndex = {};
  for (unsigned sec = 0u; sec < dr.sectionCount; ++sec) {
    const auto desc = loadPod<D9CCommandChunkWireSectionDesc>(
        payload.data() + dr.sectionTableOffset + sec * sizeof(D9CCommandChunkWireSectionDesc));
    if (desc.kind == D9C_COMMAND_CHUNK_SECTION_UP_VERTEX_DATA) {
      outVertex = payload.subspan(desc.payloadOffset, desc.byteSize);
    } else if (desc.kind == D9C_COMMAND_CHUNK_SECTION_UP_INDEX_DATA) {
      outIndex = payload.subspan(desc.payloadOffset, desc.byteSize);
    }
  }
}

void appendUniquePair(std::vector<std::pair<std::uint64_t, std::uint8_t>>& vec, std::uint64_t tex,
                      std::uint8_t asp) {
  if (tex == 0u) return;
  for (const auto& [t, a] : vec) {
    if (t == tex && a == asp) return;
  }
  vec.emplace_back(tex, asp);
}

void appendUniqueU64(std::vector<std::uint64_t>& vec, std::uint64_t val) {
  if (val == 0u) return;
  for (std::uint64_t v : vec) {
    if (v == val) return;
  }
  vec.push_back(val);
}

void removePair(std::vector<std::pair<std::uint64_t, std::uint8_t>>& vec, std::uint64_t tex,
                std::uint8_t asp) {
  std::erase_if(vec, [&](const auto& p) { return p.first == tex && p.second == asp; });
}

bool containsPair(const std::vector<std::pair<std::uint64_t, std::uint8_t>>& vec, std::uint64_t tex,
                  std::uint8_t asp) {
  for (const auto& [t, a] : vec) {
    if (t == tex && a == asp) return true;
  }
  return false;
}

core::Handle wireHandleAt(std::span<const DirectWireHandleRef> handles, std::uint32_t idx,
                          std::uint32_t kind) noexcept {
  return (idx < handles.size() && handles[idx].kind == kind) ? handles[idx].handle : core::Handle{};
}

}  // namespace

TracedDrawAccess computeTracedDrawAccess(const DirectEncodeState& state,
                                         std::uint8_t dsSupportedAspectMask,
                                         std::array<std::uint64_t, 4> rtOwningIds) noexcept {
  TracedDrawAccess out{};
  std::uint8_t boundRtMask = 0u;
  for (std::size_t s = 0u; s < state.renderTargets.size(); ++s) {
    if (state.renderTargets[s] && rtOwningIds[s] != 0u) {
      boundRtMask |= static_cast<std::uint8_t>(1u << s);
    }
  }
  out.colorWriteMask = computeDrawColorWriteMask(
      boundRtMask, state.renderStates[core::RS_COLOR_WRITE_ENABLE],
      state.renderStates[core::RS_COLOR_WRITE_ENABLE1],
      state.renderStates[core::RS_COLOR_WRITE_ENABLE2],
      state.renderStates[core::RS_COLOR_WRITE_ENABLE3]);
  const bool hasDepth = state.depthStencil && ((dsSupportedAspectMask & 2u) != 0u);
  const bool hasStencil = state.depthStencil && ((dsSupportedAspectMask & 4u) != 0u);
  const bool zEnable = state.renderStates[core::RS_Z_ENABLE] != 0u;
  const bool zWrite = state.renderStates[core::RS_Z_WRITE_ENABLE] != 0u;
  const bool zReads = state.renderStates[core::RS_Z_FUNC] != 8u /* D3DCMP_ALWAYS */;
  const bool stencilEnable = state.renderStates[core::RS_STENCIL_ENABLE] != 0u;
  out.writesDepth = hasDepth && zEnable && zWrite;
  out.readsDepth = hasDepth && zEnable && zReads;
  out.writesStencil =
      hasStencil && drawWritesStencilState(
                        stencilEnable, state.renderStates[core::RS_STENCIL_WRITEMASK],
                        state.renderStates[core::RS_STENCIL_FAIL],
                        state.renderStates[core::RS_STENCIL_ZFAIL],
                        state.renderStates[core::RS_STENCIL_PASS],
                        state.renderStates[core::RS_TWO_SIDED_STENCIL_MODE] != 0u,
                        state.renderStates[core::RS_STENCIL_CCW_FAIL],
                        state.renderStates[core::RS_STENCIL_CCW_ZFAIL],
                        state.renderStates[core::RS_STENCIL_CCW_PASS],
                        state.renderStates[core::RS_CULL_MODE]);
  out.readsStencil = hasStencil && stencilEnable;
  return out;
}

void TbdrLoweringTrace::recordBarrier(std::uint8_t prodMask, std::uint8_t consMask,
                                      bool deviceVis) {
  TbdrMetal4Op op{};
  op.kind = TbdrMetal4Op::Kind::Barrier;
  op.prodMask = prodMask;
  op.consMask = consMask;
  op.deviceVis = deviceVis;
  metal4Ops.push_back(std::move(op));
}

void TbdrLoweringTrace::recordFenceUpdate(std::uint8_t slot, std::uint8_t prodMask) {
  TbdrMetal4Op op{};
  op.kind = TbdrMetal4Op::Kind::FenceUpdate;
  op.fenceSlot = slot;
  op.prodMask = prodMask;
  metal4Ops.push_back(std::move(op));
}

void TbdrLoweringTrace::recordFenceWait(std::uint8_t slot, std::uint8_t consMask) {
  TbdrMetal4Op op{};
  op.kind = TbdrMetal4Op::Kind::FenceWait;
  op.fenceSlot = slot;
  op.consMask = consMask;
  metal4Ops.push_back(std::move(op));
}

void TbdrLoweringTrace::recordPromoteMemoryless(std::uint64_t texId) {
  TbdrMetal4Op op{};
  op.kind = TbdrMetal4Op::Kind::PromoteMemoryless;
  op.texId = texId;
  metal4Ops.push_back(std::move(op));
}

void TbdrLoweringTrace::recordOpenPass(std::vector<TbdrM4ColorAttach> colors, bool hasDs,
                                       const TbdrM4DsAttach& ds,
                                       std::array<std::uint8_t, 4> logToPhys) {
  TbdrMetal4Op op{};
  op.kind = TbdrMetal4Op::Kind::OpenPass;
  op.colors = std::move(colors);
  op.hasDs = hasDs;
  op.ds = ds;
  op.logToPhys = logToPhys;
  metal4Ops.push_back(std::move(op));
}

void TbdrLoweringTrace::recordSetSubpassMap(std::array<std::uint8_t, 4> logToPhys,
                                            std::vector<std::uint8_t> tileReadPhys) {
  TbdrMetal4Op op{};
  op.kind = TbdrMetal4Op::Kind::SetSubpassMap;
  op.logToPhys = logToPhys;
  op.tileReadPhys = std::move(tileReadPhys);
  metal4Ops.push_back(std::move(op));
}

void TbdrLoweringTrace::recordDraw(std::uint64_t opId, const TracedDrawAccess& access,
                                   std::uint8_t fullOverColorMask, bool fullOverDepth,
                                   bool fullOverStencil,
                                   std::vector<std::pair<std::uint64_t, std::uint8_t>> extSampled,
                                   std::vector<std::uint64_t> tileReads, bool hasActiveQuery) {
  TbdrMetal4Op op{};
  op.kind = TbdrMetal4Op::Kind::Draw;
  op.opId = opId;
  op.colorWriteMask = access.colorWriteMask;
  op.writesDepth = access.writesDepth;
  op.writesStencil = access.writesStencil;
  op.fullOverColorMask = fullOverColorMask;
  op.fullOverDepth = fullOverDepth;
  op.fullOverStencil = fullOverStencil;
  op.readsDepth = access.readsDepth;
  op.readsStencil = access.readsStencil;
  op.extSampled = std::move(extSampled);
  op.tileReads = std::move(tileReads);
  op.hasActiveQuery = hasActiveQuery;
  metal4Ops.push_back(std::move(op));
}

void TbdrLoweringTrace::recordPartialClear(std::uint64_t opId, std::uint8_t aspects,
                                           std::uint32_t cTag, std::uint32_t zTag,
                                           std::uint32_t sTag) {
  TbdrMetal4Op op{};
  op.kind = TbdrMetal4Op::Kind::PartialClear;
  op.opId = opId;
  op.aspects = aspects;
  op.cTag = cTag;
  op.zTag = zTag;
  op.sTag = sTag;
  metal4Ops.push_back(std::move(op));
}

void TbdrLoweringTrace::recordClosePass(std::vector<std::uint8_t> finalColorStores,
                                        std::uint8_t finalDepthStore,
                                        std::uint8_t finalStencilStore) {
  TbdrMetal4Op op{};
  op.kind = TbdrMetal4Op::Kind::ClosePass;
  op.finalColorStores = std::move(finalColorStores);
  op.finalDepthStore = finalDepthStore;
  op.finalStencilStore = finalStencilStore;
  metal4Ops.push_back(std::move(op));
}

void TbdrLoweringTrace::recordComputeBlit(std::uint64_t opId, std::uint64_t srcTex,
                                          std::uint8_t srcAsp, std::uint64_t dstTex,
                                          std::uint8_t dstAsp, bool fullOver, std::uint32_t valTag,
                                          std::uint8_t stageBit) {
  TbdrMetal4Op op{};
  op.kind = TbdrMetal4Op::Kind::ComputeBlit;
  op.opId = opId;
  op.srcTex = srcTex;
  op.srcAsp = srcAsp;
  op.dstTex = dstTex;
  op.dstAsp = dstAsp;
  op.fullOver = fullOver;
  op.valTag = valTag;
  op.stageBit = stageBit;
  metal4Ops.push_back(std::move(op));
}

void TbdrLoweringTrace::recordQuery(std::uint64_t opId) {
  TbdrMetal4Op op{};
  op.kind = TbdrMetal4Op::Kind::Query;
  op.opId = opId;
  metal4Ops.push_back(std::move(op));
}

void TbdrLoweringTrace::recordReadback(std::uint64_t opId, std::uint64_t srcTex) {
  TbdrMetal4Op op{};
  op.kind = TbdrMetal4Op::Kind::Readback;
  op.opId = opId;
  op.srcTex = srcTex;
  metal4Ops.push_back(std::move(op));
}

void TbdrLoweringTrace::recordPresent(std::uint64_t opId, std::uint64_t srcTex,
                                      std::uint64_t autoDs, bool discardBb, bool discardDs) {
  TbdrMetal4Op op{};
  op.kind = TbdrMetal4Op::Kind::Present;
  op.opId = opId;
  op.srcTex = srcTex;
  op.autoDs = autoDs;
  op.discardBb = discardBb;
  op.discardDs = discardDs;
  metal4Ops.push_back(std::move(op));
}

void TbdrLoweringSession::snapshotSurfaceIfUnseen(core::Handle surface,
                                                  const DirectMetalBackendOps& ops) {
  if (!surface) return;
  std::uint64_t owningId = 0u;
  std::uint8_t undefMask = 0u;
  bool isMemoryless = false;
  bool isDepthStencil = false;
  if (!ops.resolveSurfaceTraceState(surface, owningId, undefMask, isMemoryless, isDepthStencil) ||
      owningId == 0u) {
    return;
  }
  if (std::find(seenSurfaces.begin(), seenSurfaces.end(), owningId) != seenSurfaces.end()) {
    return;
  }
  seenSurfaces.push_back(owningId);
  if (isMemoryless) {
    appendUniqueU64(trace.initMemoryless, owningId);
  }
  if (isDepthStencil) {
    if ((undefMask & 2u) != 0u) appendUniquePair(trace.initUndef, owningId, 1u);
    if ((undefMask & 4u) != 0u) appendUniquePair(trace.initUndef, owningId, 2u);
  } else {
    if ((undefMask & 1u) != 0u) appendUniquePair(trace.initUndef, owningId, 0u);
  }
}

void TbdrLoweringSession::snapshotInitialSurfaces(const ValidatedWireChunk& chunk,
                                                  const DirectEncodeState& state,
                                                  const DirectMetalBackendOps& ops) {
  for (const auto rt : state.renderTargets) {
    snapshotSurfaceIfUnseen(rt, ops);
  }
  snapshotSurfaceIfUnseen(state.depthStencil, ops);
  snapshotSurfaceIfUnseen(state.defaultBackbufferHandle, ops);
  snapshotSurfaceIfUnseen(state.autoDepthStencilHandle, ops);
  for (const auto& ref : chunk.handles) {
    if (ref.kind == D9C_CHUNK_HANDLE_KIND_SURFACE) {
      snapshotSurfaceIfUnseen(ref.handle, ops);
    }
  }
}

void TbdrLoweringSession::markSurfaceDiscardedOnPresent(std::uint64_t owningId,
                                                        std::uint8_t aspectMask) {
  if (owningId == 0u) return;
  if ((aspectMask & 1u) != 0u) appendUniquePair(discardedOnPresent, owningId, 0u);
  if ((aspectMask & 2u) != 0u) appendUniquePair(discardedOnPresent, owningId, 1u);
  if ((aspectMask & 4u) != 0u) appendUniquePair(discardedOnPresent, owningId, 2u);
}

void TbdrLoweringSession::finalizeLiveOut() {
  trace.liveOut.clear();
  for (const auto& [tex, asp] : writtenLiveCandidates) {
    if (sawPresent && containsPair(discardedOnPresent, tex, asp)) {
      continue;
    }
    appendUniquePair(trace.liveOut, tex, asp);
  }
}

bool extractD3d9ChunkOpsFromWire(const ValidatedWireChunk& chunk,
                                 const DirectEncodeState& initialState, DirectMetalBackendOps& ops,
                                 std::uint64_t opIdBase, TbdrLoweringSession& session) {
  if (chunk.slab.size() < sizeof(D9CCommandChunkWireHeader)) return false;
  const auto header = loadPod<D9CCommandChunkWireHeader>(chunk.slab.data());
  DirectEncodeState scratch{};
  scratch.bindToCurrentThread();
  scratch.setUmaConstRing(initialState.umaConstRingCpuData, initialState.umaConstRingCapacity);
  scratch.copyLogicalStateFrom(initialState);

  std::size_t nextUploadIdx = 0u;
  for (std::uint32_t r = 0u; r < header.recordCount; ++r) {
    const auto rec = loadPod<D9CCommandChunkWireRecordHeader>(
        chunk.slab.data() + header.recordTableOffset +
        r * sizeof(D9CCommandChunkWireRecordHeader));
    const std::span<const std::byte> payload(
        chunk.slab.data() + header.payloadArenaOffset + rec.payloadOffset, rec.payloadSize);
    const auto kind = classifyDirectWireOpcode(rec.type);
    const std::uint64_t opId = opIdBase + r;

    if (kind == DirectWireOpcodeClass::ConstantUpload) {
      if (!scratch.applyConstantRecord(rec.type, payload)) return false;
    } else if (kind == DirectWireOpcodeClass::UploadCommit) {
      if (nextUploadIdx < chunk.inStreamUploads.size() &&
          chunk.inStreamUploads[nextUploadIdx].recordIndex == r) {
        const auto& up = chunk.inStreamUploads[nextUploadIdx++];
        for (std::size_t k = 0u; k < up.textureUploads.size(); ++k) {
          const auto& tu = up.textureUploads[k];
          const std::uint64_t destId = ops.resolveSampledTextureOwningId(tu.texture);
          if (destId != 0u) {
            TbdrD3d9Op d{};
            d.kind = TbdrD3d9Op::Kind::SurfaceOp;
            d.opId = opId;
            d.dstTex = destId;
            d.dstAsp = 0u;
            d.fullOver = true;
            d.valTag = static_cast<std::uint32_t>(k + 1u);
            session.trace.d3d9Ops.push_back(std::move(d));
            appendUniquePair(session.writtenLiveCandidates, destId, 0u);
            removePair(session.discardedOnPresent, destId, 0u);
          }
        }
      }
    } else if (kind == DirectWireOpcodeClass::ApplyState || kind == DirectWireOpcodeClass::Draw) {
      const auto draw = loadPod<D9CCommandChunkWireDrawHeader>(payload.data());
      if (!scratch.applyValidatedSparseSections(
              payload, std::span<const DirectWireHandleRef>(chunk.handles))) {
        return false;
      }
      if (kind == DirectWireOpcodeClass::Draw) {
        if (scratch.viewport.width == 0u || scratch.viewport.height == 0u) {
          continue;
        }
        (void)scratch.materializeAllUmaBanksToShadow(0u);
        (void)scratch.materializeAllUmaBanksToShadow(1u);
        std::array<std::uint64_t, 4> rtOwningIds{};
        for (std::size_t s = 0u; s < 4u; ++s) {
          rtOwningIds[s] = scratch.renderTargets[s]
                               ? ops.resolveOwningTextureId(scratch.renderTargets[s])
                               : 0u;
        }
        const std::uint8_t dsMask =
            scratch.depthStencil ? ops.resolveSurfaceSupportedAspectMask(scratch.depthStencil) : 0u;
        const auto access = computeTracedDrawAccess(scratch, dsMask, rtOwningIds);
        std::span<const std::byte> upV, upI;
        if (rec.type == D9C_COMMAND_RECORD_DRAW_PRIMITIVE_UP ||
            rec.type == D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE_UP) {
          extractUpSpansLocal(draw, payload, upV, upI);
        }
        const std::uint8_t overwriteMask = ops.computeFullscreenOpaqueOverwriteMask(
            scratch, rec.type, draw, chunk.bufferSnapshots, upV, upI, /*pendingClear=*/nullptr);

        TbdrD3d9Op d{};
        d.kind = TbdrD3d9Op::Kind::Draw;
        d.opId = opId;
        d.rts = rtOwningIds;
        d.ds = scratch.depthStencil ? ops.resolveOwningTextureId(scratch.depthStencil) : 0u;
        d.colorWriteMask = access.colorWriteMask;
        d.writesDepth = access.writesDepth;
        d.writesStencil = access.writesStencil;
        d.fullOverColorMask = static_cast<std::uint8_t>(overwriteMask & 0x0fu);
        d.fullOverDepth = (overwriteMask & 0x10u) != 0u;
        d.fullOverStencil = false;
        d.readsDepth = access.readsDepth;
        d.readsStencil = access.readsStencil;
        d.hasActiveQuery = session.activeOcclusion;

        const std::uint32_t sampMask = scratch.nonNullTextureMask & ops.resolveSampledTextureMask(scratch);
        std::uint32_t rem = sampMask;
        while (rem != 0u) {
          const unsigned slot = static_cast<unsigned>(std::countr_zero(rem));
          rem &= rem - 1u;
          const core::Handle tex = scratch.textures[slot];
          if (!tex) continue;
          const std::uint64_t tid = ops.resolveSampledTextureOwningId(tex);
          if (tid != 0u) {
            d.sampled.emplace_back(tid, ops.resolveSampledTextureAspect(tex));
          }
        }
        for (std::size_t s = 0u; s < 4u; ++s) {
          if (d.rts[s] != 0u && (d.colorWriteMask & (1u << s)) != 0u) {
            appendUniquePair(session.writtenLiveCandidates, d.rts[s], 0u);
            removePair(session.discardedOnPresent, d.rts[s], 0u);
          }
        }
        if (d.ds != 0u && d.writesDepth) {
          appendUniquePair(session.writtenLiveCandidates, d.ds, 1u);
          removePair(session.discardedOnPresent, d.ds, 1u);
        }
        if (d.ds != 0u && d.writesStencil) {
          appendUniquePair(session.writtenLiveCandidates, d.ds, 2u);
          removePair(session.discardedOnPresent, d.ds, 2u);
        }
        session.trace.d3d9Ops.push_back(std::move(d));
      }
    } else if (kind == DirectWireOpcodeClass::Clear) {
      const auto clear = loadPod<D9CCommandChunkWireClear>(payload.data());
      if (clear.rectOffset > payload.size() ||
          clear.rectCount > (payload.size() - clear.rectOffset) / sizeof(D9CRect)) {
        return false;
      }
      const auto facts =
          ops.resolveAttachmentClearFacts(scratch.renderTargets, scratch.depthStencil, clear.flags,
                                          scratch.viewport, scratch.scissorRect,
                                          /*scissorEnabled=*/false);
      const std::uint8_t effAspects =
          static_cast<std::uint8_t>(clear.flags & facts.backingPresentAspects & 7u);
      if (effAspects == 0u) {
        continue;
      }
      TbdrD3d9Op d{};
      d.kind = TbdrD3d9Op::Kind::Clear;
      d.opId = opId;
      for (std::size_t s = 0u; s < 4u; ++s) {
        d.rts[s] = scratch.renderTargets[s] ? ops.resolveOwningTextureId(scratch.renderTargets[s])
                                            : 0u;
      }
      d.ds = scratch.depthStencil ? ops.resolveOwningTextureId(scratch.depthStencil) : 0u;
      d.aspects = effAspects;
      d.fullCov = (clear.rectCount == 0u) && facts.viewportCoversAttachment;
      d.cTag = clear.colorARGB;
      d.zTag = std::bit_cast<std::uint32_t>(clear.z);
      d.sTag = clear.stencil & 0xffu;
      if ((effAspects & 1u) != 0u) {
        for (std::size_t s = 0u; s < 4u; ++s) {
          if (d.rts[s] != 0u) {
            appendUniquePair(session.writtenLiveCandidates, d.rts[s], 0u);
            removePair(session.discardedOnPresent, d.rts[s], 0u);
          }
        }
      }
      if (d.ds != 0u && (effAspects & 2u) != 0u) {
        appendUniquePair(session.writtenLiveCandidates, d.ds, 1u);
        removePair(session.discardedOnPresent, d.ds, 1u);
      }
      if (d.ds != 0u && (effAspects & 4u) != 0u) {
        appendUniquePair(session.writtenLiveCandidates, d.ds, 2u);
        removePair(session.discardedOnPresent, d.ds, 2u);
      }
      session.trace.d3d9Ops.push_back(std::move(d));
    } else if (kind == DirectWireOpcodeClass::SurfaceOp) {
      TbdrD3d9Op d{};
      d.kind = TbdrD3d9Op::Kind::SurfaceOp;
      d.opId = opId;
      if (rec.type == D9C_COMMAND_RECORD_COLOR_FILL &&
          payload.size() >= sizeof(D9CCommandChunkWireColorFill)) {
        const auto w = loadPod<D9CCommandChunkWireColorFill>(payload.data());
        const core::Handle dstH =
            wireHandleAt(chunk.handles, w.surfaceHandleIndex, D9C_CHUNK_HANDLE_KIND_SURFACE);
        const std::uint64_t dstId = dstH ? ops.resolveOwningTextureId(dstH) : 0u;
        d.dstTex = dstId;
        d.dstAsp = 0u;
        d.fullOver = ops.resolveSurfaceRectIsFull(dstH, w.hasRect != 0u, w.rect);
        d.srcTex = d.fullOver ? 0u : dstId;
        d.srcAsp = 0u;
        d.valTag = w.colorARGB;
      } else if (rec.type == D9C_COMMAND_RECORD_STRETCH_RECT &&
                 payload.size() >= sizeof(D9CCommandChunkWireStretchRect)) {
        const auto w = loadPod<D9CCommandChunkWireStretchRect>(payload.data());
        const core::Handle srcH =
            wireHandleAt(chunk.handles, w.srcHandleIndex, D9C_CHUNK_HANDLE_KIND_SURFACE);
        const core::Handle dstH =
            wireHandleAt(chunk.handles, w.dstHandleIndex, D9C_CHUNK_HANDLE_KIND_SURFACE);
        const bool isDs = srcH && dstH && ((ops.resolveSurfaceSupportedAspectMask(dstH) & 6u) != 0u);
        d.srcTex = srcH ? ops.resolveOwningTextureId(srcH) : 0u;
        d.srcAsp = isDs ? 1u : 0u;
        d.dstTex = dstH ? ops.resolveOwningTextureId(dstH) : 0u;
        d.dstAsp = isDs ? 1u : 0u;
        d.fullOver = ops.resolveSurfaceRectIsFull(dstH, w.hasDstRect != 0u, w.dstRect);
      } else if (rec.type == D9C_COMMAND_RECORD_UPDATE_SURFACE &&
                 payload.size() >= sizeof(D9CCommandChunkWireUpdateSurface)) {
        const auto w = loadPod<D9CCommandChunkWireUpdateSurface>(payload.data());
        const core::Handle srcH =
            wireHandleAt(chunk.handles, w.srcHandleIndex, D9C_CHUNK_HANDLE_KIND_SURFACE);
        const core::Handle dstH =
            wireHandleAt(chunk.handles, w.dstHandleIndex, D9C_CHUNK_HANDLE_KIND_SURFACE);
        d.srcTex = srcH ? ops.resolveOwningTextureId(srcH) : 0u;
        d.srcAsp = 0u;
        d.dstTex = dstH ? ops.resolveOwningTextureId(dstH) : 0u;
        d.dstAsp = 0u;
        d.fullOver = ops.resolveSurfaceRectIsFull(dstH, w.hasDstPoint != 0u, w.dstPoint) &&
                     ops.resolveSurfaceRectIsFull(srcH, w.hasSrcRect != 0u, w.srcRect);
      } else if (rec.type == D9C_COMMAND_RECORD_UPDATE_TEXTURE &&
                 payload.size() >= sizeof(D9CCommandChunkWireUpdateTexture)) {
        const auto w = loadPod<D9CCommandChunkWireUpdateTexture>(payload.data());
        const core::Handle srcH =
            wireHandleAt(chunk.handles, w.srcHandleIndex, D9C_CHUNK_HANDLE_KIND_TEXTURE);
        const core::Handle dstH =
            wireHandleAt(chunk.handles, w.dstHandleIndex, D9C_CHUNK_HANDLE_KIND_TEXTURE);
        d.srcTex = srcH ? ops.resolveSampledTextureOwningId(srcH) : 0u;
        d.srcAsp = 0u;
        d.dstTex = dstH ? ops.resolveSampledTextureOwningId(dstH) : 0u;
        d.dstAsp = 0u;
        d.fullOver = true;
      } else if (rec.type == D9C_COMMAND_RECORD_GENERATE_MIPMAPS &&
                 payload.size() >= sizeof(D9CCommandChunkWireGenerateMipmaps)) {
        const auto w = loadPod<D9CCommandChunkWireGenerateMipmaps>(payload.data());
        const core::Handle texH =
            wireHandleAt(chunk.handles, w.textureHandleIndex, D9C_CHUNK_HANDLE_KIND_TEXTURE);
        const std::uint64_t tid = texH ? ops.resolveSampledTextureOwningId(texH) : 0u;
        d.srcTex = tid;
        d.srcAsp = 0u;
        d.dstTex = tid;
        d.dstAsp = 0u;
        d.fullOver = false;
      } else if (rec.type == D9C_COMMAND_RECORD_RESZ_DEPTH_RESOLVE &&
                 payload.size() >= sizeof(D9CCommandChunkWireReszDepthResolve)) {
        const auto w = loadPod<D9CCommandChunkWireReszDepthResolve>(payload.data());
        const core::Handle srcH =
            wireHandleAt(chunk.handles, w.msaaDepthHandleIndex, D9C_CHUNK_HANDLE_KIND_SURFACE);
        const core::Handle dstH =
            wireHandleAt(chunk.handles, w.intzDestHandleIndex, D9C_CHUNK_HANDLE_KIND_TEXTURE);
        d.srcTex = srcH ? ops.resolveOwningTextureId(srcH) : 0u;
        d.srcAsp = 1u;
        d.dstTex = dstH ? ops.resolveSampledTextureOwningId(dstH) : 0u;
        d.dstAsp = 1u;
        d.fullOver = true;
      }
      if (d.dstTex != 0u) {
        appendUniquePair(session.writtenLiveCandidates, d.dstTex, d.dstAsp);
        removePair(session.discardedOnPresent, d.dstTex, d.dstAsp);
        session.trace.d3d9Ops.push_back(std::move(d));
      }
    } else if (kind == DirectWireOpcodeClass::Query) {
      if (payload.size() >= sizeof(D9CCommandChunkWireQueryIssue)) {
        const auto q = loadPod<D9CCommandChunkWireQueryIssue>(payload.data());
        const core::Handle qH =
            wireHandleAt(chunk.handles, q.queryHandleIndex, D9C_CHUNK_HANDLE_KIND_QUERY);
        if (qH && ops.resolveQueryIsOcclusion(qH)) {
          if ((q.flags & 2u /* D3DISSUE_BEGIN */) != 0u) {
            session.activeOcclusion = true;
          } else if ((q.flags & 1u /* D3DISSUE_END */) != 0u) {
            session.activeOcclusion = false;
          }
        }
      }
      TbdrD3d9Op d{};
      d.kind = TbdrD3d9Op::Kind::Query;
      d.opId = opId;
      session.trace.d3d9Ops.push_back(std::move(d));
    } else if (kind == DirectWireOpcodeClass::Readback) {
      if (payload.size() >= sizeof(D9CCommandChunkWireReadback)) {
        const auto rb = loadPod<D9CCommandChunkWireReadback>(payload.data());
        const core::Handle srcH =
            wireHandleAt(chunk.handles, rb.srcHandleIndex, D9C_CHUNK_HANDLE_KIND_SURFACE);
        TbdrD3d9Op d{};
        d.kind = TbdrD3d9Op::Kind::Readback;
        d.opId = opId;
        d.srcTex = srcH ? ops.resolveOwningTextureId(srcH) : 0u;
        session.trace.d3d9Ops.push_back(std::move(d));
      }
    } else if (kind == DirectWireOpcodeClass::Present) {
      if (payload.size() >= sizeof(D9CCommandChunkWirePresent)) {
        const auto pr = loadPod<D9CCommandChunkWirePresent>(payload.data());
        core::Handle srcH{};
        if (pr.sourceHandleIndex != D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX) {
          srcH = wireHandleAt(chunk.handles, pr.sourceHandleIndex, D9C_CHUNK_HANDLE_KIND_SURFACE);
        }
        if (!srcH) {
          srcH = scratch.defaultBackbufferHandle;
        }
        const std::uint64_t srcId = srcH ? ops.resolveOwningTextureId(srcH) : 0u;
        const std::uint64_t autoDsId =
            scratch.autoDepthStencilHandle
                ? ops.resolveOwningTextureId(scratch.autoDepthStencilHandle)
                : 0u;
        TbdrD3d9Op d{};
        d.kind = TbdrD3d9Op::Kind::Present;
        d.opId = opId;
        d.srcTex = srcId;
        d.autoDs = autoDsId;
        d.discardBb = scratch.discardBackbufferOnPresent;
        d.discardDs = scratch.discardDepthStencilOnPresent;
        session.sawPresent = true;
        if (d.discardBb && srcId != 0u) {
          appendUniquePair(session.discardedOnPresent, srcId, 0u);
        }
        if (d.discardDs && autoDsId != 0u) {
          appendUniquePair(session.discardedOnPresent, autoDsId, 1u);
          appendUniquePair(session.discardedOnPresent, autoDsId, 2u);
        }
        auto noteDiscardable = [&](core::Handle h) {
          if (!h) return;
          const std::uint8_t cfMask = ops.resolveSurfaceCrossFrameDiscardMask(h);
          if (cfMask != 0u) {
            session.markSurfaceDiscardedOnPresent(ops.resolveOwningTextureId(h), cfMask);
          } else if (ops.resolveSurfaceIsDiscardable(h)) {
            session.markSurfaceDiscardedOnPresent(ops.resolveOwningTextureId(h), 6u);
          }
        };
        noteDiscardable(scratch.depthStencil);
        noteDiscardable(scratch.autoDepthStencilHandle);
        for (const auto& ref : chunk.handles) {
          if (ref.kind == D9C_CHUNK_HANDLE_KIND_SURFACE) {
            noteDiscardable(ref.handle);
          }
        }
        session.trace.d3d9Ops.push_back(std::move(d));
      }
    }
  }
  return true;
}

std::string serializeLoweringTraceV1(const TbdrLoweringTrace& trace) {
  std::ostringstream os;
  os << "LOWERING_TRACE_V1\n";
  if (!trace.initUndef.empty()) {
    os << 'U';
    for (const auto& [t, a] : trace.initUndef) {
      os << ' ' << t << ' ' << static_cast<unsigned>(a);
    }
    os << '\n';
  }
  if (!trace.initMemoryless.empty()) {
    os << "ML";
    for (std::uint64_t t : trace.initMemoryless) {
      os << ' ' << t;
    }
    os << '\n';
  }
  if (!trace.liveOut.empty()) {
    os << "LO";
    for (const auto& [t, a] : trace.liveOut) {
      os << ' ' << t << ' ' << static_cast<unsigned>(a);
    }
    os << '\n';
  }
  for (const auto& d : trace.d3d9Ops) {
    switch (d.kind) {
      case TbdrD3d9Op::Kind::Clear:
        os << "DC " << d.opId << ' ' << d.rts[0] << ' ' << d.rts[1] << ' ' << d.rts[2] << ' '
           << d.rts[3] << ' ' << d.ds << ' ' << static_cast<unsigned>(d.aspects) << ' '
           << (d.fullCov ? 1u : 0u) << ' ' << d.cTag << ' ' << d.zTag << ' ' << d.sTag << '\n';
        break;
      case TbdrD3d9Op::Kind::Draw:
        os << "DD " << d.opId << ' ' << d.rts[0] << ' ' << d.rts[1] << ' ' << d.rts[2] << ' '
           << d.rts[3] << ' ' << d.ds << ' ' << static_cast<unsigned>(d.colorWriteMask) << ' '
           << (d.writesDepth ? 1u : 0u) << ' ' << (d.writesStencil ? 1u : 0u) << ' '
           << static_cast<unsigned>(d.fullOverColorMask) << ' ' << (d.fullOverDepth ? 1u : 0u)
           << ' ' << (d.fullOverStencil ? 1u : 0u) << ' ' << (d.readsDepth ? 1u : 0u) << ' '
           << (d.readsStencil ? 1u : 0u) << ' ' << (d.hasActiveQuery ? 1u : 0u) << ' '
           << d.sampled.size();
        for (const auto& [t, a] : d.sampled) {
          os << ' ' << t << ' ' << static_cast<unsigned>(a);
        }
        os << '\n';
        break;
      case TbdrD3d9Op::Kind::SurfaceOp:
        os << "DS " << d.opId << ' ' << d.srcTex << ' ' << static_cast<unsigned>(d.srcAsp) << ' '
           << d.dstTex << ' ' << static_cast<unsigned>(d.dstAsp) << ' ' << (d.fullOver ? 1u : 0u)
           << ' ' << d.valTag << '\n';
        break;
      case TbdrD3d9Op::Kind::Query:
        os << "DQ " << d.opId << '\n';
        break;
      case TbdrD3d9Op::Kind::Readback:
        os << "DR " << d.opId << ' ' << d.srcTex << '\n';
        break;
      case TbdrD3d9Op::Kind::Present:
        os << "DP " << d.opId << ' ' << d.srcTex << ' ' << d.autoDs << ' '
           << (d.discardBb ? 1u : 0u) << ' ' << (d.discardDs ? 1u : 0u) << '\n';
        break;
    }
  }
  for (const auto& m : trace.metal4Ops) {
    switch (m.kind) {
      case TbdrMetal4Op::Kind::Barrier:
        os << "MB " << static_cast<unsigned>(m.prodMask) << ' '
           << static_cast<unsigned>(m.consMask) << ' ' << (m.deviceVis ? 1u : 0u) << '\n';
        break;
      case TbdrMetal4Op::Kind::FenceUpdate:
        os << "MFU " << static_cast<unsigned>(m.fenceSlot) << ' '
           << static_cast<unsigned>(m.prodMask) << '\n';
        break;
      case TbdrMetal4Op::Kind::FenceWait:
        os << "MFW " << static_cast<unsigned>(m.fenceSlot) << ' '
           << static_cast<unsigned>(m.consMask) << '\n';
        break;
      case TbdrMetal4Op::Kind::PromoteMemoryless:
        os << "MPM " << m.texId << '\n';
        break;
      case TbdrMetal4Op::Kind::OpenPass:
        os << "MO " << m.colors.size() << ' ' << (m.hasDs ? 1u : 0u) << ' ' << m.ds.texId << ' '
           << (m.ds.hasDepth ? 1u : 0u) << ' ' << static_cast<unsigned>(m.ds.dLoad) << ' '
           << static_cast<unsigned>(m.ds.dStore) << ' ' << m.ds.dClearOp << ' ' << m.ds.dClearTag
           << ' ' << (m.ds.hasStencil ? 1u : 0u) << ' ' << static_cast<unsigned>(m.ds.sLoad) << ' '
           << static_cast<unsigned>(m.ds.sStore) << ' ' << m.ds.sClearOp << ' ' << m.ds.sClearTag
           << ' ' << (m.ds.isMemoryless ? 1u : 0u) << " 4 "
           << static_cast<unsigned>(m.logToPhys[0]) << ' '
           << static_cast<unsigned>(m.logToPhys[1]) << ' '
           << static_cast<unsigned>(m.logToPhys[2]) << ' '
           << static_cast<unsigned>(m.logToPhys[3]) << '\n';
        for (const auto& c : m.colors) {
          os << "MC " << c.texId << ' ' << static_cast<unsigned>(c.loadAct) << ' '
             << static_cast<unsigned>(c.storeAct) << ' ' << c.clearOpId << ' ' << c.clearTag << ' '
             << (c.isMemoryless ? 1u : 0u) << '\n';
        }
        break;
      case TbdrMetal4Op::Kind::SetSubpassMap:
        os << "MS 4 " << static_cast<unsigned>(m.logToPhys[0]) << ' '
           << static_cast<unsigned>(m.logToPhys[1]) << ' '
           << static_cast<unsigned>(m.logToPhys[2]) << ' '
           << static_cast<unsigned>(m.logToPhys[3]) << ' ' << m.tileReadPhys.size();
        for (std::uint8_t p : m.tileReadPhys) {
          os << ' ' << static_cast<unsigned>(p);
        }
        os << '\n';
        break;
      case TbdrMetal4Op::Kind::Draw:
        os << "MD " << m.opId << ' ' << static_cast<unsigned>(m.colorWriteMask) << ' '
           << (m.writesDepth ? 1u : 0u) << ' ' << (m.writesStencil ? 1u : 0u) << ' '
           << static_cast<unsigned>(m.fullOverColorMask) << ' ' << (m.fullOverDepth ? 1u : 0u)
           << ' ' << (m.fullOverStencil ? 1u : 0u) << ' ' << (m.readsDepth ? 1u : 0u) << ' '
           << (m.readsStencil ? 1u : 0u) << ' ' << (m.hasActiveQuery ? 1u : 0u) << ' '
           << m.extSampled.size();
        for (const auto& [t, a] : m.extSampled) {
          os << ' ' << t << ' ' << static_cast<unsigned>(a);
        }
        os << ' ' << m.tileReads.size();
        for (std::uint64_t t : m.tileReads) {
          os << ' ' << t;
        }
        os << '\n';
        break;
      case TbdrMetal4Op::Kind::PartialClear:
        os << "MPC " << m.opId << ' ' << static_cast<unsigned>(m.aspects) << ' ' << m.cTag << ' '
           << m.zTag << ' ' << m.sTag << '\n';
        break;
      case TbdrMetal4Op::Kind::ClosePass:
        os << "MX " << static_cast<unsigned>(m.finalDepthStore) << ' '
           << static_cast<unsigned>(m.finalStencilStore) << ' ' << m.finalColorStores.size();
        for (std::uint8_t fs : m.finalColorStores) {
          os << ' ' << static_cast<unsigned>(fs);
        }
        os << '\n';
        break;
      case TbdrMetal4Op::Kind::ComputeBlit:
        os << "MXB " << m.opId << ' ' << m.srcTex << ' ' << static_cast<unsigned>(m.srcAsp) << ' '
           << m.dstTex << ' ' << static_cast<unsigned>(m.dstAsp) << ' ' << (m.fullOver ? 1u : 0u)
           << ' ' << m.valTag << ' ' << static_cast<unsigned>(m.stageBit) << '\n';
        break;
      case TbdrMetal4Op::Kind::Query:
        os << "MQ " << m.opId << '\n';
        break;
      case TbdrMetal4Op::Kind::Readback:
        os << "MR " << m.opId << ' ' << m.srcTex << '\n';
        break;
      case TbdrMetal4Op::Kind::Present:
        os << "MP " << m.opId << ' ' << m.srcTex << ' ' << m.autoDs << ' '
           << (m.discardBb ? 1u : 0u) << ' ' << (m.discardDs ? 1u : 0u) << '\n';
        break;
    }
  }
  return os.str();
}

}  // namespace dxmt9::direct_wire
