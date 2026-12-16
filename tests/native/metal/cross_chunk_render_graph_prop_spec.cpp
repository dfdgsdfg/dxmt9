#include "metal/dxmt9_chunk_pass_dag.hpp"
#include "metal/dxmt9_direct_encode_state.hpp"
#include "metal/dxmt9_direct_metal_encoder.hpp"
#include "metal/dxmt9_direct_wire_storage.hpp"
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
    std::fprintf(stderr, "cross_chunk_render_graph_prop_spec failed: %s\n", msg);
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
// 6: Q0 (h=8, owner=8)
// 7+: read-only textures (h=100+, owner=100+)
struct ChunkBuilder {
  DirectWireSlabPool pool{1u};
  ValidatedWireChunk chunk{};
  std::vector<D9CCommandChunkWireRecordHeader> records;
  std::vector<std::byte> arena;

  explicit ChunkBuilder(std::uint32_t extraRoTextures = 0u, std::uint64_t seqId = 1u) {
    chunk.chunkSeqId = seqId;
    for (std::uint64_t hVal : {2u, 3u, 4u, 5u, 6u, 7u, 8u}) {
      DirectWireHandleRef ref;
      ref.handle = core::Handle{hVal};
      chunk.handles.push_back(std::move(ref));
    }
    for (std::uint32_t k = 0u; k < extraRoTextures; ++k) {
      DirectWireHandleRef ref;
      ref.handle = core::Handle{100u + k};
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
    if (dsIdx != D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX) {
      secs.push_back(section(8u, D9CCommandChunkWireDepthStencilBinding{1u, dsIdx}));
    } else {
      secs.push_back(section(
          8u, D9CCommandChunkWireDepthStencilBinding{0u, D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX}));
    }
    add(28u, drawPacket(std::move(secs)));
  }

  void setDepthStencilEnable(bool zEn, bool stEn) {
    const std::array<D9CCommandChunkWireRenderState, 2> pair{{
        {core::RS_Z_ENABLE, zEn ? 1u : 0u},
        {core::RS_STENCIL_ENABLE, stEn ? 1u : 0u},
    }};
    add(28u, drawPacket({{1u, sizeof(D9CCommandChunkWireRenderState), 2u, bytes(pair)}}));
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

  void queryEnd() {
    D9CCommandChunkWireQueryIssue q{};
    q.queryHandleIndex = 6u;
    q.flags = 0u;
    add(D9C_COMMAND_RECORD_QUERY_ISSUE, bytes(q));
  }

  void colorFill(std::uint32_t surfIdx, bool partial = false, std::uint32_t argb = 0xff334455u) {
    D9CCommandChunkWireColorFill cf{};
    cf.surfaceHandleIndex = surfIdx;
    cf.colorARGB = argb;
    cf.hasRect = partial ? 1u : 0u;
    add(D9C_COMMAND_RECORD_COLOR_FILL, bytes(cf));
  }

  void stretchRect(std::uint32_t srcIdx, std::uint32_t dstIdx, bool partialDst = false) {
    D9CCommandChunkWireStretchRect sr{};
    sr.srcHandleIndex = srcIdx;
    sr.dstHandleIndex = dstIdx;
    sr.hasDstRect = partialDst ? 1u : 0u;
    add(D9C_COMMAND_RECORD_STRETCH_RECT, bytes(sr));
  }

  void present(std::uint32_t srcIdx = 0u) {
    D9CCommandChunkWirePresent p{};
    p.sourceHandleIndex = srcIdx;
    add(D9C_COMMAND_RECORD_PRESENT, bytes(p));
  }

  void readback(std::uint32_t srcIdx = 0u, std::uint32_t dstIdx = 2u) {
    D9CCommandChunkWireReadback r{};
    r.srcHandleIndex = srcIdx;
    r.dstHandleIndex = dstIdx;
    add(D9C_COMMAND_RECORD_READBACK, bytes(r));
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

  ChunkLookaheadView view() const noexcept {
    return ChunkLookaheadView{
        std::span<const std::byte>(chunk.slab.data(), chunk.slab.size()),
        std::span<const DirectWireHandleRef>(chunk.handles),
        chunk.recordCount,
        chunk.hasPresent,
        chunk.hasReadback,
    };
  }
};

struct RegionVal {
  std::uint32_t full = 0u;
  std::uint32_t edge = 0u;
  bool operator==(const RegionVal&) const = default;
};

static constexpr std::uint32_t kGarbage = 0xdead9999u;

struct CrossChunkOracleOps final : public DirectMetalBackendOps {
  // [0]=RT0, [1]=RT1, [2]=Depth, [3]=Stencil
  std::array<RegionVal, 4> sutMem{};
  std::array<RegionVal, 4> refMem{};
  std::array<RegionVal, 4> tile{};
  std::array<RegionVal, 4> refTile{};

  bool passOpen = false;
  bool openDsHasDepth = false;
  bool openDsHasStencil = false;
  std::array<core::Handle, 4> openRts{};
  core::Handle openDs{};
  PassDagHints activeHints{};
  bool clipped = false;
  std::uint32_t writeGen = 10u;

  std::uint32_t crossPresentDepthDiscards = 0u;
  std::uint32_t crossChunkColorDiscards = 0u;
  std::uint32_t crossChunkDepthDiscards = 0u;

  static int rtIndex(core::Handle h) noexcept {
    if (h.value == 2u) return 0;
    if (h.value == 4u) return 1;
    return -1;
  }

  static int ownerToRtIndex(std::uint64_t owner) noexcept {
    if (owner == 10u) return 0;
    if (owner == 20u) return 1;
    return -1;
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

  std::uint32_t resolveSampledTextureMaskForShaders(core::Handle, core::Handle,
                                                    std::uint32_t) override {
    return 1u;
  }

  std::uint32_t resolveSampledTextureMask(const DirectEncodeState& state) override {
    return state.nonNullTextureMask & 1u;
  }

  PendingClearEligibilityInput resolveAttachmentClearFacts(const std::array<core::Handle, 4>& rts,
                                                           core::Handle ds, std::uint32_t flags,
                                                           const D9CViewport&, const D9CRect&,
                                                           bool) const override {
    PendingClearEligibilityInput f{};
    f.requestedAspects = static_cast<std::uint8_t>(flags & 7u);
    f.viewportCoversAttachment = true;
    f.scissorCoversAttachment = true;
    f.preservesUnclearedAspects = true;
    for (auto h : rts) {
      if (h) f.backingPresentAspects |= 1u;
    }
    if (ds) f.backingPresentAspects |= 6u;
    return f;
  }

  bool openRenderPass(const std::array<core::Handle, 4>& rts, core::Handle ds,
                      const PendingClearState* clear, ActivePassWriteTextures& writesOut,
                      std::uint8_t eagerDiscardAspects, bool deferDsStore) override {
    PassDagHints fallback{};
    fallback.dsDiscardMask = eagerDiscardAspects;
    fallback.deferDsStore = deferDsStore;
    fallback.passUsesDepth = true;
    fallback.passUsesStencil = true;
    bool ignored = false;
    return openRenderPassWithHints(rts, ds, clear, writesOut, fallback, ignored);
  }

  bool openRenderPassWithHints(const std::array<core::Handle, 4>& rts, core::Handle ds,
                               const PendingClearState* clear, ActivePassWriteTextures& writesOut,
                               const PassDagHints& hints, bool& outStencilAttached,
                               bool* outDepthAttached = nullptr) override {
    require(!passOpen, "double openRenderPass");
    passOpen = true;
    openRts = rts;
    openDs = ds;
    openDsHasDepth = false;
    openDsHasStencil = false;
    activeHints = hints;
    outStencilAttached = false;
    if (outDepthAttached) *outDepthAttached = false;
    writesOut = {};
    bool hasAnyRt = false;
    for (auto rt : rts) {
      if (!rt) continue;
      hasAnyRt = true;
      const int idx = rtIndex(rt);
      if (idx >= 0) {
        const bool cleared = clear && (clear->aspects & 1u);
        tile[idx] = cleared ? RegionVal{clear->colorARGB, clear->colorARGB} : sutMem[idx];
        refTile[idx] = cleared ? RegionVal{clear->colorARGB, clear->colorARGB} : refMem[idx];
        if (!cleared) {
          require(sutMem[idx] == refMem[idx], "RT Load saw discarded memory");
        }
      }
      writesOut.owningTextures[writesOut.count++] = resolveOwningTextureId(rt);
    }
    if (ds) {
      const bool clrD = clear && (clear->aspects & 2u);
      const bool clrS = clear && (clear->aspects & 4u);
      const bool canOmit = hints.valid;
      const bool omitD =
          canOmit && !hints.passUsesDepth && !clrD && (hasAnyRt || hints.passUsesStencil || clrS);
      const bool omitS = canOmit && !hints.passUsesStencil && !clrS && (hasAnyRt || !omitD);
      openDsHasDepth = !omitD;
      openDsHasStencil = !omitS;
      outStencilAttached = openDsHasStencil;
      if (outDepthAttached) *outDepthAttached = openDsHasDepth;
      if (openDsHasDepth) {
        tile[2] = clrD ? RegionVal{0x3f800000u, 0x3f800000u} : sutMem[2];
        refTile[2] = clrD ? RegionVal{0x3f800000u, 0x3f800000u} : refMem[2];
        if (!clrD) require(sutMem[2] == refMem[2], "Depth Load saw discarded memory");
      }
      if (openDsHasStencil) {
        tile[3] = clrS ? RegionVal{clear->stencil, clear->stencil} : sutMem[3];
        refTile[3] = clrS ? RegionVal{clear->stencil, clear->stencil} : refMem[3];
        if (!clrS) require(sutMem[3] == refMem[3], "Stencil Load saw discarded memory");
      }
      if (openDsHasDepth || openDsHasStencil) {
        writesOut.owningTextures[writesOut.count++] = resolveOwningTextureId(ds);
      }
    }
    return true;
  }

  void closeRenderPass() override {
    closeRenderPassWithDiscard(0u, 0u, perf::EncoderSplitReason::Final);
  }

  void closeRenderPassWithDiscard(std::uint8_t discardAspects, std::uint8_t colorDiscardMask,
                                  perf::EncoderSplitReason) override {
    if (!passOpen) return;
    const std::uint8_t effDsDiscard = static_cast<std::uint8_t>(
        activeHints.dsDiscardMask | (activeHints.deferDsStore ? discardAspects : 0u));
    const std::uint8_t effColorDiscard = static_cast<std::uint8_t>(
        activeHints.colorDiscardMask | (activeHints.deferColorStoreMask & colorDiscardMask));
    for (std::size_t s = 0u; s < openRts.size(); ++s) {
      if (!openRts[s]) continue;
      const int idx = rtIndex(openRts[s]);
      if (idx < 0) continue;
      const bool discardColor = (effColorDiscard & (1u << s)) != 0u;
      sutMem[idx] = discardColor ? RegionVal{kGarbage, kGarbage} : tile[idx];
      refMem[idx] = refTile[idx];
    }
    if (openDs) {
      if (openDsHasDepth) {
        sutMem[2] = (effDsDiscard & 2u) ? RegionVal{kGarbage, kGarbage} : tile[2];
        refMem[2] = refTile[2];
      }
      if (openDsHasStencil) {
        sutMem[3] = (effDsDiscard & 4u) ? RegionVal{kGarbage, kGarbage} : tile[3];
        refMem[3] = refTile[3];
      }
    }
    passOpen = false;
    openDsHasDepth = false;
    openDsHasStencil = false;
    openRts = {};
    openDs = {};
  }

  bool emitImmediateClear(const D9CCommandChunkWireClear& clear,
                          std::span<const D9CRect> clearRects,
                          const std::array<core::Handle, 4>& rts, core::Handle ds,
                          const D9CViewport&, const D9CRect&, bool) override {
    const bool partial = !clearRects.empty();
    if (clear.flags & 1u) {
      for (auto rt : rts) {
        const int idx = rtIndex(rt);
        if (idx < 0) continue;
        if (partial) {
          require(sutMem[idx] == refMem[idx], "partial color clear observed discarded mem");
          sutMem[idx].full = clear.colorARGB;
          refMem[idx].full = clear.colorARGB;
        } else {
          sutMem[idx] = {clear.colorARGB, clear.colorARGB};
          refMem[idx] = {clear.colorARGB, clear.colorARGB};
        }
      }
    }
    if (ds && (clear.flags & 2u)) {
      if (partial) {
        require(sutMem[2] == refMem[2], "partial depth clear observed discarded mem");
        sutMem[2].full = 0x3f800000u;
        refMem[2].full = 0x3f800000u;
      } else {
        sutMem[2] = {0x3f800000u, 0x3f800000u};
        refMem[2] = {0x3f800000u, 0x3f800000u};
      }
    }
    if (ds && (clear.flags & 4u)) {
      if (partial) {
        require(sutMem[3] == refMem[3], "partial stencil clear observed discarded mem");
        sutMem[3].full = clear.stencil;
        refMem[3].full = clear.stencil;
      } else {
        sutMem[3] = {clear.stencil, clear.stencil};
        refMem[3] = {clear.stencil, clear.stencil};
      }
    }
    return true;
  }

  bool flushDirtyBindingsAndDraw(DirectEncodeState& state, std::uint32_t,
                                 const D9CCommandChunkWireDrawHeader&,
                                 std::span<const DirectWireHandleRef>,
                                 std::span<const DirectWireBufferSnapshot>,
                                 const DirectUpData&) override {
    if (state.textures[0]) {
      const std::uint64_t owner = resolveOwningTextureId(state.textures[0]);
      if (owner == 10u) {
        require(sutMem[0] == refMem[0], "RT0 sample observed discarded mem");
      } else if (owner == 20u) {
        require(sutMem[1] == refMem[1], "RT1 sample observed discarded mem");
      } else if (owner == 30u) {
        require(sutMem[2] == refMem[2], "Depth sample observed discarded mem");
      }
    }
    const std::uint32_t v = ++writeGen;
    for (auto rt : openRts) {
      const int idx = rtIndex(rt);
      if (idx >= 0) {
        tile[idx] = {v, tile[idx].edge};
        refTile[idx] = {v, refTile[idx].edge};
      }
    }
    if (openDs) {
      const bool zEn = state.renderStates[core::RS_Z_ENABLE] != 0u;
      const bool zWrite = state.renderStates[core::RS_Z_WRITE_ENABLE] != 0u;
      const bool zUses =
          zEn && (zWrite || state.renderStates[core::RS_Z_FUNC] !=
                                static_cast<std::uint32_t>(core::CompareFunc::Always));
      if (zUses) {
        require(openDsHasDepth, "Z draw without depth attachment");
      }
      if (zEn && zWrite) {
        tile[2] = {v, tile[2].edge};
        refTile[2] = {v, refTile[2].edge};
      }
      if (state.renderStates[core::RS_STENCIL_ENABLE]) {
        require(openDsHasStencil, "Stencil draw without stencil attachment");
        tile[3] = {v, tile[3].edge};
        refTile[3] = {v, refTile[3].edge};
      }
    }
    return true;
  }

  bool emitSurfaceOp(std::uint32_t, std::span<const std::byte>,
                     std::span<const DirectWireHandleRef>) override {
    return true;
  }
  bool emitQueryIssue(std::span<const std::byte>, std::span<const DirectWireHandleRef>,
                      std::uint64_t) override {
    return true;
  }
  bool supportsInPassQueries() const noexcept override { return true; }
  InPassQueryResult tryEmitInPassQueryIssue(std::span<const std::byte>,
                                            std::span<const DirectWireHandleRef>,
                                            std::uint64_t) override {
    return InPassQueryResult::Handled;
  }
  bool emitReadback(std::span<const std::byte> payload,
                    std::span<const DirectWireHandleRef> handles) override {
    (void)payload;
    (void)handles;
    require(sutMem == refMem, "Readback observed discarded mem");
    return true;
  }
  bool emitPresentTail(std::span<const std::byte> payload,
                       std::span<const DirectWireHandleRef> handles, std::uint64_t,
                       std::uint64_t) override {
    if (payload.size() >= sizeof(D9CCommandChunkWirePresent)) {
      D9CCommandChunkWirePresent p{};
      std::memcpy(&p, payload.data(), sizeof(p));
      if (p.sourceHandleIndex < handles.size()) {
        const int idx = ownerToRtIndex(resolveOwningTextureId(handles[p.sourceHandleIndex].handle));
        if (idx >= 0) {
          require(sutMem[idx] == refMem[idx], "Present source observed discarded mem");
        }
      }
    }
    return true;
  }
  bool commitSubCommandBuffer(bool, std::uint64_t, bool, std::uint64_t) override { return true; }
  bool drainCommittedPrefixFence() override { return true; }
};

void testReadOnlyTextureStorm() {
  ChunkBuilder b(120u);
  b.bindTargets(0u, 4u);
  b.setDepthStencilEnable(true, true);
  for (std::uint32_t k = 0u; k < 120u; ++k) {
    b.bindTex0(7u + k);
    b.draw();
  }
  b.clear(7u);
  b.seal();

  CrossChunkOracleOps ops;
  DirectEncodeState st;
  ChunkPassDag dag;
  const bool ok = dag.build(
      std::span<const std::byte>(b.chunk.slab.data(), b.chunk.slab.size()), b.chunk.handles,
      b.chunk.recordCount, st,
      /*omitUnusedDsPass=*/true, /*perNRecordsEnabled=*/false, 0u, false,
      [&](core::Handle h) { return ops.resolveOwningTextureId(h); },
      [&](core::Handle h) { return ops.resolveOwningTextureId(h); },
      [&](core::Handle, core::Handle, std::uint32_t) { return 1u; },
      [&](const std::array<core::Handle, 4>& rts, core::Handle ds, std::uint32_t fl,
          const D9CViewport& vp, const D9CRect& sc,
          bool se) { return ops.resolveAttachmentClearFacts(rts, ds, fl, vp, sc, se); });
  require(ok && dag.valid(), "120 read-only textures DAG build must succeed");
  // First draw record is index 2 (bindTargets=0, setDepthStencilEnable=1, bindTex0=2, draw=3).
  const PassDagHints* hints = dag.findHintsForDrawRecord(3u);
  require(hints != nullptr && hints->valid, "Pass hints missing after 120 RO textures");
  require(hints->colorDiscardMask == 1u, "RT0 should discard after RO texture storm");
  require(hints->dsDiscardMask == 6u, "DS0 should discard after RO texture storm");
}

void testQueryTransparency() {
  {
    ChunkBuilder b;
    b.bindTargets(0u, 4u);
    b.setDepthStencilEnable(true, true);
    b.draw();
    b.queryEnd();
    b.clear(7u);
    b.seal();
    CrossChunkOracleOps ops;
    DirectEncodeState st;
    ChunkPassDag dag;
    require(dag.build(
                std::span<const std::byte>(b.chunk.slab.data(), b.chunk.slab.size()),
                b.chunk.handles, b.chunk.recordCount, st, true, false, 0u, false,
                [&](core::Handle h) { return ops.resolveOwningTextureId(h); },
                [&](core::Handle h) { return ops.resolveOwningTextureId(h); },
                [&](core::Handle, core::Handle, std::uint32_t) { return 1u; },
                [&](const std::array<core::Handle, 4>& rts, core::Handle ds, std::uint32_t fl,
                    const D9CViewport& vp, const D9CRect& sc,
                    bool se) { return ops.resolveAttachmentClearFacts(rts, ds, fl, vp, sc, se); }),
            "query->clear DAG build");
    const PassDagHints* hints = dag.findHintsForDrawRecord(2u);
    require(hints && hints->valid, "query->clear hints valid");
    require(hints->dsDiscardMask == 6u && hints->colorDiscardMask == 1u,
            "query must not block store elision before Clear");
  }
  {
    ChunkBuilder b;
    b.bindTargets(0u, 4u);
    b.setDepthStencilEnable(true, true);
    b.draw();
    b.queryEnd();
    b.bindTargets(2u, 4u);
    b.draw();
    b.seal();
    CrossChunkOracleOps ops;
    DirectEncodeState st;
    ChunkPassDag dag;
    require(dag.build(
                std::span<const std::byte>(b.chunk.slab.data(), b.chunk.slab.size()),
                b.chunk.handles, b.chunk.recordCount, st, true, false, 0u, false,
                [&](core::Handle h) { return ops.resolveOwningTextureId(h); },
                [&](core::Handle h) { return ops.resolveOwningTextureId(h); },
                [&](core::Handle, core::Handle, std::uint32_t) { return 1u; },
                [&](const std::array<core::Handle, 4>& rts, core::Handle ds, std::uint32_t fl,
                    const D9CViewport& vp, const D9CRect& sc,
                    bool se) { return ops.resolveAttachmentClearFacts(rts, ds, fl, vp, sc, se); }),
            "query->load DAG build");
    const PassDagHints* hints = dag.findHintsForDrawRecord(2u);
    require(hints && hints->valid, "query->load hints valid");
    require(hints->dsDiscardMask == 0u, "DS read after Query must stay stored");
  }
}

void testCrossChunkAndPresentBackwardLiveness() {
  // 1) Chunk0: Pass(RT0+DS0), Present(RT0) -> Chunk1: Clear(RT0+DS0)
  // Color0 must be stored for Present, Depth/Stencil must discard!
  {
    ChunkBuilder c0(0u, 1u);
    c0.bindTargets(0u, 4u);
    c0.setDepthStencilEnable(true, true);
    c0.draw();
    c0.present(0u);
    c0.seal();

    ChunkBuilder c1(0u, 2u);
    c1.clear(7u);
    c1.bindTex0(D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX);
    c1.draw();
    c1.seal();

    CrossChunkOracleOps ops;
    DirectEncodeState st;
    const auto la = c1.view();
    ChunkPassDag dag;
    require(dag.build(
                std::span<const std::byte>(c0.chunk.slab.data(), c0.chunk.slab.size()),
                c0.chunk.handles, c0.chunk.recordCount, st, true, false, 0u, false,
                [&](core::Handle h) { return ops.resolveOwningTextureId(h); },
                [&](core::Handle h) { return ops.resolveOwningTextureId(h); },
                [&](core::Handle, core::Handle, std::uint32_t) { return 1u; },
                [&](const std::array<core::Handle, 4>& rts, core::Handle ds, std::uint32_t fl,
                    const D9CViewport& vp, const D9CRect& sc,
                    bool se) { return ops.resolveAttachmentClearFacts(rts, ds, fl, vp, sc, se); },
                std::span<const ChunkLookaheadView>(&la, 1u)),
            "cross-present DAG build");
    const PassDagHints* hints = dag.findHintsForDrawRecord(2u);
    require(hints && hints->valid, "cross-present hints valid");
    require(hints->colorDiscardMask == 0u, "Present source RT0 must stay stored");
    require(hints->dsDiscardMask == 6u, "DS0 must discard across Present before next-chunk Clear");
  }

  // 2) Chunk0: Pass(RT1+DS0) -> Chunk1: Pass(RT0, sample RT1_tex), Clear(RT1+DS0)
  // RT1 must stay stored (sampled in Chunk1), DS0 must discard!
  {
    ChunkBuilder c0(0u, 1u);
    c0.bindTargets(2u, 4u);
    c0.setDepthStencilEnable(true, true);
    c0.draw();
    c0.seal();

    ChunkBuilder c1(0u, 2u);
    c1.bindTargets(0u, D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX);
    c1.setDepthStencilEnable(false, false);
    c1.bindTex0(3u);  // RT1_tex
    c1.draw();
    c1.bindTargets(2u, 4u);
    c1.clear(7u);
    c1.bindTex0(D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX);
    c1.draw();
    c1.seal();

    CrossChunkOracleOps ops;
    DirectEncodeState st;
    const auto la = c1.view();
    ChunkPassDag dag;
    require(dag.build(
                std::span<const std::byte>(c0.chunk.slab.data(), c0.chunk.slab.size()),
                c0.chunk.handles, c0.chunk.recordCount, st, true, false, 0u, true,
                [&](core::Handle h) { return ops.resolveOwningTextureId(h); },
                [&](core::Handle h) { return ops.resolveOwningTextureId(h); },
                [&](core::Handle, core::Handle, std::uint32_t) { return 1u; },
                [&](const std::array<core::Handle, 4>& rts, core::Handle ds, std::uint32_t fl,
                    const D9CViewport& vp, const D9CRect& sc,
                    bool se) { return ops.resolveAttachmentClearFacts(rts, ds, fl, vp, sc, se); },
                std::span<const ChunkLookaheadView>(&la, 1u)),
            "cross-chunk sample DAG build");
    const PassDagHints* hints = dag.findHintsForDrawRecord(2u);
    require(hints && hints->valid, "cross-chunk sample hints valid");
    require(hints->colorDiscardMask == 0u, "RT1 sampled in Chunk1 must stay stored");
    require(hints->dsDiscardMask == 6u, "DS0 cleared in Chunk1 must discard");
  }
}

void testRandomizedCrossChunkDifferentialOracle() {
  std::mt19937 rng(0x50424534u);
  std::uint64_t crossPresentDsDiscards = 0u;
  std::uint64_t crossChunkDiscards = 0u;

  for (int trial = 0; trial < 2000; ++trial) {
    ChunkBuilder c0(4u, 1u);
    ChunkBuilder c1(4u, 2u);
    auto appendRandomOps = [&](ChunkBuilder& cb, bool allowPresent) {
      const int n = 2 + static_cast<int>(rng() % 5u);
      for (int op = 0; op < n; ++op) {
        const std::uint32_t r = rng() % 10u;
        const std::uint32_t rt = (rng() % 2u == 0u) ? 0u : 2u;
        if (r < 4u) {
          cb.bindTargets(rt, 4u);
          cb.setDepthStencilEnable((rng() % 2u) != 0u, (rng() % 2u) != 0u);
          const std::uint32_t texPick = rng() % 6u;
          const std::uint32_t texIdx =
              texPick == 0u ? 1u : (texPick == 1u ? 3u : (texPick == 2u ? 5u : 7u + (rng() % 4u)));
          cb.bindTex0(texIdx);
          cb.draw();
        } else if (r < 7u) {
          cb.bindTargets(rt, 4u);
          cb.clear(1u | ((rng() % 2u) ? 2u : 0u) | ((rng() % 2u) ? 4u : 0u),
                   0x10101010u + rng() % 256u, (rng() % 4u) == 0u);
        } else if (r == 7u) {
          cb.queryEnd();
        } else if (r == 8u && allowPresent) {
          cb.present(0u);
          return;
        } else {
          cb.bindTargets(rt, 4u);
          cb.clear(7u, 0x20202020u, false);
        }
      }
    };
    appendRandomOps(c0, (rng() % 3u) == 0u);
    appendRandomOps(c1, false);
    c0.seal();
    c1.seal();

    DirectMetalEncoder enc;
    CrossChunkOracleOps ops;

    DirectEncodeChunkOptions opt0{};
    opt0.midChunkPolicy = MidChunkCommitPolicy::Off;
    opt0.deferEndOfChunkClose = !c0.chunk.hasPresent && !c0.chunk.hasReadback;
    const auto la = c1.view();
    opt0.lookaheadChunks = std::span<const ChunkLookaheadView>(&la, 1u);
    const auto res0 = enc.encodeWireChunk(c0.chunk, ops, opt0);
    require(res0.succeeded, "random Chunk0 encode failed");

    DirectEncodeChunkOptions opt1{};
    opt1.midChunkPolicy = MidChunkCommitPolicy::Off;
    opt1.deferEndOfChunkClose = false;
    const auto res1 = enc.encodeWireChunk(c1.chunk, ops, opt1);
    require(res1.succeeded, "random Chunk1 encode failed");
    require(enc.finishDeferredPass(ops), "finishDeferredPass failed");
    require(ops.sutMem == ops.refMem, "post-frame sutMem != refMem");

    if (c0.chunk.hasPresent &&
        (res0.discardedDepthStores > 0u || res0.discardedStencilStores > 0u)) {
      ++crossPresentDsDiscards;
    }
    if (res0.discardedColorStores > 0u || res0.discardedDepthStores > 0u) {
      ++crossChunkDiscards;
    }
  }

  require(crossPresentDsDiscards > 10u, "expected cross-Present depth/stencil discards");
  require(crossChunkDiscards > 100u, "expected cross-chunk discards");
}

void testSurfaceOpFullOverwriteKillsPriorColorStore() {
  // 1. Fullscreen ColorFill (!hasRect) kills prior color writes -> colorDiscardMask = 1.
  {
    ChunkBuilder cb(4u, 1u);
    cb.bindTargets(2u, 4u);
    cb.draw();
    cb.colorFill(2u, /*partial=*/false);
    cb.seal();

    CrossChunkOracleOps ops;
    DirectEncodeState st;
    ChunkPassDag dag;
    require(dag.build(
                std::span<const std::byte>(cb.chunk.slab.data(), cb.chunk.slab.size()),
                cb.chunk.handles, cb.chunk.recordCount, st, true, false, 0u, false,
                [&](core::Handle h) { return ops.resolveOwningTextureId(h); },
                [&](core::Handle h) { return ops.resolveOwningTextureId(h); },
                [&](core::Handle, core::Handle, std::uint32_t) { return 0u; },
                [&](const std::array<core::Handle, 4>& rts, core::Handle ds, std::uint32_t fl,
                    const D9CViewport& vp, const D9CRect& sc,
                    bool se) { return ops.resolveAttachmentClearFacts(rts, ds, fl, vp, sc, se); }),
            "full ColorFill DAG build");
    const PassDagHints* hints = dag.findHintsForDrawRecord(1u);
    require(hints && hints->valid, "full ColorFill hints valid");
    require((hints->colorDiscardMask & 1u) != 0u,
            "fullscreen ColorFill must kill prior color store to same surface");
  }
  // 2. Partial ColorFill (hasRect=1) MUST preserve prior color writes -> colorDiscardMask = 0.
  {
    ChunkBuilder cb(4u, 1u);
    cb.bindTargets(2u, 4u);
    cb.draw();
    cb.colorFill(2u, /*partial=*/true);
    cb.seal();

    CrossChunkOracleOps ops;
    DirectEncodeState st;
    ChunkPassDag dag;
    require(dag.build(
                std::span<const std::byte>(cb.chunk.slab.data(), cb.chunk.slab.size()),
                cb.chunk.handles, cb.chunk.recordCount, st, true, false, 0u, false,
                [&](core::Handle h) { return ops.resolveOwningTextureId(h); },
                [&](core::Handle h) { return ops.resolveOwningTextureId(h); },
                [&](core::Handle, core::Handle, std::uint32_t) { return 0u; },
                [&](const std::array<core::Handle, 4>& rts, core::Handle ds, std::uint32_t fl,
                    const D9CViewport& vp, const D9CRect& sc,
                    bool se) { return ops.resolveAttachmentClearFacts(rts, ds, fl, vp, sc, se); }),
            "partial ColorFill DAG build");
    const PassDagHints* hints = dag.findHintsForDrawRecord(1u);
    require(hints && hints->valid, "partial ColorFill hints valid");
    require(hints->colorDiscardMask == 0u, "partial ColorFill must preserve prior color store");
  }
  // 3. Fullscreen StretchRect (src=RT0, dst=RT1, !hasDstRect) kills RT1 store while keeping RT0 live.
  {
    ChunkBuilder cb(4u, 1u);
    cb.bindTargets(2u, 4u);
    cb.draw();
    cb.stretchRect(0u, 2u, /*partialDst=*/false);
    cb.seal();

    CrossChunkOracleOps ops;
    DirectEncodeState st;
    ChunkPassDag dag;
    require(dag.build(
                std::span<const std::byte>(cb.chunk.slab.data(), cb.chunk.slab.size()),
                cb.chunk.handles, cb.chunk.recordCount, st, true, false, 0u, false,
                [&](core::Handle h) { return ops.resolveOwningTextureId(h); },
                [&](core::Handle h) { return ops.resolveOwningTextureId(h); },
                [&](core::Handle, core::Handle, std::uint32_t) { return 0u; },
                [&](const std::array<core::Handle, 4>& rts, core::Handle ds, std::uint32_t fl,
                    const D9CViewport& vp, const D9CRect& sc,
                    bool se) { return ops.resolveAttachmentClearFacts(rts, ds, fl, vp, sc, se); }),
            "full StretchRect DAG build");
    const PassDagHints* hints = dag.findHintsForDrawRecord(1u);
    require(hints && hints->valid, "full StretchRect hints valid");
    require((hints->colorDiscardMask & 1u) != 0u,
            "fullscreen StretchRect from disjoint src must kill prior dst color store");
  }
  // 4. Self-copy StretchRect (src=RT1, dst=RT1) MUST preserve RT1!
  {
    ChunkBuilder cb(4u, 1u);
    cb.bindTargets(2u, 4u);
    cb.draw();
    cb.stretchRect(2u, 2u, /*partialDst=*/false);
    cb.seal();

    CrossChunkOracleOps ops;
    DirectEncodeState st;
    ChunkPassDag dag;
    require(dag.build(
                std::span<const std::byte>(cb.chunk.slab.data(), cb.chunk.slab.size()),
                cb.chunk.handles, cb.chunk.recordCount, st, true, false, 0u, false,
                [&](core::Handle h) { return ops.resolveOwningTextureId(h); },
                [&](core::Handle h) { return ops.resolveOwningTextureId(h); },
                [&](core::Handle, core::Handle, std::uint32_t) { return 0u; },
                [&](const std::array<core::Handle, 4>& rts, core::Handle ds, std::uint32_t fl,
                    const D9CViewport& vp, const D9CRect& sc,
                    bool se) { return ops.resolveAttachmentClearFacts(rts, ds, fl, vp, sc, se); }),
            "self-copy StretchRect DAG build");
    const PassDagHints* hints = dag.findHintsForDrawRecord(1u);
    require(hints && hints->valid, "self-copy StretchRect hints valid");
    require(hints->colorDiscardMask == 0u, "self-copy StretchRect must preserve prior color store");
  }
}

void testPhase1TbdrLivenessProperties() {
  // 1. Discardable DS at Present (with NO lookahead chunk) gets depth+stencil discard;
  //    non-discardable DS preserves depth+stencil.
  for (bool discardable : {false, true}) {
    ChunkBuilder cb(0u, 1u);
    cb.bindTargets(0u, 4u);
    cb.setDepthStencilEnable(true, true);
    cb.draw();
    cb.present(0u);
    cb.seal();

    CrossChunkOracleOps ops;
    DirectEncodeState st;
    ChunkPassDag dag;
    require(dag.build(
                std::span<const std::byte>(cb.chunk.slab.data(), cb.chunk.slab.size()),
                cb.chunk.handles, cb.chunk.recordCount, st, true, false, 0u, false,
                [&](core::Handle h) { return ops.resolveOwningTextureId(h); },
                [&](core::Handle h) { return ops.resolveOwningTextureId(h); },
                [&](core::Handle, core::Handle, std::uint32_t) { return 0u; },
                [&](const std::array<core::Handle, 4>& rts, core::Handle ds, std::uint32_t fl,
                    const D9CViewport& vp, const D9CRect& sc,
                    bool se) { return ops.resolveAttachmentClearFacts(rts, ds, fl, vp, sc, se); },
                {}, nullptr, [&](core::Handle h) { return discardable && h.value == 6u; },
                [&](core::Handle h) { return h.value == 3u || h.value == 5u || h.value == 7u; }),
            "discardable DS at Present DAG build");
    const PassDagHints* hints = dag.findHintsForDrawRecord(2u);
    require(hints && hints->valid, "discardable DS at Present hints valid");
    require(((hints->dsDiscardMask & 2u) != 0u) == discardable,
            "discardable DS at Present must discard depth iff surface is discardable");
    require(((hints->dsDiscardMask & 4u) != 0u) == discardable,
            "discardable DS at Present must discard stencil iff surface is discardable");
    require((hints->colorDiscardMask & 1u) == 0u, "Present source color must never be discarded");
  }

  // 2. getDeadAspectsAtStartByHandle: Chunk 1 full clear marks DS dead (Depth|Stencil = 6);
  //    Chunk 1 sampling DS0_tex keeps DS live (dead = 0).
  {
    ChunkBuilder c1Clear(0u, 2u);
    c1Clear.bindTargets(0u, 4u);
    c1Clear.clear(7u, 0u, false);
    c1Clear.draw();
    c1Clear.seal();

    CrossChunkOracleOps ops;
    DirectEncodeState st;
    ChunkPassDag dag;
    require(dag.build(
                std::span<const std::byte>(c1Clear.chunk.slab.data(), c1Clear.chunk.slab.size()),
                c1Clear.chunk.handles, c1Clear.chunk.recordCount, st, true, false, 0u, false,
                [&](core::Handle h) { return ops.resolveOwningTextureId(h); },
                [&](core::Handle h) { return ops.resolveOwningTextureId(h); },
                [&](core::Handle, core::Handle, std::uint32_t) { return 0u; },
                [&](const std::array<core::Handle, 4>& rts, core::Handle ds, std::uint32_t fl,
                    const D9CViewport& vp, const D9CRect& sc,
                    bool se) { return ops.resolveAttachmentClearFacts(rts, ds, fl, vp, sc, se); }),
            "c1Clear DAG build");
    const std::uint8_t deadDs = dag.getDeadAspectsAtStartByHandle(6u);
    require((deadDs & 6u) == 6u, "full clear at start of Chunk1 must mark Depth|Stencil dead");
    const std::uint8_t deadRt = dag.getDeadAspectsAtStartByHandle(2u);
    require((deadRt & 1u) == 1u, "full clear at start of Chunk1 must mark Color dead");
  }
  {
    ChunkBuilder c1Sample(0u, 2u);
    c1Sample.bindTargets(2u, D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX);
    c1Sample.bindTex0(5u);  // DS0_tex (handle 7, owner 30 == DS0 handle 6)
    c1Sample.draw();
    c1Sample.bindTargets(0u, 4u);
    c1Sample.clear(7u, 0u, false);
    c1Sample.seal();

    CrossChunkOracleOps ops;
    DirectEncodeState st;
    ChunkPassDag dag;
    require(dag.build(
                std::span<const std::byte>(c1Sample.chunk.slab.data(), c1Sample.chunk.slab.size()),
                c1Sample.chunk.handles, c1Sample.chunk.recordCount, st, true, false, 0u, false,
                [&](core::Handle h) { return ops.resolveOwningTextureId(h); },
                [&](core::Handle h) { return ops.resolveOwningTextureId(h); },
                [&](core::Handle, core::Handle, std::uint32_t) { return 1u; },
                [&](const std::array<core::Handle, 4>& rts, core::Handle ds, std::uint32_t fl,
                    const D9CViewport& vp, const D9CRect& sc,
                    bool se) { return ops.resolveAttachmentClearFacts(rts, ds, fl, vp, sc, se); },
                {}, nullptr, nullptr,
                [&](core::Handle h) { return h.value == 3u || h.value == 5u || h.value == 7u; }),
            "c1Sample DAG build");
    const std::uint8_t deadDs = dag.getDeadAspectsAtStartByHandle(6u);
    require((deadDs & 2u) == 0u,
            "sampling DS0_tex before clear in Chunk1 must keep Depth live at chunk start");
  }

  // 3. zEnable=1, zWriteEnable=0, zFunc=Always => usesDepth == false (omits DS attachment).
  for (bool zWrite : {false, true}) {
    ChunkBuilder cb(0u, 1u);
    cb.bindTargets(0u, 4u);
    const std::array<D9CCommandChunkWireRenderState, 4> rs{{
        {core::RS_Z_ENABLE, 1u},
        {core::RS_Z_WRITE_ENABLE, zWrite ? 1u : 0u},
        {core::RS_Z_FUNC, static_cast<std::uint32_t>(core::CompareFunc::Always)},
        {core::RS_STENCIL_ENABLE, 0u},
    }};
    cb.add(28u, drawPacket({{1u, sizeof(D9CCommandChunkWireRenderState), 4u, bytes(rs)}}));
    cb.draw();
    cb.seal();

    CrossChunkOracleOps ops;
    DirectEncodeState st;
    ChunkPassDag dag;
    require(dag.build(
                std::span<const std::byte>(cb.chunk.slab.data(), cb.chunk.slab.size()),
                cb.chunk.handles, cb.chunk.recordCount, st, true, false, 0u, false,
                [&](core::Handle h) { return ops.resolveOwningTextureId(h); },
                [&](core::Handle h) { return ops.resolveOwningTextureId(h); },
                [&](core::Handle, core::Handle, std::uint32_t) { return 0u; },
                [&](const std::array<core::Handle, 4>& rts, core::Handle ds, std::uint32_t fl,
                    const D9CViewport& vp, const D9CRect& sc,
                    bool se) { return ops.resolveAttachmentClearFacts(rts, ds, fl, vp, sc, se); }),
            "zFunc=Always DAG build");
    const PassDagHints* hints = dag.findHintsForDrawRecord(2u);
    require(hints && hints->valid, "zFunc=Always hints valid");
    require(hints->passUsesDepth == zWrite,
            "zEnable=1, zFunc=Always must omit depth use iff zWriteEnable=0");
  }
}

}  // namespace

int main() {
  testReadOnlyTextureStorm();
  testQueryTransparency();
  testCrossChunkAndPresentBackwardLiveness();
  testSurfaceOpFullOverwriteKillsPriorColorStore();
  testPhase1TbdrLivenessProperties();
  testRandomizedCrossChunkDifferentialOracle();
  std::printf("cross_chunk_render_graph_prop_spec: all properties passed\n");
  return 0;
}
