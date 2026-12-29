#include "metal/tbdr/dxmt9_chunk_pass_dag.hpp"
#include "metal/state/dxmt9_direct_encode_state.hpp"
#include "metal/tbdr/dxmt9_direct_metal_encoder.hpp"
#include "metal/state/dxmt9_direct_wire_storage.hpp"
#include "wire/d3d9_uma_const_ring.hpp"
#include "wire/device_c_chunk_schema.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <memory>
#include <random>
#include <string>
#include <string_view>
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

  void setSrgbWrite(bool enabled) {
    const D9CCommandChunkWireRenderState state{core::RS_SRGB_WRITE_ENABLE, enabled ? 1u : 0u};
    add(28u, drawPacket({section(1u, state)}));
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
  // RT0, RT1, depth/stencil 0 and depth/stencil 1 (queued histories).
  std::array<RegionVal, 6> sutMem{};
  std::array<RegionVal, 6> refMem{};
  std::array<RegionVal, 6> tile{};
  std::array<RegionVal, 6> refTile{};

  std::uint32_t closedPasses = 0u, storedColor = 0u, storedDepth = 0u, storedStencil = 0u;

  static std::size_t depthIndex(core::Handle ds) noexcept { return ds.value == 9u ? 4u : 2u; }

  bool passOpen = false;
  bool openDsHasDepth = false;
  bool openDsHasStencil = false;
  bool formatHasStencil = true;
  std::array<core::Handle, 4> openRts{};
  core::Handle openDs{};
  PassDagHints activeHints{};
  bool clipped = false;
  std::uint32_t writeGen = 10u;

  std::uint32_t crossPresentDepthDiscards = 0u;
  std::uint32_t crossChunkColorDiscards = 0u;
  std::uint32_t crossChunkDepthDiscards = 0u;

  // Selected per-test query outcomes let the cross-chunk oracle distinguish
  // physical query fallback from an issue handled inside the current pass.
  std::vector<InPassQueryResult> inPassQueryResults;
  std::size_t inPassQueryCursor = 0u;
  std::uint32_t queryFallbackIssues = 0u;
  std::uint32_t physicalQueryIssues = 0u;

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
    if (ds) f.backingPresentAspects |= formatHasStencil ? 6u : 2u;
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
    OpenedPassAttachments ignored{};
    return openRenderPassWithHints(rts, ds, clear, writesOut, fallback, ignored);
  }

  bool openRenderPassWithHints(const std::array<core::Handle, 4>& rts, core::Handle ds,
                               const PendingClearState* clear, ActivePassWriteTextures& writesOut,
                               const PassDagHints& hints,
                               OpenedPassAttachments& attached) override {
    attached = {false, false, hints.colorDiscardMask, hints.deferColorStoreMask};
    require(!passOpen, "double openRenderPass");
    passOpen = true;
    openRts = rts;
    openDs = ds;
    openDsHasDepth = false;
    openDsHasStencil = false;
    activeHints = hints;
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
      const auto depth = depthIndex(ds);
      const bool clrD = clear && (clear->aspects & 2u);
      const bool clrS = clear && (clear->aspects & 4u);
      const bool canOmit = hints.valid;
      const bool omitD =
          canOmit && !hints.passUsesDepth && !clrD && (hasAnyRt || hints.passUsesStencil || clrS);
      const bool omitS = canOmit && !hints.passUsesStencil && !clrS && (hasAnyRt || !omitD);
      openDsHasDepth = !omitD;
      openDsHasStencil = formatHasStencil && !omitS;
      attached.stencil = openDsHasStencil;
      attached.depth = openDsHasDepth;
      attached.supportedDsMask = formatHasStencil ? 6u : 2u;
      if (openDsHasDepth) {
        tile[depth] = clrD ? RegionVal{0x3f800000u, 0x3f800000u} : sutMem[depth];
        refTile[depth] = clrD ? RegionVal{0x3f800000u, 0x3f800000u} : refMem[depth];
        if (!clrD) require(sutMem[depth] == refMem[depth], "Depth Load saw discarded memory");
      }
      if (openDsHasStencil) {
        tile[depth + 1u] = clrS ? RegionVal{clear->stencil, clear->stencil} : sutMem[depth + 1u];
        refTile[depth + 1u] = clrS ? RegionVal{clear->stencil, clear->stencil} : refMem[depth + 1u];
        if (!clrS)
          require(sutMem[depth + 1u] == refMem[depth + 1u], "Stencil Load saw discarded memory");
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
    ++closedPasses;
    const auto depth = depthIndex(openDs);
    const std::uint8_t effDsDiscard = static_cast<std::uint8_t>(
        activeHints.dsDiscardMask | (activeHints.deferDsStore ? discardAspects : 0u));
    const std::uint8_t effColorDiscard = static_cast<std::uint8_t>(
        activeHints.colorDiscardMask | (activeHints.deferColorStoreMask & colorDiscardMask));
    for (std::size_t s = 0u; s < openRts.size(); ++s) {
      if (!openRts[s]) continue;
      const int idx = rtIndex(openRts[s]);
      if (idx < 0) continue;
      const bool discardColor = (effColorDiscard & (1u << s)) != 0u;
      if (!discardColor) ++storedColor;
      sutMem[idx] = discardColor ? RegionVal{kGarbage, kGarbage} : tile[idx];
      refMem[idx] = refTile[idx];
    }
    if (openDs) {
      if (openDsHasDepth) {
        if (!(effDsDiscard & 2u)) ++storedDepth;
        sutMem[depth] = (effDsDiscard & 2u) ? RegionVal{kGarbage, kGarbage} : tile[depth];
        refMem[depth] = refTile[depth];
      }
      if (openDsHasStencil) {
        if (!(effDsDiscard & 4u)) ++storedStencil;
        sutMem[depth + 1u] = (effDsDiscard & 4u) ? RegionVal{kGarbage, kGarbage} : tile[depth + 1u];
        refMem[depth + 1u] = refTile[depth + 1u];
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
    const auto depth = depthIndex(ds);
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
        require(sutMem[depth] == refMem[depth], "partial depth clear observed discarded mem");
        sutMem[depth].full = 0x3f800000u;
        refMem[depth].full = 0x3f800000u;
      } else {
        sutMem[depth] = {0x3f800000u, 0x3f800000u};
        refMem[depth] = {0x3f800000u, 0x3f800000u};
      }
    }
    if (ds && (clear.flags & 4u)) {
      if (partial) {
        require(sutMem[depth + 1u] == refMem[depth + 1u],
                "partial stencil clear observed discarded mem");
        sutMem[depth + 1u].full = clear.stencil;
        refMem[depth + 1u].full = clear.stencil;
      } else {
        sutMem[depth + 1u] = {clear.stencil, clear.stencil};
        refMem[depth + 1u] = {clear.stencil, clear.stencil};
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
      const auto depth = depthIndex(openDs);
      const bool zEn = state.renderStates[core::RS_Z_ENABLE] != 0u;
      const bool zWrite = state.renderStates[core::RS_Z_WRITE_ENABLE] != 0u;
      const bool zUses =
          zEn && (zWrite || state.renderStates[core::RS_Z_FUNC] !=
                                static_cast<std::uint32_t>(core::CompareFunc::Always));
      if (zUses) {
        require(openDsHasDepth, "Z draw without depth attachment");
      }
      if (zEn && zWrite) {
        tile[depth] = {v, tile[depth].edge};
        refTile[depth] = {v, refTile[depth].edge};
      }
      if (formatHasStencil && state.renderStates[core::RS_STENCIL_ENABLE]) {
        require(openDsHasStencil, "Stencil draw without stencil attachment");
        tile[depth + 1u] = {v, tile[depth + 1u].edge};
        refTile[depth + 1u] = {v, refTile[depth + 1u].edge};
      }
    }
    return true;
  }

  bool emitSurfaceOp(std::uint32_t, std::span<const std::byte>,
                     std::span<const DirectWireHandleRef>,
                     const DirectUpdateTextureDirtySnapshot* = nullptr) override {
    return true;
  }
  bool emitQueryIssue(std::span<const std::byte>, std::span<const DirectWireHandleRef>,
                      std::uint64_t) override {
    ++physicalQueryIssues;
    return true;
  }
  bool supportsInPassQueries() const noexcept override { return true; }
  InPassQueryResult tryEmitInPassQueryIssue(std::span<const std::byte>,
                                            std::span<const DirectWireHandleRef>,
                                            std::uint64_t) override {
    if (inPassQueryCursor < inPassQueryResults.size()) {
      const auto result = inPassQueryResults[inPassQueryCursor++];
      if (result == InPassQueryResult::NeedsPassClose) ++queryFallbackIssues;
      return result;
    }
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

void testQueryFallbackFromCarriedPass() {
  const auto buildCarryDag = [&](ChunkPassDag& dag, const ChunkBuilder& chunk,
                                 const DirectEncodeState& initial, const CrossChunkOracleOps& ops,
                                 bool recordLimit = false) {
    return dag.build(
        {chunk.chunk.slab.data(), chunk.chunk.slab.size()}, chunk.chunk.handles,
        chunk.chunk.recordCount, initial, true, recordLimit, recordLimit ? 3u : 0u, false,
        [&](core::Handle h) { return ops.resolveOwningTextureId(h); },
        [&](core::Handle h) { return ops.resolveOwningTextureId(h); },
        [&](core::Handle, core::Handle, std::uint32_t) { return 1u; },
        [&](const std::array<core::Handle, 4>& rts, core::Handle ds, std::uint32_t flags,
            const D9CViewport& vp, const D9CRect& sc,
            bool se) { return ops.resolveAttachmentClearFacts(rts, ds, flags, vp, sc, se); },
        {}, nullptr, nullptr, nullptr, ops.supportsInPassQueries());
  };

  // PhysicalPassHints.NoLostSample. A and B reuse the same attachment
  // slot. Closing A on a fallback or record limit consumes A's proof.
  // The later clear of A cannot discard B before a draw samples it.
  for (const bool recordLimit : {false, true}) {
    ChunkBuilder first(0u, 1u);
    first.bindTargets(0u, D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX);
    first.setDepthStencilEnable(false, false);
    first.draw();
    first.seal();

    ChunkBuilder second(0u, 2u);
    const unsigned prefixQueries = recordLimit ? 3u : 1u;
    for (unsigned i = 0u; i < prefixQueries; ++i)
      second.queryEnd();
    second.bindTargets(2u, D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX);  // B in slot 0
    second.setDepthStencilEnable(false, false);
    const auto bDraw = second.records.size();
    second.draw();
    second.queryEnd();                                            // handled inside B
    second.bindTargets(0u, D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX);  // A in slot 0
    second.clear(1u, 0x55667788u);
    second.bindTex0(3u);  // sample B after the clear has closed physical B
    second.draw();
    second.seal();

    CrossChunkOracleOps ops;
    if (!recordLimit) ops.inPassQueryResults = {InPassQueryResult::NeedsPassClose};
    DirectMetalEncoder encoder;
    DirectEncodeChunkOptions carry{};
    carry.deferEndOfChunkClose = true;
    const auto firstResult = encoder.encodeWireChunk(first.chunk, ops, carry);
    require(firstResult.succeeded && encoder.state().passOpen &&
                (encoder.state().pendingColorStoreMask & 1u) != 0u,
            "first chunk must leave A's RT0 pass carried and pending");

    ChunkPassDag dag;
    require(buildCarryDag(dag, second, encoder.state(), ops, recordLimit),
            "query-fallback carried-pass DAG build");
    const auto* preexisting = dag.getPreexistingPassHints();
    require(preexisting && preexisting->valid && (preexisting->colorDiscardMask & 1u) != 0u,
            "full clear must prove carried A dead at the DAG boundary");
    bool bDefersLiveColor = false;
    const auto events = dag.events();
    for (std::uint32_t i = 0u; i < events.size(); ++i) {
      if (events[i].kind == ChunkPassDag::EventKind::Pass &&
          events[i].firstDrawRecordIndex == bDraw) {
        bDefersLiveColor =
            (events[i].hints.deferColorStoreMask & 1u) != 0u && dag.isColorLiveAfterEvent(i, 20u);
      }
    }
    require(bDefersLiveColor, "B must remain pending and live through its later sample");

    DirectEncodeChunkOptions options{};
    if (recordLimit) {
      options.midChunkPolicy = MidChunkCommitPolicy::PerNRecords;
      options.midChunkCap = prefixQueries;
    }
    const auto secondResult = encoder.encodeWireChunk(second.chunk, ops, options);
    require(secondResult.succeeded, "query followed by a sampled B must encode");
    require(ops.queryFallbackIssues == (recordLimit ? 0u : 1u) &&
                ops.physicalQueryIssues == (recordLimit ? 0u : 1u) &&
                secondResult.inPassQueryIssues == (recordLimit ? 4u : 1u) &&
                secondResult.committedSubCbs == (recordLimit ? 2u : 1u),
            "exercise a physical record-limit or visibility-buffer split");
    require(ops.sutMem == ops.refMem, "stale carried-pass hints must not discard sampled B");
    require(ops.storedColor == 2u && secondResult.discardedColorStores == 1u,
            "query split must discard A once and preserve both B and the last draw");
    require(encoder.finishDeferredPass(ops) && !ops.passOpen,
            "query-fallback carried pass must finish closed");
  }

  // PhysicalPassHints.DeadStoreElided. No peek was available when A
  // opened. The current suffix kills only the specified aspects of A.
  for (const bool recordLimit : {false, true}) {
    for (unsigned kill = 1u; kill <= 7u; ++kill) {
      ChunkBuilder first(0u, 1u), second(0u, 2u);
      first.bindTargets(0u, 4u);
      first.setDepthStencilEnable(true, true);
      first.draw();
      first.seal();
      second.queryEnd();
      second.clear(kill);
      second.draw();
      second.seal();
      CrossChunkOracleOps ops;
      if (!recordLimit) ops.inPassQueryResults = {InPassQueryResult::NeedsPassClose};
      DirectMetalEncoder encoder;
      DirectEncodeChunkOptions options{};
      options.deferEndOfChunkClose = true;
      require(encoder.encodeWireChunk(first.chunk, ops, options).succeeded && ops.passOpen,
              "open a pass with all stores pending before the query");
      options.deferEndOfChunkClose = false;
      if (recordLimit) {
        options.midChunkPolicy = MidChunkCommitPolicy::PerNRecords;
        options.midChunkCap = 1u;
      }
      const auto result = encoder.encodeWireChunk(second.chunk, ops, options);
      require(result.succeeded && !ops.passOpen && ops.closedPasses == 2u &&
                  result.inPassQueryIssues == unsigned(recordLimit) &&
                  ops.physicalQueryIssues == unsigned(!recordLimit) &&
                  result.committedSubCbs == (recordLimit ? 2u : 1u) && ops.sutMem == ops.refMem,
              "a query split before a masked clear preserves all other aspects");
      require(result.discardedColorStores == !!(kill & 1u) &&
                  result.discardedDepthStores == !!(kill & 2u) &&
                  result.discardedStencilStores == !!(kill & 4u) &&
                  ops.storedColor + result.discardedColorStores == 2u &&
                  ops.storedDepth + result.discardedDepthStores == 2u &&
                  ops.storedStencil + result.discardedStencilStores == 2u,
              "query close must consume each dead pending aspect exactly once");
    }
  }

  // The runtime counts handled queries toward the record limit even when
  // the next pass contains no query. Two handled queries in A move the
  // limit to the first draw of B, before B's second draw can reload it.
  {
    ChunkBuilder first(0u, 1u), second(0u, 2u);
    first.bindTargets(0u, D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX);
    first.setDepthStencilEnable(false, false);
    first.draw();
    first.seal();
    second.queryEnd();
    second.queryEnd();
    second.bindTargets(2u, D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX);
    second.draw();
    second.draw();
    second.clear(1u);
    second.draw();
    second.seal();
    CrossChunkOracleOps ops;
    DirectMetalEncoder encoder;
    DirectEncodeChunkOptions options{};
    options.deferEndOfChunkClose = true;
    require(encoder.encodeWireChunk(first.chunk, ops, options).succeeded && ops.passOpen,
            "carry A to the record limit test");
    options.deferEndOfChunkClose = false;
    options.midChunkPolicy = MidChunkCommitPolicy::PerNRecords;
    options.midChunkCap = 3u;
    const auto r = encoder.encodeWireChunk(second.chunk, ops, options);
    require(r.succeeded && r.inPassQueryIssues == 2u && r.committedSubCbs == 2u &&
                r.openedPasses == 3u && !ops.passOpen && ops.sutMem == ops.refMem,
            "prior in-pass queries must not hide a split before a compatible draw");
  }

  // PhysicalPassHints.NoLostReload. A compatible draw after a query
  // needs the same depth and stencil even if the query closes the pass.
  for (const bool handled : {false, true}) {
    ChunkBuilder first(0u, 1u);
    first.bindTargets(0u, 4u);
    first.setDepthStencilEnable(true, true);
    first.draw();
    first.seal();

    ChunkBuilder second(0u, 2u);
    second.queryEnd();
    second.bindTargets(0u, 4u);
    second.setDepthStencilEnable(true, true);
    second.draw();
    second.clear(6u, 0u);
    second.seal();

    CrossChunkOracleOps ops;
    if (!handled) ops.inPassQueryResults = {InPassQueryResult::NeedsPassClose};
    DirectMetalEncoder encoder;
    DirectEncodeChunkOptions carry{};
    carry.deferEndOfChunkClose = true;
    const auto firstResult = encoder.encodeWireChunk(first.chunk, ops, carry);
    require(firstResult.succeeded && encoder.state().passOpen,
            "same-target continuation must start with a carried pass");

    ChunkPassDag dag;
    require(buildCarryDag(dag, second, encoder.state(), ops),
            "same-target query-fallback DAG build");
    const auto* preexisting = dag.getPreexistingPassHints();
    require(preexisting && preexisting->valid && preexisting->deferDsStore &&
                preexisting->dsDiscardMask == 0u && dag.events().front().continuesAfterQuery,
            "preserve a possible depth reload before the later clear");

    const auto secondResult = encoder.encodeWireChunk(second.chunk, ops, {});
    require(secondResult.succeeded, "same-target query fallback must reload live DS");
    require(ops.queryFallbackIssues == (handled ? 0u : 1u) &&
                ops.physicalQueryIssues == (handled ? 0u : 1u) &&
                secondResult.inPassQueryIssues == (handled ? 1u : 0u),
            "same-target query must take the requested path");
    require(ops.sutMem == ops.refMem,
            "query fallback must store DS before the compatible redraw reloads it");
    require(encoder.finishDeferredPass(ops) && !ops.passOpen,
            "same-target query-fallback pass must finish closed");
  }

  // Enabling stencil on D16/D24X8 cannot attach it. An unnecessary
  // reopen would reload depth discarded in anticipation of the full clear.
  for (const bool query : {false, true}) {
    for (const bool inheritedStencil : {false, true}) {
      ChunkBuilder chunk;
      chunk.bindTargets(0u, 4u);
      chunk.setDepthStencilEnable(true, false);
      chunk.draw();
      if (query) chunk.queryEnd();
      if (inheritedStencil) chunk.setDepthStencilEnable(true, true);
      chunk.draw();
      if (!inheritedStencil) chunk.setDepthStencilEnable(true, true);
      chunk.draw();
      chunk.clear(2u);
      chunk.draw();
      chunk.seal();
      CrossChunkOracleOps ops;
      ops.formatHasStencil = false;
      ops.inPassQueryResults = {InPassQueryResult::NeedsPassClose};
      DirectMetalEncoder encoder;
      const auto result = encoder.encodeWireChunk(chunk.chunk, ops, {});
      require(result.succeeded && ops.sutMem == ops.refMem && !ops.passOpen,
              "missing stencil must preserve depth before the clear");
      require(ops.queryFallbackIssues == unsigned(query) &&
                  ops.closedPasses == 2u + unsigned(query) &&
                  ops.storedDepth == 1u + unsigned(query) && result.discardedDepthStores == 1u &&
                  ops.storedStencil == 0u && result.discardedStencilStores == 0u,
              "a format without stencil must never split or count a stencil store");
    }
  }

  // PhysicalPassHints.ReattachOmittedStencil. A D24S8 pass which did
  // omit stencil must reopen when it becomes live in the following chunk.
  for (const bool supported : {false, true}) {
    ChunkBuilder first(0u, 1u), next(0u, 2u);
    first.bindTargets(0u, 4u);
    first.setDepthStencilEnable(true, false);
    first.draw();
    first.seal();
    next.setDepthStencilEnable(true, true);
    next.draw();
    next.seal();
    DirectMetalEncoder encoder;
    CrossChunkOracleOps ops;
    ops.formatHasStencil = supported;
    DirectEncodeChunkOptions carry{};
    carry.deferEndOfChunkClose = true;
    const auto a = encoder.encodeWireChunk(first.chunk, ops, carry);
    require(a.succeeded && !ops.openDsHasStencil && ops.openDsHasDepth &&
                encoder.state().needsDsReopen(true, true) == supported,
            "only a supported, omitted stencil aspect can require a reopen");
    ChunkPassDag dag;
    require(buildCarryDag(dag, next, encoder.state(), ops) &&
                dag.events().size() == 1u + unsigned(supported),
            "the carried DAG must agree with physical aspect compatibility");
    const auto b = encoder.encodeWireChunk(next.chunk, ops, {});
    require(b.succeeded && b.openedPasses == unsigned(supported) &&
                ops.closedPasses == 1u + unsigned(supported) &&
                ops.storedStencil == unsigned(supported) && ops.sutMem == ops.refMem &&
                !encoder.state().needsDsReopen(true, true),
            "reattach an omitted stencil once while retaining depth");
  }

  // A physical query close must retain pending DS writes until a later draw
  // reloads them. The second split can come from either an sRGB-write change
  // in either direction or a sampled texture alias of the color target.
  for (const bool startsSrgb : {false, true}) {
    for (const bool sampleColorAlias : {false, true}) {
      ChunkBuilder chunk(0u, 3u);
      chunk.bindTargets(0u, 4u);
      chunk.setDepthStencilEnable(true, true);
      if (startsSrgb) chunk.setSrgbWrite(true);
      chunk.draw();
      chunk.queryEnd();
      chunk.draw();
      if (sampleColorAlias) {
        chunk.bindTex0(1u);  // RT0 texture alias, owner 10.
      } else {
        chunk.setSrgbWrite(!startsSrgb);
      }
      chunk.draw();
      chunk.clear(6u);  // Prior DS writes are dead only after this clear.
      if (sampleColorAlias) chunk.bindTex0(D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX);
      chunk.draw();
      chunk.seal();

      CrossChunkOracleOps ops;
      ops.inPassQueryResults = {InPassQueryResult::NeedsPassClose};
      DirectMetalEncoder encoder;
      const auto result = encoder.encodeWireChunk(chunk.chunk, ops, {});
      require(result.succeeded && !ops.passOpen && ops.queryFallbackIssues == 1u &&
                  ops.physicalQueryIssues == 1u,
              "query close followed by an sRGB or color-alias boundary must encode");
      require(ops.storedDepth == 3u && ops.storedStencil == 3u &&
                  result.discardedDepthStores == 1u && result.discardedStencilStores == 1u,
              "query reload stores must survive until the later full DS clear");
      require(ops.storedDepth + result.discardedDepthStores == ops.closedPasses &&
                  ops.storedStencil + result.discardedStencilStores == ops.closedPasses &&
                  result.discardedColorStores + ops.storedColor == ops.closedPasses,
              "effective store and discard counts must cover each closed pass once");
      require(ops.sutMem == ops.refMem,
              "query split must preserve DS through the later state or color-alias boundary");
    }
  }

  // Compatible draws share the reopened pass. A following full DS clear can
  // discard those writes without adding an intermediate store.
  {
    ChunkBuilder chunk(0u, 4u);
    chunk.bindTargets(0u, 4u);
    chunk.setDepthStencilEnable(true, true);
    chunk.draw();
    chunk.queryEnd();
    chunk.draw();
    chunk.draw();
    chunk.clear(6u);
    chunk.draw();
    chunk.seal();

    CrossChunkOracleOps ops;
    ops.inPassQueryResults = {InPassQueryResult::NeedsPassClose};
    DirectMetalEncoder encoder;
    const auto result = encoder.encodeWireChunk(chunk.chunk, ops, {});
    require(result.succeeded && !ops.passOpen && ops.queryFallbackIssues == 1u &&
                ops.physicalQueryIssues == 1u,
            "compatible multi-draw query control must take the physical fallback");
    require(ops.storedDepth == 2u && ops.storedStencil == 2u && result.discardedDepthStores == 1u &&
                result.discardedStencilStores == 1u &&
                ops.storedDepth + result.discardedDepthStores == ops.closedPasses &&
                ops.storedStencil + result.discardedStencilStores == ops.closedPasses,
            "compatible multi-draws must add no store before a full DS clear");
    require(ops.sutMem == ops.refMem,
            "compatible multi-draw clear control must preserve final DS contents");
  }

  // Overflow the bounded DAG with unrelated RT1 fills before a pass with no
  // query. Conservative fallback must retain DS at the sRGB split and discard
  // it only at the later full clear.
  {
    ChunkBuilder chunk(0u, 5u);
    for (unsigned i = 0u; i < ChunkPassDag::kMaxEvents + 1u; ++i)
      chunk.colorFill(2u);
    chunk.bindTargets(0u, 4u);
    chunk.setDepthStencilEnable(true, true);
    chunk.draw();
    chunk.setSrgbWrite(true);
    chunk.draw();
    chunk.clear(6u);
    chunk.draw();
    chunk.seal();

    CrossChunkOracleOps ops;
    ChunkPassDag dag;
    const DirectEncodeState initial{};
    require(!buildCarryDag(dag, chunk, initial, ops),
            "unrelated surface events must exhaust the bounded DAG");
    DirectMetalEncoder encoder;
    const auto result = encoder.encodeWireChunk(chunk.chunk, ops, {});
    require(result.succeeded && !ops.passOpen && ops.queryFallbackIssues == 0u &&
                ops.physicalQueryIssues == 0u,
            "DAG-exhaustion control without a prior query must encode");
    require(ops.storedDepth == 2u && ops.storedStencil == 2u && result.discardedDepthStores == 1u &&
                result.discardedStencilStores == 1u &&
                ops.storedDepth + result.discardedDepthStores == ops.closedPasses &&
                ops.storedStencil + result.discardedStencilStores == ops.closedPasses,
            "DAG exhaustion must not discard DS before its sRGB reload");
    require(ops.sutMem == ops.refMem,
            "DAG exhaustion must preserve DS across the no-query state-change boundary");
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

void buildLocalGraph(ChunkPassDag& dag, const ChunkBuilder& b, const DirectEncodeState& state,
                     bool inPass, std::span<const ChunkLookaheadView> ahead = {}) {
  CrossChunkOracleOps ops;
  const auto owner = [&](core::Handle h) { return ops.resolveOwningTextureId(h); };
  require(dag.build(
              {b.chunk.slab.data(), b.chunk.slab.size()}, b.chunk.handles, b.chunk.recordCount,
              state, true, false, 0u, !ahead.empty(), owner, owner,
              [](core::Handle, core::Handle, unsigned) { return 0xffffffffu; },
              [&](const auto& rts, core::Handle ds, auto flags, const auto& vp, const auto& sc,
                  bool se) { return ops.resolveAttachmentClearFacts(rts, ds, flags, vp, sc, se); },
              ahead, nullptr, nullptr, [](core::Handle) { return true; }, inPass),
          "local pass graph did not build");
}

Section umaBank() {
  return section(D9C_COMMAND_CHUNK_SECTION_UMA_CONST_BANK,
                 D9CCommandChunkWireUmaConstBank{256u, 0u, 0u, d3d9::kUmaVsSubBankRegs, 0u});
}

void testLocalSegmentFacts() {
  // Compare the scan's constant-space summaries with an independent search
  // of the actual half-open record ranges, including trailing state records.
  ChunkPassDag dag;
  DirectEncodeState initial;
  for (unsigned encoded = 0u; encoded < 6u * 6u * 6u * 6u; ++encoded) {
    ChunkBuilder b;
    b.bindTargets(0u, 4u);
    unsigned rt = 0u;
    std::vector<unsigned> banks;
    unsigned digits = encoded;
    for (unsigned j = 0u; j < 4u; ++j, digits /= 6u) {
      switch (digits % 6u) {
        case 0u:
          b.draw();
          break;
        case 1u:
          b.queryEnd();
          break;
        case 2u:
        case 3u:
          banks.push_back(b.records.size());
          b.add(digits % 6u == 2u ? D9C_COMMAND_RECORD_DRAW_PRIMITIVE
                                  : D9C_COMMAND_RECORD_APPLY_STATE,
                drawPacket({umaBank()}));
          break;
        case 4u:
          rt ^= 2u;
          b.bindTargets(rt, 4u);
          b.draw();
          break;
        case 5u:
          b.colorFill(2u);
          break;
      }
    }
    b.draw();
    b.seal();
    for (const bool inPass : {false, true}) {
      buildLocalGraph(dag, b, initial, inPass);
      for (const auto& ev : dag.events()) {
        if (ev.kind != ChunkPassDag::EventKind::Pass || ev.isLookahead) continue;
        require(boundedSubpassSegment(ev, b.chunk.recordCount), "bad local record span");
        bool query = false;
        bool bank = false;
        for (auto i = ev.firstSegmentRecordIndex; i < ev.endSegmentRecordIndex; ++i) {
          if (i < ev.firstDrawRecordIndex && b.records[i].type == D9C_COMMAND_RECORD_QUERY_ISSUE)
            query = true;
          bank |= std::find(banks.begin(), banks.end(), i) != banks.end();
        }
        require(ev.hasPrefixQuery == query && ev.hasUmaConstBank == bank,
                "scratch replay preflight disagrees with segment contents");
      }
    }
  }

  // A query issued against an inherited pass may also appear in the next
  // local segment when that pass closes before its first local draw.
  initial.bindToCurrentThread();
  initial.onRenderPassOpened({core::Handle{2u}}, core::Handle{6u}, {});
  ChunkBuilder b;
  b.queryEnd();
  b.bindTargets(2u, 4u);
  b.draw();
  b.seal();
  buildLocalGraph(dag, b, initial, true);
  require(dag.events().size() == 2u && dag.events()[0].hitQuery && dag.events()[1].hasPrefixQuery,
          "query in an inherited pass was lost from its local record range");
}

void testContinuationMetadata() {
  ChunkBuilder first(0u, 1u);
  first.bindTargets(0u, 4u);
  first.setDepthStencilEnable(true, false);
  first.draw();
  first.seal();
  ChunkBuilder next(0u, 2u);
  next.setDepthStencilEnable(true, true);
  next.add(D9C_COMMAND_RECORD_APPLY_STATE,
           drawPacket({umaBank(), section(D9C_COMMAND_CHUNK_SECTION_TEXTURE,
                                          D9CCommandChunkWireTextureBinding{16u, 1u, 3u, 0u})}));
  next.add(D9C_COMMAND_RECORD_DRAW_PRIMITIVE_UP,
           drawPacket({section(D9C_COMMAND_CHUNK_SECTION_UMA_UP,
                               D9CCommandChunkWireUmaUp{512u, 48u, 0u})}));
  next.queryEnd();
  next.clear(7u);
  next.draw();
  next.seal();
  const auto ahead = next.view();
  DirectEncodeState state;
  ChunkPassDag dag;
  buildLocalGraph(dag, first, state, true, {&ahead, 1u});
  const auto& pass = dag.events().front();
  const auto* hints = dag.findHintsForDrawRecord(2u);
  require(hints && hints->valid && pass.continuesInLookahead && !pass.isLookahead,
          "queued continuation must extend the primary event");
  require(pass.endSegmentRecordIndex == first.chunk.recordCount && !pass.hasUmaConstBank &&
              !pass.hasPrefixQuery,
          "queued records must not enter the primary replay range");
  require(hints->passUsesStencil && hints->hasQuery && pass.hasSharedUp &&
              hints->hasVertexSampledTex && hints->sampledTexCount == 1u &&
              hints->sampledTexIds[0] == 20u,
          "queued hazard and sampling metadata was lost");
  require(hints->dsDiscardMask == 0u && hints->colorDiscardMask == 0u &&
              dag.isColorLiveAfterEvent(0u, 10u),
          "a possible close before the queued draw must preserve the attachments");
}

void testOmittedAspectCounts() {
  for (const bool depth : {false, true}) {
    for (const bool stencil : {false, true}) {
      for (const bool visible : {false, true}) {
        ChunkBuilder first(0u, 1u);
        first.bindTargets(0u, 4u);
        first.setDepthStencilEnable(depth, stencil);
        first.draw();
        first.seal();
        ChunkBuilder second(0u, 2u);
        second.clear(7u);
        second.draw();
        second.seal();
        const auto ahead = second.view();
        DirectMetalEncoder encoder;
        CrossChunkOracleOps ops;
        DirectEncodeChunkOptions opts{};
        opts.deferEndOfChunkClose = true;
        if (visible) opts.lookaheadChunks = {&ahead, 1u};
        const auto a = encoder.encodeWireChunk(first.chunk, ops, opts);
        require(a.succeeded && ops.openDsHasDepth == depth && ops.openDsHasStencil == stencil,
                "depth/stencil attachment selection");
        const auto b = encoder.encodeWireChunk(second.chunk, ops, {});
        require(b.succeeded && ops.sutMem == ops.refMem, "clear after omitted aspect");
        require(a.discardedDepthStores + b.discardedDepthStores == unsigned(depth) &&
                    a.discardedStencilStores + b.discardedStencilStores == unsigned(stencil),
                "omitted aspects must not count as discarded stores");
        require(!encoder.state().pendingDsStoreMask && !encoder.state().pendingColorStoreMask,
                "closed pass leaked pending stores");
      }
    }
  }
}

// [ephyra-provenance]
// campaign_id: queued-pass-20261216
// seed: tests/verification/fuzz/seeds/queued-pass-20261216.json
// seed_sha256: cef3488c8e6742c51c2020de6255e42203ee0fbe7ea02375804b57050faa2d77
//
// A cut is before its indexed action. Every action ends in a draw, including
// the implicit initial draw. The symbolic backend checks each load before a
// later clear can conceal a mismatch. No Metal device or Wine is required.
enum class QueueMode { Whole, Closed, Queued, Carry, Late, Middle, BlindCarry };

struct QueueCost {
  std::uint32_t passes = 0u, color = 0u, depth = 0u, stencil = 0u;
  bool operator==(const QueueCost&) const = default;
};

QueueCost replayQueuedPass(std::string_view actions, unsigned cuts, QueueMode mode) {
  require(!actions.empty() && actions.size() <= 8u && cuts < (1u << actions.size()),
          "invalid queued-pass history");
  std::vector<std::unique_ptr<ChunkBuilder>> chunks;
  auto newChunk = [&] {
    chunks.push_back(std::make_unique<ChunkBuilder>(0u, chunks.size() + 1u));
    DirectWireHandleRef ds1;
    ds1.handle = core::Handle{9u};
    chunks.back()->chunk.handles.push_back(std::move(ds1));
  };
  newChunk();
  std::uint32_t rt = 0u, ds = 4u;
  chunks.front()->bindTargets(rt, ds);
  chunks.front()->setDepthStencilEnable(true, true);
  chunks.front()->draw();
  for (unsigned i = 0u; i < actions.size(); ++i) {
    if (mode != QueueMode::Whole && (cuts & (1u << i))) newChunk();
    auto& chunk = *chunks.back();
    std::uint32_t flags = 0u;
    switch (actions[i]) {
      case 'D':
        break;
      case 'B':
        rt = 0u;
        flags = 6u;
        break;
      case 'O':
        rt = 2u;
        flags = 7u;
        break;
      case 'R':
        flags = 6u;
        break;
      case 'C':
        flags = 1u;
        break;
      case 'Z':
        flags = 3u;
        break;
      case 'T':
        rt ^= 2u;
        break;
      case 'S':
        ds = ds == 4u ? 7u : 4u;
        break;
      default:
        require(false, "invalid queued-pass action");
    }
    if (actions[i] != 'D') chunk.bindTargets(rt, ds);
    if (flags) chunk.clear(flags, i + 1u, actions[i] == 'R');
    chunk.draw();
  }
  std::vector<ChunkLookaheadView> views;
  for (auto& chunk : chunks) {
    chunk->seal();
    views.push_back(chunk->view());
  }
  DirectMetalEncoder encoder;
  CrossChunkOracleOps ops;
  QueueCost result{};
  for (std::size_t i = 0u; i < chunks.size(); ++i) {
    DirectEncodeChunkOptions options{};
    options.midChunkPolicy = MidChunkCommitPolicy::Off;
    options.passLoweringMode = PassLoweringMode::Tbdr;
    options.deferEndOfChunkClose = i + 1u < chunks.size() && mode != QueueMode::Closed &&
                                   mode != QueueMode::Queued &&
                                   !(mode == QueueMode::Middle && i == 1u);
    if (mode != QueueMode::Closed && mode != QueueMode::BlindCarry) {
      options.lookaheadChunks = std::span<const ChunkLookaheadView>(views).subspan(i + 1u);
    }
    const auto r = encoder.encodeWireChunk(chunks[i]->chunk, ops, options);
    require(r.succeeded, "queued encode failed");
    result.passes += r.openedPasses;
    result.color += r.discardedColorStores;
    result.depth += r.discardedDepthStores;
    result.stencil += r.discardedStencilStores;
    if (mode == QueueMode::Late && options.deferEndOfChunkClose) {
      require(encoder.finishDeferredPass(ops), "late close failed");
    }
  }
  require(encoder.finishDeferredPass(ops) && !ops.passOpen, "undrained queue");
  require(ops.sutMem == ops.refMem, "queued final attachment mismatch");
  require(ops.writeGen == actions.size() + 11u && result.passes == ops.closedPasses,
          "lost draw or pass");
  require(result.color + ops.storedColor == result.passes &&
              result.depth + ops.storedDepth == result.passes &&
              result.stencil + ops.storedStencil == result.passes,
          "encoder discard counts differ from effective store actions");
  return {result.passes, ops.storedColor, ops.storedDepth, ops.storedStencil};
}

constexpr std::array kQueueModes{QueueMode::Whole,     QueueMode::Closed, QueueMode::Queued,
                                 QueueMode::Carry,     QueueMode::Late,   QueueMode::Middle,
                                 QueueMode::BlindCarry};

// QueuedPassContinuation.NoStalePeek and FreshClearElided. The middle
// forced close may use only the visibility available in its own DAG.
void testCarriedTailProof() {
  for (bool previousPeek : {false, true}) {
    for (bool freshPeek : {false, true}) {
      for (bool reload : {false, true}) {
        for (unsigned flags = 1u; flags <= 7u; ++flags) {
          ChunkBuilder first(0u, 1u), middle(0u, 2u), last(0u, 3u);
          first.bindTargets(0u, 4u);
          first.setDepthStencilEnable(true, true);
          first.draw();
          first.seal();
          middle.draw();
          middle.seal();
          if (reload) last.draw();
          last.clear(flags);
          last.draw();
          last.seal();
          const std::array views{middle.view(), last.view()};
          DirectMetalEncoder encoder;
          CrossChunkOracleOps ops;
          DirectEncodeChunkOptions options{};
          options.deferEndOfChunkClose = true;
          if (previousPeek) options.lookaheadChunks = views;
          const auto a = encoder.encodeWireChunk(first.chunk, ops, options);
          require(a.succeeded && ops.passOpen && !a.discardedColorStores &&
                      !a.discardedDepthStores && !a.discardedStencilStores,
                  "the middle draw may reload every aspect");
          options = {};
          if (freshPeek) options.lookaheadChunks = std::span(views).last(1u);
          const auto b = encoder.encodeWireChunk(middle.chunk, ops, options);
          const auto dead = freshPeek && !reload ? flags : 0u;
          require(b.succeeded && !ops.passOpen && !b.openedPasses &&
                      b.discardedColorStores == (dead & 1u) &&
                      b.discardedDepthStores == ((dead >> 1u) & 1u) &&
                      b.discardedStencilStores == ((dead >> 2u) & 1u),
                  "middle close must use the current suffix for each pending aspect");
          const auto c = encoder.encodeWireChunk(last.chunk, ops, {});
          require(c.succeeded && !ops.passOpen && ops.sutMem == ops.refMem,
                  "middle store decision must preserve the following draw");
        }
      }
    }
  }
}

void testQueuedPassContinuation() {
  require(replayQueuedPass("DB", 1u, QueueMode::Queued) == QueueCost{3u, 3u, 2u, 2u},
          "forced continuation must store before the next depth/stencil load");
  require(replayQueuedPass("DB", 1u, QueueMode::Carry) == QueueCost{2u, 2u, 1u, 1u},
          "carried continuation must resolve Unknown at the clear");
  require(replayQueuedPass("B", 1u, QueueMode::Queued) == QueueCost{2u, 2u, 1u, 1u},
          "immediate clear still permits eager discard");
  require(replayQueuedPass("C", 1u, QueueMode::Carry) == QueueCost{2u, 1u, 2u, 2u},
          "carried color discard must count once");
  require(replayQueuedPass("DC", 1u, QueueMode::Queued) == QueueCost{3u, 2u, 3u, 3u},
          "color load before a full clear must be defined");
  require(replayQueuedPass("DB", 3u, QueueMode::Middle) == QueueCost{2u, 2u, 1u, 1u},
          "fresh full clear must elide the pending depth/stencil stores at a middle close");
  require(replayQueuedPass("DZ", 3u, QueueMode::Middle) == QueueCost{2u, 1u, 1u, 2u},
          "a color and depth clear preserves the carried stencil aspect");
  require(replayQueuedPass("DR", 3u, QueueMode::Middle) == QueueCost{2u, 2u, 2u, 2u},
          "partial clear after a middle close requires all stores");
  require(replayQueuedPass("DDB", 3u, QueueMode::Middle) == QueueCost{3u, 3u, 2u, 2u},
          "middle flush must preserve the next load");
  QueueCost total{};
  unsigned schedules = 0u;
  for (std::string_view actions : {"BDODB", "ODDOBD", "BDDBDD", "OBOB"}) {
    const auto whole = replayQueuedPass(actions, 0u, QueueMode::Whole);
    for (unsigned cuts = 0u; cuts < (1u << actions.size()); ++cuts) {
      for (auto mode : kQueueModes) {
        if (mode == QueueMode::Whole) continue;
        const auto cost = replayQueuedPass(actions, cuts, mode);
        if (mode == QueueMode::Carry) {
          require(cost == whole, "a queued carry lost a pass or a discard");
          total.passes += cost.passes;
          total.color += cost.color;
          total.depth += cost.depth;
          total.stencil += cost.stencil;
        }
      }
      ++schedules;
    }
  }
  require(schedules == 176u && total == QueueCost{656u, 576u, 176u, 176u},
          "queued carry coverage or store budget changed");
  // 3DMark06 adds independent depth and target switches and rectangular clears.
  for (std::string_view actions : {"DSRZ", "TSDC", "ZDSRT", "SRDCDS"}) {
    const auto whole = replayQueuedPass(actions, 0u, QueueMode::Whole);
    for (unsigned cuts = 0u; cuts < (1u << actions.size()); ++cuts) {
      for (auto mode : kQueueModes) {
        if (mode == QueueMode::Whole) continue;
        const auto cost = replayQueuedPass(actions, cuts, mode);
        if (mode == QueueMode::Carry) require(cost == whole, "3DMark06 carry cost mismatch");
      }
    }
  }
}

// Batch protocol for the offline temporal search. Each line is a bounded
// action string and the cut mask. Emit actual pass and attachment store counts.
int runQueuedCost() {
  std::string actions;
  unsigned cuts = 0u;
  while (std::cin >> actions) {
    if (!(std::cin >> cuts)) return 2;
    for (auto mode : kQueueModes) {
      const auto cost = replayQueuedPass(actions, cuts, mode);
      std::cout << cost.passes << ' ' << cost.color << ' ' << cost.depth << ' ' << cost.stencil
                << ' ';
    }
    std::cout << '\n';
  }
  return std::cin.eof() ? 0 : 2;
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

void testLookaheadPendingClearTailAndCoveringRect() {
  auto runLookaheadCase = [&](bool partialRect, bool anyRectCoversFull) -> const PassDagHints* {
    static ChunkPassDag dag;
    ChunkBuilder c0(0u, 1u);
    c0.bindTargets(0u, 4u);
    c0.setDepthStencilEnable(true, false);
    c0.draw();
    c0.present(0u);
    c0.seal();
    ChunkBuilder c1(0u, 2u);
    c1.bindTargets(0u, 4u);
    c1.clear(2u, 0u, partialRect);  // PendingClearOnly depth clear, no trailing draw!
    c1.seal();

    CrossChunkOracleOps ops;
    DirectEncodeState st;
    st.bindToCurrentThread();
    st.discardDepthStencilOnPresent = false;
    const std::array<ChunkLookaheadView, 1> la{{c1.view()}};
    const bool built = dag.build(
        std::span<const std::byte>(c0.chunk.slab.data(), c0.chunk.slab.size()),
        c0.chunk.handles, c0.chunk.recordCount, st, true, false, 0u, false,
        [&](core::Handle h) { return ops.resolveOwningTextureId(h); },
        [&](core::Handle h) { return ops.resolveOwningTextureId(h); },
        [&](core::Handle, core::Handle, std::uint32_t) { return 0u; },
        [&](const std::array<core::Handle, 4>& rts, core::Handle ds, std::uint32_t fl,
            const D9CViewport& vp, const D9CRect& sc,
            bool se) { return ops.resolveAttachmentClearFacts(rts, ds, fl, vp, sc, se); },
        la, nullptr, [&](core::Handle) { return 0u; }, nullptr, false, false, false, true,
        [&](const std::array<core::Handle, 4>&, core::Handle, std::uint32_t, const D9CViewport&,
            const D9CRect&, bool, std::span<const D9CRect>) { return anyRectCoversFull; });
    require(built && dag.valid(), "lookahead PendingClearOnly DAG build");
    return dag.findHintsForDrawRecord(2u);
  };

  // 1. Full zero-rect lookahead PendingClearOnly flushes at tail and discards depth.
  const PassDagHints* hFull = runLookaheadCase(false, false);
  require(hFull && (hFull->dsDiscardMask & 2u) != 0u,
          "cross-Present lookahead full PendingClearOnly must set dsDiscardMask |= 2");

  // 2. Partial-rect lookahead clear keeps depth live under R1/F1.
  const PassDagHints* hPartial = runLookaheadCase(true, false);
  require(hPartial && (hPartial->dsDiscardMask & 2u) == 0u,
          "cross-Present lookahead partial clear must keep dsDiscardMask bit 2 clear (R1/F1)");

  // 3. Covering pRect lookahead clear sets clearFullCoverageMask and discards depth.
  const PassDagHints* hCoverRect = runLookaheadCase(true, true);
  require(hCoverRect && (hCoverRect->dsDiscardMask & 2u) != 0u,
          "cross-Present lookahead covering pRect clear must set dsDiscardMask |= 2");
}

void testDeferredCloseWithQueuedLookahead() {
  // Positive: Chunk 0 carries open pass with pending color+depth stores;
  // Chunk 1 full-clears color+depth -> finishDeferredPass discards both stores.
  {
    ChunkBuilder c0(0u, 1u);
    c0.bindTargets(0u, 4u);
    c0.draw();
    c0.seal();
    ChunkBuilder c1(0u, 2u);
    c1.clear(3u);
    c1.draw();
    c1.seal();

    DirectMetalEncoder enc;
    CrossChunkOracleOps ops;
    DirectEncodeChunkOptions carry{};
    carry.deferEndOfChunkClose = true;
    require(enc.encodeWireChunk(c0.chunk, ops, carry).succeeded && ops.passOpen,
            "deferred close lookahead positive: Chunk 0 carry");
    const auto la1 = c1.view();
    DirectDeferredCloseStats stats{};
    const DirectDeferredCloseRequest req{
        .reason = DeferredCloseReason::NormalFlush,
        .passLoweringMode = PassLoweringMode::Tbdr,
        .resetPending = false,
        .freshLookaheadChunks = std::span<const ChunkLookaheadView>(&la1, 1u),
    };
    require(enc.finishDeferredPass(ops, req, nullptr, &stats),
            "deferred close lookahead positive: finishDeferredPass");
    require(!ops.passOpen && stats.discardedColorStores == 1u && stats.discardedDepthStores == 1u,
            "deferred close lookahead positive: expected color and depth discards");
    require(enc.encodeWireChunk(c1.chunk, ops, {}).succeeded && ops.sutMem == ops.refMem,
            "deferred close lookahead positive: Chunk 1 memory mismatch");
  }
  // Negative 1: Chunk 1 draws BEFORE clearing -> neither store may be discarded.
  {
    ChunkBuilder c0(0u, 1u);
    c0.bindTargets(0u, 4u);
    c0.draw();
    c0.seal();
    ChunkBuilder c1(0u, 2u);
    c1.draw();
    c1.clear(3u);
    c1.draw();
    c1.seal();

    DirectMetalEncoder enc;
    CrossChunkOracleOps ops;
    DirectEncodeChunkOptions carry{};
    carry.deferEndOfChunkClose = true;
    require(enc.encodeWireChunk(c0.chunk, ops, carry).succeeded && ops.passOpen,
            "deferred close lookahead neg1: Chunk 0 carry");
    const auto la1 = c1.view();
    DirectDeferredCloseStats stats{};
    const DirectDeferredCloseRequest req{
        .reason = DeferredCloseReason::NormalFlush,
        .passLoweringMode = PassLoweringMode::Tbdr,
        .resetPending = false,
        .freshLookaheadChunks = std::span<const ChunkLookaheadView>(&la1, 1u),
    };
    require(enc.finishDeferredPass(ops, req, nullptr, &stats),
            "deferred close lookahead neg1: finishDeferredPass");
    require(!ops.passOpen && stats.discardedColorStores == 0u && stats.discardedDepthStores == 0u,
            "deferred close lookahead neg1: draw before clear must retain both stores");
    require(enc.encodeWireChunk(c1.chunk, ops, {}).succeeded && ops.sutMem == ops.refMem,
            "deferred close lookahead neg1: Chunk 1 memory mismatch");
  }
  // Negative 2: default finishDeferredPass(ops) with empty lookahead stays conservative.
  {
    ChunkBuilder c0(0u, 1u);
    c0.bindTargets(0u, 4u);
    c0.draw();
    c0.seal();
    ChunkBuilder c1(0u, 2u);
    c1.clear(3u);
    c1.draw();
    c1.seal();

    DirectMetalEncoder enc;
    CrossChunkOracleOps ops;
    DirectEncodeChunkOptions carry{};
    carry.deferEndOfChunkClose = true;
    require(enc.encodeWireChunk(c0.chunk, ops, carry).succeeded && ops.passOpen,
            "deferred close lookahead neg2: Chunk 0 carry");
    require(enc.finishDeferredPass(ops), "deferred close lookahead neg2: finishDeferredPass");
    require(!ops.passOpen && enc.encodeWireChunk(c1.chunk, ops, {}).succeeded &&
                ops.sutMem == ops.refMem,
            "deferred close lookahead neg2: conservative close mismatch");
  }
  // Negative 3: non-normal reasons and resetPending must stay conservative even with lookahead.
  for (const auto reason :
       {DeferredCloseReason::OrphanCb, DeferredCloseReason::CertifyBoundary,
        DeferredCloseReason::NormalFlush}) {
    const bool resetPending = (reason == DeferredCloseReason::NormalFlush);
    ChunkBuilder c0(0u, 1u);
    c0.bindTargets(0u, 4u);
    c0.draw();
    c0.seal();
    ChunkBuilder c1(0u, 2u);
    c1.clear(3u);
    c1.draw();
    c1.seal();

    DirectMetalEncoder enc;
    CrossChunkOracleOps ops;
    DirectEncodeChunkOptions carry{};
    carry.deferEndOfChunkClose = true;
    require(enc.encodeWireChunk(c0.chunk, ops, carry).succeeded && ops.passOpen,
            "deferred close policy neg3: Chunk 0 carry");
    require(!shouldPollDeferredCloseLookahead(reason, PassLoweringMode::Tbdr, enc.state(),
                                               resetPending),
            "deferred close policy neg3: must not poll");
    const auto la1 = c1.view();
    DirectDeferredCloseStats stats{};
    const DirectDeferredCloseRequest req{
        .reason = reason,
        .passLoweringMode = PassLoweringMode::Tbdr,
        .resetPending = resetPending,
        .freshLookaheadChunks = std::span<const ChunkLookaheadView>(&la1, 1u),
    };
    require(enc.finishDeferredPass(ops, req, nullptr, &stats),
            "deferred close policy neg3: finishDeferredPass");
    require(!ops.passOpen && stats.discardedColorStores == 0u &&
                stats.discardedDepthStores == 0u && stats.discardedStencilStores == 0u,
            "deferred close policy neg3: non-normal/reset close must retain all stores");
    require(enc.encodeWireChunk(c1.chunk, ops, {}).succeeded && ops.sutMem == ops.refMem,
            "deferred close policy neg3: Chunk 1 memory mismatch");
  }
  // CountOnce: closed pass or zero pending masks produce zero discard delta.
  const auto closedDelta = computeCarriedDiscardCloseDelta(false, 0x6u, 0x6u, 0xfu, 0xfu);
  const auto noPendingDelta = computeCarriedDiscardCloseDelta(true, 0x6u, 0x0u, 0xfu, 0x0u);
  const auto fullDelta = computeCarriedDiscardCloseDelta(true, 0x6u, 0x6u, 0xfu, 0x5u);
  require(closedDelta.colorCount == 0u && closedDelta.depthCount == 0u &&
              closedDelta.stencilCount == 0u,
          "CountOnce: closed pass must yield zero delta");
  require(noPendingDelta.colorCount == 0u && noPendingDelta.depthCount == 0u &&
              noPendingDelta.stencilCount == 0u,
          "CountOnce: zero pending mask must yield zero delta");
  require(fullDelta.colorCount == 2u && fullDelta.depthCount == 1u &&
              fullDelta.stencilCount == 1u,
          "CountOnce: expected masked color/depth/stencil counts");
}

}  // namespace

int main(int argc, char** argv) {
  if (argc == 2 && std::string_view(argv[1]) == "--queued-cost") return runQueuedCost();
  if (argc != 1) return 2;
  testLocalSegmentFacts();
  testContinuationMetadata();
  testOmittedAspectCounts();
  testCarriedTailProof();
  testQueuedPassContinuation();
  testReadOnlyTextureStorm();
  testQueryTransparency();
  testQueryFallbackFromCarriedPass();
  testCrossChunkAndPresentBackwardLiveness();
  testSurfaceOpFullOverwriteKillsPriorColorStore();
  testPhase1TbdrLivenessProperties();
  testLookaheadPendingClearTailAndCoveringRect();
  testDeferredCloseWithQueuedLookahead();
  testRandomizedCrossChunkDifferentialOracle();
  std::printf("cross_chunk_render_graph_prop_spec: all properties passed\n");
  return 0;
}
