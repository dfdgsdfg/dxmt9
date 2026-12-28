// SPDX-License-Identifier: LGPL-2.1-or-later
// Differential Ephyra fuzzing harness for PassElisionRulesRefinement:
//   - Rule H / G: Color attachment stripping + PSO format match + reopen
//   - Gate 1: Unwritten stencil DontCare + undefinedAspectMask preservation
//   - Gate 3: Dead draw skip + active occlusion query preservation
//   - Rules F & I: Dead / overwritten clear-only pass elimination
// Exercises production DirectMetalEncoder + ChunkPassDag + all 6 shared pure
// predicates against an independent clean-room serial D3D9 oracle with TBDR
// DontCare poison semantics.

#include "pass_store_elision_abi.h"

#include "dxmt9/core_constants.hpp"
#include "dxmt9/device_c.h"
#include "metal/tbdr/dxmt9_direct_metal_encoder.hpp"
#include "metal/abi/dxmt9_direct_wire_predicates.hpp"

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace dxmt9::ephyra_alloc {
extern thread_local bool measuring;
extern thread_local uint64_t allocations;
}  // namespace dxmt9::ephyra_alloc

namespace {

using namespace dxmt9;
using namespace dxmt9::direct_wire;

constexpr uint32_t kPoison = 0xdeadbeefu;

// Fixed handles in wire handle table:
//   0: RT0 (Handle 2), 1: RT1 (Handle 4)
//   2: DS0 (Handle 6, non-discardable), 3: DS1 (Handle 8, discardable on Present)
//   4: Q0  (Handle 10), 5: Q1 (Handle 12)
constexpr uint32_t kRt0Idx = 0u;
constexpr uint32_t kRt1Idx = 1u;
constexpr uint32_t kDs0Idx = 2u;
constexpr uint32_t kDs1Idx = 3u;
constexpr uint32_t kQ0Idx = 4u;
constexpr uint32_t kQ1Idx = 5u;
constexpr uint32_t kHandleCount = 6u;

constexpr core::Handle kHandles[kHandleCount] = {
    core::Handle{2u}, core::Handle{4u},  core::Handle{6u},
    core::Handle{8u}, core::Handle{10u}, core::Handle{12u},
};

int rtSlotForHandle(core::Handle h) noexcept {
  if (h.value == 2u) return 0;
  if (h.value == 4u) return 1;
  return -1;
}

int dsSlotForHandle(core::Handle h) noexcept {
  if (h.value == 6u) return 0;
  if (h.value == 8u) return 1;
  return -1;
}

int querySlotForHandle(core::Handle h) noexcept {
  if (h.value == 10u) return 0;
  if (h.value == 12u) return 1;
  return -1;
}

template <class T>
void appendObj(std::vector<std::byte>& dst, const T& obj) {
  const auto off = dst.size();
  dst.resize(off + sizeof(T));
  std::memcpy(dst.data() + off, &obj, sizeof(T));
}

template <class T>
T readObj(std::span<const std::byte> src, size_t off = 0u) noexcept {
  T obj{};
  std::memcpy(&obj, src.data() + off, sizeof(T));
  return obj;
}

struct WireSection {
  uint16_t kind = 0u;
  uint16_t elemSize = 0u;
  uint32_t count = 0u;
  std::vector<std::byte> bytes;
};

template <class T>
WireSection makeSection(uint16_t kind, const T& value) {
  WireSection s{};
  s.kind = kind;
  s.elemSize = sizeof(T);
  s.count = 1u;
  appendObj(s.bytes, value);
  return s;
}

std::vector<std::byte> buildDrawPayload(uint32_t drawTag, std::vector<WireSection> sections) {
  std::sort(sections.begin(), sections.end(),
            [](const WireSection& a, const WireSection& b) { return a.kind < b.kind; });
  D9CCommandChunkWireDrawHeader h{};
  h.primitiveType = 4u;
  h.primitiveCount = 1u;
  h.numVertices = 3u;
  h.startVertex = drawTag;  // carries symbolic write value for both SUT & Reference!
  h.stride = 12u;
  h.sectionCount = static_cast<uint32_t>(sections.size());
  h.sectionTableOffset = sizeof(h);
  h.sectionPayloadOffset =
      static_cast<uint32_t>(sizeof(h) + sections.size() * sizeof(D9CCommandChunkWireSectionDesc));
  std::vector<std::byte> out(h.sectionPayloadOffset);
  std::memcpy(out.data(), &h, sizeof(h));
  for (size_t i = 0u; i < sections.size(); ++i) {
    while (out.size() % 4u)
      out.push_back(std::byte{});
    D9CCommandChunkWireSectionDesc d{sections[i].kind, sections[i].elemSize, sections[i].count,
                                     static_cast<uint32_t>(out.size()),
                                     static_cast<uint32_t>(sections[i].bytes.size())};
    std::memcpy(out.data() + h.sectionTableOffset + i * sizeof(d), &d, sizeof(d));
    out.insert(out.end(), sections[i].bytes.begin(), sections[i].bytes.end());
  }
  return out;
}

struct WireChunkSpec {
  bool deferEnd = false;
  bool hasPresent = false;
  std::vector<D9CCommandChunkWireRecordHeader> recs;
  std::vector<std::byte> arena;

  void addRecord(uint32_t type, const std::vector<std::byte>& payload) {
    while (arena.size() % 8u)
      arena.push_back(std::byte{});
    D9CCommandChunkWireRecordHeader rh{};
    rh.type = type;
    rh.payloadOffset = static_cast<uint32_t>(arena.size());
    rh.payloadSize = static_cast<uint32_t>(payload.size());
    recs.push_back(rh);
    arena.insert(arena.end(), payload.begin(), payload.end());
    if (type == D9C_COMMAND_RECORD_PRESENT) hasPresent = true;
  }

  ValidatedWireChunk materialize(DirectWireSlabPool& pool, uint64_t seq) const {
    ValidatedWireChunk chunk{};
    chunk.handles.reserve(kHandleCount);
    for (uint32_t i = 0u; i < kHandleCount; ++i) {
      DirectWireHandleRef ref{};
      ref.handle = kHandles[i];
      chunk.handles.push_back(std::move(ref));
    }
    const uint32_t recBytes = static_cast<uint32_t>(recs.size() * sizeof(recs[0]));
    const uint32_t payOff = 48u + recBytes;
    D9CCommandChunkWireHeader h{2u,     48u,
                                32u,    16u,
                                48u,    static_cast<uint32_t>(recs.size()),
                                0u,     0u,
                                payOff, static_cast<uint32_t>(arena.size()),
                                0u,     0u};
    auto slab = pool.tryAcquire(payOff + arena.size());
    if (!slab) std::abort();
    chunk.slab = std::move(*slab);
    std::memcpy(chunk.slab.data(), &h, sizeof(h));
    if (!recs.empty()) std::memcpy(chunk.slab.data() + 48u, recs.data(), recBytes);
    if (!arena.empty()) std::memcpy(chunk.slab.data() + payOff, arena.data(), arena.size());
    chunk.chunkSeqId = seq;
    chunk.presentOrdinal = seq;
    chunk.recordCount = static_cast<uint32_t>(recs.size());
    chunk.handleCount = kHandleCount;
    chunk.hasPresent = hasPresent;
    chunk.sectionsValidated = true;
    return chunk;
  }
};

// Two-pixel symbolic surface memory (pixel 0 = partial/full region, pixel 1 = full-only region).
struct SurfaceMem {
  std::array<std::array<uint32_t, 2>, 2> color{};
  std::array<std::array<uint32_t, 2>, 2> depth{};
  std::array<std::array<uint32_t, 2>, 2> stencil{};
  std::array<bool, 2> colorDefined{false, false};
  std::array<bool, 2> depthDefined{false, false};
  std::array<bool, 2> stencilDefined{false, false};
  std::array<uint64_t, 2> occCount{};
};

// Clean-room serial D3D9 reference interpreter (no DAG, no elision, no skipping).
struct SerialD3D9Oracle {
  DirectEncodeState st{};
  SurfaceMem mem{};
  std::array<bool, 2> occActive{false, false};

  SerialD3D9Oracle() {
    st.bindToCurrentThread();
    st.renderTargets[0] = kHandles[kRt0Idx];
    st.depthStencil = kHandles[kDs0Idx];
    st.viewport = {0u, 0u, 64u, 64u, 0.0f, 1.0f};
    st.scissorRect = {0, 0, 64, 64};
    st.defaultBackbufferHandle = kHandles[kRt0Idx];
    st.autoDepthStencilHandle = kHandles[kDs1Idx];
    st.discardDepthStencilOnPresent = true;
  }

  void runChunk(const ValidatedWireChunk& chunk) {
    const auto bytes = std::span<const std::byte>(chunk.slab.data(), chunk.slab.size());
    const auto hdr = readObj<D9CCommandChunkWireHeader>(bytes);
    for (uint32_t i = 0u; i < hdr.recordCount; ++i) {
      const auto rec = readObj<D9CCommandChunkWireRecordHeader>(
          bytes, hdr.recordTableOffset + i * sizeof(D9CCommandChunkWireRecordHeader));
      const auto pay = bytes.subspan(hdr.payloadArenaOffset + rec.payloadOffset, rec.payloadSize);
      const auto kind = classifyDirectWireOpcode(rec.type);
      if (kind == DirectWireOpcodeClass::ApplyState || kind == DirectWireOpcodeClass::Draw) {
        st.applyValidatedSparseSections(pay, chunk.handles);
        if (kind == DirectWireOpcodeClass::Draw) {
          const auto dh = readObj<D9CCommandChunkWireDrawHeader>(pay);
          const uint32_t tag = dh.startVertex;
          for (uint32_t s = 0u; s < 4u; ++s) {
            const int idx = rtSlotForHandle(st.renderTargets[s]);
            if (idx < 0) continue;
            const uint32_t cweReg = (s == 0u)   ? core::RS_COLOR_WRITE_ENABLE
                                    : (s == 1u) ? core::RS_COLOR_WRITE_ENABLE1
                                    : (s == 2u) ? core::RS_COLOR_WRITE_ENABLE2
                                                : core::RS_COLOR_WRITE_ENABLE3;
            if ((st.renderStates[cweReg] & 0xfu) != 0u) {
              if (!mem.colorDefined[idx]) {
                mem.color[idx] = {tag ^ (s + 1u), tag + 3u};
              } else {
                mem.color[idx][0] = (mem.color[idx][0] * 31u) ^ tag ^ (s + 1u);
                mem.color[idx][1] = (mem.color[idx][1] * 17u) ^ (tag + 3u);
              }
              mem.colorDefined[idx] = true;
            }
          }
          const int dsIdx = dsSlotForHandle(st.depthStencil);
          if (dsIdx >= 0) {
            if (st.renderStates[core::RS_Z_ENABLE] != 0u &&
                st.renderStates[core::RS_Z_WRITE_ENABLE] != 0u) {
              if (!mem.depthDefined[dsIdx]) {
                mem.depth[dsIdx] = {tag, tag + 7u};
              } else {
                mem.depth[dsIdx][0] = (mem.depth[dsIdx][0] * 13u) ^ tag;
                mem.depth[dsIdx][1] = (mem.depth[dsIdx][1] * 19u) ^ (tag + 7u);
              }
              mem.depthDefined[dsIdx] = true;
            }
            if (drawWritesStencilState(st.renderStates[core::RS_STENCIL_ENABLE] != 0u,
                                       st.renderStates[core::RS_STENCIL_WRITEMASK],
                                       st.renderStates[core::RS_STENCIL_FAIL],
                                       st.renderStates[core::RS_STENCIL_ZFAIL],
                                       st.renderStates[core::RS_STENCIL_PASS],
                                       st.renderStates[core::RS_TWO_SIDED_STENCIL_MODE] != 0u,
                                       st.renderStates[core::RS_STENCIL_CCW_FAIL],
                                       st.renderStates[core::RS_STENCIL_CCW_ZFAIL],
                                       st.renderStates[core::RS_STENCIL_CCW_PASS])) {
              if (!mem.stencilDefined[dsIdx]) {
                mem.stencil[dsIdx] = {tag, tag + 11u};
              } else {
                mem.stencil[dsIdx][0] = (mem.stencil[dsIdx][0] * 29u) ^ tag;
                mem.stencil[dsIdx][1] = (mem.stencil[dsIdx][1] * 37u) ^ (tag + 11u);
              }
              mem.stencilDefined[dsIdx] = true;
            }
          }
          for (uint32_t q = 0u; q < 2u; ++q) {
            if (occActive[q]) ++mem.occCount[q];
          }
        }
      } else if (kind == DirectWireOpcodeClass::Clear) {
        const auto cl = readObj<D9CCommandChunkWireClear>(pay);
        const bool full = (cl.rectCount == 0u) && st.viewport.width >= 64u;
        if (cl.flags & 1u) {
          for (auto rt : st.renderTargets) {
            const int idx = rtSlotForHandle(rt);
            if (idx < 0) continue;
            mem.color[idx][0] = cl.colorARGB;
            if (full) {
              mem.color[idx][1] = cl.colorARGB;
              mem.colorDefined[idx] = true;
            }
          }
        }
        const int dsIdx = dsSlotForHandle(st.depthStencil);
        if (dsIdx >= 0) {
          if (cl.flags & 2u) {
            uint32_t zBits = 0u;
            std::memcpy(&zBits, &cl.z, sizeof(zBits));
            mem.depth[dsIdx][0] = zBits;
            if (full) {
              mem.depth[dsIdx][1] = zBits;
              mem.depthDefined[dsIdx] = true;
            }
          }
          if (cl.flags & 4u) {
            mem.stencil[dsIdx][0] = cl.stencil;
            if (full) {
              mem.stencil[dsIdx][1] = cl.stencil;
              mem.stencilDefined[dsIdx] = true;
            }
          }
        }
      } else if (kind == DirectWireOpcodeClass::Query) {
        const auto qi = readObj<D9CCommandChunkWireQueryIssue>(pay);
        if (qi.queryHandleIndex < chunk.handles.size()) {
          const int qIdx = querySlotForHandle(chunk.handles[qi.queryHandleIndex].handle);
          if (qIdx >= 0) {
            if (qi.flags & 2u) occActive[qIdx] = true;
            if (qi.flags & 1u) occActive[qIdx] = false;
          }
        }
      } else if (kind == DirectWireOpcodeClass::SurfaceOp) {
        if (rec.type == D9C_COMMAND_RECORD_COLOR_FILL) {
          const auto cf = readObj<D9CCommandChunkWireColorFill>(pay);
          if (cf.surfaceHandleIndex < chunk.handles.size()) {
            const int idx = rtSlotForHandle(chunk.handles[cf.surfaceHandleIndex].handle);
            if (idx >= 0) {
              mem.color[idx][0] = cf.colorARGB;
              if (!cf.hasRect) {
                mem.color[idx][1] = cf.colorARGB;
                mem.colorDefined[idx] = true;
              }
            }
          }
        } else if (rec.type == D9C_COMMAND_RECORD_STRETCH_RECT) {
          const auto sr = readObj<D9CCommandChunkWireStretchRect>(pay);
          if (sr.srcHandleIndex < chunk.handles.size() &&
              sr.dstHandleIndex < chunk.handles.size()) {
            const int srcIdx = rtSlotForHandle(chunk.handles[sr.srcHandleIndex].handle);
            const int dstIdx = rtSlotForHandle(chunk.handles[sr.dstHandleIndex].handle);
            if (srcIdx >= 0 && dstIdx >= 0 && srcIdx != dstIdx) {
              mem.color[dstIdx][0] = mem.color[srcIdx][0];
              if (!sr.hasDstRect) {
                mem.color[dstIdx][1] = mem.color[srcIdx][1];
                mem.colorDefined[dstIdx] = mem.colorDefined[srcIdx];
              } else if (!mem.colorDefined[srcIdx]) {
                mem.colorDefined[dstIdx] = false;
              }
            }
          }
        }
      } else if (kind == DirectWireOpcodeClass::Present) {
        // DS1 is autoDepthStencil with discardDepthStencilOnPresent = true.
        mem.depthDefined[1] = false;
        mem.stencilDefined[1] = false;
      }
    }
  }
};

// Metal 4 TBDR simulator backend wired directly to DirectMetalEncoder.
class TbdrSimBackend final : public DirectMetalBackendOps {
public:
  SurfaceMem mem{};
  // undefinedAspectMask: bit 0=color, bit 1=depth, bit 2=stencil (starts 0x7 like TBDR pool)
  std::array<uint8_t, 2> rtUndef{1u, 1u};
  std::array<uint8_t, 2> dsUndef{6u, 6u};
  std::array<bool, 2> occActive{false, false};

  // Active physical render pass state
  bool passOpen = false;
  std::array<core::Handle, 4> openRts{};
  std::array<bool, 4> openColorAttached{};
  std::array<bool, 4> openColorEagerDiscard{};
  std::array<bool, 4> openColorPendingStore{};
  std::array<std::array<uint32_t, 2>, 2> tileColor{};
  core::Handle openDs{};
  bool openDepthAttached = false;
  bool openStencilAttached = false;
  bool openDepthEagerDiscard = false;
  bool openStencilEagerDiscard = false;
  bool openDepthPendingStore = false;
  bool openStencilPendingStore = false;
  bool openStencilUndefinedAtOpen = false;
  bool openPassWroteStencil = false;
  std::array<uint32_t, 2> tileDepth{};
  std::array<uint32_t, 2> tileStencil{};

  // Error latch & scenario counters
  std::array<bool, 2> trueColorDefined{false, false};
  std::array<bool, 2> trueDepthDefined{false, false};
  std::array<bool, 2> trueStencilDefined{false, false};
  uint32_t errorCode = 0u;
  uint64_t reopenAfterColorStrip = 0u;
  uint64_t deferredUnwrittenStencilElided = 0u;
  uint64_t stencilWrittenThenPreserved = 0u;
  uint64_t occlusionDrawsPreserved = 0u;
  uint64_t liveClearsPreserved = 0u;
  uint8_t prevClosedOmittedColorMask = 0u;

  bool supportsInPassQueries() const noexcept override { return true; }
  bool supportsDeadClearElision() const noexcept override { return true; }
  bool preservesMetal4TablesOnPassOpen() const noexcept override { return true; }
  bool hasActiveOcclusionQuery() const noexcept override { return occActive[0] || occActive[1]; }

  std::uint64_t resolveOwningTextureId(core::Handle h) const override { return h.value; }
  bool resolveSurfaceIsDiscardable(core::Handle surface) const override {
    return surface.value == kHandles[kDs1Idx].value;
  }
  std::uint8_t resolveSurfaceCrossFrameDiscardMask(core::Handle surface) const override {
    return resolveSurfaceIsDiscardable(surface) ? static_cast<uint8_t>(2u | 4u) : 0u;
  }
  bool resolveSampledTextureIsWritable(core::Handle tex) const override { return tex.value != 0u; }

  PendingClearEligibilityInput resolveAttachmentClearFacts(const std::array<core::Handle, 4>& rts,
                                                           core::Handle ds,
                                                           std::uint32_t clearFlags,
                                                           const D9CViewport& vp, const D9CRect&,
                                                           bool) const override {
    PendingClearEligibilityInput f{};
    f.requestedAspects = static_cast<uint8_t>(clearFlags & 7u);
    f.viewportCoversAttachment = (vp.x == 0u && vp.y == 0u && vp.width >= 64u && vp.height >= 64u);
    f.scissorEnabled = false;
    f.scissorCoversAttachment = true;
    f.preservesUnclearedAspects = true;
    for (auto rt : rts) {
      if (rt) f.backingPresentAspects |= 1u;
    }
    if (ds) f.backingPresentAspects |= 6u;
    return f;
  }

  bool openRenderPass(const std::array<core::Handle, 4>& rts, core::Handle ds,
                      const PendingClearState* pendingClear, ActivePassWriteTextures& writesOut,
                      std::uint8_t eagerDiscardAspects = 0u, bool deferDsStore = false) override {
    PassDagHints fallback{};
    fallback.dsDiscardMask = eagerDiscardAspects;
    fallback.deferDsStore = deferDsStore;
    OpenedPassAttachments ignored{};
    return openRenderPassWithHints(rts, ds, pendingClear, writesOut, fallback, ignored);
  }

  bool openRenderPassWithHints(const std::array<core::Handle, 4>& rts, core::Handle ds,
                               const PendingClearState* clear, ActivePassWriteTextures& writesOut,
                               const PassDagHints& hints,
                               OpenedPassAttachments& attached) override {
    if (passOpen) {
      errorCode = 10u;
      return false;
    }
    writesOut = {};
    attached = {};
    uint8_t presentColorMask = 0u;
    uint8_t clearedColorMask = 0u;
    for (size_t i = 0u; i < 4u; ++i) {
      if (!rts[i]) continue;
      presentColorMask |= static_cast<uint8_t>(1u << i);
      if (writesOut.count < writesOut.owningTextures.size()) {
        writesOut.owningTextures[writesOut.count++] = resolveOwningTextureId(rts[i]);
      }
      if (clear && (clear->aspects & 1u) != 0u && clear->renderTargets[i] == rts[i]) {
        clearedColorMask |= static_cast<uint8_t>(1u << i);
      }
    }
    const bool hasBoundColor = (presentColorMask != 0u);
    const bool willHaveColor =
        (presentColorMask & (hints.valid ? (hints.colorWrittenMask | clearedColorMask) : 0xfu)) !=
        0u;

    openDs = ds;
    openDepthAttached = openStencilAttached = false;
    openDepthEagerDiscard = openStencilEagerDiscard = false;
    openDepthPendingStore = openStencilPendingStore = false;
    openStencilUndefinedAtOpen = false;
    openPassWroteStencil = false;

    const int dsIdx = dsSlotForHandle(ds);
    if (dsIdx >= 0) {
      const bool match = clear && clear->depthStencil == ds;
      const bool clearD = match && ((clear->aspects & 2u) != 0u);
      const bool clearS = match && ((clear->aspects & 4u) != 0u);
      const bool omitD = hints.valid && !hints.passUsesDepth && !clearD &&
                         (willHaveColor || hints.passUsesStencil || clearS);
      if (!omitD) {
        openDepthAttached = true;
        openDepthEagerDiscard = (hints.dsDiscardMask & 2u) != 0u;
        openDepthPendingStore = hints.deferDsStore && !openDepthEagerDiscard;
        if (clearD) {
          uint32_t zBits = 0u;
          std::memcpy(&zBits, &clear->z, sizeof(zBits));
          tileDepth = {zBits, zBits};
          trueDepthDefined[dsIdx] = true;
          ++liveClearsPreserved;
        } else if ((dsUndef[dsIdx] & 2u) != 0u) {
          if (trueDepthDefined[dsIdx]) {
            errorCode = 19u;  // DontCare load on defined depth!
            return false;
          }
          tileDepth = {kPoison, kPoison};
        } else {
          if (trueDepthDefined[dsIdx] &&
              (mem.depth[dsIdx][0] == kPoison || mem.depth[dsIdx][1] == kPoison)) {
            errorCode = 21u;  // Loaded poisoned depth!
            return false;
          }
          tileDepth = mem.depth[dsIdx];
        }
        if (!openDepthPendingStore) {
          if (openDepthEagerDiscard)
            dsUndef[dsIdx] |= 2u;
          else
            dsUndef[dsIdx] &= static_cast<uint8_t>(~2u);
        }
      }
      const bool omitS =
          hints.valid && !hints.passUsesStencil && !clearS && (willHaveColor || openDepthAttached);
      if (!omitS) {
        openStencilAttached = true;
        const bool stencilUndefBefore = (dsUndef[dsIdx] & 4u) != 0u;
        openStencilUndefinedAtOpen = stencilUndefBefore;
        openPassWroteStencil = clearS;
        const bool unwrittenElide =
            canElideUnwrittenStencil(true, stencilUndefBefore, clearS, hints.valid,
                                     hints.passWritesStencil, hints.openAtChunkEnd);
        if (unwrittenElide) {
          if (trueStencilDefined[dsIdx]) {
            errorCode = 18u;  // Unwritten-stencil elision fired on defined stencil!
            return false;
          }
          openStencilEagerDiscard = true;
          openStencilPendingStore = false;
          tileStencil = {kPoison, kPoison};
          attached.unwrittenStencilElided = true;
          dsUndef[dsIdx] |= 4u;
        } else {
          openStencilEagerDiscard = (hints.dsDiscardMask & 4u) != 0u;
          openStencilPendingStore = hints.deferDsStore && !openStencilEagerDiscard;
          if (clearS) {
            tileStencil = {clear->stencil, clear->stencil};
            trueStencilDefined[dsIdx] = true;
            ++liveClearsPreserved;
          } else if (stencilUndefBefore) {
            if (trueStencilDefined[dsIdx]) {
              errorCode = 17u;  // DontCare stencil load on defined stencil!
              return false;
            }
            tileStencil = {kPoison, kPoison};
          } else {
            if (trueStencilDefined[dsIdx] &&
                (mem.stencil[dsIdx][0] == kPoison || mem.stencil[dsIdx][1] == kPoison)) {
              errorCode = 22u;  // Loaded poisoned stencil!
              return false;
            }
            tileStencil = mem.stencil[dsIdx];
          }
          if (!openStencilPendingStore) {
            if (openStencilEagerDiscard)
              dsUndef[dsIdx] |= 4u;
            else
              dsUndef[dsIdx] &= static_cast<uint8_t>(~4u);
          }
        }
      }
      if ((openDepthAttached || openStencilAttached) &&
          writesOut.count < writesOut.owningTextures.size()) {
        writesOut.owningTextures[writesOut.count++] = resolveOwningTextureId(ds);
      }
      attached.depth = openDepthAttached;
      attached.stencil = openStencilAttached;
      attached.supportedDsMask = 6u;
    }

    const uint8_t stripMask =
        computePassColorStripMask(true, hints.valid, presentColorMask, hints.colorWrittenMask,
                                  clearedColorMask, openDepthAttached || openStencilAttached);
    attached.omittedColorMask = stripMask;
    if (prevClosedOmittedColorMask != 0u &&
        (prevClosedOmittedColorMask & (presentColorMask & ~stripMask)) != 0u) {
      ++reopenAfterColorStrip;
    }
    prevClosedOmittedColorMask = 0u;

    openRts = rts;
    openColorAttached = {};
    openColorEagerDiscard = {};
    openColorPendingStore = {};
    for (size_t i = 0u; i < 4u; ++i) {
      const int idx = rtSlotForHandle(rts[i]);
      if (idx < 0) continue;
      const uint8_t bit = static_cast<uint8_t>(1u << i);
      if ((stripMask & bit) != 0u) {
        continue;  // Stripped by Rule H/G: no Load, no Store, no PSO color format!
      }
      openColorAttached[i] = true;
      const bool clearing = (clearedColorMask & bit) != 0u;
      const bool discardC = (hints.colorDiscardMask & bit) != 0u;
      const bool deferC = !discardC && ((hints.deferColorStoreMask & bit) != 0u);
      openColorEagerDiscard[i] = discardC;
      openColorPendingStore[i] = deferC;
      if (discardC) attached.eagerColorMask |= bit;
      if (deferC) attached.pendingColorMask |= bit;
      if (clearing) {
        tileColor[idx] = {clear->colorARGB, clear->colorARGB};
        trueColorDefined[idx] = true;
        ++liveClearsPreserved;
      } else if ((rtUndef[idx] & 1u) != 0u) {
        if (trueColorDefined[idx]) {
          errorCode = 16u;  // DontCare color load on defined color!
          return false;
        }
        tileColor[idx] = {kPoison, kPoison};
      } else {
        if (trueColorDefined[idx] &&
            (mem.color[idx][0] == kPoison || mem.color[idx][1] == kPoison)) {
          errorCode = 20u;  // Loaded poisoned color!
          return false;
        }
        tileColor[idx] = mem.color[idx];
      }
      if (!deferC) {
        if (discardC)
          rtUndef[idx] |= 1u;
        else
          rtUndef[idx] &= static_cast<uint8_t>(~1u);
      }
    }

    const bool anyAttached =
        (presentColorMask & ~stripMask) != 0u || openDepthAttached || openStencilAttached;
    if (!anyAttached && (hasBoundColor || dsIdx >= 0)) {
      errorCode = 11u;  // Attachmentless Metal pass!
      return false;
    }
    passOpen = true;
    return true;
  }

  void closeRenderPass() override {
    closeRenderPassWithDiscard(0u, 0u, perf::EncoderSplitReason::Final);
  }

  void closeRenderPassWithDiscard(std::uint8_t discardAspects, std::uint8_t colorDiscardMask,
                                  perf::EncoderSplitReason) override {
    if (!passOpen) return;
    uint8_t omitted = 0u;
    for (size_t i = 0u; i < 4u; ++i) {
      const int idx = rtSlotForHandle(openRts[i]);
      if (idx < 0) continue;
      if (!openColorAttached[i]) {
        omitted |= static_cast<uint8_t>(1u << i);
        continue;
      }
      const uint8_t bit = static_cast<uint8_t>(1u << i);
      const bool discardC =
          openColorPendingStore[i] ? ((colorDiscardMask & bit) != 0u) : openColorEagerDiscard[i];
      if (discardC) {
        mem.color[idx] = {kPoison, kPoison};
        rtUndef[idx] |= 1u;
      } else {
        mem.color[idx] = tileColor[idx];
        rtUndef[idx] &= static_cast<uint8_t>(~1u);
      }
    }
    prevClosedOmittedColorMask = omitted;
    const int dsIdx = dsSlotForHandle(openDs);
    if (dsIdx >= 0) {
      if (openDepthAttached) {
        const bool discardD =
            openDepthPendingStore ? ((discardAspects & 2u) != 0u) : openDepthEagerDiscard;
        if (discardD) {
          mem.depth[dsIdx] = {kPoison, kPoison};
          dsUndef[dsIdx] |= 2u;
        } else {
          mem.depth[dsIdx] = tileDepth;
          dsUndef[dsIdx] &= static_cast<uint8_t>(~2u);
        }
      }
      if (openStencilAttached) {
        const bool unwrittenDeferred =
            openStencilPendingStore && canElideDeferredUnwrittenStencil(
                                           true, openStencilUndefinedAtOpen, openPassWroteStencil);
        if (unwrittenDeferred && (discardAspects & 4u) == 0u) {
          ++deferredUnwrittenStencilElided;
        }
        const bool discardS = openStencilPendingStore
                                  ? (((discardAspects & 4u) != 0u) || unwrittenDeferred)
                                  : openStencilEagerDiscard;
        if (discardS) {
          mem.stencil[dsIdx] = {kPoison, kPoison};
          dsUndef[dsIdx] |= 4u;
        } else {
          mem.stencil[dsIdx] = tileStencil;
          dsUndef[dsIdx] &= static_cast<uint8_t>(~4u);
        }
      }
    }
    passOpen = false;
  }

  bool emitImmediateClear(const D9CCommandChunkWireClear& cl, std::span<const D9CRect>,
                          const std::array<core::Handle, 4>& rts, core::Handle ds,
                          const D9CViewport& vp, const D9CRect&, bool) override {
    const bool full = (cl.rectCount == 0u) && vp.width >= 64u;
    if (cl.flags & 1u) {
      for (auto rt : rts) {
        const int idx = rtSlotForHandle(rt);
        if (idx < 0) continue;
        if (!full && trueColorDefined[idx] && mem.color[idx][1] == kPoison) {
          errorCode = 23u;
          return false;
        }
        mem.color[idx][0] = cl.colorARGB;
        if (full) {
          mem.color[idx][1] = cl.colorARGB;
          trueColorDefined[idx] = true;
        }
        rtUndef[idx] &= static_cast<uint8_t>(~1u);
      }
    }
    const int dsIdx = dsSlotForHandle(ds);
    if (dsIdx >= 0) {
      if (cl.flags & 2u) {
        uint32_t zBits = 0u;
        std::memcpy(&zBits, &cl.z, sizeof(zBits));
        if (!full && trueDepthDefined[dsIdx] && mem.depth[dsIdx][1] == kPoison) {
          errorCode = 24u;
          return false;
        }
        mem.depth[dsIdx][0] = zBits;
        if (full) {
          mem.depth[dsIdx][1] = zBits;
          trueDepthDefined[dsIdx] = true;
        }
        dsUndef[dsIdx] &= static_cast<uint8_t>(~2u);
      }
      if (cl.flags & 4u) {
        if (!full && trueStencilDefined[dsIdx] && mem.stencil[dsIdx][1] == kPoison) {
          errorCode = 25u;
          return false;
        }
        mem.stencil[dsIdx][0] = cl.stencil;
        if (full) {
          mem.stencil[dsIdx][1] = cl.stencil;
          trueStencilDefined[dsIdx] = true;
        }
        dsUndef[dsIdx] &= static_cast<uint8_t>(~4u);
      }
    }
    return true;
  }

  bool flushDirtyBindingsAndDraw(DirectEncodeState& s, std::uint32_t,
                                 const D9CCommandChunkWireDrawHeader& d,
                                 std::span<const DirectWireHandleRef>,
                                 std::span<const DirectWireBufferSnapshot>,
                                 const DirectUpData&) override {
    if (!passOpen) {
      errorCode = 30u;
      return false;
    }
    // Check sampled texture is not poisoned (if defined).
    if (s.textures[0]) {
      const int rtIdx = rtSlotForHandle(s.textures[0]);
      if (rtIdx >= 0 && trueColorDefined[rtIdx] &&
          (mem.color[rtIdx][0] == kPoison || mem.color[rtIdx][1] == kPoison)) {
        errorCode = 31u;
        return false;
      }
      const int dsIdx = dsSlotForHandle(s.textures[0]);
      if (dsIdx >= 0 && trueDepthDefined[dsIdx] &&
          (mem.depth[dsIdx][0] == kPoison || mem.depth[dsIdx][1] == kPoison)) {
        errorCode = 32u;
        return false;
      }
    }
    const uint32_t tag = d.startVertex;
    bool wroteColor = false;
    for (uint32_t slot = 0u; slot < 4u; ++slot) {
      const int idx = rtSlotForHandle(s.renderTargets[slot]);
      if (idx < 0) continue;
      const uint32_t cweReg = (slot == 0u)   ? core::RS_COLOR_WRITE_ENABLE
                              : (slot == 1u) ? core::RS_COLOR_WRITE_ENABLE1
                              : (slot == 2u) ? core::RS_COLOR_WRITE_ENABLE2
                                             : core::RS_COLOR_WRITE_ENABLE3;
      if ((s.renderStates[cweReg] & 0xfu) != 0u) {
        if (!openColorAttached[slot]) {
          errorCode = 33u;  // Rule H violation: wrote color to stripped attachment!
          return false;
        }
        if (!trueColorDefined[idx] || tileColor[idx][0] == kPoison) {
          tileColor[idx] = {tag ^ (slot + 1u), tag + 3u};
        } else {
          tileColor[idx][0] = (tileColor[idx][0] * 31u) ^ tag ^ (slot + 1u);
          tileColor[idx][1] = (tileColor[idx][1] * 17u) ^ (tag + 3u);
        }
        trueColorDefined[idx] = true;
        wroteColor = true;
      }
    }
    bool wroteDepth = false;
    bool wroteStencil = false;
    const int dsIdx = dsSlotForHandle(s.depthStencil);
    if (dsIdx >= 0) {
      const bool usesDepth =
          s.renderStates[core::RS_Z_ENABLE] != 0u &&
          (s.renderStates[core::RS_Z_WRITE_ENABLE] != 0u || s.renderStates[core::RS_Z_FUNC] != 8u);
      if (usesDepth && !openDepthAttached) {
        errorCode = 34u;  // Depth used without attachment!
        return false;
      }
      if (s.renderStates[core::RS_Z_ENABLE] != 0u &&
          s.renderStates[core::RS_Z_WRITE_ENABLE] != 0u) {
        if (!trueDepthDefined[dsIdx] || tileDepth[0] == kPoison) {
          tileDepth = {tag, tag + 7u};
        } else {
          tileDepth[0] = (tileDepth[0] * 13u) ^ tag;
          tileDepth[1] = (tileDepth[1] * 19u) ^ (tag + 7u);
        }
        trueDepthDefined[dsIdx] = true;
        wroteDepth = true;
      }
      const bool stEn = s.renderStates[core::RS_STENCIL_ENABLE] != 0u;
      if (stEn && !openStencilAttached) {
        errorCode = 35u;  // Stencil used without attachment!
        return false;
      }
      if (stEn && trueStencilDefined[dsIdx] &&
          (tileStencil[0] == kPoison || tileStencil[1] == kPoison)) {
        errorCode = 36u;  // Stencil read observed poison after stencil was defined!
        return false;
      }
      if (stEn && trueStencilDefined[dsIdx] && tileStencil[0] != kPoison) {
        ++stencilWrittenThenPreserved;
      }
      if (drawWritesStencilState(
              stEn, s.renderStates[core::RS_STENCIL_WRITEMASK],
              s.renderStates[core::RS_STENCIL_FAIL], s.renderStates[core::RS_STENCIL_ZFAIL],
              s.renderStates[core::RS_STENCIL_PASS],
              s.renderStates[core::RS_TWO_SIDED_STENCIL_MODE] != 0u,
              s.renderStates[core::RS_STENCIL_CCW_FAIL], s.renderStates[core::RS_STENCIL_CCW_ZFAIL],
              s.renderStates[core::RS_STENCIL_CCW_PASS])) {
        if (!trueStencilDefined[dsIdx] || tileStencil[0] == kPoison) {
          tileStencil = {tag, tag + 11u};
        } else {
          tileStencil[0] = (tileStencil[0] * 29u) ^ tag;
          tileStencil[1] = (tileStencil[1] * 37u) ^ (tag + 11u);
        }
        trueStencilDefined[dsIdx] = true;
        openPassWroteStencil = true;
        wroteStencil = true;
      }
    }
    for (uint32_t q = 0u; q < 2u; ++q) {
      if (occActive[q]) {
        ++mem.occCount[q];
        if (!wroteColor && !wroteDepth && !wroteStencil) ++occlusionDrawsPreserved;
      }
    }
    s.stateDirty = s.encoderDirty = DirectDirtyMask::None;
    return true;
  }

  bool emitSurfaceOp(std::uint32_t type, std::span<const std::byte> pay,
                     std::span<const DirectWireHandleRef> handles,
                     const DirectUpdateTextureDirtySnapshot* = nullptr) override {
    if (type == D9C_COMMAND_RECORD_COLOR_FILL) {
      const auto cf = readObj<D9CCommandChunkWireColorFill>(pay);
      if (cf.surfaceHandleIndex < handles.size()) {
        const int idx = rtSlotForHandle(handles[cf.surfaceHandleIndex].handle);
        if (idx >= 0) {
          if (cf.hasRect && trueColorDefined[idx] && mem.color[idx][1] == kPoison) {
            errorCode = 40u;
            return false;
          }
          mem.color[idx][0] = cf.colorARGB;
          if (!cf.hasRect) {
            mem.color[idx][1] = cf.colorARGB;
            trueColorDefined[idx] = true;
          }
          rtUndef[idx] &= static_cast<uint8_t>(~1u);
        }
      }
    } else if (type == D9C_COMMAND_RECORD_STRETCH_RECT) {
      const auto sr = readObj<D9CCommandChunkWireStretchRect>(pay);
      if (sr.srcHandleIndex < handles.size() && sr.dstHandleIndex < handles.size()) {
        const int srcIdx = rtSlotForHandle(handles[sr.srcHandleIndex].handle);
        const int dstIdx = rtSlotForHandle(handles[sr.dstHandleIndex].handle);
        if (srcIdx >= 0 && dstIdx >= 0 && srcIdx != dstIdx) {
          if (trueColorDefined[srcIdx] &&
              (mem.color[srcIdx][0] == kPoison || mem.color[srcIdx][1] == kPoison)) {
            errorCode = 41u;
            return false;
          }
          mem.color[dstIdx][0] = mem.color[srcIdx][0];
          if (!sr.hasDstRect) {
            mem.color[dstIdx][1] = mem.color[srcIdx][1];
            trueColorDefined[dstIdx] = trueColorDefined[srcIdx];
          } else if (!trueColorDefined[srcIdx]) {
            trueColorDefined[dstIdx] = false;
          }
          rtUndef[dstIdx] &= static_cast<uint8_t>(~1u);
        }
      }
    }
    return true;
  }

  bool emitQueryIssue(std::span<const std::byte> pay, std::span<const DirectWireHandleRef> handles,
                      std::uint64_t) override {
    const auto qi = readObj<D9CCommandChunkWireQueryIssue>(pay);
    if (qi.queryHandleIndex < handles.size()) {
      const int qIdx = querySlotForHandle(handles[qi.queryHandleIndex].handle);
      if (qIdx >= 0) {
        if (qi.flags & 2u) occActive[qIdx] = true;
        if (qi.flags & 1u) occActive[qIdx] = false;
      }
    }
    return true;
  }

  InPassQueryResult tryEmitInPassQueryIssue(std::span<const std::byte> pay,
                                            std::span<const DirectWireHandleRef> handles,
                                            std::uint64_t seq) override {
    return emitQueryIssue(pay, handles, seq) ? InPassQueryResult::Handled
                                             : InPassQueryResult::Failed;
  }

  bool emitReadback(std::span<const std::byte>, std::span<const DirectWireHandleRef>) override {
    return true;
  }

  bool emitPresentTail(std::span<const std::byte> pay, std::span<const DirectWireHandleRef> handles,
                       std::uint64_t, std::uint64_t) override {
    const auto pr = readObj<D9CCommandChunkWirePresent>(pay);
    if (pr.sourceHandleIndex < handles.size()) {
      const int idx = rtSlotForHandle(handles[pr.sourceHandleIndex].handle);
      if (idx >= 0 && trueColorDefined[idx] &&
          (mem.color[idx][0] == kPoison || mem.color[idx][1] == kPoison)) {
        errorCode = 42u;
        return false;
      }
    }
    return true;
  }

  void notifyPresentDiscard(core::Handle autoDs, bool, bool discardDs) override {
    if (discardDs) {
      const int dsIdx = dsSlotForHandle(autoDs);
      if (dsIdx >= 0) {
        dsUndef[dsIdx] |= 6u;
        trueDepthDefined[dsIdx] = false;
        trueStencilDefined[dsIdx] = false;
      }
    }
  }

  bool commitSubCommandBuffer(bool, std::uint64_t, bool, std::uint64_t) override { return true; }
  bool drainCommittedPrefixFence() override { return true; }
};

void initEncoderDefaults(DirectEncodeState& s) {
  DirectEncodeDefaults defs{};
  defs.renderTarget0 = kHandles[kRt0Idx];
  defs.depthStencil = kHandles[kDs0Idx];
  defs.viewport = {0u, 0u, 64u, 64u, 0.0f, 1.0f};
  defs.scissorRect = {0, 0, 64, 64};
  defs.zEnable = true;
  defs.discardDepthStencilOnPresent = true;
  defs.discardBackbufferOnPresent = true;
  s.applyDefaults(defs);
  s.autoDepthStencilHandle = kHandles[kDs1Idx];
}

}  // namespace

extern "C" Dxmt9PassRulesResult dxmt9_ephyra_pass_elision_rules(
    const Dxmt9PassRulesCommand* commands, size_t count) {
  Dxmt9PassRulesResult out{};
  if ((!commands && count > 0u) || count > 2048u) {
    out.error = 1u;
    return out;
  }

  // Partition commands into chunks (delimited by op == 8).
  std::vector<WireChunkSpec> chunkSpecs;
  chunkSpecs.emplace_back();
  for (size_t idx = 0u; idx < count; ++idx) {
    const auto& c = commands[idx];
    auto& cur = chunkSpecs.back();
    switch (c.op) {
      case 0u: {  // Bind RT0 (a%2), RT1 (b: 0=null,1=RT0,2=RT1), DS (c: 0=DS0,1=DS1,2=null)
        std::vector<WireSection> secs;
        const uint32_t rt0 = (c.a % 2u) == 0u ? kRt0Idx : kRt1Idx;
        const uint32_t rt1 = (c.b == 0u)   ? D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX
                             : (c.b == 1u) ? kRt0Idx
                                           : kRt1Idx;
        std::array<D9CCommandChunkWireRenderTargetBinding, 2> rtb{
            D9CCommandChunkWireRenderTargetBinding{0u, 1u, rt0, 0u},
            D9CCommandChunkWireRenderTargetBinding{1u, 1u, rt1, 0u},
        };
        WireSection rtSec{D9C_COMMAND_CHUNK_SECTION_RENDER_TARGET, sizeof(rtb[0]), 2u, {}};
        appendObj(rtSec.bytes, rtb);
        secs.push_back(std::move(rtSec));
        const uint32_t dsIdx = (c.c == 0u)   ? kDs0Idx
                               : (c.c == 1u) ? kDs1Idx
                                             : D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX;
        secs.push_back(makeSection(D9C_COMMAND_CHUNK_SECTION_DEPTH_STENCIL,
                                   D9CCommandChunkWireDepthStencilBinding{1u, dsIdx}));
        cur.addRecord(D9C_COMMAND_RECORD_APPLY_STATE, buildDrawPayload(0u, std::move(secs)));
        break;
      }
      case 1u: {  // Set RenderStates: a=cwe0, b=cwe1, c=zEn|(zWr<<1)|(stEn<<2)|(stWr<<3)|(stOp<<4)|(srgb<<5)|(zFuncAlways<<6)
        std::array<D9CCommandChunkWireRenderState, 9> rs{
            D9CCommandChunkWireRenderState{core::RS_COLOR_WRITE_ENABLE, c.a & 0xfu},
            D9CCommandChunkWireRenderState{core::RS_COLOR_WRITE_ENABLE1, c.b & 0xfu},
            D9CCommandChunkWireRenderState{core::RS_Z_ENABLE, (c.c & 1u) ? 1u : 0u},
            D9CCommandChunkWireRenderState{core::RS_Z_WRITE_ENABLE, (c.c & 2u) ? 1u : 0u},
            D9CCommandChunkWireRenderState{core::RS_Z_FUNC, (c.c & 64u) ? 8u : 2u},
            D9CCommandChunkWireRenderState{core::RS_STENCIL_ENABLE, (c.c & 4u) ? 1u : 0u},
            D9CCommandChunkWireRenderState{core::RS_STENCIL_WRITEMASK, (c.c & 8u) ? 0xffu : 0u},
            D9CCommandChunkWireRenderState{core::RS_STENCIL_PASS, (c.c & 16u) ? 3u : 1u},
            D9CCommandChunkWireRenderState{core::RS_SRGB_WRITE_ENABLE, (c.c & 32u) ? 1u : 0u},
        };
        WireSection sec{D9C_COMMAND_CHUNK_SECTION_RENDER_STATE,
                        sizeof(rs[0]),
                        static_cast<uint32_t>(rs.size()),
                        {}};
        appendObj(sec.bytes, rs);
        cur.addRecord(D9C_COMMAND_RECORD_APPLY_STATE, buildDrawPayload(0u, {std::move(sec)}));
        break;
      }
      case 2u: {  // Bind Texture 0: a = 0(null), 1(RT0), 2(RT1), 3(DS0), 4(DS1)
        const uint32_t texIdx =
            (c.a == 0u || c.a > 4u) ? D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX : (c.a - 1u);
        cur.addRecord(
            D9C_COMMAND_RECORD_APPLY_STATE,
            buildDrawPayload(0u,
                             {makeSection(D9C_COMMAND_CHUNK_SECTION_TEXTURE,
                                          D9CCommandChunkWireTextureBinding{0u, 1u, texIdx, 0u})}));
        break;
      }
      case 3u: {  // Draw
        cur.addRecord(D9C_COMMAND_RECORD_DRAW_PRIMITIVE, buildDrawPayload(c.value | 1u, {}));
        break;
      }
      case 4u: {  // Clear: a=aspects(1..7), b=partial(0/1), value=clearVal
        const uint32_t aspects = (c.a & 7u) ? (c.a & 7u) : 1u;
        const bool partial = (c.b != 0u);
        std::vector<std::byte> pay;
        D9CCommandChunkWireClear cl{
            aspects,
            c.value,
            static_cast<float>((c.value & 0xffu) + 1u) / 256.0f,
            c.value & 0xffu,
            partial ? 1u : 0u,
            partial ? static_cast<uint32_t>(sizeof(D9CCommandChunkWireClear)) : 0u};
        appendObj(pay, cl);
        if (partial) appendObj(pay, D9CRect{0, 0, 32, 32});
        cur.addRecord(D9C_COMMAND_RECORD_CLEAR, pay);
        break;
      }
      case 5u: {  // QueryIssue: a=qIdx(0/1), b=flags(2=BEGIN, 1=END)
        std::vector<std::byte> pay;
        const uint32_t qh = (c.a & 1u) ? kQ1Idx : kQ0Idx;
        appendObj(pay, D9CCommandChunkWireQueryIssue{qh, (c.b & 2u) ? 2u : 1u});
        cur.addRecord(D9C_COMMAND_RECORD_QUERY_ISSUE, pay);
        break;
      }
      case 6u: {  // SurfaceOp: a=0(ColorFill) / 1(StretchRect), b=dst(0/1), c=hasRect(0/1)
        std::vector<std::byte> pay;
        if ((c.a & 1u) == 0u) {
          D9CCommandChunkWireColorFill cf{};
          cf.surfaceHandleIndex = (c.b & 1u) ? kRt1Idx : kRt0Idx;
          cf.colorARGB = c.value;
          cf.hasRect = (c.c != 0u) ? 1u : 0u;
          cf.rect = {0, 0, 32, 32};
          appendObj(pay, cf);
          cur.addRecord(D9C_COMMAND_RECORD_COLOR_FILL, pay);
        } else {
          D9CCommandChunkWireStretchRect sr{};
          sr.srcHandleIndex = (c.b & 1u) ? kRt0Idx : kRt1Idx;
          sr.dstHandleIndex = (c.b & 1u) ? kRt1Idx : kRt0Idx;
          sr.hasDstRect = (c.c != 0u) ? 1u : 0u;
          sr.dstRect = {0, 0, 32, 32};
          appendObj(pay, sr);
          cur.addRecord(D9C_COMMAND_RECORD_STRETCH_RECT, pay);
        }
        break;
      }
      case 7u: {  // Present (source = RT0)
        std::vector<std::byte> pay;
        D9CCommandChunkWirePresent pr{};
        pr.sourceHandleIndex = kRt0Idx;
        appendObj(pay, pr);
        cur.addRecord(D9C_COMMAND_RECORD_PRESENT, pay);
        break;
      }
      case 8u: {  // CommitChunk: a=deferEndOfChunkClose(0/1)
        cur.deferEnd = (c.a != 0u);
        if (!cur.recs.empty()) chunkSpecs.emplace_back();
        break;
      }
      default:
        out.error = 1u;
        return out;
    }
  }
  while (!chunkSpecs.empty() && chunkSpecs.back().recs.empty()) {
    chunkSpecs.pop_back();
  }
  if (chunkSpecs.empty()) return out;

  DirectWireSlabPool pool{chunkSpecs.size() + 1u};
  std::vector<ValidatedWireChunk> chunks;
  chunks.reserve(chunkSpecs.size());
  for (size_t i = 0u; i < chunkSpecs.size(); ++i) {
    chunks.push_back(chunkSpecs[i].materialize(pool, i + 1u));
  }

  // Run independent serial reference oracle across all chunks.
  SerialD3D9Oracle ref{};
  for (const auto& ch : chunks) {
    ref.runChunk(ch);
  }

  // Warm run on independent encoder, then measured run with zero-allocation check.
  DirectMetalEncoder encoder{};
  encoder.state().bindToCurrentThread();
  initEncoderDefaults(encoder.state());
  TbdrSimBackend sut{};

  for (size_t ci = 0u; ci < chunks.size(); ++ci) {
    std::array<ChunkLookaheadView, 2> laViews{};
    size_t laCount = 0u;
    for (size_t k = ci + 1u; k < chunks.size() && laCount < laViews.size(); ++k) {
      laViews[laCount++] = ChunkLookaheadView{
          std::span<const std::byte>(chunks[k].slab.data(), chunks[k].slab.size()),
          std::span<const DirectWireHandleRef>(chunks[k].handles),
          chunks[k].recordCount,
          chunks[k].hasPresent,
          chunks[k].hasReadback,
      };
    }
    DirectEncodeChunkOptions opts{};
    opts.passLoweringMode = PassLoweringMode::Tbdr;
    opts.deferEndOfChunkClose = chunkSpecs[ci].deferEnd && (ci + 1u < chunks.size());
    opts.lookaheadChunks = std::span<const ChunkLookaheadView>(laViews.data(), laCount);

    dxmt9::ephyra_alloc::allocations = 0u;
    dxmt9::ephyra_alloc::measuring = true;
    const auto r = encoder.encodeWireChunk(chunks[ci], sut, opts);
    dxmt9::ephyra_alloc::measuring = false;
    if (r.succeeded) out.warm_heap_allocs += dxmt9::ephyra_alloc::allocations;

    ++out.chunks;
    out.passes += r.openedPasses;
    out.encoded_draws += r.encodedDraws;
    out.stripped_color_attachments += r.strippedColorAttachments;
    out.unwritten_stencil_elided += r.unwrittenStencilElided;
    out.dead_draws_skipped += r.deadDrawsSkipped;
    out.dead_clears_culled += r.deadClearPassesCulled;
    if (!r.succeeded || sut.errorCode != 0u) {
      out.error = sut.errorCode ? sut.errorCode : 50u;
      out.failed_chunk = static_cast<uint32_t>(ci);
      break;
    }
  }
  if (out.error == 0u) {
    if (!encoder.finishDeferredPass(sut)) {
      out.error = sut.errorCode ? sut.errorCode : 51u;
    }
  }
  out.reopen_after_color_strip = sut.reopenAfterColorStrip;
  out.unwritten_stencil_elided += sut.deferredUnwrittenStencilElided;
  out.stencil_written_then_preserved = sut.stencilWrittenThenPreserved;
  out.occlusion_draws_preserved = sut.occlusionDrawsPreserved;
  out.live_clears_preserved = sut.liveClearsPreserved;

  // Differential equivalence check at sequence end: every defined surface aspect
  // and every occlusion query counter MUST match the serial D3D9 oracle bit-for-bit!
  if (out.error == 0u) {
    for (int i = 0; i < 2; ++i) {
      if (ref.mem.colorDefined[i] && sut.mem.color[i] != ref.mem.color[i]) {
        out.error = 60u + static_cast<uint32_t>(i);
        break;
      }
      if (ref.mem.depthDefined[i] && sut.mem.depth[i] != ref.mem.depth[i]) {
        out.error = 62u + static_cast<uint32_t>(i);
        break;
      }
      if (ref.mem.stencilDefined[i] && sut.mem.stencil[i] != ref.mem.stencil[i]) {
        out.error = 64u + static_cast<uint32_t>(i);
        break;
      }
      if (sut.mem.occCount[i] != ref.mem.occCount[i]) {
        out.error = 66u + static_cast<uint32_t>(i);
        break;
      }
    }
  }

  for (auto& ch : chunks) {
    if (!ch.slab.empty()) {
      ch.slab.finishDecode();
      pool.release(std::move(ch.slab));
    }
  }
  return out;
}
