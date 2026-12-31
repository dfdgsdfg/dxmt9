#include "direct_wire_reference.hpp"
#include "metal/tbdr/dxmt9_tbdr_pass_scheduler.hpp"
#include "metal/tbdr/dxmt9_direct_metal_encoder.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <span>
#include <source_location>
#include <vector>

using namespace dxmt9;
using namespace dxmt9::direct_wire;
using namespace dxmt9::direct_wire::test;

namespace {

unsigned checks = 0u;
void require(bool cond, const char* msg = "",
             std::source_location loc = std::source_location::current()) {
  ++checks;
  if (!cond) {
    std::fprintf(stderr, "FAIL [%u] %s:%u: %s\n", checks, loc.file_name(), loc.line(), msg);
    std::abort();
  }
}

ChunkPassDag::DagEvent makePass(std::uint64_t rt0, std::uint64_t ds, std::uint8_t colWr,
                                std::initializer_list<std::uint64_t> sampled = {},
                                std::uint8_t clearAsp = 0u, bool useD = false, bool useS = false,
                                bool wrD = false, bool wrS = false, std::uint8_t colDisc = 0u,
                                std::uint8_t dsDisc = 0u, bool srgb = false) {
  ChunkPassDag::DagEvent ev{};
  ev.kind = ChunkPassDag::EventKind::Pass;
  ev.rtHandles[0] = rt0;
  ev.rtOwningTex[0] = rt0;
  ev.dsHandle = ds;
  ev.dsOwningTex = ds;
  ev.colorWrittenMask = colWr;
  ev.pendingClearAspects = clearAsp;
  ev.usesDepth = useD;
  ev.usesStencil = useS;
  ev.writesDepth = wrD;
  ev.writesStencil = wrS;
  ev.srgbWriteEnable = srgb;
  ev.hints.valid = true;
  ev.hints.colorDiscardMask = colDisc;
  ev.hints.dsDiscardMask = dsDisc;
  for (std::uint64_t s : sampled) {
    if (ev.sampledTexCount < ev.sampledTexIds.size()) {
      ev.sampledTexIds[ev.sampledTexCount++] = s;
    }
  }
  return ev;
}

template <class T>
std::vector<std::byte> toBytes(const T& v) {
  std::vector<std::byte> out(sizeof(v));
  std::memcpy(out.data(), &v, sizeof(v));
  return out;
}

struct Sec {
  unsigned kind, width, count;
  std::vector<std::byte> data;
};

template <class T>
Sec makeSec(unsigned kind, T value) {
  return {kind, sizeof(T), 1u, toBytes(value)};
}

std::vector<std::byte> makeDraw(std::vector<Sec> secs = {}, unsigned primCount = 1u) {
  std::sort(secs.begin(), secs.end(), [](const auto& a, const auto& b) { return a.kind < b.kind; });
  D9CCommandChunkWireDrawHeader h{};
  h.primitiveType = 4u;
  h.primitiveCount = primCount;
  h.sectionCount = static_cast<unsigned>(secs.size());
  h.sectionTableOffset = sizeof(h);
  h.sectionPayloadOffset =
      static_cast<unsigned>(sizeof(h) + secs.size() * sizeof(D9CCommandChunkWireSectionDesc));
  auto out = toBytes(h);
  out.resize(h.sectionPayloadOffset);
  for (unsigned i = 0u; i < secs.size(); ++i) {
    while (out.size() % 4u)
      out.push_back(std::byte{});
    D9CCommandChunkWireSectionDesc d{
        static_cast<std::uint16_t>(secs[i].kind), static_cast<std::uint16_t>(secs[i].width),
        secs[i].count, static_cast<unsigned>(out.size()),
        static_cast<unsigned>(secs[i].data.size())};
    std::memcpy(out.data() + h.sectionTableOffset + i * sizeof(d), &d, sizeof(d));
    out.insert(out.end(), secs[i].data.begin(), secs[i].data.end());
  }
  return out;
}

struct ChunkBuilder {
  DirectWireSlabPool pool{1};
  ValidatedWireChunk chunk;
  std::vector<D9CCommandChunkWireRecordHeader> records;
  std::vector<std::byte> arena;
  ChunkBuilder() {
    chunk.chunkSeqId = 42u;
    for (unsigned i = 0u; i < 8u; ++i) {
      DirectWireHandleRef ref;
      ref.handle = core::Handle{10u + i};
      chunk.handles.push_back(std::move(ref));
    }
  }
  ~ChunkBuilder() {
    if (!chunk.slab.empty()) {
      require(chunk.slab.finishDecode(), "finishDecode");
      require(pool.release(std::move(chunk.slab)), "pool.release");
    }
  }
  void add(unsigned type, std::vector<std::byte> payload) {
    while (arena.size() % 8u)
      arena.push_back(std::byte{});
    records.push_back({type, 0u, static_cast<unsigned>(arena.size()),
                       static_cast<unsigned>(payload.size()), 0u, 0u, 0u, 0u});
    arena.insert(arena.end(), payload.begin(), payload.end());
  }
  void seal() {
    D9CCommandChunkWireHeader h{
        2u,
        48u,
        32u,
        16u,
        48u,
        static_cast<unsigned>(records.size()),
        0u,
        0u,
        static_cast<unsigned>(48u + records.size() * 32u),
        static_cast<unsigned>(arena.size()),
        0u,
        0u,
    };
    const std::size_t total = h.payloadArenaOffset + arena.size();
    auto slab = pool.tryAcquire(total);
    require(slab.has_value(), "pool.tryAcquire");
    chunk.slab = std::move(*slab);
    auto* data = chunk.slab.data();
    std::memcpy(data, &h, sizeof(h));
    std::memcpy(data + h.recordTableOffset, records.data(),
                records.size() * sizeof(D9CCommandChunkWireRecordHeader));
    std::memcpy(data + h.payloadArenaOffset, arena.data(), arena.size());
    chunk.recordCount = h.recordCount;
    chunk.handleCount = static_cast<unsigned>(chunk.handles.size());
    chunk.sectionsValidated = true;
  }
};

void testAdversarialUntrustedSchedulerFuzz() {
  std::mt19937 rng(0x4612cafeu);
  const IslandSchedulePolicy cleanPolicy{};

  for (unsigned trial = 0u; trial < 500u; ++trial) {
    const std::uint32_t n = 2u + (rng() % 10u);
    std::vector<ChunkPassDag::DagEvent> evs;
    evs.reserve(n);
    for (std::uint32_t i = 0u; i < n; ++i) {
      const unsigned kindRoll = rng() % 14u;
      if (kindRoll == 0u) {
        ChunkPassDag::DagEvent b{};
        b.kind = ChunkPassDag::EventKind::Barrier;
        evs.push_back(b);
      } else if (kindRoll == 1u) {
        auto ip = makePass(10u + (rng() % 3u), 0u, 1u);
        ip.hasInPassClear = true;
        evs.push_back(ip);
      } else if (kindRoll == 2u) {
        ChunkPassDag::DagEvent nr{};
        nr.kind = ChunkPassDag::EventKind::Pass;
        nr.boundRtHandles[0] = 100u + (rng() % 2u);
        nr.dsHandle = 20u;
        nr.dsOwningTex = 20u;
        nr.usesDepth = true;
        nr.hints.valid = true;
        evs.push_back(nr);
      } else if (kindRoll <= 4u) {
        const std::uint64_t shDs = 50u + (rng() % 3u);
        std::uint64_t samp = (rng() % 3u == 0u) ? (10u + (rng() % 3u)) : 0u;
        if (samp) {
          evs.push_back(makePass(0u, shDs, 0u, {samp}, 2u, true, false, true, false, 0u, 0u));
        } else {
          evs.push_back(makePass(0u, shDs, 0u, {}, 2u, true, false, true, false, 0u, 0u));
        }
      } else {
        const std::uint64_t rt = 10u + (rng() % 3u);
        const std::uint64_t rt1 = (rng() % 4u == 0u) ? (14u + (rng() % 2u)) : 0u;
        const std::uint64_t ds = (rng() % 2u == 0u) ? (20u + (rng() % 2u)) : 0u;
        const bool wrD = ds && (rng() % 2u == 0u);
        const bool wrS = ds && (rng() % 3u == 0u);
        const std::uint8_t clr = (rng() % 5u == 0u) ? 1u : 0u;
        const std::uint8_t cDisc = (rng() % 3u == 0u) ? 1u : 0u;
        const std::uint8_t dDisc = (ds && (rng() % 3u == 0u)) ? 2u : 0u;
        const bool srgb = (rng() % 4u == 0u);
        const bool openEnd = (i + 1u == n) && (rng() % 5u == 0u);
        ChunkPassDag::DagEvent ev{};
        if (rng() % 2u == 0u) {
          ev = makePass(rt, ds, static_cast<std::uint8_t>(1u + (rng() % 3u)),
                        {10u + (rng() % 3u)}, clr, ds != 0u, wrS, wrD, wrS, cDisc, dDisc, srgb);
        } else {
          ev = makePass(rt, ds, static_cast<std::uint8_t>(1u + (rng() % 3u)), {}, clr, ds != 0u,
                        wrS, wrD, wrS, cDisc, dDisc, srgb);
        }
        if (rt1 != 0u) {
          ev.rtHandles[1] = rt1;
          ev.rtOwningTex[1] = rt1;
        }
        ev.openAtChunkEnd = openEnd;
        evs.push_back(ev);
      }
    }

    // 1) Normal heuristic proposal must certify cleanly and satisfy every group invariant.
    const auto prop = proposeTbdrPassSchedule(evs, PassScheduleMode::Full, true);
    const auto cert = certifyPassSchedule(evs, prop, cleanPolicy);
    PassReorderPlan certPlan{};
    certPlan.count = cert.eventCount;
    certPlan.order = cert.order;
    require(verifyPassReorderSafety(evs, certPlan), "certified schedule must be hazard-free");
    std::uint32_t expectedBegin = 0u;
    for (std::uint32_t gi = 0u; gi < cert.groupCount; ++gi) {
      const auto& g = cert.groups[gi];
      require(g.beginPos == expectedBegin && g.beginPos < g.endPos && g.endPos <= n,
              "groups must contiguously partition [0, n)");
      expectedBegin = g.endPos;
      std::uint8_t unionColWr = 0u;
      bool unionWrS = false;
      std::uint16_t tailOrig = cert.order[g.endPos - 1u];
      bool invTail = false;
      for (std::uint32_t tp = g.endPos; tp < n; ++tp) {
        if (cert.order[tp] < tailOrig) invTail = true;
      }
      require(g.hasInvertedTail == invTail, "inverted tail flag mismatch");
      for (std::uint32_t p = g.beginPos; p < g.endPos; ++p) {
        const auto& ev = evs[cert.order[p]];
        unionColWr |= ev.colorWrittenMask;
        unionWrS = unionWrS || ev.writesStencil;
        if (p > g.beginPos) {
          const auto& prevEv = evs[cert.order[p - 1u]];
          require(cert.order[p - 1u] < cert.order[p], "group must keep origOrderIncreasing");
          require(ev.pendingClearAspects == 0u && !ev.hasInPassClear && !prevEv.hasInPassClear,
                  "group must not coalesce across clear or in-pass clear");
          require(scheduler_detail::effectiveBoundRtHandles(prevEv) ==
                      scheduler_detail::effectiveBoundRtHandles(ev),
                  "group must match effective bound RT handles (including NullRt)");
        }
      }
      require(g.hints.colorWrittenMask == unionColWr, "group colorWrittenMask union mismatch");
      require(g.hints.passWritesStencil == unionWrS, "group passWritesStencil union mismatch");
      if (invTail) {
        require(g.hints.colorDiscardMask == 0u && g.hints.dsDiscardMask == 0u &&
                    g.hints.deferColorStoreMask == 0u && !g.hints.deferDsStore &&
                    !g.hints.openAtChunkEnd,
                "inverted tail must zero all store/defer/openAtChunkEnd hints");
      } else {
        require(g.hints.colorDiscardMask == (evs[tailOrig].hints.colorDiscardMask & 0xfu),
                "non-inverted tail must inherit tail colorDiscardMask");
      }
    }
    require(expectedBegin == n, "groups must cover entire island");

    // 2) Adversarial mutations: duplicate index, OOB index, reversed hazard pair.
    if (n >= 2u) {
      PassReorderPlan dup = makeIdentityReorderPlan(n);
      dup.order[1] = dup.order[0];
      const auto dupCert = certifyPassSchedule(evs, dup, cleanPolicy);
      require(!dupCert.isReordered, "duplicate index proposal must fail closed to identity");

      PassReorderPlan oob = makeIdentityReorderPlan(n);
      oob.order[0] = static_cast<std::uint16_t>(n + 5u);
      const auto oobCert = certifyPassSchedule(evs, oob, cleanPolicy);
      require(!oobCert.isReordered, "OOB index proposal must fail closed to identity");

      // Swap any hazardous adjacent pair if present.
      for (std::uint32_t i = 0u; i + 1u < n; ++i) {
        if (passesHaveHazard(extractPassFootprint(evs[i]), extractPassFootprint(evs[i + 1u]))) {
          PassReorderPlan badSwap = makeIdentityReorderPlan(n);
          std::swap(badSwap.order[i], badSwap.order[i + 1u]);
          const auto swapCert = certifyPassSchedule(evs, badSwap, cleanPolicy);
          require(!swapCert.isReordered, "hazardous swap must fail closed to identity");
          break;
        }
      }
    }

    // 3) Policy violations: in-order upload or UMA without atomicSingleCb/ring must fail closed.
    if (cert.isReordered) {
      const auto upCert = certifyPassSchedule(
          evs, prop, IslandSchedulePolicy{.hasInOrderUpload = true, .atomicSingleCb = true});
      require(!upCert.isReordered, "in-order upload must block reordering");

      const auto umaNoAtom = certifyPassSchedule(
          evs, prop,
          IslandSchedulePolicy{.hasUmaConst = true, .hasUmaRing = true, .atomicSingleCb = false});
      require(!umaNoAtom.isReordered, "UMA without atomicSingleCb must block reordering");

      const auto umaNoRing = certifyPassSchedule(
          evs, prop,
          IslandSchedulePolicy{.hasSharedUp = true, .hasUmaRing = false, .atomicSingleCb = true});
      require(!umaNoRing.isReordered, "SharedUP without ring must block reordering");
    }
  }
}

void testFfxiS00050AlternateColor48To2WithUma() {
  ChunkBuilder b;
  // Seed ring bytes for valid UMA_CONST_BANK descriptors.
  std::array<std::byte, 4096> ring{};
  // Use even handle indices because FakeMetalBackendOps maps handle -> value / 2
  // (adjacent odd/even handles alias the same canonical owning texture).
  D9CCommandChunkWireRenderTargetBinding rtA{0u, 1u, 0u, 0u};
  D9CCommandChunkWireRenderTargetBinding rtB{0u, 1u, 2u, 0u};
  D9CCommandChunkWireDepthStencilBinding dsA{1u, 4u};
  D9CCommandChunkWireDepthStencilBinding dsNull{1u, D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX};
  const auto uma =
      makeSec(D9C_COMMAND_CHUNK_SECTION_UMA_CONST_BANK,
              D9CCommandChunkWireUmaConstBank{0u, 0u, 0u, d3d9::kUmaVsSubBankRegs, 0u});

  for (unsigned i = 0u; i < 24u; ++i) {
    if (i == 0u) {
      b.add(D9C_COMMAND_RECORD_DRAW_PRIMITIVE,
            makeDraw({makeSec(7u, rtA), makeSec(8u, dsA), uma}, 1u + i));
    } else {
      b.add(D9C_COMMAND_RECORD_DRAW_PRIMITIVE,
            makeDraw({makeSec(7u, rtA), makeSec(8u, dsA)}, 1u + i));
    }
    b.add(D9C_COMMAND_RECORD_DRAW_PRIMITIVE,
          makeDraw({makeSec(7u, rtB), makeSec(8u, dsNull)}, 100u + i));
  }
  b.seal();

  // DirectMetalEncoder execution with fake backend opens strictly 2 render passes!
  struct CountPassOps : FakeMetalBackendOps {
    std::uint32_t openCount = 0u;
    std::vector<unsigned> prims;
    std::vector<unsigned> rtAPrims;
    std::vector<unsigned> rtBPrims;
    bool openRenderPassWithHints(const std::array<core::Handle, 4>& rts, core::Handle ds,
                                 const PendingClearState* pc, ActivePassWriteTextures& w,
                                 const PassDagHints& hints, OpenedPassAttachments& att) override {
      ++openCount;
      return FakeMetalBackendOps::openRenderPassWithHints(rts, ds, pc, w, hints, att);
    }
    bool flushDirtyBindingsAndDraw(DirectEncodeState& s, std::uint32_t type,
                                   const D9CCommandChunkWireDrawHeader& dr,
                                   std::span<const DirectWireHandleRef> hs,
                                   std::span<const DirectWireBufferSnapshot> snaps,
                                   const DirectUpData& up) override {
      prims.push_back(dr.primitiveCount);
      if (s.renderTargets[0] == core::Handle{10u}) rtAPrims.push_back(dr.primitiveCount);
      if (s.renderTargets[0] == core::Handle{12u}) rtBPrims.push_back(dr.primitiveCount);
      return FakeMetalBackendOps::flushDirtyBindingsAndDraw(s, type, dr, hs, snaps, up);
    }
  };

  SerialReferenceOracle ref;
  ref.state.setUmaConstRing(ring.data(), static_cast<std::uint32_t>(ring.size()));
  ref.run(b.chunk);
  std::vector<unsigned> refRtAPrims;
  std::vector<unsigned> refRtBPrims;
  for (unsigned i = 0u; i < 24u; ++i) {
    refRtAPrims.push_back(1u + i);
    refRtBPrims.push_back(100u + i);
  }

  DirectMetalEncoder enc;
  enc.state().bindToCurrentThread();
  enc.state().setUmaConstRing(ring.data(), static_cast<std::uint32_t>(ring.size()));
  CountPassOps ops;
  DirectEncodeChunkOptions opts{};
  opts.midChunkPolicy = MidChunkCommitPolicy::Off;
  const auto res = enc.encodeWireChunk(b.chunk, ops, opts);
  require(res.succeeded, "FFXI s00050 chunk encode succeeded");
  require(ops.openCount == 2u, "FFXI s00050 48 alternating passes must coalesce to 2 passes");
  require(res.coalescedSplitPasses == 46u, "expected 46 coalesced splits");
  require(res.reorderedPasses > 0u, "expected reorderedPasses > 0");
  std::vector<Observable> refDrawObs;
  for (const auto& obs : ref.semantic.observations) {
    if (obs.type == 1u) refDrawObs.push_back(obs);
  }
  require(!ref.semantic.observations.empty() && ref.semantic.observations.back().type == 0u,
          "SerialReferenceOracle ends with tail observation");
  require(ops.prims.size() == refDrawObs.size(),
          "encoded draw count must match SerialReferenceOracle draw observations");
  require(ops.rtAPrims == refRtAPrims && ops.rtBPrims == refRtBPrims,
          "per-RT draw order must match serial reference");
  require(enc.state().renderTargets == ref.state.renderTargets &&
              enc.state().depthStencil == ref.state.depthStencil,
          "post-chunk logical state must match SerialReferenceOracle");
  require(enc.state().renderTargets[0] == core::Handle{12u} && !enc.state().depthStencil,
          "post-chunk logical state must match last original pass (rtB, null DS)");
}

void testNonMonotonic3StageFusionInvertedTail() {
  // Reproduces A-H1: [0,1,2,3,4] -> [0,3,1,2,4] where 3-stage fusion chain
  // [0, 3, 1] is non-monotonic (maxOrig = 3, tail = 2 < 3).
  ChunkBuilder b;
  D9CCommandChunkWireRenderTargetBinding rtA{0u, 1u, 0u, 0u};   // handle 10, owner 5
  D9CCommandChunkWireRenderTargetBinding rtC{0u, 1u, 2u, 0u};   // handle 12, owner 6
  D9CCommandChunkWireRenderTargetBinding rtX{0u, 1u, 4u, 0u};   // handle 14, owner 7
  D9CCommandChunkWireRenderTargetBinding rtB{0u, 1u, 6u, 0u};   // handle 16, owner 8
  D9CCommandChunkWireDepthStencilBinding ds1{1u, 5u};           // handle 15, owner 7 -> use idx 4?
  (void)ds1;
  // Allocate unique owning ids: handle = 10 + idx -> owner = handle / 2.
  b.chunk.handles.clear();
  for (unsigned i = 0u; i < 6u; ++i) {
    DirectWireHandleRef ref;
    ref.handle = core::Handle{20u + i * 2u};  // owners 10, 11, 12, 13, 14, 15
    b.chunk.handles.push_back(std::move(ref));
  }
  D9CCommandChunkWireRenderTargetBinding hRtA{0u, 1u, 0u, 0u};
  D9CCommandChunkWireRenderTargetBinding hRtC{0u, 1u, 1u, 0u};
  D9CCommandChunkWireRenderTargetBinding hRtX{0u, 1u, 2u, 0u};
  D9CCommandChunkWireRenderTargetBinding hRtB{0u, 1u, 3u, 0u};
  D9CCommandChunkWireDepthStencilBinding hDs1{1u, 4u};
  D9CCommandChunkWireDepthStencilBinding hDsNull{1u, D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX};
  D9CCommandChunkWireTextureBinding texRtA{0u, 1u, 0u, 0u};
  D9CCommandChunkWireTextureBinding texRtB{0u, 1u, 3u, 0u};
  D9CCommandChunkWireTextureBinding texNull{0u, 1u, D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX, 0u};
  D9CCommandChunkWireRenderState zEn{core::RS_Z_ENABLE, 1u};
  D9CCommandChunkWireRenderState zWrOff{core::RS_Z_WRITE_ENABLE, 0u};
  D9CCommandChunkWireRenderState zAlways{core::RS_Z_FUNC, 8u};
  D9CCommandChunkWireRenderState zLess{core::RS_Z_FUNC, 2u};

  // 0: write rtA, ds=null
  b.add(D9C_COMMAND_RECORD_DRAW_PRIMITIVE, makeDraw({makeSec(7u, hRtA), makeSec(8u, hDsNull)}, 1u));
  // 1: read rtA, write rtC, ds=null
  b.add(D9C_COMMAND_RECORD_DRAW_PRIMITIVE,
        makeDraw({makeSec(2u, texRtA), makeSec(7u, hRtC), makeSec(8u, hDsNull)}, 2u));
  // 2: read ds1, write rtX
  b.add(D9C_COMMAND_RECORD_DRAW_PRIMITIVE,
        makeDraw({makeSec(2u, texNull), makeSec(7u, hRtX), makeSec(8u, hDs1),
                  makeSec(1u, zEn), makeSec(1u, zWrOff), makeSec(1u, zLess)},
                 3u));
  // 3: clear rtB + read rtA + read ds1 (would have dsDiscard=2 if 4 clears ds1!)
  D9CCommandChunkWireClear clrB{1u, 0u, 1.0f, 0u, 0u, 0u};
  b.add(D9C_COMMAND_RECORD_DRAW_PRIMITIVE,
        makeDraw({makeSec(2u, texNull), makeSec(7u, hRtB), makeSec(8u, hDs1)}, 4u));
  // Also test the exact `order = [0, 3, 1, 2, 4]` scheduler certification invariants directly
  // and through DirectMetalEncoder with fusion enabled.
  b.add(D9C_COMMAND_RECORD_CLEAR, toBytes(clrB));
  b.add(D9C_COMMAND_RECORD_DRAW_PRIMITIVE,
        makeDraw({makeSec(2u, texRtB), makeSec(7u, hRtA), makeSec(8u, hDs1),
                  makeSec(1u, zAlways)},
                 5u));
  b.seal();

  struct FusionSpyOps : FakeMetalBackendOps {
    bool sawFusedOpen = false;
    bool fusedFailedSafety = false;
    bool supportsSubpassFusion() const noexcept override { return true; }
    bool resolveSubpassSurfaceMeta(core::Handle h, SubpassSurfaceMeta& out) const noexcept override {
      out = {h.value, resolveOwningTextureId(h), 64u, 64u, 1u, true, false};
      return true;
    }
    SubpassDrawFusionCheck inspectSubpassDrawFusion(
        const DirectEncodeState& s, std::uint32_t, const D9CCommandChunkWireDrawHeader&,
        std::span<const DirectWireHandleRef>, std::span<const DirectWireBufferSnapshot>,
        std::span<const std::byte>, std::span<const std::byte>,
        std::span<const std::uint64_t> earlierWritten, std::uint32_t, std::uint32_t,
        std::span<const DirectInStreamUpload>) noexcept override {
      SubpassDrawFusionCheck chk{};
      if (!s.textures[0]) return chk;
      const std::uint64_t own = resolveOwningTextureId(s.textures[0]);
      for (std::uint64_t e : earlierWritten) {
        if (e == own) {
          chk.eligible = true;
          chk.tileInputCount = 1u;
          chk.tileInputSamplers[0] = 0u;
          chk.tileInputOwningIds[0] = own;
          break;
        }
      }
      return chk;
    }
    bool openFusedSubpassRenderPass(const MultiSubpassFusionPlan& plan,
                                    const std::array<std::optional<PendingClearState>,
                                                     kMaxFusedSubpasses>&,
                                    core::Handle ds, const PassDagHints& hints,
                                    ActivePassWriteTextures& writes, bool& stencilAttached,
                                    bool* outDepthAttached) override {
      sawFusedOpen = true;
      if (ds && hints.dsDiscardMask != 0u) {
        fusedFailedSafety = true;
      }
      for (std::uint8_t p = 0u; p < plan.physicalColorCount; ++p) {
        if (plan.physicalRtHandles[p] == 26u /* rtB */ &&
            (plan.elidedStorePhysicalMask & (1u << p)) != 0u) {
          fusedFailedSafety = true;
        }
      }
      writes = {};
      if (ds) writes.owningTextures[writes.count++] = resolveOwningTextureId(ds);
      stencilAttached = false;
      if (outDepthAttached) *outDepthAttached = static_cast<bool>(ds);
      passOpen = true;
      passDepth = ds;
      return true;
    }
    bool advanceFusedSubpass(std::uint8_t, const MultiSubpassFusionPlan&,
                             const std::array<core::Handle, 4>& rts,
                             const std::array<std::uint8_t, kMaxTileReadsPerSubpass>&) override {
      passTargets = rts;
      return true;
    }
  };

  // Drive exact [0,1,2,3,4] -> [0,3,1,2,4] fusion scenario via real encoder.
  {
    ChunkBuilder fb;
    fb.chunk.handles.clear();
    for (unsigned i = 0u; i < 5u; ++i) {
      DirectWireHandleRef ref;
      ref.handle = core::Handle{40u + i * 2u};  // 0:rtA(40), 1:rtC(42), 2:rtX(44), 3:rtB(46), 4:ds1(48)
      fb.chunk.handles.push_back(std::move(ref));
    }
    D9CCommandChunkWireRenderTargetBinding fRtA{0u, 1u, 0u, 0u};
    D9CCommandChunkWireRenderTargetBinding fRtC{0u, 1u, 1u, 0u};
    D9CCommandChunkWireRenderTargetBinding fRtX{0u, 1u, 2u, 0u};
    D9CCommandChunkWireRenderTargetBinding fRtB{0u, 1u, 3u, 0u};
    D9CCommandChunkWireDepthStencilBinding fDs1{1u, 4u};
    D9CCommandChunkWireDepthStencilBinding fDsNull{1u, D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX};
    D9CCommandChunkWireTextureBinding fTexA{0u, 1u, 0u, 0u};
    D9CCommandChunkWireTextureBinding fTexB{0u, 1u, 3u, 0u};
    D9CCommandChunkWireTextureBinding fTexNull{0u, 1u, D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX, 0u};
    // 0: write rtA
    fb.add(D9C_COMMAND_RECORD_DRAW_PRIMITIVE, makeDraw({makeSec(7u, fRtA), makeSec(8u, fDsNull)}, 1u));
    // 1: read rtA, write rtC
    fb.add(D9C_COMMAND_RECORD_DRAW_PRIMITIVE,
           makeDraw({makeSec(2u, fTexA), makeSec(7u, fRtC), makeSec(8u, fDsNull)}, 2u));
    // 2: read ds1, write rtX
    fb.add(D9C_COMMAND_RECORD_DRAW_PRIMITIVE,
           makeDraw({makeSec(2u, fTexNull), makeSec(7u, fRtX), makeSec(8u, fDs1),
                     makeSec(1u, zEn), makeSec(1u, zWrOff), makeSec(1u, zLess)},
                    3u));
    // 3: read rtA, write rtB, read ds1
    fb.add(D9C_COMMAND_RECORD_DRAW_PRIMITIVE,
           makeDraw({makeSec(2u, fTexA), makeSec(7u, fRtB), makeSec(8u, fDs1),
                     makeSec(1u, zEn), makeSec(1u, zWrOff), makeSec(1u, zLess)},
                    4u));
    // 4: clear ds1, read rtB, write rtA
    D9CCommandChunkWireClear clrDs{2u, 0u, 1.0f, 0u, 0u, 0u};
    fb.add(D9C_COMMAND_RECORD_CLEAR, toBytes(clrDs));
    fb.add(D9C_COMMAND_RECORD_DRAW_PRIMITIVE,
           makeDraw({makeSec(2u, fTexB), makeSec(7u, fRtA), makeSec(8u, fDs1),
                     makeSec(1u, zEn), makeSec(1u, zWrOff), makeSec(1u, zLess)},
                    5u));
    fb.seal();

    DirectMetalEncoder enc;
    enc.state().bindToCurrentThread();
    FusionSpyOps ops;
    ops.sampledMaskOverride = 1u;
    DirectEncodeChunkOptions opts{};
    opts.midChunkPolicy = MidChunkCommitPolicy::Off;
    const auto res = enc.encodeWireChunk(fb.chunk, ops, opts);
    require(res.succeeded, "A-H1 fusion chunk encode succeeded");
    require(!ops.fusedFailedSafety, "A-H1 non-monotonic fusion must not discard ds1 or rtB");
  }

  // Also assert scheduler + certifyPassSchedule on exact [0, 3, 1, 2, 4] permutation.
  {
    std::array<ChunkPassDag::DagEvent, 5> evs = {
        makePass(10u, 0u, 1u),
        makePass(12u, 0u, 1u, {10u}),
        makePass(14u, 20u, 1u, {}, 0u, true, false, false, false),
        makePass(16u, 20u, 1u, {10u}, 0u, true, false, false, false, 1u, 2u),
        makePass(10u, 20u, 1u, {16u}, 2u, true, false, true, false),
    };
    PassReorderPlan prop = makeIdentityReorderPlan(5u);
    prop.order[0] = 0u;
    prop.order[1] = 3u;
    prop.order[2] = 1u;
    prop.order[3] = 2u;
    prop.order[4] = 4u;
    const auto cert = certifyPassSchedule(evs, prop, IslandSchedulePolicy{});
    require(cert.isReordered, "exact [0,3,1,2,4] permutation is hazard-free");
    // Group containing orig=3 has inverted tail orig=2 < 3 -> must suppress discards.
    const auto* grp3 = cert.findGroupForPos(1u);
    require(grp3 != nullptr && grp3->hasInvertedTail && grp3->hints.dsDiscardMask == 0u &&
                grp3->hints.colorDiscardMask == 0u,
            "group for orig=3 must detect inverted tail orig=2 and zero discards");
  }
  (void)rtA;
  (void)rtC;
  (void)rtX;
  (void)rtB;
}

void testNullRtDistinctHandlesNeverCoalesce() {
  struct NullRtOps : FakeMetalBackendOps {
    std::uint32_t openCount = 0u;
    std::vector<std::uint8_t> dsDiscards;
    std::uint64_t resolveOwningTextureId(core::Handle h) const override {
      if (h.value == 60u || h.value == 62u) return 0u;  // Distinct NullRt surfaces!
      return h.value / 2u;
    }
    bool openRenderPassWithHints(const std::array<core::Handle, 4>& rts, core::Handle ds,
                                 const PendingClearState* pc, ActivePassWriteTextures& w,
                                 const PassDagHints& hints, OpenedPassAttachments& att) override {
      ++openCount;
      dsDiscards.push_back(hints.dsDiscardMask);
      return FakeMetalBackendOps::openRenderPassWithHints(rts, ds, pc, w, hints, att);
    }
  };
  ChunkBuilder b;
  b.chunk.handles.clear();
  for (std::uint64_t hv : {60u, 62u, 64u, 66u}) {
    DirectWireHandleRef ref;
    ref.handle = core::Handle{hv};
    b.chunk.handles.push_back(std::move(ref));
  }
  D9CCommandChunkWireRenderTargetBinding nr1{0u, 1u, 0u, 0u};
  D9CCommandChunkWireRenderTargetBinding nr2{0u, 1u, 1u, 0u};
  D9CCommandChunkWireRenderTargetBinding rtReal{0u, 1u, 2u, 0u};
  D9CCommandChunkWireDepthStencilBinding ds1{1u, 3u};
  D9CCommandChunkWireRenderState zEn{core::RS_Z_ENABLE, 1u};
  D9CCommandChunkWireRenderState zWr{core::RS_Z_WRITE_ENABLE, 1u};
  b.add(D9C_COMMAND_RECORD_DRAW_PRIMITIVE,
        makeDraw({makeSec(7u, nr1), makeSec(8u, ds1), makeSec(1u, zEn), makeSec(1u, zWr)}, 1u));
  b.add(D9C_COMMAND_RECORD_DRAW_PRIMITIVE, makeDraw({makeSec(7u, nr2), makeSec(8u, ds1)}, 2u));
  b.add(D9C_COMMAND_RECORD_DRAW_PRIMITIVE, makeDraw({makeSec(7u, rtReal), makeSec(8u, ds1)}, 3u));
  b.seal();

  DirectMetalEncoder enc;
  enc.state().bindToCurrentThread();
  NullRtOps ops;
  DirectEncodeChunkOptions opts{};
  opts.midChunkPolicy = MidChunkCommitPolicy::Off;
  const auto res = enc.encodeWireChunk(b.chunk, ops, opts);
  require(res.succeeded, "NullRt chunk encode succeeded");
  require(ops.openCount == 3u, "distinct NullRt handles must not coalesce into one pass");
  // Scheduler check directly.
  std::array<ChunkPassDag::DagEvent, 2> evs{};
  evs[0].kind = ChunkPassDag::EventKind::Pass;
  evs[0].boundRtHandles[0] = 60u;
  evs[0].dsHandle = 66u;
  evs[0].dsOwningTex = 33u;
  evs[0].usesDepth = true;
  evs[0].hints.valid = true;
  evs[1] = evs[0];
  evs[1].boundRtHandles[0] = 62u;
  const auto cert = certifyPassSchedule(evs, makeIdentityReorderPlan(2u), IslandSchedulePolicy{});
  require(cert.groupCount == 2u, "certifyPassSchedule must keep distinct NullRt handles separate");
}

void testCullModeDeadDrawHeadSyncWithChunkPassDag() {
  // Two-sided stencil: front=KEEP, CCW=REPLACE, CULL_MODE=CW (2) -> live draw in both
  // ChunkPassDag and encodeSingleRecord; CULL_MODE=CCW (3) -> dead draw in both!
  ChunkBuilder b;
  b.chunk.handles.clear();
  for (std::uint64_t hv : {80u, 82u, 84u}) {
    DirectWireHandleRef ref;
    ref.handle = core::Handle{hv};
    b.chunk.handles.push_back(std::move(ref));
  }
  D9CCommandChunkWireRenderTargetBinding rt0{0u, 1u, 0u, 0u};
  D9CCommandChunkWireRenderTargetBinding rt1{0u, 1u, 1u, 0u};
  D9CCommandChunkWireDepthStencilBinding ds0{1u, 2u};
  D9CCommandChunkWireRenderState stEn{core::RS_STENCIL_ENABLE, 1u};
  D9CCommandChunkWireRenderState stMask{core::RS_STENCIL_WRITEMASK, 0xffu};
  D9CCommandChunkWireRenderState stKeep{core::RS_STENCIL_PASS, 1u};
  D9CCommandChunkWireRenderState stTwoSided{core::RS_TWO_SIDED_STENCIL_MODE, 1u};
  D9CCommandChunkWireRenderState stCcwReplace{core::RS_STENCIL_CCW_PASS, 3u};
  D9CCommandChunkWireRenderState cullCcw{core::RS_CULL_MODE, 3u};
  D9CCommandChunkWireRenderState cullNone{core::RS_CULL_MODE, 1u};
  D9CCommandChunkWireRenderState cwe0{core::RS_COLOR_WRITE_ENABLE, 0u};
  D9CCommandChunkWireRenderState cweF{core::RS_COLOR_WRITE_ENABLE, 0xfu};
  D9CCommandChunkWireRenderState zOff{core::RS_Z_ENABLE, 0u};

  // Pass 0 head draw: culled CCW back-face stencil write -> DEAD in both DAG and encoder.
  b.add(D9C_COMMAND_RECORD_DRAW_PRIMITIVE,
        makeDraw({makeSec(7u, rt0), makeSec(8u, ds0), makeSec(1u, stEn), makeSec(1u, stMask),
                  makeSec(1u, stKeep), makeSec(1u, stTwoSided), makeSec(1u, stCcwReplace),
                  makeSec(1u, cullCcw), makeSec(1u, cwe0), makeSec(1u, zOff)},
                 1u));
  // Pass 0 second draw: live color draw on rt0 + ds0.
  b.add(D9C_COMMAND_RECORD_DRAW_PRIMITIVE,
        makeDraw({makeSec(1u, cullNone), makeSec(1u, cweF)}, 2u));
  // Pass 1: alternate RT1 + ds0 so scheduler reorders/groups safely.
  b.add(D9C_COMMAND_RECORD_DRAW_PRIMITIVE, makeDraw({makeSec(7u, rt1)}, 3u));
  // Pass 2: clear ds0.
  D9CCommandChunkWireClear clrDs{4u, 0u, 1.0f, 0u, 0u, 0u};
  b.add(D9C_COMMAND_RECORD_CLEAR, toBytes(clrDs));
  b.add(D9C_COMMAND_RECORD_DRAW_PRIMITIVE, makeDraw({makeSec(7u, rt0)}, 4u));
  b.seal();

  DirectEncodeState init{};
  init.bindToCurrentThread();
  ChunkPassDag dag;
  const bool built = dag.build(
      std::span<const std::byte>(b.chunk.slab.data(), b.chunk.slab.size()), b.chunk.handles,
      b.chunk.recordCount, init, true, false, 0u, false,
      [](core::Handle h) { return h.value / 2u; }, [](core::Handle h) { return h.value / 2u; },
      [](core::Handle, core::Handle, std::uint32_t) { return 0u; },
      [](const std::array<core::Handle, 4>& rts, core::Handle ds, std::uint32_t fl,
         const D9CViewport&, const D9CRect&, bool) {
        return PendingClearEligibilityInput{
            0u, false, true, true, static_cast<std::uint8_t>(fl),
            static_cast<std::uint8_t>((rts[0] ? 1u : 0u) | (ds ? 6u : 0u)), false, true};
      });
  require(built && dag.eventCount() >= 2u, "DAG built for cull-mode dead-draw test");
  require(dag.events()[0].firstDrawRecordIndex == 1u,
          "ChunkPassDag must skip culled CCW stencil dead draw using RS_CULL_MODE");

  DirectMetalEncoder enc;
  enc.state().bindToCurrentThread();
  FakeMetalBackendOps ops;
  DirectEncodeChunkOptions opts{};
  opts.midChunkPolicy = MidChunkCommitPolicy::Off;
  const auto res = enc.encodeWireChunk(b.chunk, ops, opts);
  require(res.succeeded && res.deadDrawsSkipped == 1u,
          "encoder and ChunkPassDag must agree on exactly 1 skipped dead draw");
}

void testHasInPassClearBlocksReorderAndCoalesce() {
  std::array<ChunkPassDag::DagEvent, 2> evs = {
      makePass(10u, 0u, 1u),
      makePass(20u, 0u, 1u),
  };
  evs[1].hasInPassClear = true;
  require(extractPassFootprint(evs[1]).isOpaqueBarrier,
          "hasInPassClear must make pass footprint an opaque barrier");
  PassReorderPlan swap = makeIdentityReorderPlan(2u);
  swap.order[0] = 1u;
  swap.order[1] = 0u;
  const auto certSwap = certifyPassSchedule(evs, swap, IslandSchedulePolicy{});
  require(!certSwap.isReordered, "certifyPassSchedule must reject reorder across hasInPassClear");

  evs[1].rtHandles[0] = 10u;
  evs[1].rtOwningTex[0] = 10u;
  const auto certCoal = certifyPassSchedule(evs, makeIdentityReorderPlan(2u), IslandSchedulePolicy{});
  require(certCoal.groupCount == 2u, "certifyPassSchedule must not coalesce hasInPassClear");

  // Shadow pass with hasInPassClear must not qualify for hoisting.
  auto sh = makePass(0u, 30u, 0u, {}, 2u, true, false, true, false);
  sh.hasInPassClear = true;
  require(!isShadowOrDepthOnlyPass(sh), "hasInPassClear must disqualify shadow hoist");
}

void testUntrustedProposalCountersIgnored() {
  std::array<ChunkPassDag::DagEvent, 2> evs = {
      makePass(10u, 0u, 1u),
      makePass(20u, 0u, 1u),
  };
  PassReorderPlan spoof = makeIdentityReorderPlan(2u);
  spoof.hoistedPassCount = 99u;
  spoof.reorderedPassCount = 99u;
  spoof.fusionUnlockedPairCount = 99u;
  const auto cert = certifyPassOrder(evs, spoof, IslandSchedulePolicy{});
  require(!cert.isReordered && cert.hoistedShadowPassCount == 0u &&
              cert.reorderedPassCount == 0u && cert.fusionUnlockedPairCount == 0u,
          "TCB must ignore spoofed counters on identity proposal");
}

void testProducerConsumerAdjacencyUnlock() {
  // Move 3b: Write(A) -> Indep(C) -> Read(A)&Write(B)
  // Expect [Indep(C), Write(A), Consumer] so producer lands right before consumer!
  {
    std::array<ChunkPassDag::DagEvent, 3> evs = {
        makePass(10u, 0u, 1u),
        makePass(30u, 0u, 1u),
        makePass(20u, 0u, 1u, {10u}),
    };
    const auto prop = proposeTbdrPassSchedule(evs, PassScheduleMode::Full, true);
    const auto cert = certifyPassSchedule(evs, prop, IslandSchedulePolicy{});
    require(cert.isReordered && cert.order[0] == 1u && cert.order[1] == 0u && cert.order[2] == 2u,
            "Move 3b must advance Write(A) right before Read(A)");
    require(!cert.groups[2].hasInvertedTail,
            "Move 3b keeps consumer tail free of inverted events");
  }
  // Move 3a fallback: Write(A) -> C(reads? wait: hazard with A via WAW/RAW on D) -> Read(A)&Write(B)
  // Give A and C a shared writable DS=40 (so prod A cannot advance past C), while consumer B only reads A (no hazard with C)!
  {
    std::array<ChunkPassDag::DagEvent, 3> evs = {
        makePass(10u, 40u, 1u, {}, 0u, true, false, true, false),
        makePass(30u, 40u, 1u, {}, 0u, true, false, true, false),
        makePass(20u, 0u, 1u, {10u}),
    };
    const auto prop = proposeTbdrPassSchedule(evs, PassScheduleMode::Full, true);
    const auto cert = certifyPassSchedule(evs, prop, IslandSchedulePolicy{});
    require(cert.isReordered && cert.order[0] == 0u && cert.order[1] == 2u && cert.order[2] == 1u,
            "Move 3a fallback must pull consumer right after Write(A)");
  }
}

}  // namespace

int main() {
  testAdversarialUntrustedSchedulerFuzz();
  testFfxiS00050AlternateColor48To2WithUma();
  testNonMonotonic3StageFusionInvertedTail();
  testNullRtDistinctHandlesNeverCoalesce();
  testCullModeDeadDrawHeadSyncWithChunkPassDag();
  testHasInPassClearBlocksReorderAndCoalesce();
  testUntrustedProposalCountersIgnored();
  testProducerConsumerAdjacencyUnlock();
  std::printf("PASS: tbdr_pass_scheduler_prop_spec (%u checks)\n", checks);
  return 0;
}
