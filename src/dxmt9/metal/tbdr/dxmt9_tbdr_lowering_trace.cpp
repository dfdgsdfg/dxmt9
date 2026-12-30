// @formal-binding: domain=pass_lowering lean=Dxmt9TbdrValidator.LoweringValidator
#include "metal/tbdr/dxmt9_tbdr_lowering_trace.hpp"

#include "metal/tbdr/dxmt9_direct_metal_encoder.hpp"
#include "metal/abi/dxmt9_direct_wire_predicates.hpp"
#include "metal/generated/dxmt9_tbdr_pass_tables.generated.hpp"
#include "metal_base/generated/dxmt9_state_tables.generated.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <sstream>
#include <unordered_set>

namespace dxmt9::direct_wire {
namespace {

template <class T>
T loadPod(const std::byte* bytes) {
  T v{};
  std::memcpy(&v, bytes, sizeof(v));
  return v;
}

bool extractUpSpansLocal(const D9CCommandChunkWireDrawHeader& dr,
                         std::span<const std::byte> payload, DirectMetalBackendOps& ops,
                         DirectUpData& outUpData) {
  outUpData = {};
  for (unsigned sec = 0u; sec < dr.sectionCount; ++sec) {
    const auto desc = loadPod<D9CCommandChunkWireSectionDesc>(
        payload.data() + dr.sectionTableOffset + sec * sizeof(D9CCommandChunkWireSectionDesc));
    if (desc.kind == D9C_COMMAND_CHUNK_SECTION_UP_VERTEX_DATA) {
      outUpData.vertex = payload.subspan(desc.payloadOffset, desc.byteSize);
    } else if (desc.kind == D9C_COMMAND_CHUNK_SECTION_UP_INDEX_DATA) {
      outUpData.index = payload.subspan(desc.payloadOffset, desc.byteSize);
    } else if (desc.kind == D9C_COMMAND_CHUNK_SECTION_UMA_UP) {
      const auto up = loadPod<D9CCommandChunkWireUmaUp>(payload.data() + desc.payloadOffset);
      if (!ops.resolveSharedUp(up, outUpData)) return false;
    }
  }
  return true;
}

void appendUniquePair(std::vector<std::pair<std::uint64_t, std::uint8_t>>& vec, std::uint64_t tex,
                      std::uint8_t asp) {
  if (tex == 0u) return;
  for (const auto& [t, a] : vec) {
    if (t == tex && a == asp) return;
  }
  vec.emplace_back(tex, asp);
}

void appendUniqueLiveKey(std::vector<TbdrLiveKey>& vec, std::uint64_t tex, std::uint8_t asp,
                         std::uint8_t subIdx) {
  if (tex == 0u) return;
  for (const auto& k : vec) {
    if (k.texId == tex && k.aspect == asp && k.subIdx == subIdx) return;
  }
  vec.push_back({tex, asp, subIdx});
}

void appendUniqueLiveCandidate(std::vector<TbdrLiveCandidate>& vec, std::uint64_t tex,
                               std::uint8_t asp, std::uint64_t subMask) {
  if (tex == 0u) return;
  for (auto& c : vec) {
    if (c.texId == tex && c.aspect == asp) {
      if (c.subMask == 0u || subMask == 0u) {
        c.subMask = 0u;
      } else {
        c.subMask |= subMask;
      }
      return;
    }
  }
  vec.push_back({tex, asp, subMask});
}

void removeLiveCandidate(std::vector<TbdrLiveCandidate>& vec, std::uint64_t tex, std::uint8_t asp,
                         std::uint64_t subMask) {
  if (subMask == 0u) {
    std::erase_if(vec,
                  [&](const TbdrLiveCandidate& c) { return c.texId == tex && c.aspect == asp; });
  } else {
    for (auto& c : vec) {
      if (c.texId == tex && c.aspect == asp) {
        if (c.subMask == 0u) {
          c.texId = 0u;  // conservative: clear whole-resource discard on any partial rewrite
        } else {
          c.subMask &= ~subMask;
          if (c.subMask == 0u) c.texId = 0u;
        }
      }
    }
    std::erase_if(vec, [](const TbdrLiveCandidate& c) { return c.texId == 0u; });
  }
}

bool isDiscardedCandidateSub(const std::vector<TbdrLiveCandidate>& vec, std::uint64_t tex,
                             std::uint8_t asp, std::uint8_t subIdx) {
  for (const auto& c : vec) {
    if (c.texId == tex && c.aspect == asp &&
        (c.subMask == 0u || (subIdx < 64u && ((c.subMask >> subIdx) & 1ull) != 0ull))) {
      return true;
    }
  }
  return false;
}

void noteObservedSubMask(std::vector<std::uint64_t>& masks, std::uint64_t subMask) {
  if (subMask == 0u) return;
  if (std::find(masks.begin(), masks.end(), subMask) == masks.end()) {
    masks.push_back(subMask);
  }
}

void appendUniqueU64(std::vector<std::uint64_t>& vec, std::uint64_t val) {
  if (val == 0u) return;
  for (std::uint64_t v : vec) {
    if (v == val) return;
  }
  vec.push_back(val);
}

core::Handle wireHandleAt(std::span<const DirectWireHandleRef> handles, std::uint32_t idx,
                          std::uint32_t kind) noexcept {
  return (idx < handles.size() && handles[idx].kind == kind) ? handles[idx].handle : core::Handle{};
}

}  // namespace

bool populateTbdrWitnessPts(TbdrFullscreenWitness& w,
                            std::span<const std::array<float, 2>> pts) noexcept {
  if (pts.size() > w.ptNum.size()) return false;
  w.ptCount = static_cast<std::uint8_t>(pts.size());
  for (std::size_t i = 0u; i < pts.size(); ++i) {
    const float fx = pts[i][0];
    const float fy = pts[i][1];
    if (!std::isfinite(fx) || !std::isfinite(fy) || std::fabs(fx) > 1.0e7f ||
        std::fabs(fy) > 1.0e7f) {
      return false;
    }
    w.ptNum[i][0] = static_cast<std::int64_t>(
        std::llround(static_cast<double>(fx) * static_cast<double>(kTbdrWitnessRatDen)));
    w.ptNum[i][1] = static_cast<std::int64_t>(
        std::llround(static_cast<double>(fy) * static_cast<double>(kTbdrWitnessRatDen)));
  }
  return true;
}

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
  out.colorWriteMask = generated::tbdrDrawColorWriteMask(
      boundRtMask, state.renderStates[core::RS_COLOR_WRITE_ENABLE],
      state.renderStates[core::RS_COLOR_WRITE_ENABLE1],
      state.renderStates[core::RS_COLOR_WRITE_ENABLE2],
      state.renderStates[core::RS_COLOR_WRITE_ENABLE3]);
  const bool hasDepth = state.depthStencil && ((dsSupportedAspectMask & 2u) != 0u);
  const bool hasStencil = state.depthStencil && ((dsSupportedAspectMask & 4u) != 0u);
  const bool zEnable = state.renderStates[core::RS_Z_ENABLE] != 0u;
  const bool zWrite = state.renderStates[core::RS_Z_WRITE_ENABLE] != 0u;
  const bool stencilEnable = state.renderStates[core::RS_STENCIL_ENABLE] != 0u;
  out.writesDepth = generated::tbdrDrawWritesDepth(hasDepth, zEnable, zWrite);
  out.readsDepth =
      generated::tbdrDrawReadsDepth(hasDepth, zEnable, state.renderStates[core::RS_Z_FUNC]);
  out.writesStencil =
      hasStencil &&
      convert::generated::drawWritesStencilState(
          stencilEnable, state.renderStates[core::RS_STENCIL_WRITEMASK],
          state.renderStates[core::RS_STENCIL_FAIL], state.renderStates[core::RS_STENCIL_ZFAIL],
          state.renderStates[core::RS_STENCIL_PASS],
          state.renderStates[core::RS_TWO_SIDED_STENCIL_MODE] != 0u,
          state.renderStates[core::RS_CULL_MODE], state.renderStates[core::RS_STENCIL_CCW_FAIL],
          state.renderStates[core::RS_STENCIL_CCW_ZFAIL],
          state.renderStates[core::RS_STENCIL_CCW_PASS]);
  out.readsStencil = generated::tbdrDrawReadsStencil(hasStencil, stencilEnable);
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
                                       std::array<std::uint8_t, 8> logToPhys) {
  TbdrMetal4Op op{};
  op.kind = TbdrMetal4Op::Kind::OpenPass;
  op.colors = std::move(colors);
  op.hasDs = hasDs;
  op.ds = ds;
  op.logToPhys = logToPhys;
  metal4Ops.push_back(std::move(op));
}

void TbdrLoweringTrace::recordSetSubpassMap(std::array<std::uint8_t, 8> logToPhys,
                                            std::vector<std::uint8_t> tileReadPhys) {
  TbdrMetal4Op op{};
  op.kind = TbdrMetal4Op::Kind::SetSubpassMap;
  op.logToPhys = logToPhys;
  op.tileReadPhys = std::move(tileReadPhys);
  metal4Ops.push_back(std::move(op));
}

void TbdrLoweringTrace::recordDraw(
    std::uint64_t opId, const TracedDrawAccess& access, std::uint8_t fullOverColorMask,
    bool fullOverDepth, bool fullOverStencil, std::vector<TbdrSubSampleRef> extSampled,
    std::vector<std::uint64_t> tileReads, bool hasActiveQuery,
    std::vector<std::pair<std::uint8_t, std::uint8_t>> shaderTileInputs, bool hasShaderTileInputs) {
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
  op.shaderTileInputs = std::move(shaderTileInputs);
  op.hasShaderTileInputs = hasShaderTileInputs;
  metal4Ops.push_back(std::move(op));
}

void TbdrLoweringTrace::recordPartialClear(std::uint64_t opId, std::uint8_t aspects,
                                           std::uint32_t cTag, std::uint32_t zTag,
                                           std::uint32_t sTag, bool fullCov) {
  TbdrMetal4Op op{};
  op.kind = TbdrMetal4Op::Kind::PartialClear;
  op.opId = opId;
  op.aspects = aspects;
  op.cTag = cTag;
  op.zTag = zTag;
  op.sTag = sTag;
  op.clearFullCov = fullCov;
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
                                          std::uint8_t stageBit, std::uint64_t srcSubMask,
                                          std::uint64_t dstSubMask) {
  TbdrMetal4Op op{};
  op.kind = TbdrMetal4Op::Kind::ComputeBlit;
  op.opId = opId;
  op.srcTex = srcTex;
  op.srcAsp = srcAsp;
  op.srcSubMask = srcSubMask;
  op.dstTex = dstTex;
  op.dstAsp = dstAsp;
  op.dstSubMask = dstSubMask;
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

void TbdrLoweringTrace::recordReadback(std::uint64_t opId, std::uint64_t srcTex,
                                       std::uint8_t srcSub, std::uint64_t srcSubMask) {
  TbdrMetal4Op op{};
  op.kind = TbdrMetal4Op::Kind::Readback;
  op.opId = opId;
  op.srcTex = srcTex;
  op.srcSub = srcSub;
  op.srcSubMask = srcSubMask;
  metal4Ops.push_back(std::move(op));
}

void TbdrLoweringTrace::recordPresent(std::uint64_t opId, std::uint64_t srcTex,
                                      std::uint64_t autoDs, bool discardBb, bool discardDs,
                                      std::uint8_t srcSub, std::uint64_t srcSubMask) {
  TbdrMetal4Op op{};
  op.kind = TbdrMetal4Op::Kind::Present;
  op.opId = opId;
  op.srcTex = srcTex;
  op.autoDs = autoDs;
  op.discardBb = discardBb;
  op.discardDs = discardDs;
  op.srcSub = srcSub;
  op.srcSubMask = srcSubMask;
  metal4Ops.push_back(std::move(op));
}

void TbdrLoweringSession::noteDiscardableSurface(core::Handle surface,
                                                 const DirectMetalBackendOps& ops) {
  if (!surface || !ops.resolveSurfaceIsDiscardable(surface)) {
    return;
  }
  const std::uint64_t owningId = ops.resolveOwningTextureId(surface);
  if (owningId == 0u) return;
  const std::uint64_t subMask = ops.resolveSurfaceSubresourceMask(surface);
  noteObservedSubMask(observedSubMasks, subMask);
  appendUniqueLiveCandidate(discardableOnPresentCandidates, owningId, 1u, subMask);
  appendUniqueLiveCandidate(discardableOnPresentCandidates, owningId, 2u, subMask);
}

void TbdrLoweringSession::snapshotSurfaceIfUnseen(core::Handle surface,
                                                  const DirectMetalBackendOps& ops) {
  if (!surface) return;
  noteDiscardableSurface(surface, ops);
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
                                                        std::uint8_t aspectMask,
                                                        std::uint64_t subMask) {
  if (owningId == 0u) return;
  noteObservedSubMask(observedSubMasks, subMask);
  if ((aspectMask & 1u) != 0u) appendUniqueLiveCandidate(discardedOnPresent, owningId, 0u, subMask);
  if ((aspectMask & 2u) != 0u) appendUniqueLiveCandidate(discardedOnPresent, owningId, 1u, subMask);
  if ((aspectMask & 4u) != 0u) appendUniqueLiveCandidate(discardedOnPresent, owningId, 2u, subMask);
}

void TbdrLoweringSession::finalizeLiveOut() {
  trace.liveOut.clear();
  std::uint64_t unionMask = 0u;
  for (const std::uint64_t m : observedSubMasks) {
    unionMask |= m;
  }
  for (const auto& c : writtenLiveCandidates) {
    if (c.subMask != 0u) {
      std::uint64_t rem = c.subMask;
      while (rem != 0u) {
        const std::uint8_t s = static_cast<std::uint8_t>(std::countr_zero(rem));
        rem &= rem - 1ull;
        if (sawPresent && isDiscardedCandidateSub(discardedOnPresent, c.texId, c.aspect, s)) {
          continue;
        }
        appendUniqueLiveKey(trace.liveOut, c.texId, c.aspect, s);
      }
    } else {
      // Whole-resource write (subMask == 0): check subresource 0, every observed
      // explicit subresource bit in this trace, and sentinel 64 (untouched mips/slices).
      std::uint64_t rem = unionMask | 1ull;
      while (rem != 0u) {
        const std::uint8_t s = static_cast<std::uint8_t>(std::countr_zero(rem));
        rem &= rem - 1ull;
        if (sawPresent && isDiscardedCandidateSub(discardedOnPresent, c.texId, c.aspect, s)) {
          continue;
        }
        appendUniqueLiveKey(trace.liveOut, c.texId, c.aspect, s);
      }
      if (!(sawPresent && isDiscardedCandidateSub(discardedOnPresent, c.texId, c.aspect, 64u))) {
        appendUniqueLiveKey(trace.liveOut, c.texId, c.aspect, 64u);
      }
    }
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
  std::unordered_set<std::uint64_t> clearedUpdateTextureSrcs;
  for (std::uint32_t r = 0u; r < header.recordCount; ++r) {
    const auto rec = loadPod<D9CCommandChunkWireRecordHeader>(
        chunk.slab.data() + header.recordTableOffset + r * sizeof(D9CCommandChunkWireRecordHeader));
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
            const std::uint64_t dstSubMask =
                ops.resolveTextureSubresourceMask(tu.texture, tu.subresource);
            TbdrD3d9Op d{};
            d.kind = TbdrD3d9Op::Kind::SurfaceOp;
            d.opId = opId;
            d.dstTex = destId;
            d.dstAsp = 0u;
            d.dstSubMask = dstSubMask;
            d.fullOver = true;
            d.valTag = static_cast<std::uint32_t>(k + 1u);
            session.trace.d3d9Ops.push_back(std::move(d));
            noteObservedSubMask(session.observedSubMasks, dstSubMask);
            appendUniqueLiveCandidate(session.writtenLiveCandidates, destId, 0u, dstSubMask);
            removeLiveCandidate(session.discardedOnPresent, destId, 0u, dstSubMask);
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
        std::array<std::uint64_t, 4> rtSubMasks{};
        for (std::size_t s = 0u; s < 4u; ++s) {
          if (scratch.renderTargets[s]) {
            rtOwningIds[s] = ops.resolveOwningTextureId(scratch.renderTargets[s]);
            rtSubMasks[s] = ops.resolveSurfaceSubresourceMask(scratch.renderTargets[s]);
          }
        }
        const core::Handle effectiveDs =
            (scratch.depthStencil && ops.resolveDepthStencilCompatibleWithRenderTargets(
                                         scratch.renderTargets, scratch.depthStencil))
                ? scratch.depthStencil
                : core::Handle{};
        if (effectiveDs) {
          session.noteDiscardableSurface(effectiveDs, ops);
        }
        const std::uint64_t dsSubMask =
            effectiveDs ? ops.resolveSurfaceSubresourceMask(effectiveDs) : 0u;
        const std::uint8_t dsMask =
            effectiveDs ? ops.resolveSurfaceSupportedAspectMask(effectiveDs) : 0u;
        const auto access = computeTracedDrawAccess(scratch, dsMask, rtOwningIds);
        DirectUpData upData{};
        if (rec.type == D9C_COMMAND_RECORD_DRAW_PRIMITIVE_UP ||
            rec.type == D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE_UP) {
          if (!extractUpSpansLocal(draw, payload, ops, upData)) {
            upData = {};
          }
        }
        const auto pendingUploads =
            std::span<const DirectInStreamUpload>(chunk.inStreamUploads.data(), nextUploadIdx);
        TbdrFullscreenWitness fw{};
        const std::uint8_t overwriteMask = ops.computeFullscreenOpaqueOverwriteMaskWithWitness(
            scratch, rec.type, draw, chunk.bufferSnapshots, upData.vertex, upData.index,
            /*pendingClear=*/nullptr, &fw, pendingUploads);

        TbdrD3d9Op d{};
        d.kind = TbdrD3d9Op::Kind::Draw;
        d.opId = opId;
        d.rts = rtOwningIds;
        d.rtSubMasks = rtSubMasks;
        d.ds = effectiveDs ? ops.resolveOwningTextureId(effectiveDs) : 0u;
        d.dsSubMask = dsSubMask;
        d.colorWriteMask = access.colorWriteMask;
        d.writesDepth = access.writesDepth;
        d.writesStencil = access.writesStencil;
        d.fullOverColorMask = static_cast<std::uint8_t>(overwriteMask & 0x0fu);
        d.fullOverDepth = effectiveDs ? ((overwriteMask & 0x10u) != 0u) : false;
        d.fullOverStencil = false;
        d.readsDepth = access.readsDepth;
        d.readsStencil = access.readsStencil;
        d.hasActiveQuery = session.activeOcclusion;
        if (fw.valid && (d.fullOverColorMask != 0u || d.fullOverDepth)) {
          d.fullscreenWitness = fw;
        }

        const std::uint32_t sampMask =
            scratch.nonNullTextureMask & ops.resolveSampledTextureMask(scratch);
        std::uint32_t rem = sampMask;
        while (rem != 0u) {
          const unsigned slot = static_cast<unsigned>(std::countr_zero(rem));
          rem &= rem - 1u;
          const core::Handle tex = scratch.textures[slot];
          if (!tex) continue;
          const std::uint64_t tid = ops.resolveSampledTextureOwningId(tex);
          if (tid != 0u) {
            d.sampled.push_back({tid, ops.resolveSampledTextureAspect(tex), 0u});
          }
        }
        for (std::size_t s = 0u; s < 4u; ++s) {
          if (d.rts[s] != 0u && (d.colorWriteMask & (1u << s)) != 0u) {
            noteObservedSubMask(session.observedSubMasks, d.rtSubMasks[s]);
            appendUniqueLiveCandidate(session.writtenLiveCandidates, d.rts[s], 0u, d.rtSubMasks[s]);
            removeLiveCandidate(session.discardedOnPresent, d.rts[s], 0u, d.rtSubMasks[s]);
          }
        }
        if (d.ds != 0u && d.writesDepth) {
          noteObservedSubMask(session.observedSubMasks, d.dsSubMask);
          appendUniqueLiveCandidate(session.writtenLiveCandidates, d.ds, 1u, d.dsSubMask);
          removeLiveCandidate(session.discardedOnPresent, d.ds, 1u, d.dsSubMask);
        }
        if (d.ds != 0u && d.writesStencil) {
          noteObservedSubMask(session.observedSubMasks, d.dsSubMask);
          appendUniqueLiveCandidate(session.writtenLiveCandidates, d.ds, 2u, d.dsSubMask);
          removeLiveCandidate(session.discardedOnPresent, d.ds, 2u, d.dsSubMask);
        }
        session.trace.d3d9Ops.push_back(std::move(d));
      }
    } else if (kind == DirectWireOpcodeClass::Clear) {
      const auto clear = loadPod<D9CCommandChunkWireClear>(payload.data());
      if (clear.rectOffset > payload.size() ||
          clear.rectCount > (payload.size() - clear.rectOffset) / sizeof(D9CRect)) {
        return false;
      }
      const std::array<core::Handle, 4> clearRts =
          (clear.flags & 1u) == 0u ? std::array<core::Handle, 4>{} : scratch.renderTargets;
      const core::Handle clearDs =
          (clear.flags & (2u | 4u)) == 0u ? core::Handle{} : scratch.depthStencil;
      const bool scissorEnabled = scratch.renderStates[core::RS_SCISSOR_TEST_ENABLE] != 0u;
      const auto facts = ops.resolveAttachmentClearFacts(
          clearRts, clearDs, clear.flags, scratch.viewport, scratch.scissorRect, scissorEnabled);
      const std::uint8_t effAspects =
          static_cast<std::uint8_t>(clear.flags & facts.backingPresentAspects & 7u);
      if (effAspects == 0u) {
        continue;
      }
      TbdrD3d9Op d{};
      d.kind = TbdrD3d9Op::Kind::Clear;
      d.opId = opId;
      for (std::size_t s = 0u; s < 4u; ++s) {
        if (scratch.renderTargets[s]) {
          d.rts[s] = ops.resolveOwningTextureId(scratch.renderTargets[s]);
          d.rtSubMasks[s] = ops.resolveSurfaceSubresourceMask(scratch.renderTargets[s]);
        }
      }
      if (scratch.depthStencil) {
        session.noteDiscardableSurface(scratch.depthStencil, ops);
        d.ds = ops.resolveOwningTextureId(scratch.depthStencil);
        d.dsSubMask = ops.resolveSurfaceSubresourceMask(scratch.depthStencil);
      }
      d.aspects = effAspects;
      const std::span<const D9CRect> clearRects(
          reinterpret_cast<const D9CRect*>(payload.data() + clear.rectOffset), clear.rectCount);
      const bool anyRectCoversFull =
          clear.rectCount > 0u &&
          ops.resolveClearRectsCoverAttachment(clearRts, clearDs, clear.flags, scratch.viewport,
                                               scratch.scissorRect, scissorEnabled, clearRects);
      d.fullCov = generated::clearCoversFullAttachment(
          clear.rectCount, anyRectCoversFull, facts.viewportCoversAttachment, facts.scissorEnabled,
          facts.scissorCoversAttachment);
      d.cTag = clear.colorARGB;
      d.zTag = std::bit_cast<std::uint32_t>(clear.z);
      d.sTag = clear.stencil & 0xffu;
      if ((effAspects & 1u) != 0u) {
        for (std::size_t s = 0u; s < 4u; ++s) {
          if (d.rts[s] != 0u) {
            noteObservedSubMask(session.observedSubMasks, d.rtSubMasks[s]);
            appendUniqueLiveCandidate(session.writtenLiveCandidates, d.rts[s], 0u, d.rtSubMasks[s]);
            removeLiveCandidate(session.discardedOnPresent, d.rts[s], 0u, d.rtSubMasks[s]);
          }
        }
      }
      if (d.ds != 0u && (effAspects & 2u) != 0u) {
        noteObservedSubMask(session.observedSubMasks, d.dsSubMask);
        appendUniqueLiveCandidate(session.writtenLiveCandidates, d.ds, 1u, d.dsSubMask);
        removeLiveCandidate(session.discardedOnPresent, d.ds, 1u, d.dsSubMask);
      }
      if (d.ds != 0u && (effAspects & 4u) != 0u) {
        noteObservedSubMask(session.observedSubMasks, d.dsSubMask);
        appendUniqueLiveCandidate(session.writtenLiveCandidates, d.ds, 2u, d.dsSubMask);
        removeLiveCandidate(session.discardedOnPresent, d.ds, 2u, d.dsSubMask);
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
        const std::uint64_t dstSm = dstH ? ops.resolveSurfaceSubresourceMask(dstH) : 0u;
        d.dstTex = dstId;
        d.dstAsp = 0u;
        d.dstSubMask = dstSm;
        d.fullOver = ops.resolveSurfaceRectIsFull(dstH, w.hasRect != 0u, w.rect);
        d.srcTex = d.fullOver ? 0u : dstId;
        d.srcAsp = 0u;
        d.srcSubMask = d.fullOver ? 0u : dstSm;
        d.valTag = w.colorARGB;
      } else if (rec.type == D9C_COMMAND_RECORD_STRETCH_RECT &&
                 payload.size() >= sizeof(D9CCommandChunkWireStretchRect)) {
        const auto w = loadPod<D9CCommandChunkWireStretchRect>(payload.data());
        const core::Handle srcH =
            wireHandleAt(chunk.handles, w.srcHandleIndex, D9C_CHUNK_HANDLE_KIND_SURFACE);
        const core::Handle dstH =
            wireHandleAt(chunk.handles, w.dstHandleIndex, D9C_CHUNK_HANDLE_KIND_SURFACE);
        const bool isDs =
            srcH && dstH && ((ops.resolveSurfaceSupportedAspectMask(dstH) & 6u) != 0u);
        if (isDs) {
          session.noteDiscardableSurface(srcH, ops);
          session.noteDiscardableSurface(dstH, ops);
        }
        d.srcTex = srcH ? ops.resolveOwningTextureId(srcH) : 0u;
        d.srcAsp = isDs ? 1u : 0u;
        d.srcSubMask = srcH ? ops.resolveSurfaceSubresourceMask(srcH) : 0u;
        d.dstTex = dstH ? ops.resolveOwningTextureId(dstH) : 0u;
        d.dstAsp = isDs ? 1u : 0u;
        d.dstSubMask = dstH ? ops.resolveSurfaceSubresourceMask(dstH) : 0u;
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
        d.srcSubMask = srcH ? ops.resolveSurfaceSubresourceMask(srcH) : 0u;
        d.dstTex = dstH ? ops.resolveOwningTextureId(dstH) : 0u;
        d.dstAsp = 0u;
        d.dstSubMask = dstH ? ops.resolveSurfaceSubresourceMask(dstH) : 0u;
        d.fullOver = ops.resolveSurfaceRectIsFull(dstH, w.hasDstPoint != 0u, w.dstPoint) &&
                     ops.resolveSurfaceRectIsFull(srcH, w.hasSrcRect != 0u, w.srcRect);
      } else if (rec.type == D9C_COMMAND_RECORD_UPDATE_TEXTURE &&
                 payload.size() >= sizeof(D9CCommandChunkWireUpdateTexture)) {
        const auto w = loadPod<D9CCommandChunkWireUpdateTexture>(payload.data());
        const core::Handle srcH =
            wireHandleAt(chunk.handles, w.srcHandleIndex, D9C_CHUNK_HANDLE_KIND_TEXTURE);
        const core::Handle dstH =
            wireHandleAt(chunk.handles, w.dstHandleIndex, D9C_CHUNK_HANDLE_KIND_TEXTURE);
        const auto* dirtySnap =
            findUpdateTextureDirtySnapshot(chunk.updateTextureDirtySnapshots, r);
        const bool hasDirty =
            dirtySnap != nullptr
                ? (srcH && dstH && ops.resolveUpdateTextureHasDirtyRegions(srcH, dstH, dirtySnap))
                : (srcH && dstH && !clearedUpdateTextureSrcs.contains(srcH.value) &&
                   ops.resolveUpdateTextureHasDirtyRegions(srcH, dstH, nullptr));
        if (hasDirty) {
          d.srcTex = ops.resolveSampledTextureOwningId(srcH);
          d.srcAsp = 0u;
          d.dstTex = ops.resolveSampledTextureOwningId(dstH);
          d.dstAsp = 0u;
          d.fullOver = false;
          if (dirtySnap == nullptr) {
            clearedUpdateTextureSrcs.insert(srcH.value);
          }
        }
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
        d.srcSubMask = srcH ? ops.resolveSurfaceSubresourceMask(srcH) : 0u;
        d.dstTex = dstH ? ops.resolveSampledTextureOwningId(dstH) : 0u;
        d.dstAsp = 1u;
        d.fullOver = true;
      }
      if (d.dstTex != 0u) {
        noteObservedSubMask(session.observedSubMasks, d.srcSubMask);
        noteObservedSubMask(session.observedSubMasks, d.dstSubMask);
        appendUniqueLiveCandidate(session.writtenLiveCandidates, d.dstTex, d.dstAsp, d.dstSubMask);
        removeLiveCandidate(session.discardedOnPresent, d.dstTex, d.dstAsp, d.dstSubMask);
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
        const std::uint64_t srcSm = srcH ? ops.resolveSurfaceSubresourceMask(srcH) : 0u;
        TbdrD3d9Op d{};
        d.kind = TbdrD3d9Op::Kind::Readback;
        d.opId = opId;
        d.srcTex = srcH ? ops.resolveOwningTextureId(srcH) : 0u;
        d.srcSub = tbdrFirstSubBit(srcSm);
        d.srcSubMask = srcSm;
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
        const std::uint64_t srcSm = srcH ? ops.resolveSurfaceSubresourceMask(srcH) : 0u;
        const std::uint64_t autoDsId =
            scratch.autoDepthStencilHandle
                ? ops.resolveOwningTextureId(scratch.autoDepthStencilHandle)
                : 0u;
        TbdrD3d9Op d{};
        d.kind = TbdrD3d9Op::Kind::Present;
        d.opId = opId;
        d.srcTex = srcId;
        d.srcSub = tbdrFirstSubBit(srcSm);
        d.srcSubMask = srcSm;
        d.autoDs = autoDsId;
        d.discardBb = scratch.discardBackbufferOnPresent;
        d.discardDs = scratch.discardDepthStencilOnPresent;
        session.sawPresent = true;
        noteObservedSubMask(session.observedSubMasks, d.srcSubMask);
        if (d.discardBb && srcId != 0u) {
          appendUniqueLiveCandidate(session.discardedOnPresent, srcId, 0u, d.srcSubMask);
        }
        if (d.discardDs && autoDsId != 0u) {
          appendUniqueLiveCandidate(session.discardedOnPresent, autoDsId, 1u, 0u);
          appendUniqueLiveCandidate(session.discardedOnPresent, autoDsId, 2u, 0u);
        }
        // Derive liveOut strictly from D3D9 API discard semantics (never from
        // speculative cross-frame history heuristics).
        auto noteDiscardable = [&](core::Handle h) {
          if (!h) return;
          if (ops.resolveSurfaceIsDiscardable(h)) {
            session.markSurfaceDiscardedOnPresent(ops.resolveOwningTextureId(h), 6u,
                                                  ops.resolveSurfaceSubresourceMask(h));
          }
        };
        for (const auto& c : session.discardableOnPresentCandidates) {
          noteObservedSubMask(session.observedSubMasks, c.subMask);
          appendUniqueLiveCandidate(session.discardedOnPresent, c.texId, c.aspect, c.subMask);
        }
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
    os << "LOS";
    for (const auto& k : trace.liveOut) {
      os << ' ' << k.texId << ' ' << static_cast<unsigned>(k.aspect) << ' '
         << static_cast<unsigned>(k.subIdx);
    }
    os << '\n';
  }
  for (const auto& d : trace.d3d9Ops) {
    switch (d.kind) {
      case TbdrD3d9Op::Kind::Clear:
        os << "DC " << d.opId << ' ' << d.rts[0] << ' ' << d.rts[1] << ' ' << d.rts[2] << ' '
           << d.rts[3] << ' ' << d.ds << ' ' << static_cast<unsigned>(d.aspects) << ' '
           << (d.fullCov ? 1u : 0u) << ' ' << d.cTag << ' ' << d.zTag << ' ' << d.sTag << ' '
           << d.rtSubMasks[0] << ' ' << d.rtSubMasks[1] << ' ' << d.rtSubMasks[2] << ' '
           << d.rtSubMasks[3] << ' ' << d.dsSubMask << '\n';
        break;
      case TbdrD3d9Op::Kind::Draw:
        os << "DD2 " << d.opId << ' ' << d.rts[0] << ' ' << d.rts[1] << ' ' << d.rts[2] << ' '
           << d.rts[3] << ' ' << d.rtSubMasks[0] << ' ' << d.rtSubMasks[1] << ' ' << d.rtSubMasks[2]
           << ' ' << d.rtSubMasks[3] << ' ' << d.ds << ' ' << d.dsSubMask << ' '
           << static_cast<unsigned>(d.colorWriteMask) << ' ' << (d.writesDepth ? 1u : 0u) << ' '
           << (d.writesStencil ? 1u : 0u) << ' ' << static_cast<unsigned>(d.fullOverColorMask)
           << ' ' << (d.fullOverDepth ? 1u : 0u) << ' ' << (d.fullOverStencil ? 1u : 0u) << ' '
           << (d.readsDepth ? 1u : 0u) << ' ' << (d.readsStencil ? 1u : 0u) << ' '
           << (d.hasActiveQuery ? 1u : 0u) << ' ' << d.sampled.size();
        for (const auto& sr : d.sampled) {
          os << ' ' << sr.texId << ' ' << static_cast<unsigned>(sr.aspect) << ' ' << sr.subMask;
        }
        os << '\n';
        if (d.fullscreenWitness.valid) {
          const auto& w = d.fullscreenWitness;
          os << "DFW " << d.opId << ' ' << w.alphaTestEnable << ' ' << w.alphaFunc << ' '
             << w.stencilEnable << ' ' << w.stencilFunc << ' ' << w.twoSided << ' '
             << w.stencilCcwFunc << ' ' << w.clipPlaneEnable << ' ' << w.fillMode << ' '
             << w.cullMode << ' ' << w.zEnable << ' ' << w.zWriteEnable << ' ' << w.zFunc << ' '
             << w.blendEnable << ' ' << w.srcBlend << ' ' << w.dstBlend << ' ' << w.blendOp << ' '
             << w.sepAlpha << ' ' << w.srcBlendAlpha << ' ' << w.dstBlendAlpha << ' '
             << w.blendOpAlpha << ' ' << w.cwe[0] << ' ' << w.cwe[1] << ' ' << w.cwe[2] << ' '
             << w.cwe[3] << ' ' << (w.psUsesDiscard ? 1u : 0u) << ' '
             << static_cast<unsigned>(w.psWrittenMask) << ' ' << (w.vsPassThroughOrPosT ? 1u : 0u)
             << ' ' << (w.hasDepth ? 1u : 0u) << ' ' << w.rtW << ' ' << w.rtH << ' ' << w.vpX << ' '
             << w.vpY << ' ' << w.vpW << ' ' << w.vpH << ' ' << w.scEnable << ' ' << w.scLeft << ' '
             << w.scTop << ' ' << w.scRight << ' ' << w.scBottom << ' ' << (w.isStrip ? 1u : 0u)
             << ' ' << static_cast<unsigned>(w.ptCount);
          for (std::uint8_t i = 0u; i < w.ptCount && i < w.ptNum.size(); ++i) {
            os << ' ' << w.ptNum[i][0] << ' ' << kTbdrWitnessRatDen << ' ' << w.ptNum[i][1] << ' '
               << kTbdrWitnessRatDen;
          }
          os << '\n';
        }
        break;
      case TbdrD3d9Op::Kind::SurfaceOp:
        os << "DS " << d.opId << ' ' << d.srcTex << ' ' << static_cast<unsigned>(d.srcAsp) << ' '
           << d.dstTex << ' ' << static_cast<unsigned>(d.dstAsp) << ' ' << (d.fullOver ? 1u : 0u)
           << ' ' << d.valTag << ' ' << d.srcSubMask << ' ' << d.dstSubMask << '\n';
        break;
      case TbdrD3d9Op::Kind::Query:
        os << "DQ " << d.opId << '\n';
        break;
      case TbdrD3d9Op::Kind::Readback:
        os << "DR " << d.opId << ' ' << d.srcTex << ' ' << static_cast<unsigned>(d.srcSub) << ' '
           << d.srcSubMask << '\n';
        break;
      case TbdrD3d9Op::Kind::Present:
        os << "DP " << d.opId << ' ' << d.srcTex << ' ' << d.autoDs << ' '
           << (d.discardBb ? 1u : 0u) << ' ' << (d.discardDs ? 1u : 0u) << ' '
           << static_cast<unsigned>(d.srcSub) << ' ' << d.srcSubMask << '\n';
        break;
    }
  }
  for (const auto& m : trace.metal4Ops) {
    switch (m.kind) {
      case TbdrMetal4Op::Kind::Barrier:
        os << "MB " << static_cast<unsigned>(m.prodMask) << ' ' << static_cast<unsigned>(m.consMask)
           << ' ' << (m.deviceVis ? 1u : 0u) << '\n';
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
        os << "MO2 " << m.colors.size() << ' ' << (m.hasDs ? 1u : 0u) << ' ' << m.ds.texId << ' '
           << (m.ds.hasDepth ? 1u : 0u) << ' ' << static_cast<unsigned>(m.ds.dLoad) << ' '
           << static_cast<unsigned>(m.ds.dStore) << ' ' << m.ds.dClearOp << ' ' << m.ds.dClearTag
           << ' ' << (m.ds.hasStencil ? 1u : 0u) << ' ' << static_cast<unsigned>(m.ds.sLoad) << ' '
           << static_cast<unsigned>(m.ds.sStore) << ' ' << m.ds.sClearOp << ' ' << m.ds.sClearTag
           << ' ' << (m.ds.isMemoryless ? 1u : 0u) << ' ' << m.ds.subMask << " 8";
        for (std::size_t i = 0u; i < 8u; ++i) {
          os << ' ' << static_cast<unsigned>(m.logToPhys[i]);
        }
        os << '\n';
        for (const auto& c : m.colors) {
          os << "MC " << c.texId << ' ' << static_cast<unsigned>(c.loadAct) << ' '
             << static_cast<unsigned>(c.storeAct) << ' ' << c.clearOpId << ' ' << c.clearTag << ' '
             << (c.isMemoryless ? 1u : 0u) << ' ' << c.subMask << ' ' << c.resolveTexId << ' '
             << c.pixelFormat << ' ' << (c.isSrgb ? 1u : 0u) << '\n';
        }
        break;
      case TbdrMetal4Op::Kind::SetSubpassMap:
        os << "MS 8";
        for (std::size_t i = 0u; i < 8u; ++i) {
          os << ' ' << static_cast<unsigned>(m.logToPhys[i]);
        }
        os << ' ' << m.tileReadPhys.size();
        for (std::uint8_t p : m.tileReadPhys) {
          os << ' ' << static_cast<unsigned>(p);
        }
        os << '\n';
        break;
      case TbdrMetal4Op::Kind::Draw:
        if (m.hasShaderTileInputs) {
          os << "MD2 " << m.opId << ' ' << static_cast<unsigned>(m.colorWriteMask) << ' '
             << (m.writesDepth ? 1u : 0u) << ' ' << (m.writesStencil ? 1u : 0u) << ' '
             << static_cast<unsigned>(m.fullOverColorMask) << ' ' << (m.fullOverDepth ? 1u : 0u)
             << ' ' << (m.fullOverStencil ? 1u : 0u) << ' ' << (m.readsDepth ? 1u : 0u) << ' '
             << (m.readsStencil ? 1u : 0u) << ' ' << (m.hasActiveQuery ? 1u : 0u) << ' '
             << m.extSampled.size();
          for (const auto& sr : m.extSampled) {
            os << ' ' << sr.texId << ' ' << static_cast<unsigned>(sr.aspect) << ' ' << sr.subMask;
          }
          os << ' ' << m.tileReads.size();
          for (std::uint64_t t : m.tileReads) {
            os << ' ' << t;
          }
          os << ' ' << m.shaderTileInputs.size();
          for (const auto& [samp, logSlot] : m.shaderTileInputs) {
            os << ' ' << static_cast<unsigned>(samp) << ' ' << static_cast<unsigned>(logSlot);
          }
          os << '\n';
        } else {
          os << "MD " << m.opId << ' ' << static_cast<unsigned>(m.colorWriteMask) << ' '
             << (m.writesDepth ? 1u : 0u) << ' ' << (m.writesStencil ? 1u : 0u) << ' '
             << static_cast<unsigned>(m.fullOverColorMask) << ' ' << (m.fullOverDepth ? 1u : 0u)
             << ' ' << (m.fullOverStencil ? 1u : 0u) << ' ' << (m.readsDepth ? 1u : 0u) << ' '
             << (m.readsStencil ? 1u : 0u) << ' ' << (m.hasActiveQuery ? 1u : 0u) << ' '
             << m.extSampled.size();
          for (const auto& sr : m.extSampled) {
            os << ' ' << sr.texId << ' ' << static_cast<unsigned>(sr.aspect);
          }
          os << ' ' << m.tileReads.size();
          for (std::uint64_t t : m.tileReads) {
            os << ' ' << t;
          }
          os << '\n';
        }
        break;
      case TbdrMetal4Op::Kind::PartialClear:
        os << "MPC " << m.opId << ' ' << static_cast<unsigned>(m.aspects) << ' ' << m.cTag << ' '
           << m.zTag << ' ' << m.sTag << ' ' << (m.clearFullCov ? 1u : 0u) << '\n';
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
           << ' ' << m.valTag << ' ' << static_cast<unsigned>(m.stageBit) << ' ' << m.srcSubMask
           << ' ' << m.dstSubMask << '\n';
        break;
      case TbdrMetal4Op::Kind::Query:
        os << "MQ " << m.opId << '\n';
        break;
      case TbdrMetal4Op::Kind::Readback:
        os << "MR " << m.opId << ' ' << m.srcTex << ' ' << static_cast<unsigned>(m.srcSub) << ' '
           << m.srcSubMask << '\n';
        break;
      case TbdrMetal4Op::Kind::Present:
        os << "MP " << m.opId << ' ' << m.srcTex << ' ' << m.autoDs << ' '
           << (m.discardBb ? 1u : 0u) << ' ' << (m.discardDs ? 1u : 0u) << ' '
           << static_cast<unsigned>(m.srcSub) << ' ' << m.srcSubMask << '\n';
        break;
    }
  }
  os << "LOWERING_END " << trace.d3d9Ops.size() << ' ' << trace.metal4Ops.size() << '\n';
  return os.str();
}

}  // namespace dxmt9::direct_wire
