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
      const unsigned kindRoll = rng() % 12u;
      if (kindRoll == 0u) {
        ChunkPassDag::DagEvent b{};
        b.kind = ChunkPassDag::EventKind::Barrier;
        evs.push_back(b);
      } else if (kindRoll <= 2u) {
        const std::uint64_t shDs = 50u + (rng() % 3u);
        std::uint64_t samp = (rng() % 3u == 0u) ? (10u + (rng() % 3u)) : 0u;
        if (samp) {
          evs.push_back(makePass(0u, shDs, 0u, {samp}, 2u, true, false, true, false, 0u, 0u));
        } else {
          evs.push_back(makePass(0u, shDs, 0u, {}, 2u, true, false, true, false, 0u, 0u));
        }
      } else {
        const std::uint64_t rt = 10u + (rng() % 3u);
        const std::uint64_t ds = (rng() % 2u == 0u) ? (20u + (rng() % 2u)) : 0u;
        const bool wrD = ds && (rng() % 2u == 0u);
        const bool wrS = ds && (rng() % 3u == 0u);
        const std::uint8_t clr = (rng() % 5u == 0u) ? 1u : 0u;
        const std::uint8_t cDisc = (rng() % 3u == 0u) ? 1u : 0u;
        const std::uint8_t dDisc = (ds && (rng() % 3u == 0u)) ? 2u : 0u;
        const bool srgb = (rng() % 4u == 0u);
        if (rng() % 2u == 0u) {
          evs.push_back(makePass(rt, ds, static_cast<std::uint8_t>(1u + (rng() % 3u)),
                                 {10u + (rng() % 3u)}, clr, ds != 0u, wrS, wrD, wrS, cDisc, dDisc,
                                 srgb));
        } else {
          evs.push_back(makePass(rt, ds, static_cast<std::uint8_t>(1u + (rng() % 3u)), {}, clr,
                                 ds != 0u, wrS, wrD, wrS, cDisc, dDisc, srgb));
        }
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
          require(cert.order[p - 1u] < cert.order[p], "group must keep origOrderIncreasing");
          require(ev.pendingClearAspects == 0u, "group must not coalesce across clear");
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
      return FakeMetalBackendOps::flushDirtyBindingsAndDraw(s, type, dr, hs, snaps, up);
    }
  };

  SerialReferenceOracle ref;
  ref.run(b.chunk);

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
  require(ops.prims.size() == 48u, "all 48 draws must execute");
  require(enc.state().renderTargets[0] == core::Handle{12u} && !enc.state().depthStencil,
          "post-chunk logical state must match last original pass (rtB, null DS)");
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
  testProducerConsumerAdjacencyUnlock();
  std::printf("PASS: tbdr_pass_scheduler_prop_spec (%u checks)\n", checks);
  return 0;
}
