#include "metal/tbdr/dxmt9_chunk_pass_dag.hpp"
#include "metal/state/dxmt9_direct_encode_state.hpp"
#include "metal/tbdr/dxmt9_direct_metal_encoder.hpp"
#include "metal/state/dxmt9_direct_wire_storage.hpp"
#include "wire/device_c_chunk_schema.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <vector>

namespace {

using namespace dxmt9;
using namespace dxmt9::direct_wire;

void require(bool cond, const char* msg) {
  if (!cond) {
    std::fprintf(stderr, "chunk_pass_dag_prop_spec failed: %s\n", msg);
    std::abort();
  }
}

template <class T>
std::vector<std::byte> bytes(const T& v) {
  std::vector<std::byte> out(sizeof(v));
  std::memcpy(out.data(), &v, sizeof(v));
  return out;
}

struct Section {
  unsigned kind;
  unsigned width;
  unsigned count;
  std::vector<std::byte> data;
};

template <class T>
Section section(unsigned kind, T value) {
  return {kind, sizeof(T), 1u, bytes(value)};
}

std::vector<std::byte> drawPacket(std::vector<Section> sections = {}, unsigned topology = 4u) {
  std::sort(sections.begin(), sections.end(),
            [](const Section& a, const Section& b) { return a.kind < b.kind; });
  D9CCommandChunkWireDrawHeader h{};
  h.primitiveType = topology;
  h.primitiveCount = 1u;
  h.sectionCount = static_cast<std::uint32_t>(sections.size());
  h.sectionTableOffset = sizeof(h);
  h.sectionPayloadOffset = sizeof(h) + static_cast<std::uint32_t>(sections.size()) *
                                           sizeof(D9CCommandChunkWireSectionDesc);
  auto out = bytes(h);
  out.resize(h.sectionPayloadOffset);
  for (std::size_t i = 0u; i < sections.size(); ++i) {
    const auto& s = sections[i];
    while (out.size() % 4u != 0u)
      out.push_back(std::byte{});
    D9CCommandChunkWireSectionDesc d{
        static_cast<std::uint16_t>(s.kind), static_cast<std::uint16_t>(s.width), s.count,
        static_cast<std::uint32_t>(out.size()), static_cast<std::uint32_t>(s.data.size())};
    std::memcpy(out.data() + h.sectionTableOffset + i * sizeof(d), &d, sizeof(d));
    out.insert(out.end(), s.data.begin(), s.data.end());
  }
  return out;
}

// Handle indices in ChunkBuilder:
// 0: RT0 (h=2, owner=10)
// 1: RT0_tex (h=3, owner=10)
// 2: RT1 (h=4, owner=20)
// 3: RT1_tex (h=5, owner=20)
// 4: DS0 (h=6, owner=30)
// 5: DS0_tex (h=7, owner=30)
struct ChunkBuilder {
  DirectWireSlabPool pool{1u};
  ValidatedWireChunk chunk{};
  std::vector<D9CCommandChunkWireRecordHeader> records;
  std::vector<std::byte> arena;

  ChunkBuilder() {
    chunk.chunkSeqId = 1u;
    for (std::uint64_t hVal : {2u, 3u, 4u, 5u, 6u, 7u}) {
      DirectWireHandleRef ref;
      ref.handle = core::Handle{hVal};
      chunk.handles.push_back(std::move(ref));
    }
  }

  ~ChunkBuilder() {
    if (!chunk.slab.empty()) {
      require(chunk.slab.finishDecode(), "finishDecode failed");
      require(pool.release(std::move(chunk.slab)), "slab release failed");
    }
  }

  void add(unsigned type, std::vector<std::byte> payload) {
    while (arena.size() % 8u != 0u)
      arena.push_back(std::byte{});
    records.push_back({type, 0u, static_cast<std::uint32_t>(arena.size()),
                       static_cast<std::uint32_t>(payload.size()), 0u, 0u, 0u, 0u});
    arena.insert(arena.end(), payload.begin(), payload.end());
    if (type == D9C_COMMAND_RECORD_PRESENT) {
      chunk.hasPresent = true;
      chunk.presentOrdinal = 1u;
    }
    if (type == D9C_COMMAND_RECORD_READBACK) {
      chunk.hasReadback = true;
    }
  }

  void bindTargets(std::uint32_t rtIdx, std::uint32_t dsIdx) {
    std::vector<Section> secs;
    secs.push_back(section(7u, D9CCommandChunkWireRenderTargetBinding{0u, 1u, rtIdx, 0u}));
    secs.push_back(section(8u, D9CCommandChunkWireDepthStencilBinding{1u, dsIdx}));
    add(28u, drawPacket(std::move(secs)));
  }

  void setDepthStencilEnable(bool zEn, bool stEn) {
    const std::array<D9CCommandChunkWireRenderState, 2> pair{{
        {core::RS_Z_ENABLE, zEn ? 1u : 0u},
        {core::RS_STENCIL_ENABLE, stEn ? 1u : 0u},
    }};
    add(28u, drawPacket({{1u, sizeof(D9CCommandChunkWireRenderState), 2u, bytes(pair)}}));
  }

  void setSrgbWriteEnable(bool en) {
    add(28u, drawPacket({section(
                 1u, D9CCommandChunkWireRenderState{core::RS_SRGB_WRITE_ENABLE, en ? 1u : 0u})}));
  }

  void bindTex0(std::uint32_t texIdx) {
    add(28u, drawPacket({section(2u, D9CCommandChunkWireTextureBinding{0u, 1u, texIdx, 0u})}));
  }

  void draw() { add(1u, drawPacket()); }

  void clear(std::uint32_t flags, std::uint32_t color = 0x11223344u, bool partial = false) {
    auto p = bytes(
        D9CCommandChunkWireClear{flags, color, 0.5f, color, partial ? 1u : 0u, partial ? 24u : 0u});
    if (partial) {
      p.resize(24u + sizeof(D9CRect));
    }
    add(20u, std::move(p));
  }

  void seal() {
    D9CCommandChunkWireHeader h{2u,
                                48u,
                                32u,
                                16u,
                                48u,
                                static_cast<std::uint32_t>(records.size()),
                                0u,
                                0u,
                                static_cast<std::uint32_t>(48u + records.size() * 32u),
                                static_cast<std::uint32_t>(arena.size()),
                                0u,
                                0u};
    auto slab = pool.tryAcquire(h.payloadArenaOffset + arena.size());
    require(slab.has_value(), "slab acquire failed");
    chunk.slab = std::move(*slab);
    std::memcpy(chunk.slab.data(), &h, sizeof(h));
    std::memcpy(chunk.slab.data() + 48u, records.data(), records.size() * 32u);
    std::memcpy(chunk.slab.data() + h.payloadArenaOffset, arena.data(), arena.size());
    chunk.recordCount = static_cast<std::uint32_t>(records.size());
    chunk.handleCount = static_cast<std::uint32_t>(chunk.handles.size());
  }
};

struct RegionVal {
  std::uint32_t full = 0u;
  std::uint32_t edge = 0u;
  bool operator==(const RegionVal&) const = default;
};

static constexpr std::uint32_t kGarbage = 0xdead9999u;

struct TbdrOracleOps : public DirectMetalBackendOps {
  // Surfaces: [0]=RT0, [1]=RT1, [2]=Depth, [3]=Stencil
  std::array<RegionVal, 4> sutMem{};
  std::array<RegionVal, 4> refMem{};
  std::array<RegionVal, 4> tile{};
  std::array<RegionVal, 4> refTile{};

  bool passOpen = false;
  std::array<core::Handle, 4> openRts{};
  core::Handle openDs{};
  PassDagHints activeHints{};
  bool activeDepthAttached = false;
  bool activeStencilAttached = false;
  bool clipped = false;
  bool inPassClearEnabled = false;
  bool occlusionActive = false;
  bool forceOmitColor0 = false;
  bool forceUnwrittenStencilElided = false;
  std::uint32_t inPassClearCalls = 0u;
  std::uint32_t lastInPassClearFlags = 0u;
  std::uint32_t writeGen = 10u;

  std::vector<PassDagHints> openedHints;
  std::vector<bool> openedStencilAttached;
  std::uint32_t colorDiscards = 0u;
  std::uint32_t depthDiscards = 0u;
  std::uint32_t stencilDiscards = 0u;
  std::uint32_t stencilOmissions = 0u;

  static int surfIndexForRt(core::Handle h) noexcept {
    if (h.value == 2u) return 0;
    if (h.value == 4u) return 1;
    return -1;
  }

  bool isOpenWriteOwner(std::uint64_t owner) const noexcept {
    for (auto rt : openRts) {
      if (rt && resolveOwningTextureId(rt) == owner) return true;
    }
    if (openDs && resolveOwningTextureId(openDs) == owner) return true;
    return false;
  }

  bool supportsInPassClear() const noexcept override { return inPassClearEnabled; }
  bool hasActiveOcclusionQuery() const noexcept override { return occlusionActive; }
  InPassClearResult tryEmitInPassClear(DirectEncodeState&, const D9CCommandChunkWireClear& clear,
                                       std::span<const D9CRect>, bool) override {
    if (!inPassClearEnabled || !passOpen || occlusionActive) return InPassClearResult::Declined;
    if ((clear.flags & 1u) != 0u && forceOmitColor0) return InPassClearResult::Declined;
    if ((clear.flags & 4u) != 0u && forceUnwrittenStencilElided) {
      return InPassClearResult::Declined;
    }
    ++inPassClearCalls;
    lastInPassClearFlags = clear.flags;
    if (clear.flags & 1u) {
      const std::uint32_t v = ++writeGen;
      tile[0] = {v, v};
      refTile[0] = {v, v};
    }
    if (clear.flags & 2u) {
      const std::uint32_t v = ++writeGen;
      tile[2] = {v, v};
      refTile[2] = {v, v};
    }
    if (clear.flags & 4u) {
      const std::uint32_t v = ++writeGen;
      tile[3] = {v, v};
      refTile[3] = {v, v};
    }
    return InPassClearResult::Handled;
  }

  std::uint64_t resolveOwningTextureId(core::Handle h) const override {
    switch (h.value) {
      case 2u:
      case 3u:
        return 10u;
      case 4u:
      case 5u:
        return 20u;
      case 6u:
      case 7u:
        return 30u;
      default:
        return h.value;
    }
  }

  PendingClearEligibilityInput resolveAttachmentClearFacts(const std::array<core::Handle, 4>& rts,
                                                           core::Handle ds, std::uint32_t flags,
                                                           const D9CViewport&, const D9CRect&,
                                                           bool) const override {
    std::uint8_t backing = ds ? 6u : 0u;
    if (rts[0]) backing |= 1u;
    return {0u, clipped, !clipped, true, static_cast<std::uint8_t>(flags), backing, false, true};
  }

  bool openRenderPass(const std::array<core::Handle, 4>& rts, core::Handle ds,
                      const PendingClearState* pendingClear, ActivePassWriteTextures& writesOut,
                      std::uint8_t eagerDiscardAspects, bool deferDsStore) override {
    PassDagHints fallback{};
    fallback.dsDiscardMask = eagerDiscardAspects;
    fallback.deferDsStore = deferDsStore;
    fallback.passUsesDepth = true;
    fallback.passUsesStencil = true;
    OpenedPassAttachments ignored{};
    return openRenderPassWithHints(rts, ds, pendingClear, writesOut, fallback, ignored);
  }

  bool openRenderPassWithHints(const std::array<core::Handle, 4>& rts, core::Handle ds,
                               const PendingClearState* pendingClear,
                               ActivePassWriteTextures& writesOut, const PassDagHints& hints,
                               OpenedPassAttachments& attached) override {
    attached = {false, false, hints.colorDiscardMask, hints.deferColorStoreMask};
    require(!passOpen, "openRenderPassWithHints while already open");
    writesOut = {};
    for (auto rt : rts) {
      if (rt) writesOut.owningTextures[writesOut.count++] = resolveOwningTextureId(rt);
    }
    if (ds) {
      writesOut.owningTextures[writesOut.count++] = resolveOwningTextureId(ds);
    }

    const bool clearColor = pendingClear && (pendingClear->aspects & 1u) != 0u;
    const bool clearDepth = pendingClear && (pendingClear->aspects & 2u) != 0u;
    const bool clearStencil = pendingClear && (pendingClear->aspects & 4u) != 0u;
    bool hasAnyRt = false;
    for (auto rt : rts) {
      if (rt) {
        hasAnyRt = true;
        break;
      }
    }
    const bool canOmit = hints.valid;
    const bool omitDepth = canOmit && !hints.passUsesDepth && !clearDepth &&
                           (hasAnyRt || hints.passUsesStencil || clearStencil);
    const bool omitStencil =
        canOmit && !hints.passUsesStencil && !clearStencil && (hasAnyRt || !omitDepth);
    activeDepthAttached = static_cast<bool>(ds) && !omitDepth;
    attached.stencil = static_cast<bool>(ds) && !omitStencil;
    attached.depth = activeDepthAttached;

    if (ds && !attached.stencil) {
      ++stencilOmissions;
    }
    openedHints.push_back(hints);
    openedStencilAttached.push_back(attached.stencil);

    passOpen = true;
    openRts = rts;
    openDs = ds;
    activeHints = hints;
    activeStencilAttached = attached.stencil;

    for (auto rt : rts) {
      const int idx = surfIndexForRt(rt);
      if (idx < 0) continue;
      if (clearColor) {
        const std::uint32_t v = ++writeGen;
        tile[idx] = {v, v};
        refTile[idx] = {v, v};
      } else {
        require(sutMem[idx] == refMem[idx], "color Load observed garbage");
        tile[idx] = sutMem[idx];
        refTile[idx] = refMem[idx];
      }
    }
    if (ds) {
      if (activeDepthAttached) {
        if (clearDepth) {
          const std::uint32_t v = ++writeGen;
          tile[2] = {v, v};
          refTile[2] = {v, v};
        } else {
          require(sutMem[2] == refMem[2], "depth Load observed garbage");
          tile[2] = sutMem[2];
          refTile[2] = refMem[2];
        }
      }
      if (activeStencilAttached) {
        if (clearStencil) {
          const std::uint32_t v = ++writeGen;
          tile[3] = {v, v};
          refTile[3] = {v, v};
        } else {
          require(sutMem[3] == refMem[3], "stencil Load observed garbage");
          tile[3] = sutMem[3];
          refTile[3] = refMem[3];
        }
      }
    }
    return true;
  }

  void closeRenderPass() override {
    closeRenderPassWithDiscard(0u, 0u, perf::EncoderSplitReason::Final);
  }

  void closeRenderPassWithDiscard(std::uint8_t lateDiscardAspects, std::uint8_t colorDiscardMask,
                                  perf::EncoderSplitReason) override {
    if (!passOpen) return;
    const std::uint8_t dsDiscard =
        static_cast<std::uint8_t>(activeHints.dsDiscardMask | lateDiscardAspects);
    for (std::size_t s = 0u; s < openRts.size(); ++s) {
      const int idx = surfIndexForRt(openRts[s]);
      if (idx < 0) continue;
      if ((activeHints.colorDiscardMask & (1u << s)) != 0u ||
          ((activeHints.deferColorStoreMask & colorDiscardMask & (1u << s)) != 0u)) {
        sutMem[idx] = {kGarbage, kGarbage};
        ++colorDiscards;
      } else {
        sutMem[idx] = tile[idx];
      }
      refMem[idx] = refTile[idx];
    }
    if (openDs) {
      if (activeDepthAttached) {
        if ((dsDiscard & 2u) != 0u) {
          sutMem[2] = {kGarbage, kGarbage};
          ++depthDiscards;
        } else {
          sutMem[2] = tile[2];
        }
        refMem[2] = refTile[2];
      }
      if (activeStencilAttached) {
        if ((dsDiscard & 4u) != 0u) {
          sutMem[3] = {kGarbage, kGarbage};
          ++stencilDiscards;
        } else {
          sutMem[3] = tile[3];
        }
        refMem[3] = refTile[3];
      }
    }
    passOpen = false;
    openRts = {};
    openDs = {};
    activeHints = {};
    activeStencilAttached = false;
  }

  bool emitImmediateClear(const D9CCommandChunkWireClear& clear, std::span<const D9CRect>,
                          const std::array<core::Handle, 4>& rts, core::Handle ds,
                          const D9CViewport&, const D9CRect&, bool) override {
    require(!passOpen, "emitImmediateClear while passOpen");
    const std::uint32_t v = ++writeGen;
    auto applyClear = [&](int idx) {
      if (clipped || clear.rectCount != 0u) {
        require(sutMem[idx].edge == refMem[idx].edge, "partial clear edge observed garbage");
        sutMem[idx].full = v;
        refMem[idx].full = v;
      } else {
        sutMem[idx] = {v, v};
        refMem[idx] = {v, v};
      }
    };
    if ((clear.flags & 1u) != 0u) {
      for (auto rt : rts) {
        const int idx = surfIndexForRt(rt);
        if (idx >= 0) applyClear(idx);
      }
    }
    if (ds) {
      if ((clear.flags & 2u) != 0u) applyClear(2);
      if ((clear.flags & 4u) != 0u) applyClear(3);
    }
    return true;
  }

  bool flushDirtyBindingsAndDraw(DirectEncodeState& state, std::uint32_t,
                                 const D9CCommandChunkWireDrawHeader&,
                                 std::span<const DirectWireHandleRef>,
                                 std::span<const DirectWireBufferSnapshot>,
                                 const DirectUpData&) override {
    require(passOpen, "draw without open pass");
    for (unsigned slot = 0u; slot < 20u; ++slot) {
      if ((state.nonNullTextureMask & (1u << slot)) == 0u) continue;
      const auto h = state.textures[slot];
      const std::uint64_t owner = resolveOwningTextureId(h);
      if (isOpenWriteOwner(owner)) continue;
      if (owner == 10u) {
        require(sutMem[0] == refMem[0], "sampled RT0 observed garbage");
      } else if (owner == 20u) {
        require(sutMem[1] == refMem[1], "sampled RT1 observed garbage");
      } else if (owner == 30u) {
        require(sutMem[2] == refMem[2], "sampled Depth observed garbage");
      }
    }
    for (auto rt : openRts) {
      const int idx = surfIndexForRt(rt);
      if (idx < 0) continue;
      const std::uint32_t v = ++writeGen;
      tile[idx] = {v, v};
      refTile[idx] = {v, v};
    }
    if (openDs) {
      if (state.renderStates[core::RS_Z_ENABLE] != 0u) {
        const std::uint32_t v = ++writeGen;
        tile[2] = {v, v};
        refTile[2] = {v, v};
      }
      if (state.renderStates[core::RS_STENCIL_ENABLE] != 0u) {
        require(activeStencilAttached, "draw enabled stencil without stencil attachment");
        const std::uint32_t v = ++writeGen;
        tile[3] = {v, v};
        refTile[3] = {v, v};
      }
    }
    state.stateDirty = state.encoderDirty = DirectDirtyMask::None;
    return true;
  }

  void verifyAllSurfacesMatchReference(const char* where) const {
    require(sutMem[0] == refMem[0], where);
    require(sutMem[1] == refMem[1], where);
    require(sutMem[2] == refMem[2], where);
    require(sutMem[3] == refMem[3], where);
  }

  bool emitSurfaceOp(std::uint32_t type, std::span<const std::byte> payload,
                     std::span<const DirectWireHandleRef> handles,
                     const DirectUpdateTextureDirtySnapshot* = nullptr) override {
    if (type == D9C_COMMAND_RECORD_COLOR_FILL &&
        payload.size() >= sizeof(D9CCommandChunkWireColorFill)) {
      D9CCommandChunkWireColorFill w{};
      std::memcpy(&w, payload.data(), sizeof(w));
      if (w.surfaceHandleIndex < handles.size()) {
        const int idx = surfIndexForRt(handles[w.surfaceHandleIndex].handle);
        if (idx >= 0) {
          if (w.hasRect != 0u) {
            require(sutMem[idx] == refMem[idx], "Partial ColorFill observed garbage");
            const std::uint32_t v = ++writeGen;
            sutMem[idx].full = v;
            refMem[idx].full = v;
          } else {
            const std::uint32_t v = ++writeGen;
            sutMem[idx] = {v, v};
            refMem[idx] = {v, v};
          }
        }
        return true;
      }
    }
    verifyAllSurfacesMatchReference("SurfaceOp observed garbage");
    return true;
  }
  bool emitQueryIssue(std::span<const std::byte>, std::span<const DirectWireHandleRef>,
                      std::uint64_t) override {
    return true;
  }
  bool emitReadback(std::span<const std::byte>, std::span<const DirectWireHandleRef>) override {
    verifyAllSurfacesMatchReference("Readback observed garbage");
    return true;
  }
  bool emitPresentTail(std::span<const std::byte>, std::span<const DirectWireHandleRef>,
                       std::uint64_t, std::uint64_t) override {
    verifyAllSurfacesMatchReference("Present observed garbage");
    return true;
  }
  bool commitSubCommandBuffer(bool, std::uint64_t, bool, std::uint64_t) override { return true; }
  bool drainCommittedPrefixFence() override { return true; }
};

void testSharedUpOrdering() {
  for (const auto indexed : {false, true}) {
    ChunkBuilder b;
    b.bindTargets(0u, 4u);
    b.draw();
    b.bindTargets(2u, 4u);
    b.draw();
    auto packet = drawPacket({section(D9C_COMMAND_CHUNK_SECTION_UMA_UP,
                                      D9CCommandChunkWireUmaUp{256, 60, indexed ? 6u : 0u})});
    D9CCommandChunkWireDrawHeader header;
    std::memcpy(&header, packet.data(), sizeof(header));
    header.stride = 20u;
    header.numVertices = 3u;
    header.indexFormat = indexed ? 101u : 0u;
    std::memcpy(packet.data(), &header, sizeof(header));
    b.add(indexed ? D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE_UP
                  : D9C_COMMAND_RECORD_DRAW_PRIMITIVE_UP,
          std::move(packet));
    b.draw();
    b.bindTargets(0u, 4u);
    b.draw();
    b.seal();
    TbdrOracleOps ops;
    DirectEncodeState st;
    ChunkPassDag dag;
    const auto owner = [&](core::Handle h) { return ops.resolveOwningTextureId(h); };
    require(dag.build(
                {b.chunk.slab.data(), b.chunk.slab.size()}, b.chunk.handles, b.chunk.recordCount,
                st, true, false, 0u, false, owner, owner,
                [](core::Handle, core::Handle, std::uint32_t) { return 0u; },
                [&](const std::array<core::Handle, 4>& rts, core::Handle ds, std::uint32_t flags,
                    const D9CViewport& vp, const D9CRect& sc, bool se) {
                  return ops.resolveAttachmentClearFacts(rts, ds, flags, vp, sc, se);
                }),
            "shared UP DAG builds");
    const auto events = dag.events();
    require(events.size() == 3 && !events[0].hasSharedUp && events[1].hasSharedUp &&
                !events[2].hasSharedUp,
            "only the middle pass is excluded from reordering through its last draw");
  }
}

void testCrossPassColorAndDsElision() {
  DirectEncodeChunkOptions opts;
  opts.midChunkPolicy = MidChunkCommitPolicy::Off;

  // Pass 0 on (RT0, DS0) -> Pass 1 on (RT1, NoDS, no sample) -> FullClear(RT0, DS0)
  DirectMetalEncoder enc;
  enc.state().bindToCurrentThread();
  TbdrOracleOps ops;
  ChunkBuilder b;
  b.bindTargets(0u, 4u);
  b.setDepthStencilEnable(true, true);
  b.draw();  // Pass 0
  b.bindTargets(2u, D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX);
  b.draw();  // Pass 1 (intervening pass on RT1)
  b.bindTargets(0u, 4u);
  b.clear(7u);
  b.draw();  // Pass 2
  b.seal();

  const auto r = enc.encodeWireChunk(b.chunk, ops, opts);
  require(r.succeeded, "cross-pass test chunk encode failed");
  require(ops.openedHints.size() == 3u, "expected 3 passes");
  require(ops.openedHints[0].valid, "Pass 0 hints must be valid");
  require(ops.openedHints[0].colorDiscardMask == 1u,
          "Pass 0 RT0 color store must elide across intervening RT1 pass");
  require(ops.openedHints[0].dsDiscardMask == 6u,
          "Pass 0 DS0 depth+stencil store must elide across intervening RT1 pass");
  require(r.discardedColorStores == 1u && r.discardedDepthStores == 1u &&
              r.discardedStencilStores == 1u,
          "result discard counts mismatch");
  ops.verifyAllSurfacesMatchReference("post cross-pass mismatch");
}

void testInterveningSampleBlocksColorElisionOnly() {
  DirectEncodeChunkOptions opts;
  opts.midChunkPolicy = MidChunkCommitPolicy::Off;

  DirectMetalEncoder enc;
  enc.state().bindToCurrentThread();
  TbdrOracleOps ops;
  ChunkBuilder b;
  b.bindTargets(0u, 4u);
  b.setDepthStencilEnable(true, false);
  b.draw();  // Pass 0 writes RT0, DS0
  b.bindTargets(2u, D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX);
  b.bindTex0(1u);  // RT0_tex (owner=10)
  b.draw();        // Pass 1 samples RT0!
  b.bindTex0(D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX);
  b.bindTargets(0u, 4u);
  b.clear(7u);
  b.draw();  // Pass 2
  b.seal();

  const auto r = enc.encodeWireChunk(b.chunk, ops, opts);
  require(r.succeeded, "intervening sample chunk failed");
  require(ops.openedHints.size() == 3u, "expected 3 passes in sample test");
  require(ops.openedHints[0].colorDiscardMask == 0u,
          "sampling RT0 in intervening Pass 1 must block RT0 color discard");
  require(ops.openedHints[0].dsDiscardMask == 6u,
          "DS0 was not sampled and is cleared later, so DS0 still discards");
  ops.verifyAllSurfacesMatchReference("post intervening-sample mismatch");
}

void testUnusedStencilPruningAndInPassMerge() {
  DirectEncodeChunkOptions opts;
  opts.midChunkPolicy = MidChunkCommitPolicy::Off;

  // 1) Z=1, S=0 pass omits stencil attachment
  {
    DirectMetalEncoder enc;
    enc.state().bindToCurrentThread();
    TbdrOracleOps ops;
    ChunkBuilder b;
    b.bindTargets(0u, 4u);
    b.setDepthStencilEnable(true, false);
    b.draw();
    b.seal();
    const auto r = enc.encodeWireChunk(b.chunk, ops, opts);
    require(r.succeeded && ops.openedHints.size() == 1u, "stencil prune failed");
    require(!ops.openedHints[0].passUsesStencil && !ops.openedStencilAttached[0],
            "Z=1,S=0 must omit stencil attachment");
  }

  // 2) Draw(Z=1, S=0) followed by Draw(Z=1, S=1) in same pass keeps passUsesStencil=true
  //    from pass open with ZERO mid-pass split.
  {
    DirectMetalEncoder enc;
    enc.state().bindToCurrentThread();
    TbdrOracleOps ops;
    ChunkBuilder b;
    b.bindTargets(0u, 4u);
    b.setDepthStencilEnable(true, false);
    b.draw();
    b.setDepthStencilEnable(true, true);
    b.draw();
    b.seal();
    const auto r = enc.encodeWireChunk(b.chunk, ops, opts);
    require(r.succeeded && r.openedPasses == 1u && ops.openedHints.size() == 1u,
            "S=0 -> S=1 in same DS pass must merge into 1 pass without split");
    require(ops.openedHints[0].passUsesStencil && ops.openedStencilAttached[0],
            "merged DS pass must attach stencil from pass open");
    ops.verifyAllSurfacesMatchReference("post stencil merge mismatch");
  }

  // 3) Z=0, S=0 draws still omit entire DS attachment (Option A contract)
  {
    DirectMetalEncoder enc;
    enc.state().bindToCurrentThread();
    TbdrOracleOps ops;
    ChunkBuilder b;
    b.bindTargets(0u, 4u);
    b.setDepthStencilEnable(false, false);
    b.draw();
    b.setDepthStencilEnable(true, false);
    b.draw();
    b.seal();
    const auto r = enc.encodeWireChunk(b.chunk, ops, opts);
    require(r.succeeded && r.openedPasses == 2u, "Z=0,S=0 draw omits DS and splits cleanly on Z=1");
  }
}

void testSafetyGuards() {
  DirectEncodeChunkOptions opts;
  opts.midChunkPolicy = MidChunkCommitPolicy::Off;

  // 1) Partial clear prevents store elision
  {
    DirectMetalEncoder enc;
    enc.state().bindToCurrentThread();
    TbdrOracleOps ops;
    ChunkBuilder b;
    b.bindTargets(0u, 4u);
    b.setDepthStencilEnable(true, true);
    b.draw();
    b.clear(7u, 0x1u, true);  // partial rect
    b.seal();
    const auto r = enc.encodeWireChunk(b.chunk, ops, opts);
    require(r.succeeded && r.discardedColorStores == 0u && r.discardedDepthStores == 0u &&
                r.discardedStencilStores == 0u,
            "partial clear must block store elision");
  }

  // 2) Targeted partial SurfaceOp blocks store elision on the touched surface (RT0)
  //    while allowing unrelated surfaces (DS0) to discard before Clear(7).
  {
    DirectMetalEncoder enc;
    enc.state().bindToCurrentThread();
    TbdrOracleOps ops;
    ChunkBuilder b;
    b.bindTargets(0u, 4u);
    b.setDepthStencilEnable(true, true);
    b.draw();
    D9CCommandChunkWireColorFill partialFill{};
    partialFill.hasRect = 1u;
    b.add(D9C_COMMAND_RECORD_COLOR_FILL, bytes(partialFill));
    b.clear(7u);
    b.seal();
    const auto r = enc.encodeWireChunk(b.chunk, ops, opts);
    require(
        r.succeeded && ops.openedHints[0].colorDiscardMask == 0u &&
            ops.openedHints[0].dsDiscardMask == 6u,
        "Targeted partial SurfaceOp(RT0) must protect RT0 while permitting unrelated DS0 discard");
  }
  // 2b) Full-surface ColorFill overwrites RT0 completely so both RT0 and DS0 can discard.
  {
    DirectMetalEncoder enc;
    enc.state().bindToCurrentThread();
    TbdrOracleOps ops;
    ChunkBuilder b;
    b.bindTargets(0u, 4u);
    b.setDepthStencilEnable(true, true);
    b.draw();
    b.add(D9C_COMMAND_RECORD_COLOR_FILL, bytes(D9CCommandChunkWireColorFill{}));
    b.clear(7u);
    b.seal();
    const auto r = enc.encodeWireChunk(b.chunk, ops, opts);
    require(r.succeeded && ops.openedHints[0].colorDiscardMask == 1u &&
                ops.openedHints[0].dsDiscardMask == 6u,
            "Full-surface ColorFill(RT0) must permit RT0 and DS0 store elision");
  }

  // 3) PerNRecords split suppresses eager store elision
  {
    DirectEncodeChunkOptions perN;
    perN.midChunkPolicy = MidChunkCommitPolicy::PerNRecords;
    perN.midChunkCap = 1u;
    DirectMetalEncoder enc;
    enc.state().bindToCurrentThread();
    TbdrOracleOps ops;
    ChunkBuilder b;
    b.bindTargets(0u, 4u);
    b.setDepthStencilEnable(true, true);
    b.draw();
    b.clear(7u);
    b.seal();
    const auto r = enc.encodeWireChunk(b.chunk, ops, perN);
    require(r.succeeded && ops.openedHints[0].colorDiscardMask == 0u &&
                ops.openedHints[0].dsDiscardMask == 0u,
            "PerNRecords split must suppress eager discard");
  }
}

void testRandomizedProperty() {
  std::mt19937_64 rng(0x4d41474943444147ULL);
  std::uint64_t totalColorDiscards = 0u;
  std::uint64_t totalDepthDiscards = 0u;
  std::uint64_t totalStencilDiscards = 0u;
  std::uint64_t totalStencilOmissions = 0u;

  for (int trial = 0; trial < 400; ++trial) {
    DirectMetalEncoder enc;
    enc.state().bindToCurrentThread();
    TbdrOracleOps ops;
    const bool deferChunkEnd = (rng() % 2u) == 0u;

    for (int chunkIdx = 0; chunkIdx < 2; ++chunkIdx) {
      ChunkBuilder b;
      const std::size_t opCount = 4u + (rng() % 9u);
      bool boundYet = false;
      for (std::size_t k = 0u; k < opCount; ++k) {
        const std::uint64_t act = !boundYet ? 0u : (rng() % 10u);
        if (act == 0u || act == 1u) {
          // Bind RT0 or RT1, optionally DS0 or Null
          const std::uint32_t rtIdx = (rng() % 2u == 0u) ? 0u : 2u;
          const std::uint32_t dsIdx = (rng() % 5u == 0u) ? D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX : 4u;
          b.bindTargets(rtIdx, dsIdx);
          b.setDepthStencilEnable((rng() % 4u) != 0u, (rng() % 3u) == 0u);
          // Bind or clear sampled texture
          const std::uint64_t texRoll = rng() % 5u;
          const std::uint32_t texIdx = texRoll == 0u   ? 1u
                                       : texRoll == 1u ? 3u
                                       : texRoll == 2u ? 5u
                                                       : D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX;
          b.bindTex0(texIdx);
          b.draw();
          boundYet = true;
        } else if (act <= 4u) {
          b.draw();
        } else if (act == 5u) {
          b.setDepthStencilEnable((rng() % 2u) != 0u, (rng() % 2u) != 0u);
          b.draw();
        } else if (act == 6u) {
          const std::uint32_t flags = 1u + static_cast<std::uint32_t>(rng() % 7u);
          const bool partial = (rng() % 4u) == 0u;
          b.clear(flags, 0x55u, partial);
        } else if (act == 7u) {
          b.add(D9C_COMMAND_RECORD_QUERY_ISSUE, bytes(D9CCommandChunkWireQueryIssue{}));
        } else if (act == 8u) {
          b.add(D9C_COMMAND_RECORD_COLOR_FILL, bytes(D9CCommandChunkWireColorFill{}));
        } else {
          b.add(D9C_COMMAND_RECORD_READBACK, bytes(D9CCommandChunkWireReadback{}));
        }
      }
      b.seal();

      DirectEncodeChunkOptions opts;
      opts.midChunkPolicy =
          (rng() % 5u == 0u) ? MidChunkCommitPolicy::PerNRecords : MidChunkCommitPolicy::Off;
      opts.midChunkCap = 2u;
      opts.deferEndOfChunkClose = deferChunkEnd;

      const auto res = enc.encodeWireChunk(b.chunk, ops, opts);
      require(res.succeeded, "randomized property trial encode failed");
    }
    require(enc.finishDeferredPass(ops), "finishDeferredPass failed");
    ops.verifyAllSurfacesMatchReference("end of trial memory mismatch");

    totalColorDiscards += ops.colorDiscards;
    totalDepthDiscards += ops.depthDiscards;
    totalStencilDiscards += ops.stencilDiscards;
    totalStencilOmissions += ops.stencilOmissions;
  }

  require(totalColorDiscards > 0u, "expected positive color store discards");
  require(totalDepthDiscards > 0u, "expected positive depth store discards");
  require(totalStencilDiscards > 0u, "expected positive stencil store discards");
  require(totalStencilOmissions > 0u, "expected positive stencil omissions");
  std::printf(
      "chunk_pass_dag_prop_spec: 400 trials passed (colorDiscards=%llu depthDiscards=%llu "
      "stencilDiscards=%llu stencilOmissions=%llu)\n",
      static_cast<unsigned long long>(totalColorDiscards),
      static_cast<unsigned long long>(totalDepthDiscards),
      static_cast<unsigned long long>(totalStencilDiscards),
      static_cast<unsigned long long>(totalStencilOmissions));
}

void testSrgbWriteEnablePassSplit() {
  DirectEncodeChunkOptions opts;
  opts.midChunkPolicy = MidChunkCommitPolicy::Off;

  DirectMetalEncoder enc;
  enc.state().bindToCurrentThread();
  TbdrOracleOps ops;
  ChunkBuilder b;
  b.bindTargets(0u, D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX);
  b.setSrgbWriteEnable(false);
  b.draw();  // Pass 0 (linear)
  b.setSrgbWriteEnable(true);
  b.draw();  // Pass 1 (sRGB) -> must split pass and preserve Pass 0 color store!
  b.setSrgbWriteEnable(false);
  b.draw();  // Pass 2 (linear) -> must split pass again!
  b.seal();

  const auto r = enc.encodeWireChunk(b.chunk, ops, opts);
  require(r.succeeded, "sRGB write pass split chunk failed");
  require(r.openedPasses == 3u && ops.openedHints.size() == 3u,
          "SRGBWRITEENABLE 0->1->0 must split into 3 render passes");
  require(!ops.openedHints[0].srgbWriteEnable && ops.openedHints[1].srgbWriteEnable &&
              !ops.openedHints[2].srgbWriteEnable,
          "PassDagHints::srgbWriteEnable must match each split pass");
  require(ops.openedHints[0].colorDiscardMask == 0u && ops.openedHints[1].colorDiscardMask == 0u,
          "intermediate passes before sRGB-split continuation must not discard color store");
  ops.verifyAllSurfacesMatchReference("post sRGB split mismatch");
}

void testGraduatedPassElisionRules() {
  // Graduated Ephyra Regression A: non-deferred chunk end (`deferEndOfChunkClose=false`)
  // with a lookahead chunk writing color MUST close the virtual pass before scanning
  // lookahead so Chunk 1's depth-only pass still strips color (Rule H).
  {
    DirectEncodeState init{};
    init.bindToCurrentThread();
    init.renderTargets[0] = core::Handle{10};
    init.depthStencil = core::Handle{30};
    init.viewport = {0u, 0u, 64u, 64u, 0.0f, 1.0f};
    init.scissorRect = {0, 0, 64, 64};

    ChunkBuilder c1;
    c1.bindTargets(0u, 4u);
    {
      D9CCommandChunkWireRenderState cwe{core::RS_COLOR_WRITE_ENABLE, 0u};
      c1.add(D9C_COMMAND_RECORD_APPLY_STATE,
             drawPacket({section(D9C_COMMAND_CHUNK_SECTION_RENDER_STATE, cwe)}));
    }
    c1.setDepthStencilEnable(true, false);
    c1.draw();
    c1.seal();

    ChunkBuilder c2;
    c2.bindTargets(0u, 4u);
    {
      D9CCommandChunkWireRenderState cwe{core::RS_COLOR_WRITE_ENABLE, 0xfu};
      c2.add(D9C_COMMAND_RECORD_APPLY_STATE,
             drawPacket({section(D9C_COMMAND_CHUNK_SECTION_RENDER_STATE, cwe)}));
    }
    c2.draw();
    c2.seal();

    ChunkLookaheadView la{
        std::span<const std::byte>(c2.chunk.slab.data(), c2.chunk.slab.size()),
        std::span<const DirectWireHandleRef>(c2.chunk.handles),
        c2.chunk.recordCount,
        false,
        false,
    };
    ChunkPassDag dag;
    const bool built = dag.build(
        std::span<const std::byte>(c1.chunk.slab.data(), c1.chunk.slab.size()),
        std::span<const DirectWireHandleRef>(c1.chunk.handles), c1.chunk.recordCount, init, true,
        false, 0u, /*chunkEndCanDefer=*/false, [](core::Handle h) { return h.value / 2u; },
        [](core::Handle h) { return h.value / 2u; },
        [](core::Handle, core::Handle, std::uint32_t) { return 0xfffffu; },
        [](const std::array<core::Handle, 4>& rts, core::Handle ds, std::uint32_t flags,
           const D9CViewport&, const D9CRect&, bool) {
          PendingClearEligibilityInput f{};
          f.requestedAspects = static_cast<std::uint8_t>(flags & 7u);
          f.backingPresentAspects = static_cast<std::uint8_t>((rts[0] ? 1u : 0u) | (ds ? 6u : 0u));
          f.viewportCoversAttachment = true;
          f.scissorCoversAttachment = true;
          f.preservesUnclearedAspects = true;
          return f;
        },
        std::span<const ChunkLookaheadView>(&la, 1u));
    require(built && dag.valid(), "graduated regression A DAG build");
    const auto* h = dag.findHintsForDrawRecord(3u);
    require(h && h->valid && h->colorWrittenMask == 0u,
            "non-deferred chunk end must not leak lookahead colorWrittenMask into chunk 1");
  }

  // Graduated Ephyra Regression B (case=3292): chunk starting with an active occlusion
  // query that ends mid-chunk before Clear(7) -> dead draw -> Clear(3) -> Query END.
  // Flush must match exact pendingClear aspects and preserve live stencil aspect (bit 4).
  {
    struct OccFlushSpy final : public TbdrOracleOps {
      bool occActive = true;
      std::uint8_t flushedClearAspects = 0u;
      bool supportsDeadClearElision() const noexcept override { return true; }
      bool hasActiveOcclusionQuery() const noexcept override { return occActive; }
      bool openRenderPassWithHints(const std::array<core::Handle, 4>& rts, core::Handle ds,
                                   const PendingClearState* pendingClear,
                                   ActivePassWriteTextures& writesOut, const PassDagHints& hints,
                                   OpenedPassAttachments& attached) override {
        if (pendingClear) flushedClearAspects |= pendingClear->aspects;
        return TbdrOracleOps::openRenderPassWithHints(rts, ds, pendingClear, writesOut, hints,
                                                      attached);
      }
      bool emitQueryIssue(std::span<const std::byte> pay, std::span<const DirectWireHandleRef>,
                          std::uint64_t) override {
        if (pay.size() >= sizeof(D9CCommandChunkWireQueryIssue)) {
          D9CCommandChunkWireQueryIssue qi{};
          std::memcpy(&qi, pay.data(), sizeof(qi));
          if (qi.flags & 1u) occActive = false;
          if (qi.flags & 2u) occActive = true;
        }
        return true;
      }
    };

    DirectMetalEncoder enc;
    enc.state().bindToCurrentThread();
    OccFlushSpy ops;
    ChunkBuilder b;
    b.bindTargets(0u, 4u);
    {
      // Disable color, depth, stencil writes -> draws are dead once occlusion query ends.
      std::array<D9CCommandChunkWireRenderState, 3> rs{{
          {core::RS_COLOR_WRITE_ENABLE, 0u},
          {core::RS_Z_ENABLE, 0u},
          {core::RS_STENCIL_ENABLE, 0u},
      }};
      std::vector<std::byte> raw(sizeof(rs));
      std::memcpy(raw.data(), rs.data(), sizeof(rs));
      b.add(D9C_COMMAND_RECORD_APPLY_STATE,
            drawPacket({Section{D9C_COMMAND_CHUNK_SECTION_RENDER_STATE, sizeof(rs[0]), 3u, raw}}));
    }
    // End the pre-existing occlusion query.
    b.add(D9C_COMMAND_RECORD_QUERY_ISSUE, bytes(D9CCommandChunkWireQueryIssue{0u, 1u}));
    b.clear(7u, 0x40u, false);  // Clear Color|Depth|Stencil (stencil = 0x40)
    b.draw();                   // Dead draw skipped by encoder (occActive == false)
    b.clear(3u, 0x11u, false);  // Coalesces Color|Depth while keeping Stencil = 0x40
    b.add(D9C_COMMAND_RECORD_QUERY_ISSUE, bytes(D9CCommandChunkWireQueryIssue{0u, 1u}));
    b.seal();

    DirectEncodeChunkOptions opts{};
    opts.passLoweringMode = PassLoweringMode::Tbdr;
    const auto r = enc.encodeWireChunk(b.chunk, ops, opts);
    require(r.succeeded && r.deadDrawsSkipped == 1u, "graduated case=3292 dead draw skipped");
    require((ops.flushedClearAspects & 4u) != 0u,
            "graduated case=3292 must preserve live stencil clear aspect on flush");
  }
}

void testUploadedNonWritableTextureTrackedInSampledHints() {
  DirectEncodeState init;
  init.bindToCurrentThread();

  ChunkBuilder b;
  DirectWireHandleRef uploadTexRef{};
  uploadTexRef.handle = core::Handle{500u};
  uploadTexRef.kind = D9C_CHUNK_HANDLE_KIND_TEXTURE;
  b.chunk.handles.push_back(std::move(uploadTexRef));

  // Record 0: GPU upload into non-RT/DS texture handle 500 (handle index 6).
  D9CCommandRecordUploadTextureSubresource upload{};
  upload.textureHandleIndex = 6u;
  upload.subresource = 0u;
  upload.ringOffset = 0u;
  upload.byteSize = 64u;
  upload.rowPitch = 16u;
  upload.width = 4u;
  upload.height = 4u;
  b.add(D9C_COMMAND_RECORD_UPLOAD_TEXTURE_SUBRESOURCE, bytes(upload));
  // Record 1: bind RT0 (index 0) and null DS.
  b.bindTargets(0u, D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX);
  // Record 2: bind uploaded non-writable texture 500 (index 6) to slot 0.
  b.bindTex0(6u);
  // Record 3: draw sampling texture 500.
  b.draw();
  b.seal();

  ChunkPassDag dag;
  const bool built = dag.build(
      std::span<const std::byte>(b.chunk.slab.data(), b.chunk.slab.size()),
      std::span<const DirectWireHandleRef>(b.chunk.handles), b.chunk.recordCount, init, true, false,
      0u, /*chunkEndCanDefer=*/false, [](core::Handle h) { return h.value; },
      [](core::Handle h) { return h.value; },
      [](core::Handle, core::Handle, std::uint32_t) { return 0x1u; },
      [](const std::array<core::Handle, 4>& rts, core::Handle ds, std::uint32_t flags,
         const D9CViewport&, const D9CRect&, bool) {
        PendingClearEligibilityInput f{};
        f.requestedAspects = static_cast<std::uint8_t>(flags & 7u);
        f.backingPresentAspects = static_cast<std::uint8_t>((rts[0] ? 1u : 0u) | (ds ? 6u : 0u));
        f.viewportCoversAttachment = true;
        f.scissorCoversAttachment = true;
        f.preservesUnclearedAspects = true;
        return f;
      },
      /*lookaheadChunks=*/{}, /*resolveSurfaceIsMsaa=*/nullptr,
      /*resolveSurfaceIsDiscardable=*/nullptr,
      /*resolveSampledTexIsWritable=*/[](core::Handle) { return false; });
  require(built && dag.valid(), "uploaded non-writable texture DAG build");
  const auto* h = dag.findHintsForDrawRecord(3u);
  require(h && h->valid && !h->readsAllTextures, "expected valid targeted hints for draw");
  bool foundUploadId = false;
  for (std::uint8_t i = 0u; i < h->sampledTexCount; ++i) {
    if (h->sampledTexIds[i] == 500u) foundUploadId = true;
  }
  require(foundUploadId,
          "non-writable GPU-uploaded texture must appear in sampledTexIds for Blit->Fragment RAW");
}

void testSampledTexIdsOverflowSetsReadsAllTextures() {
  std::array<std::uint64_t, 20u> ids{};
  std::uint8_t count = 0u;
  bool readsAll = false;
  for (std::uint64_t i = 1u; i <= 20u; ++i) {
    ChunkPassDag::insertSampledTextureId(ids, count, readsAll, i * 10u);
  }
  require(count == 20u && !readsAll, "20 distinct sampled texture IDs fit without overflow");
  // Duplicate ID must not overflow.
  ChunkPassDag::insertSampledTextureId(ids, count, readsAll, 50u);
  require(count == 20u && !readsAll, "duplicate sampled texture ID must not trigger overflow");
  // 21st distinct ID must force readsAllTextures = true.
  ChunkPassDag::insertSampledTextureId(ids, count, readsAll, 210u);
  require(count == 20u && readsAll,
          "W0.4 21st distinct sampled texture ID must set readsAllTextures");
}

void testInPassClearDagEncoderLockstep() {
  const DirectEncodeChunkOptions tbdrOpts{MidChunkCommitPolicy::Off, 0u, false, false,
                                          PassLoweringMode::Tbdr};
  // 1. Mid-pass Z-only, Color-only, and Stencil-only clears lower in-pass without splitting.
  for (std::uint32_t clrFlags : {2u, 1u, 4u}) {
    ChunkBuilder b;
    b.bindTargets(0u, 4u);
    b.setDepthStencilEnable(true, clrFlags == 4u);
    b.draw();
    b.clear(clrFlags, 0xff224466u, /*partial=*/true);
    b.draw();
    b.seal();

    TbdrOracleOps ops;
    ops.inPassClearEnabled = true;
    DirectMetalEncoder enc;
    enc.state().bindToCurrentThread();
    const auto r = enc.encodeWireChunk(b.chunk, ops, tbdrOpts);
    require(r.succeeded && r.inPassClears == 1u && ops.inPassClearCalls == 1u &&
                ops.lastInPassClearFlags == clrFlags,
            "mid-pass partial clear must lower to 1 in-pass clear draw");
    require(r.openedPasses == 1u, "mid-pass in-pass clear must not split the render pass");
  }

  // 2. Full-overwrite clear (flags=7, full cover) prefers CloseAndCoalesce + discard.
  {
    ChunkBuilder b;
    b.bindTargets(0u, 4u);
    b.setDepthStencilEnable(true, true);
    b.draw();
    b.clear(7u, 0xff112233u, /*partial=*/false);
    b.draw();
    b.seal();

    TbdrOracleOps ops;
    ops.inPassClearEnabled = true;
    DirectMetalEncoder enc;
    enc.state().bindToCurrentThread();
    const auto r = enc.encodeWireChunk(b.chunk, ops, tbdrOpts);
    require(r.succeeded && r.inPassClears == 0u && ops.inPassClearCalls == 0u,
            "full-overwrite clear must prefer CloseAndCoalesce over InPassClearDraw");
    require(r.pendingClearsFused == 1u && ops.depthDiscards >= 1u,
            "full-overwrite clear must coalesce and discard prior depth");
  }

  // 3. Fail-closed: active occlusion query declines in-pass clear.
  {
    ChunkBuilder b;
    b.bindTargets(0u, 4u);
    b.setDepthStencilEnable(true, false);
    b.draw();
    b.clear(2u, 0u, /*partial=*/true);
    b.draw();
    b.seal();

    TbdrOracleOps ops;
    ops.inPassClearEnabled = true;
    ops.occlusionActive = true;
    DirectMetalEncoder enc;
    enc.state().bindToCurrentThread();
    const auto r = enc.encodeWireChunk(b.chunk, ops, tbdrOpts);
    require(r.succeeded && r.inPassClears == 0u && ops.inPassClearCalls == 0u,
            "active occlusion query must block in-pass clear");
  }

  // 4. Fail-closed: preexisting pass with omitted color0 blocks color in-pass clear.
  {
    ChunkBuilder b;
    b.bindTargets(0u, 4u);
    b.clear(1u, 0xff334455u, /*partial=*/true);
    b.seal();

    TbdrOracleOps ops;
    ops.inPassClearEnabled = true;
    ops.passOpen = true;
    ops.openRts = {core::Handle{2u}, {}, {}, {}};
    ops.openDs = core::Handle{6u};
    DirectMetalEncoder enc;
    enc.state().bindToCurrentThread();
    enc.state().renderTargets = ops.openRts;
    enc.state().depthStencil = ops.openDs;
    enc.state().onRenderPassOpened(
        ops.openRts, ops.openDs, {},
        OpenedPassAttachments{.depth = true, .stencil = true, .omittedColorMask = 1u});
    const auto r = enc.encodeWireChunk(b.chunk, ops, tbdrOpts);
    require(r.succeeded && r.inPassClears == 0u && ops.inPassClearCalls == 0u,
            "Rule-H omitted color attachment must block color in-pass clear");
  }

  // 5. Fail-closed: preexisting pass with unwritten-stencil elision blocks stencil in-pass clear.
  {
    ChunkBuilder b;
    b.bindTargets(0u, 4u);
    b.clear(4u, 0x5au, /*partial=*/true);
    b.seal();

    TbdrOracleOps ops;
    ops.inPassClearEnabled = true;
    ops.passOpen = true;
    ops.openRts = {core::Handle{2u}, {}, {}, {}};
    ops.openDs = core::Handle{6u};
    DirectMetalEncoder enc;
    enc.state().bindToCurrentThread();
    enc.state().renderTargets = ops.openRts;
    enc.state().depthStencil = ops.openDs;
    enc.state().onRenderPassOpened(
        ops.openRts, ops.openDs, {},
        OpenedPassAttachments{.depth = true, .stencil = true, .unwrittenStencilElided = true});
    const auto r = enc.encodeWireChunk(b.chunk, ops, tbdrOpts);
    require(r.succeeded && r.inPassClears == 0u && ops.inPassClearCalls == 0u,
            "unwritten-stencil elision must block stencil in-pass clear");
  }
}

void testLookaheadBufferSnapshotsAndUploadHandleFilter() {
  struct DummyVbDrawOps : TbdrOracleOps {
    std::uint8_t computeFullscreenOpaqueOverwriteMask(
        const DirectEncodeState& state, std::uint32_t, const D9CCommandChunkWireDrawHeader&,
        std::span<const DirectWireBufferSnapshot> bufferSnapshots, std::span<const std::byte>,
        std::span<const std::byte>, const PendingClearState*,
        std::span<const DirectInStreamUpload> = {}) override {
      if (state.streams[0].handle.value != 88u) return 0u;
      for (const auto& snap : bufferSnapshots) {
        if (snap.buffer.value == 88u && snap.contentsAddress != 0u) {
          return 0x1u;  // RT0 full overwrite proved from lookahead bufferSnapshots
        }
      }
      return 0u;
    }
  };

  auto runCase = [](bool includeUploadRec, std::uint64_t uploadedBufVal, bool includeInStreamMeta,
                    std::uint8_t expectLocalDiscard, const char* label) {
    ChunkBuilder local;
    local.bindTargets(0u, D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX);
    local.draw();
    if (includeUploadRec) {
      D9CCommandRecordCommitSharedUploadRanges upHdr{};
      upHdr.rangeCount = 1u;
      upHdr.newProducerCursor = 64u;
      auto pay = bytes(upHdr);
      D9CBufferRangeUpload rng{};
      rng.objectId = uploadedBufVal;
      rng.generation = 1u;
      rng.size = 64u;
      const auto rb = bytes(rng);
      pay.insert(pay.end(), rb.begin(), rb.end());
      const std::uint32_t upRecIdx = static_cast<std::uint32_t>(local.records.size());
      local.add(D9C_COMMAND_RECORD_COMMIT_SHARED_UPLOAD_RANGES, std::move(pay));
      if (includeInStreamMeta) {
        DirectInStreamUpload meta{};
        meta.recordIndex = upRecIdx;
        meta.touchedBuffers.push_back(core::Handle{uploadedBufVal});
        local.chunk.inStreamUploads.push_back(std::move(meta));
      }
    }
    local.seal();

    ChunkBuilder la;
    la.chunk.chunkSeqId = 2u;
    const std::uint32_t vbIdx = static_cast<std::uint32_t>(la.chunk.handles.size());
    la.chunk.handles.push_back(DirectWireHandleRef{.handle = core::Handle{88u}});
    la.bindTargets(0u, D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX);
    D9CCommandChunkWireDrawHeader dh{};
    dh.primitiveType = 4u;
    dh.primitiveCount = 1u;
    dh.sectionCount = 1u;
    dh.sectionTableOffset = sizeof(dh);
    dh.sectionPayloadOffset = sizeof(dh) + sizeof(D9CCommandChunkWireSectionDesc);
    auto dp = bytes(dh);
    dp.resize(dh.sectionPayloadOffset);
    D9CCommandChunkWireStreamBinding ss{0u, 1u, vbIdx, 0u, 16u, 1u, 0u};
    D9CCommandChunkWireSectionDesc sd{D9C_COMMAND_CHUNK_SECTION_STREAM, sizeof(ss), 1u,
                                      static_cast<std::uint32_t>(dp.size()), sizeof(ss)};
    std::memcpy(dp.data() + dh.sectionTableOffset, &sd, sizeof(sd));
    const auto sb = bytes(ss);
    dp.insert(dp.end(), sb.begin(), sb.end());
    la.add(D9C_COMMAND_RECORD_DRAW_PRIMITIVE, std::move(dp));
    la.seal();

    const std::uint8_t dummyVert = 0u;
    DirectWireBufferSnapshot snap{};
    snap.buffer = core::Handle{88u};
    snap.contentsAddress = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(&dummyVert));
    snap.size = 64u;
    std::array<DirectWireBufferSnapshot, 1> laSnaps{};
    laSnaps[0] = std::move(snap);

    const std::array<ChunkLookaheadView, 1> laViews{{
        ChunkLookaheadView{
            {la.chunk.slab.data(), la.chunk.slab.size()},
            la.chunk.handles,
            la.chunk.recordCount,
            false,
            false,
            la.chunk.chunkSeqId,
            true,
            laSnaps,
            la.chunk.inStreamUploads,
        },
    }};

    DummyVbDrawOps ops;
    DirectEncodeState st;
    DirectEncodeState fsScratch;
    ChunkPassDag dag;
    const auto owner = [&](core::Handle h) { return ops.resolveOwningTextureId(h); };
    require(dag.build(
                {local.chunk.slab.data(), local.chunk.slab.size()}, local.chunk.handles,
                local.chunk.recordCount, st, true, false, 0u, false, owner, owner,
                [](core::Handle, core::Handle, std::uint32_t) { return 0u; },
                [&](const std::array<core::Handle, 4>& rts, core::Handle ds, std::uint32_t flags,
                    const D9CViewport& vp, const D9CRect& sc, bool se) {
                  return ops.resolveAttachmentClearFacts(rts, ds, flags, vp, sc, se);
                },
                laViews, nullptr, nullptr, nullptr, false, false, true, false, nullptr,
                [&](const DirectEncodeState& fsSt, std::uint32_t recType,
                    const D9CCommandChunkWireDrawHeader& drawHdr,
                    std::span<const DirectWireBufferSnapshot> snaps, std::span<const std::byte> upV,
                    std::span<const std::byte> upI, const PendingClearState* pend) {
                  return ops.computeFullscreenOpaqueOverwriteMask(fsSt, recType, drawHdr, snaps,
                                                                  upV, upI, pend);
                },
                &fsScratch, local.chunk.bufferSnapshots, local.chunk.inStreamUploads),
            label);
    const auto evs = dag.events();
    require(evs.size() >= 2u, label);
    require(evs[0].hints.colorDiscardMask == expectLocalDiscard, label);
  };

  runCase(true, 99u, true, 1u,
          "unrelated UploadCommit must allow lookahead VB fullscreen overwrite color discard");
  runCase(true, 88u, true, 0u,
          "UploadCommit targeting quad VB must fail closed and keep color store");
  runCase(true, 99u, false, 0u, "UploadCommit missing inStreamUploads metadata must fail closed");
}

void testMultiClearProducerSubpassFusion() {
  struct MultiClearFusionOps : TbdrOracleOps {
    std::uint32_t fusedOpens = 0u;
    std::uint32_t fusedAdvances = 0u;
    std::uint32_t complexClearRejects = 0u;
    bool supportsSubpassFusion() const noexcept override { return true; }
    void noteSubpassFusionDiag(SubpassFusionDiagReason reason,
                               std::uint64_t delta = 1u) noexcept override {
      if (reason == SubpassFusionDiagReason::RejectComplexClear) {
        complexClearRejects += static_cast<std::uint32_t>(delta);
      }
    }
    bool resolveSubpassSurfaceMeta(core::Handle surface, SubpassSurfaceMeta& out) const override {
      out = {};
      out.handle = surface.value;
      out.owningTex = resolveOwningTextureId(surface);
      out.width = 64u;
      out.height = 64u;
      out.sampleCount = 1u;
      return out.owningTex != 0u;
    }
    std::uint32_t resolveSampledTextureMaskForShaders(core::Handle, core::Handle,
                                                      std::uint32_t ffpStageMask) override {
      return ffpStageMask;
    }
    SubpassDrawFusionCheck inspectSubpassDrawFusion(
        const DirectEncodeState& state, std::uint32_t, const D9CCommandChunkWireDrawHeader&,
        std::span<const DirectWireHandleRef>, std::span<const DirectWireBufferSnapshot>,
        std::span<const std::byte>, std::span<const std::byte>,
        std::span<const std::uint64_t> earlierWrittenOwningIds, std::uint32_t, std::uint32_t,
        std::span<const DirectInStreamUpload> = {}) override {
      SubpassDrawFusionCheck chk{};
      if ((state.nonNullTextureMask & 1u) == 0u) return chk;
      const std::uint64_t texOwn = resolveSampledTextureOwningId(state.textures[0]);
      for (std::uint64_t w : earlierWrittenOwningIds) {
        if (w == texOwn) {
          chk.eligible = true;
          chk.tileInputCount = 1u;
          chk.tileInputSamplers[0] = 0u;
          chk.tileInputOwningIds[0] = texOwn;
          return chk;
        }
      }
      return chk;
    }
    bool openFusedSubpassRenderPass(
        const MultiSubpassFusionPlan& plan,
        const std::array<std::optional<PendingClearState>, kMaxFusedSubpasses>& stageClears,
        core::Handle sharedDs, const PassDagHints& hints, ActivePassWriteTextures& writesOut,
        bool& outStencilAttached, bool* outDepthAttached) override {
      require(plan.stageCount == 2u, "expected 2-stage fused plan");
      require(stageClears[0].has_value() && stageClears[0]->aspects == 3u,
              "producer clear must coalesce COLOR (1) and DEPTH (2) aspects");
      writesOut = {};
      writesOut.owningTextures[0] = resolveOwningTextureId(core::Handle{plan.physicalRtHandles[0]});
      writesOut.count = 1u;
      passOpen = true;
      openRts = {core::Handle{plan.physicalRtHandles[0]}, {}, {}, {}};
      openDs = sharedDs;
      activeHints = hints;
      activeDepthAttached = static_cast<bool>(sharedDs);
      activeStencilAttached = false;
      outStencilAttached = false;
      if (outDepthAttached) *outDepthAttached = activeDepthAttached;
      ++fusedOpens;
      return true;
    }
    bool advanceFusedSubpass(std::uint8_t, const MultiSubpassFusionPlan&,
                             const std::array<core::Handle, 4>& logicalRts,
                             const std::array<std::uint8_t, kMaxTileReadsPerSubpass>&) override {
      openRts = logicalRts;
      ++fusedAdvances;
      return true;
    }
  };

  ChunkBuilder b;
  b.bindTargets(0u, 4u);
  b.setDepthStencilEnable(true, false);
  b.clear(1u, 0xff000000u);  // Clear(TARGET)
  b.clear(2u, 0u);           // Clear(ZBUFFER)
  b.draw();
  b.bindTargets(2u, 4u);
  b.bindTex0(1u);  // sample RT0_tex -> feeds RT1
  b.draw();
  b.seal();

  DirectEncodeChunkOptions opts;
  opts.midChunkPolicy = MidChunkCommitPolicy::Off;
  MultiClearFusionOps ops;
  DirectMetalEncoder enc;
  enc.state().bindToCurrentThread();
  const auto r = enc.encodeWireChunk(b.chunk, ops, opts);
  require(r.succeeded, "multi-clear fusion encode failed");
  require(ops.complexClearRejects == 0u,
          "multi-clear producer must not reject as RejectComplexClear");
  require(ops.fusedOpens == 1u && ops.fusedAdvances == 1u && r.pendingClearsFused == 2u,
          "producer with Clear(TARGET)+Clear(ZBUFFER) must fuse into 1 multi-subpass render pass");
}

}  // namespace

int main() {
  testSharedUpOrdering();
  testCrossPassColorAndDsElision();
  testInterveningSampleBlocksColorElisionOnly();
  testUnusedStencilPruningAndInPassMerge();
  testSafetyGuards();
  testSrgbWriteEnablePassSplit();
  testGraduatedPassElisionRules();
  testUploadedNonWritableTextureTrackedInSampledHints();
  testSampledTexIdsOverflowSetsReadsAllTextures();
  testInPassClearDagEncoderLockstep();
  testLookaheadBufferSnapshotsAndUploadHandleFilter();
  testMultiClearProducerSubpassFusion();
  testRandomizedProperty();
  return 0;
}
