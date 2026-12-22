#include "metal/dxmt9_tbdr_barrier_tracker.hpp"
#include "metal/generated/dxmt9_tbdr_pass_tables.generated.hpp"

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <random>
#include <span>
#include <unordered_map>
#include <vector>

namespace {

using namespace dxmt9::direct_wire;

void require(bool cond, const char* msg) {
  if (!cond) {
    std::fprintf(stderr, "tbdr_barrier_tracker_prop_spec FAILED: %s\n", msg);
    std::abort();
  }
}

void testIndependentPassesElideBarrier() {
  CbHazardTracker t;
  const std::array<std::uint64_t, 1> rtA{100u};
  const std::array<std::uint64_t, 1> rtB{200u};
  const auto p0 = t.planRenderPass(rtA, {}, false, false);
  require(!p0.waitNeeded, "first pass in CB needs no barrier");
  t.recordRenderPass(rtA, {}, false, false);

  // Disjoint RT B with no sampling of RT A must NOT emit any barrier.
  const auto p1 = t.planRenderPass(rtB, {}, false, false);
  require(!p1.waitNeeded, "independent pass on disjoint RT must elide barrier");
  t.recordRenderPass(rtB, {}, false, false);

  // Third pass sampling RT A in Fragment only must wait Fragment->Fragment (NOT Vertex!).
  const std::array<std::uint64_t, 1> rtC{300u};
  const auto p2 = t.planRenderPass(rtC, rtA, false, false);
  require(p2.waitNeeded, "RAW sample of prior RT must require barrier");
  require((p2.producerStages & cb_stage::Fragment) != 0u, "RAW producer must include Fragment");
  require(p2.consumerStages == cb_stage::Fragment,
          "fragment-only RAW must NOT stall Vertex stage (preserve TBDR overlap)");
  t.recordRenderPass(rtC, rtA, false, false);
}

void testDrawTimeVertexTextureGuardAndWar() {
  CbHazardTracker t;
  const std::array<std::uint64_t, 1> rtA{10u};
  const std::array<std::uint64_t, 1> rtB{20u};

  // Pass 0 writes RT A.
  (void)t.planRenderPass(rtA, {}, false, false);
  t.recordRenderPass(rtA, {}, false, false);

  // Pass 1 opens on RT B without knowing it will dynamically VTF-sample RT A.
  const auto p1 = t.planRenderPass(rtB, {}, false, false);
  require(!p1.waitNeeded, "disjoint pass open emits no upfront barrier");

  // Draw inside Pass 1 binds RT A on a Vertex sampler slot!
  const auto vtf = t.planDrawSampledTexture(10u, /*vertexStage=*/true);
  require(vtf.waitNeeded && vtf.consumerStages == cb_stage::Vertex &&
              (vtf.producerStages & cb_stage::Fragment) != 0u,
          "on-demand draw guard must emit Fragment->Vertex barrier for VTF");
  t.recordActivePassSampledTexture(10u, /*vertexStage=*/true);

  // Second draw binding same RT A on Vertex needs no duplicate barrier.
  const auto vtf2 = t.planDrawSampledTexture(10u, /*vertexStage=*/true);
  require(!vtf2.waitNeeded, "already-waited Vertex epoch must not re-emit barrier");
  t.recordRenderPass(rtB, {}, false, false);

  // Pass 2 overwrites RT A (WAR after Pass 1 Vertex read): must wait Vertex->Fragment!
  const auto p2 = t.planRenderPass(rtA, {}, false, false);
  require(p2.waitNeeded && (p2.producerStages & cb_stage::Vertex) != 0u &&
              (p2.consumerStages & cb_stage::Fragment) != 0u,
          "WAR after VTF read must synchronize Vertex->Fragment");
}

void testOverflowFailsSafe() {
  CbHazardTracker t;
  // Fill all kMaxTrackedResources slots plus one eviction (no waits emitted yet).
  for (std::uint64_t id = 1u; id <= CbHazardTracker::kMaxTrackedResources + 1u; ++id) {
    const std::array<std::uint64_t, 1> w{id};
    (void)t.planRenderPass(w, {}, false, false);
    t.recordRenderPass(w, {}, false, false);
  }
  const std::array<std::uint64_t, 1> fresh{99999u};
  const auto p = t.planRenderPass(fresh, {}, false, false);
  require(p.waitNeeded, "evicted write watermark must fail-safe with conservative barrier");
}

void testRandomizedAgainstOracle() {
  std::mt19937_64 rng(0xB4121E2ull);
  constexpr std::uint64_t kNumResources = 8u;

  for (int cb = 0; cb < 200; ++cb) {
    CbHazardTracker t;
    struct RefRes {
      std::uint32_t lastWrite = 0u;
      std::uint32_t lastRead = 0u;
    };
    std::array<RefRes, kNumResources + 1u> ref{};
    std::uint32_t refEpoch = 0u;
    std::uint32_t refWaitV = 0u, refWaitF = 0u, refWaitB = 0u;

    for (int op = 0; op < 24; ++op) {
      const int kind = static_cast<int>(rng() % 3u);
      if (kind == 0) {
        // Render pass: 1 write RT + optional 1 sampled tex (fragment or vertex).
        const std::uint64_t w = 1u + (rng() % kNumResources);
        const bool hasSample = (rng() % 2u) != 0u;
        std::uint64_t s = hasSample ? (1u + (rng() % kNumResources)) : 0u;
        if (s == w) s = 0u;
        const bool vertSample = (rng() % 4u) == 0u;
        const bool unknownSample = (rng() % 8u) == 0u;

        std::array<std::uint64_t, 1> writes{w};
        std::array<std::uint64_t, 1> samples{s};
        const auto sampleSpan = (s != 0u && !unknownSample)
                                    ? std::span<const std::uint64_t>(samples)
                                    : std::span<const std::uint64_t>{};

        const auto plan = t.planRenderPass(writes, sampleSpan, unknownSample, vertSample);
        if (plan.waitNeeded) {
          if (plan.consumerStages & cb_stage::Fragment) refWaitF = refEpoch;
          if (plan.consumerStages & cb_stage::Vertex) refWaitV = refEpoch;
        }
        if (s != 0u) {
          const auto guard = t.planDrawSampledTexture(s, vertSample);
          if (guard.waitNeeded) {
            if (guard.consumerStages & cb_stage::Fragment) refWaitF = refEpoch;
            if (guard.consumerStages & cb_stage::Vertex) refWaitV = refEpoch;
          }
          t.recordActivePassSampledTexture(s, vertSample);
        }

        // Verify zero missed WAW, WAR, or RAW!
        require(ref[w].lastWrite <= refWaitF, "oracle detected missed WAW in render pass");
        require(ref[w].lastRead <= refWaitF, "oracle detected missed WAR in render pass");
        if (s != 0u) {
          const std::uint32_t effWait = vertSample ? refWaitV : refWaitF;
          require(ref[s].lastWrite <= effWait, "oracle detected missed RAW in render pass");
        }

        t.recordRenderPass(writes, sampleSpan, unknownSample, vertSample);
        ++refEpoch;
        ref[w].lastWrite = refEpoch;
        if (s != 0u) ref[s].lastRead = refEpoch;
      } else {
        // Blit copy from r -> w
        const std::uint64_t w = 1u + (rng() % kNumResources);
        std::uint64_t r = (rng() % 2u) ? (1u + (rng() % kNumResources)) : 0u;
        if (r == w) r = 0u;

        const auto plan = t.planBlit(r, w);
        if (plan.waitNeeded) {
          require((plan.consumerStages & cb_stage::Blit) != 0u, "blit plan must wait Blit stage");
          refWaitB = refEpoch;
        }
        require(ref[w].lastWrite <= refWaitB, "oracle detected missed WAW in blit");
        require(ref[w].lastRead <= refWaitB, "oracle detected missed WAR in blit");
        if (r != 0u) {
          require(ref[r].lastWrite <= refWaitB, "oracle detected missed RAW in blit");
        }

        t.recordBlit(r, w);
        ++refEpoch;
        ref[w].lastWrite = refEpoch;
        if (r != 0u) ref[r].lastRead = refEpoch;
      }
    }
  }
}

// Also verify the exact O(1) circular ring placement predicate used in
// TBDR barrier tracker range overlap property test against an exhaustive O(N) oracle.
void testO1CircularRingPlacementOracle() {
  struct Alloc {
    std::size_t offset;
    std::size_t size;
    std::uint64_t seq;
  };
  auto canPlaceO1 = [](const std::deque<Alloc>& allocs, std::size_t cap, std::size_t off,
                       std::size_t sz) noexcept -> bool {
    if (sz > cap || off > cap - sz) return false;
    if (allocs.empty()) return true;
    const std::size_t head = allocs.front().offset;
    const std::size_t backOff = allocs.back().offset;
    const std::size_t tailEnd = backOff + allocs.back().size;
    if (head <= backOff) {
      return off >= tailEnd || (off + sz) <= head;
    }
    return off >= tailEnd && (off + sz) <= head;
  };
  auto canPlaceRef = [](const std::deque<Alloc>& allocs, std::size_t cap, std::size_t off,
                        std::size_t sz) noexcept -> bool {
    if (sz > cap || off > cap - sz) return false;
    for (const auto& a : allocs) {
      if (!(off + sz <= a.offset || off >= a.offset + a.size)) return false;
    }
    return true;
  };

  std::mt19937_64 rng(0xC12C01A2ull);
  constexpr std::size_t kCap = 4096u;
  std::deque<Alloc> allocs;
  std::size_t cursor = 0u;
  std::uint64_t nextSeq = 1u;
  std::uint64_t completedSeq = 0u;

  for (int step = 0; step < 3000; ++step) {
    // Reclaim randomly up to nextSeq.
    if ((rng() % 3u) == 0u && completedSeq < nextSeq) {
      completedSeq += 1u + (rng() % std::min<std::uint64_t>(4u, nextSeq - completedSeq));
      while (!allocs.empty() && allocs.front().seq <= completedSeq) {
        allocs.pop_front();
      }
      if (allocs.empty()) cursor = 0u;
    }

    const std::size_t align = std::size_t{16u} << (rng() % 4u);
    const std::size_t sz = align * (1u + (rng() % 24u));
    const std::size_t alignedCursor = (cursor + align - 1u) & ~(align - 1u);

    // Check equivalence at both cursor and wrap=0!
    require(
        canPlaceO1(allocs, kCap, alignedCursor, sz) == canPlaceRef(allocs, kCap, alignedCursor, sz),
        "O(1) circular ring check disagreed with O(N) oracle at cursor");
    require(canPlaceO1(allocs, kCap, 0u, sz) == canPlaceRef(allocs, kCap, 0u, sz),
            "O(1) circular ring check disagreed with O(N) oracle at offset 0");

    std::size_t chosen = alignedCursor;
    if (!canPlaceO1(allocs, kCap, chosen, sz)) {
      chosen = 0u;
      if (!canPlaceO1(allocs, kCap, chosen, sz)) {
        // Simulated slab rotation.
        allocs.clear();
        cursor = 0u;
        chosen = 0u;
      }
    }
    allocs.push_back(Alloc{chosen, sz, nextSeq});
    cursor = chosen + sz;
    if ((rng() % 2u) == 0u) ++nextSeq;
  }
}

void testUntrackedAssetReadBlitGuardNoRedundantBarriers() {
  CbHazardTracker t;
  // Render pass samples many untracked static asset textures without overflowing.
  const std::uint64_t rt = 10u;
  for (std::uint64_t assetId = 1000u; assetId < 1200u; ++assetId) {
    t.recordActivePassSampledTexture(assetId, false, /*trackResource=*/false);
  }
  t.recordRenderPass(std::span(&rt, 1u), {}, false, false);

  // First blit write to an untracked asset texture must wait for Fragment WAR.
  const auto p1 = t.planBlit(0u, 1050u);
  require(p1.waitNeeded && (p1.producerStages & cb_stage::Fragment) != 0u &&
              p1.consumerStages == cb_stage::Blit,
          "first blit write to untracked texture after render read must emit Fragment->Blit WAR "
          "barrier");
  t.recordBlit(0u, 1050u);

  // Subsequent independent blit write to a distinct untracked texture must NOT
  // re-emit redundant Fragment->Blit barriers when no new render pass ran.
  const auto p2 = t.planBlit(0u, 1051u);
  require(!p2.waitNeeded,
          "second independent untracked blit after WAR wait must elide redundant barrier");
  t.recordBlit(0u, 1051u);

  // Blit write to the SAME texture (1050u) must still emit a Blit->Blit WAW barrier.
  const auto p3 = t.planBlit(0u, 1050u);
  require(p3.waitNeeded && (p3.producerStages & cb_stage::Blit) != 0u &&
              p3.consumerStages == cb_stage::Blit,
          "repeat blit write to same texture must still emit Blit->Blit WAW barrier");
}

void testCrossCbPersistenceAndExternalBlit() {
  CbHazardTracker t;
  const std::array<std::uint64_t, 1> rtA{42u};
  const std::array<std::uint64_t, 1> rtB{99u};

  // CB 1: render pass writes rtA, then CB commits WITHOUT cross-CB MTLEvent drain.
  (void)t.planRenderPass(rtA, {}, false, false);
  t.recordRenderPass(rtA, {}, false, false);
  t.onCommandBufferCommitted();

  // CB 2: sampling rtA must still see the cross-CB Fragment->Fragment RAW hazard!
  const auto p2 = t.planRenderPass(rtB, rtA, false, false);
  require(p2.waitNeeded && (p2.producerStages & cb_stage::Fragment) != 0u &&
              p2.consumerStages == cb_stage::Fragment,
          "cross-CB RAW after onCommandBufferCommitted must preserve Fragment->Fragment barrier");
  t.recordRenderPass(rtB, rtA, false, false);

  // External blit (e.g. Initializer::flushToWait on the same MTL4CommandQueue)
  // writes an untracked texture; next render pass sampling any texture must wait Blit.
  t.recordExternalBlit();
  const auto p3 = t.planRenderPass(rtA, rtB, false, false);
  require(p3.waitNeeded && (p3.producerStages & cb_stage::Blit) != 0u,
          "render pass after recordExternalBlit must wait Blit producer stage");
  t.recordRenderPass(rtA, rtB, false, false);

  // Randomized cross-CB oracle: commit CBs randomly without resetting epochs and
  // verify zero missed RAW/WAR/WAW hazards across CB boundaries.
  std::mt19937_64 rng(0x4CB0A1Eull);
  constexpr std::uint64_t kNumResources = 8u;
  CbHazardTracker rtTracker;
  struct RefRes {
    std::uint64_t lastWrite = 0u;
    std::uint64_t lastRead = 0u;
  };
  std::array<RefRes, kNumResources + 1u> ref{};
  std::uint64_t refEpoch = 0u;
  std::uint64_t refWaitV = 0u, refWaitF = 0u, refWaitB = 0u;

  for (int op = 0; op < 600; ++op) {
    if ((rng() % 5u) == 0u) {
      rtTracker.onCommandBufferCommitted();
    }
    const int kind = static_cast<int>(rng() % 3u);
    if (kind == 0) {
      const std::uint64_t w = 1u + (rng() % kNumResources);
      std::uint64_t s = (rng() % 2u) ? (1u + (rng() % kNumResources)) : 0u;
      if (s == w) s = 0u;
      const bool vertSample = (rng() % 4u) == 0u;
      const std::array<std::uint64_t, 1> writes{w};
      const std::array<std::uint64_t, 1> samples{s};
      const auto sampleSpan =
          s ? std::span<const std::uint64_t>(samples) : std::span<const std::uint64_t>{};
      const auto plan = rtTracker.planRenderPass(writes, sampleSpan, false, vertSample);
      if (plan.waitNeeded) {
        if (plan.consumerStages & cb_stage::Fragment) refWaitF = refEpoch;
        if (plan.consumerStages & cb_stage::Vertex) refWaitV = refEpoch;
      }
      require(ref[w].lastWrite <= refWaitF, "cross-CB oracle detected missed WAW");
      require(ref[w].lastRead <= refWaitF, "cross-CB oracle detected missed WAR");
      if (s != 0u) {
        const std::uint64_t effWait = vertSample ? refWaitV : refWaitF;
        require(ref[s].lastWrite <= effWait, "cross-CB oracle detected missed RAW");
      }
      rtTracker.recordRenderPass(writes, sampleSpan, false, vertSample);
      ++refEpoch;
      ref[w].lastWrite = refEpoch;
      if (s != 0u) ref[s].lastRead = refEpoch;
    } else if (kind == 1) {
      const std::uint64_t w = 1u + (rng() % kNumResources);
      std::uint64_t r = (rng() % 2u) ? (1u + (rng() % kNumResources)) : 0u;
      if (r == w) r = 0u;
      const auto plan = rtTracker.planBlit(r, w);
      if (plan.waitNeeded) refWaitB = refEpoch;
      require(ref[w].lastWrite <= refWaitB, "cross-CB oracle detected missed blit WAW");
      require(ref[w].lastRead <= refWaitB, "cross-CB oracle detected missed blit WAR");
      if (r != 0u)
        require(ref[r].lastWrite <= refWaitB, "cross-CB oracle detected missed blit RAW");
      rtTracker.recordBlit(r, w);
      ++refEpoch;
      ref[w].lastWrite = refEpoch;
      if (r != 0u) ref[r].lastRead = refEpoch;
    } else {
      rtTracker.recordExternalBlit();
      ++refEpoch;
      for (std::uint64_t id = 1u; id <= kNumResources; ++id) {
        ref[id].lastWrite = refEpoch;
      }
    }
  }
}

void testFragmentBarrierDoesNotSuppressBlitRaw() {
  CbHazardTracker t;
  const std::array<std::uint64_t, 1> rtA{10u};
  const std::uint64_t texB = 20u;

  // Pass 0 writes rtA (Fragment stage).
  (void)t.planRenderPass(rtA, {}, false, false);
  t.recordRenderPass(rtA, {}, false, false);
  // Blit uploads texB (Blit stage) and CB commits on single MTL4CommandQueue.
  (void)t.planBlit(0u, texB);
  t.recordBlit(0u, texB);
  t.onCommandBufferCommitted();

  // Pass 1 opens writing rtA without DAG hint for texB -> emits Fragment->Fragment WAW.
  const auto p1 = t.planRenderPass(rtA, {}, false, false);
  require(p1.waitNeeded && p1.producerStages == cb_stage::Fragment &&
              p1.consumerStages == cb_stage::Fragment,
          "pass 1 open should emit Fragment->Fragment WAW barrier only");

  // Draw inside Pass 1 samples texB -> MUST still emit Blit->Fragment RAW barrier!
  const auto drawGuard = t.planDrawSampledTexture(texB, /*vertexStage=*/false);
  require(drawGuard.waitNeeded && (drawGuard.producerStages & cb_stage::Blit) != 0u &&
              drawGuard.consumerStages == cb_stage::Fragment,
          "Fragment->Fragment barrier must NEVER suppress unwaited Blit->Fragment RAW");
}

void testBlitUploadedAssetTextureWarAfterRenderRead() {
  CbHazardTracker t;
  const std::array<std::uint64_t, 1> rtA{10u};
  const std::uint64_t assetTex = 777u;

  // Blit uploads assetTex (puts assetTex into entries_), then Pass 0 samples it
  // with trackResource=false (non-RT asset texture).
  (void)t.planBlit(0u, assetTex);
  t.recordBlit(0u, assetTex);
  (void)t.planRenderPass(rtA, {}, false, false);
  (void)t.planDrawSampledTexture(assetTex, /*vertexStage=*/false);
  t.recordActivePassSampledTexture(assetTex, /*vertexStage=*/false, /*trackResource=*/false);
  t.recordRenderPass(rtA, {}, false, false);
  t.onCommandBufferCommitted();

  // Subsequent blit overwriting assetTex MUST emit Fragment->Blit WAR barrier!
  const auto warPlan = t.planBlit(0u, assetTex);
  require(warPlan.waitNeeded && (warPlan.producerStages & cb_stage::Fragment) != 0u &&
              warPlan.consumerStages == cb_stage::Blit,
          "blit overwrite of previously-blitted asset texture after render read must emit "
          "Fragment->Blit WAR");
}

void testExternalBlitSelfHealsWithoutLatching() {
  CbHazardTracker t;
  const std::array<std::uint64_t, 1> rtA{100u};
  const std::array<std::uint64_t, 1> rtB{200u};
  const std::array<std::uint64_t, 1> rtC{300u};

  // Out-of-band initializer blit writes unknown resource in Blit stage.
  t.recordExternalBlit();

  // First render pass must wait on Blit -> Fragment only (NOT Fragment->Fragment).
  const auto p0 = t.planRenderPass(rtA, {}, false, false);
  require(p0.waitNeeded && p0.producerStages == cb_stage::Blit &&
              p0.consumerStages == cb_stage::Fragment,
          "first pass after external blit must wait Blit->Fragment only");
  t.recordRenderPass(rtA, {}, false, false);
  t.onCommandBufferCommitted();

  // Second independent pass on disjoint RT B must emit ZERO barriers (no sticky latch!).
  const auto p1 = t.planRenderPass(rtB, {}, false, false);
  require(!p1.waitNeeded,
          "independent pass after external blit watermark is satisfied must emit zero barriers");
  t.recordRenderPass(rtB, {}, false, false);

  // Third independent pass on disjoint RT C must also emit ZERO barriers.
  const auto p2 = t.planRenderPass(rtC, {}, false, false);
  require(!p2.waitNeeded, "subsequent independent passes must remain barrier-free");
}

void testEvictionIntoWatermarksSoundAndSelfHealing() {
  CbHazardTracker t;
  // Exceed kMaxTrackedResources by 1 to force an unwaited eviction into the watermark.
  for (std::uint64_t id = 1u; id <= CbHazardTracker::kMaxTrackedResources + 1u; ++id) {
    const std::array<std::uint64_t, 1> w{id};
    (void)t.planRenderPass(w, {}, false, false);
    t.recordRenderPass(w, {}, false, false);
  }
  const std::array<std::uint64_t, 1> fresh1{99991u};
  const auto p1 = t.planRenderPass(fresh1, {}, false, false);
  require(p1.waitNeeded, "first pass after eviction must wait on evicted write watermark");
  t.recordRenderPass(fresh1, {}, false, false);

  // Next disjoint pass must self-heal and emit ZERO barriers.
  const std::array<std::uint64_t, 1> fresh2{99992u};
  const auto p2 = t.planRenderPass(fresh2, {}, false, false);
  require(!p2.waitNeeded, "disjoint pass after eviction watermark is satisfied must self-heal");

  // Randomized stress over 256 resources (> kMaxTrackedResources=128) against exact oracle.
  std::mt19937_64 rng(0xE11C710Full);
  constexpr std::uint64_t kManyResources = 256u;
  CbHazardTracker stress;
  struct Ref {
    std::array<std::uint64_t, 3> wEpoch{};
    std::array<std::uint64_t, 3> rEpoch{};
  };
  std::vector<Ref> ref(kManyResources + 1u);
  std::uint64_t epoch = 0u;
  std::array<std::array<std::uint64_t, 3>, 3> hwWaited{};
  auto advanceHw = [&](const CbBarrierPlan& plan) {
    if (!plan.waitNeeded) return;
    for (int c = 0; c < 3; ++c) {
      if ((plan.consumerStages & (1u << c)) == 0u) continue;
      for (int p = 0; p < 3; ++p) {
        if ((plan.producerStages & (1u << p)) == 0u) continue;
        if (epoch > hwWaited[c][p]) hwWaited[c][p] = epoch;
      }
    }
  };
  auto checkWaited = [&](int consIdx, const std::array<std::uint64_t, 3>& evEpochs,
                         const char* msg) {
    for (int p = 0; p < 3; ++p) {
      if (evEpochs[p] == 0u) continue;
      require(evEpochs[p] <= hwWaited[consIdx][p], msg);
    }
  };

  for (int step = 0; step < 1500; ++step) {
    if (step % 37 == 0) {
      stress.onCommandBufferCommitted();
    }
    const int kind = static_cast<int>(rng() % 20u);
    if (kind == 0) {
      stress.recordExternalBlit();
      ++epoch;
      for (std::uint64_t id = 1u; id <= kManyResources; ++id) {
        ref[id].wEpoch[0] = epoch;
      }
    } else if (kind < 14) {
      const std::uint64_t w = 1u + (rng() % kManyResources);
      std::uint64_t s = (rng() % 2u) ? (1u + (rng() % kManyResources)) : 0u;
      if (s == w) s = 0u;
      const bool vtf = (rng() % 5u) == 0u;
      const bool unk = (rng() % 11u) == 0u;
      const std::array<std::uint64_t, 1> writes{w};
      const std::array<std::uint64_t, 1> samples{s};
      const auto sampSpan = (s != 0u && !unk) ? std::span<const std::uint64_t>(samples)
                                              : std::span<const std::uint64_t>{};
      advanceHw(stress.planRenderPass(writes, sampSpan, unk, vtf));
      if (s != 0u) {
        advanceHw(stress.planDrawSampledTexture(s, vtf));
        stress.recordActivePassSampledTexture(s, vtf, true);
      }
      checkWaited(2, ref[w].wEpoch, "eviction stress missed render WAW");
      checkWaited(2, ref[w].rEpoch, "eviction stress missed render WAR");
      if (s != 0u) {
        checkWaited(vtf ? 1 : 2, ref[s].wEpoch, "eviction stress missed render RAW");
      }
      stress.recordRenderPass(writes, sampSpan, unk, vtf);
      ++epoch;
      ref[w].wEpoch[2] = epoch;
      if (s != 0u) {
        ref[s].rEpoch[vtf ? 1 : 2] = epoch;
      }
    } else {
      const std::uint64_t w = 1u + (rng() % kManyResources);
      std::uint64_t r = (rng() % 2u) ? (1u + (rng() % kManyResources)) : 0u;
      if (r == w) r = 0u;
      advanceHw(stress.planBlit(r, w));
      checkWaited(0, ref[w].wEpoch, "eviction stress missed blit WAW");
      checkWaited(0, ref[w].rEpoch, "eviction stress missed blit WAR");
      if (r != 0u) {
        checkWaited(0, ref[r].wEpoch, "eviction stress missed blit RAW");
      }
      stress.recordBlit(r, w);
      ++epoch;
      ref[w].wEpoch[0] = epoch;
      if (r != 0u) {
        ref[r].rEpoch[0] = epoch;
      }
    }
  }
}

void testFencePoolVisibilityAndDistinctConsumers() {
  CbHazardTracker t;
  t.setFencePoolEnabled(true);
  const std::array<std::uint64_t, 1> rtA{501u};
  const std::array<std::uint64_t, 1> rtB{502u};
  const std::array<std::uint64_t, 1> rtC{503u};

  // Pass 0 writes rtA -> allocates fence slot 1 (epoch 1 & 31).
  const auto p0 = t.planRenderPass(rtA, {}, false, false);
  require(!p0.hasAnySync(), "first pass needs no sync");
  const auto u0 = t.recordRenderPass(rtA, {}, false, false);
  require(u0.updateNeeded && u0.fenceSlot == 1u, "pass 0 should emit fence slot 1");

  // Pass 1 (distinct consumer #1) reads rtA (RAW) -> must wait fence 1.
  const auto p1 = t.planRenderPass(rtB, rtA, false, false);
  require(!p1.waitNeeded && p1.fenceWaitCount == 1u && p1.fenceWaits[0].fenceSlot == u0.fenceSlot,
          "RAW consumer #1 must wait fence 1");
  // Intra-encoder draw-time re-check of rtA in Pass 1 must deduplicate fence 1.
  const auto dup = t.planDrawSampledTexture(501u, false);
  require(!dup.hasAnySync(), "intra-encoder duplicate RAW must dedup fence wait");
  const auto u1 = t.recordRenderPass(rtB, rtA, false, false);
  require(u1.updateNeeded && u1.fenceSlot == 2u, "pass 1 should emit fence slot 2");

  // Pass 2 (distinct consumer #2) ALSO reads rtA (RAW) -> MUST still wait fence 1!
  // MTLFence waitForFence only orders the current encoder, never future independent encoders.
  const auto p2 = t.planRenderPass(rtC, rtA, false, false);
  require(!p2.waitNeeded && p2.fenceWaitCount == 1u && p2.fenceWaits[0].fenceSlot == u0.fenceSlot,
          "distinct consumer #2 must NOT skip fence 1 wait");
  const auto u2 = t.recordRenderPass(rtC, rtA, false, false);
  require(u2.updateNeeded && u2.fenceSlot == 3u, "pass 2 should emit fence slot 3");

  // Verify queue-barrier visibility split (fence pool disabled):
  // RAW sets needsDeviceVisibility=true, pure WAR sets needsDeviceVisibility=false.
  CbHazardTracker tb;
  tb.setFencePoolEnabled(false);
  (void)tb.planRenderPass(rtA, {}, false, false);
  (void)tb.recordRenderPass(rtA, {}, false, false);
  const auto rawBarrier = tb.planRenderPass(rtB, rtA, false, false);
  require(rawBarrier.waitNeeded && rawBarrier.needsDeviceVisibility,
          "RAW queue barrier must request MTL4VisibilityOptionDevice");
  const std::array<std::uint64_t, 1> texRo{777u};
  (void)tb.recordRenderPass(rtB, texRo, false, false);
  const auto warBarrier = tb.planRenderPass(texRo, {}, false, false);
  require(warBarrier.waitNeeded && !warBarrier.needsDeviceVisibility,
          "pure WAR queue barrier must use execution-only MTL4VisibilityOptionNone");
}

void testCoalescedComputeAndExternalPresentNoFence() {
  CbHazardTracker t;
  t.setFencePoolEnabled(true);
  const std::array<std::uint64_t, 1> rtA{801u};
  const std::array<std::uint64_t, 1> rtB{802u};

  // Coalesced compute encoder performs 2 disjoint blits and emits ONE fence update at finish.
  const auto b0 = t.planBlit(0u, 801u, /*writeEverReadByGpu=*/false);
  require(!b0.hasAnySync(), "first blit to fresh resource needs no sync");
  t.recordActiveComputeBlit(0u, 801u);
  const auto b1 = t.planBlit(0u, 802u, /*writeEverReadByGpu=*/false);
  require(!b1.hasAnySync(), "second disjoint coalesced blit needs no sync");
  t.recordActiveComputeBlit(0u, 802u);
  const auto uc = t.finishComputeEncoder();
  require(uc.updateNeeded && uc.fenceSlot == 1u,
          "coalesced compute encoder must emit single fence slot 1");

  // External Present reads rtA without emitting a fence (emitFence = false).
  const auto pp = t.planBlit(801u, 0u, /*writeEverReadByGpu=*/true);
  require(!pp.waitNeeded && pp.fenceWaitCount == 1u && pp.fenceWaits[0].fenceSlot == uc.fenceSlot,
          "Present reading compute-written rtA must wait fence 1");
  (void)t.recordBlit(801u, 0u, /*emitFence=*/false);

  // Subsequent render pass overwriting rtA (WAR against Present) must fall back to
  // queue barrier (NOT wait on an unsignaled Present fence!).
  const auto pAfter = t.planRenderPass(rtA, {}, false, false);
  require(pAfter.waitNeeded, "WAR after emitFence=false Present must use barrier fallback");
  for (std::uint8_t i = 0u; i < pAfter.fenceWaitCount; ++i) {
    require(pAfter.fenceWaits[i].fenceSlot == uc.fenceSlot,
            "must never wait on unsignaled Present fence slot");
  }

  // Fresh texture upload (writeEverReadByGpu = false) must NOT trigger untracked-read barrier!
  const auto pUnk = t.planRenderPass(rtB, {}, /*readsAllTextures=*/true, false);
  (void)pUnk;
  (void)t.recordRenderPass(rtB, {}, /*readsAllTextures=*/true, false);
  const auto freshUpload = t.planBlit(0u, 9999u, /*writeEverReadByGpu=*/false);
  require(!freshUpload.hasAnySync(),
          "never-read fresh upload target must skip untracked-read watermark barrier");
}

void testDisjointSubresourceMipSliceBarrierElision() {
  CbHazardTracker t;
  t.setFencePoolEnabled(true);
  const std::array<std::uint64_t, 1> cubeTex{9001u};

  // Cubemap 6-face sequential rendering: disjoint slices 0..5 must emit ZERO WAW barriers.
  for (std::uint32_t face = 0u; face < 6u; ++face) {
    const std::array<std::uint64_t, 1> mask{CbHazardTracker::subresourceMask(0u, face)};
    const auto plan = t.planRenderPass(cubeTex, {}, false, false, mask);
    require(!plan.hasAnySync(), "disjoint cubemap face write must not emit false WAW barrier");
    (void)t.recordRenderPass(cubeTex, {}, false, false, true, mask);
  }

  // Sampling the whole cubemap in a subsequent pass must synchronize against ALL 6 faces
  // via a queue-stage barrier (writeMultiDisjoint disables unsafe single-fence wait).
  const std::array<std::uint64_t, 1> dstRt{9002u};
  const auto samplePlan = t.planRenderPass(dstRt, cubeTex, false, false);
  require(samplePlan.waitNeeded && samplePlan.needsDeviceVisibility &&
              (samplePlan.producerStages & cb_stage::Fragment) != 0u &&
              samplePlan.fenceWaitCount == 0u,
          "whole-texture sample after parallel disjoint face writes must emit queue barrier");
  (void)t.recordRenderPass(dstRt, cubeTex, false, false);

  // Overlapping write to the SAME subresource (mip 0, face 0) must emit a WAW barrier.
  const std::array<std::uint64_t, 1> face0Mask{CbHazardTracker::subresourceMask(0u, 0u)};
  (void)t.planRenderPass(cubeTex, {}, false, false, face0Mask);
  (void)t.recordRenderPass(cubeTex, {}, false, false, true, face0Mask);
  const auto overlapPlan = t.planRenderPass(cubeTex, {}, false, false, face0Mask);
  require(overlapPlan.hasAnySync(), "overlapping subresource WAW must synchronize");

  // Multi-mip blit uploads to the same texture (mip 0, 1, 2, 3) must NOT emit WAW barriers.
  CbHazardTracker tb;
  tb.setFencePoolEnabled(true);
  for (std::uint32_t mip = 0u; mip < 4u; ++mip) {
    const std::uint64_t mipMask = CbHazardTracker::subresourceMask(mip, 0u);
    const auto bPlan = tb.planBlit(0u, 9100u, /*writeEverReadByGpu=*/false,
                                   CbHazardTracker::kAllSubresourcesMask, mipMask);
    require(!bPlan.hasAnySync(), "disjoint mip blit upload must skip WAW barrier");
    tb.recordActiveComputeBlit(0u, 9100u, CbHazardTracker::kAllSubresourcesMask, mipMask);
  }
  const auto upd = tb.finishComputeEncoder();
  require(upd.updateNeeded, "coalesced multi-mip upload must emit single compute fence update");
  const std::array<std::uint64_t, 1> sampledUpload{9100u};
  const auto usePlan = tb.planRenderPass(dstRt, sampledUpload, false, false);
  require(usePlan.waitNeeded && (usePlan.producerStages & cb_stage::Blit) != 0u,
          "render pass sampling multi-mip uploaded texture must wait Blit->Fragment");
}

void testPresentBlitFallbackAndNilDrawableWatermarkPreservation() {
  // Regression for A7-P1-M1:
  // 1) Peeking both Blit and RenderPass plans (`advanceWatermarks=false`) when
  //    Blit already waited past backbuffer B's epoch but Fragment did NOT must
  //    still produce a Fragment->Fragment RAW barrier on PresentBlit4->Present4
  //    fallback, without advancing Blit watermarks.
  // 2) Skipping present on a nil drawable without calling commitBarrierPlan must
  //    leave all watermarks intact so a subsequent real Blit still waits.
  CbHazardTracker t;
  const std::array<std::uint64_t, 1> backbuf{7001u};
  const std::array<std::uint64_t, 1> auxRt{7002u};

  // Epoch 1: render pass writes backbuf (Fragment).
  (void)t.planRenderPass(backbuf, {}, false, false);
  (void)t.recordRenderPass(backbuf, {}, false, false);

  // Epoch 2: an earlier blit reads backbuf -> advances Blit's waitedDeviceVis_[Blit][Fragment],
  // while Fragment has NOT waited past epoch 1.
  const auto earlyBlit = t.planBlit(7001u, 0u);
  require(earlyBlit.waitNeeded && earlyBlit.needsDeviceVisibility,
          "early blit reading backbuf must synchronize Fragment->Blit");
  (void)t.recordBlit(7001u, 0u);

  // Peek both plans for Present on backbuf: Blit needs nothing, RenderPass NEEDS Fragment->Fragment!
  const auto peekBlit =
      t.planBlit(7001u, 0u, true, CbHazardTracker::kAllSubresourcesMask,
                 CbHazardTracker::kAllSubresourcesMask, /*advanceWatermarks=*/false);
  const auto peekRender =
      t.planRenderPass({}, backbuf, false, false, {}, /*advanceWatermarks=*/false);
  require(!peekBlit.waitNeeded, "Blit stage already waited past epoch 1");
  require(peekRender.waitNeeded && peekRender.needsDeviceVisibility &&
              (peekRender.producerStages & cb_stage::Fragment) != 0u,
          "Present4 fallback MUST still require Fragment->Fragment RAW barrier");

  // Commit only RenderPass fallback (not Blit), then render auxRt in epoch 4.
  t.commitBarrierPlan(peekRender);
  (void)t.recordRenderPass({}, backbuf, false, false);
  (void)t.planRenderPass(auxRt, {}, false, false);
  (void)t.recordRenderPass(auxRt, {}, false, false);

  // Peek Blit for a nil-drawable skipped present on auxRt (do NOT commit!).
  const auto skippedBlitPeek =
      t.planBlit(7002u, 0u, true, CbHazardTracker::kAllSubresourcesMask,
                 CbHazardTracker::kAllSubresourcesMask, /*advanceWatermarks=*/false);
  require(skippedBlitPeek.waitNeeded && skippedBlitPeek.needsDeviceVisibility,
          "unwaited auxRt peek must require Fragment->Blit");

  // Because the nil-drawable present never encoded or committed, a subsequent real
  // blit reading auxRt MUST STILL get its Fragment->Blit barrier!
  const auto realBlitAfterSkip = t.planBlit(7002u, 0u);
  require(realBlitAfterSkip.waitNeeded && realBlitAfterSkip.needsDeviceVisibility &&
              (realBlitAfterSkip.producerStages & cb_stage::Fragment) != 0u,
          "skipped nil-drawable present must not corrupt Blit watermarks");
}

void testHasUnwaitedTrackedWriteQuery() {
  CbHazardTracker t;
  require(!t.hasUnwaitedTrackedWrite(0u), "null handle must report no unwaited write");
  require(!t.hasUnwaitedTrackedWrite(9999u), "untracked texture must report no unwaited write");

  t.recordActiveComputeBlit(0u, 9999u);
  (void)t.finishComputeEncoder();
  require(t.hasUnwaitedTrackedWrite(9999u),
          "fresh compute upload blit must report unwaited tracked write");

  // With fence pool disabled, a Fragment-only wait leaves Vertex/Blit unwaited.
  const std::array<std::uint64_t, 1> sampled{9999u};
  const auto fragPlan = t.planRenderPass({}, sampled, false, false);
  require(fragPlan.waitNeeded && (fragPlan.producerStages & cb_stage::Blit) != 0u,
          "Fragment consumer must wait Blit->Fragment after upload");
  require(t.hasUnwaitedTrackedWrite(9999u),
          "single consumer stage wait must keep write unwaited for other stages");

  // Once the GPU retires the CB containing the upload, the tracked write clears.
  t.onCommandBufferCommitted(/*submittedMetal4Seq=*/1u, /*completedMetal4Seq=*/0u);
  require(t.hasUnwaitedTrackedWrite(9999u),
          "in-flight CB must keep tracked write unwaited until GPU completion");
  t.onCommandBufferCommitted(/*submittedMetal4Seq=*/2u, /*completedMetal4Seq=*/1u);
  require(!t.hasUnwaitedTrackedWrite(9999u),
          "GPU-retired upload blit must no longer report unwaited tracked write");
}

void testFragmentlessAndLazyBindKernelPartition() {
  namespace gen = dxmt9::direct_wire::generated;
  // Fragmentless elides fragment slots 0..15 while preserving vertex slots 16..19.
  const std::uint32_t rawAll = 0x000fffffu;
  const std::uint32_t fragless = gen::tbdrActiveDrawSampledMask(rawAll, 0u, true);
  require((fragless & gen::kTbdrFragSlotsMask) == 0u,
          "fragmentless draw must clear all fragment slots");
  require((fragless & gen::kTbdrVertSlotsMask) == gen::kTbdrVertSlotsMask,
          "fragmentless draw must preserve vertex slots 16..19");
  require(!gen::tbdrShouldBindFragmentStage(true) && gen::tbdrShouldBindFragmentStage(false),
          "tbdrShouldBindFragmentStage polarity mismatch");

  // Vertex texture in slot 16 survives fragmentless + fused fragment slots.
  require(gen::tbdrActiveDrawSampledMask(0x00010003u, 0x00000001u, true) == 0x00010000u,
          "slot 16 must survive fragmentless and fused fragment slot 0");
  // Fused slot suppresses that slot in color draws too.
  require(gen::tbdrActiveDrawSampledMask(0x00010003u, 0x00000001u, false) == 0x00010002u,
          "color draw must exclude fused slot 0");

  std::mt19937 rng(0x51a9c3u);
  for (int iter = 0; iter < 1000; ++iter) {
    const std::uint32_t eff = rng() & 0x00ffffffu;
    const std::uint32_t def = rng() & 0x00ffffffu;
    const std::uint32_t pendSamp = rng() & 0x00ffffffu;
    const std::uint32_t sampled = rng() & 0x00ffffffu;
    const std::uint32_t writable = rng() & 0x00ffffffu;
    const std::uint32_t writeCount = rng() % 3u;

    const std::uint32_t actS = gen::tbdrActiveSampBindMask(pendSamp, sampled);
    const std::uint32_t defS = gen::tbdrDeferredSampBindMask(pendSamp, sampled);
    require((actS & defS) == 0u, "sampler active/deferred must be disjoint");
    require((actS | defS) == (pendSamp & gen::kTbdrAllTexSlotsMask),
            "sampler active|deferred must equal masked pending");

    const std::uint32_t actT =
        gen::tbdrActiveTexBindMask(eff, def, sampled, writable, writeCount);
    const std::uint32_t defT =
        gen::tbdrDeferredTexBindMask(eff, def, sampled, writable, writeCount);
    require((actT & defT) == 0u, "texture active/deferred must be disjoint");
    require((actT | defT) == ((eff | def) & gen::kTbdrAllTexSlotsMask),
            "texture active|deferred must equal masked pending");
    if (writeCount != 0u) {
      const std::uint32_t mustCheck = (eff & writable) & gen::kTbdrAllTexSlotsMask;
      require((actT & mustCheck) == mustCheck,
              "dirty writable slot must be checked immediately when activeWriteCount != 0");
    }
  }
  // Unsampled dirty writable slot during active write pass must NOT be deferred.
  const std::uint32_t slot2 = 1u << 2u;
  require(gen::tbdrActiveTexBindMask(slot2, 0u, 0u, slot2, 1u) == slot2 &&
              gen::tbdrDeferredTexBindMask(slot2, 0u, 0u, slot2, 1u) == 0u,
          "unsampled dirty writable slot must stay in active bind mask");
  // Deferred unused sampler wakes up when a subsequent draw samples it.
  const std::uint32_t deferredSamp = gen::tbdrDeferredSampBindMask(slot2, 0u);
  require(deferredSamp == slot2 && gen::tbdrActiveSampBindMask(deferredSamp, slot2) == slot2 &&
              gen::tbdrDeferredSampBindMask(deferredSamp, slot2) == 0u,
          "deferred sampler must wake up on subsequent sampling draw");
}

}  // namespace

int main() {
  testIndependentPassesElideBarrier();
  testDrawTimeVertexTextureGuardAndWar();
  testOverflowFailsSafe();
  testRandomizedAgainstOracle();
  testO1CircularRingPlacementOracle();
  testUntrackedAssetReadBlitGuardNoRedundantBarriers();
  testCrossCbPersistenceAndExternalBlit();
  testFragmentBarrierDoesNotSuppressBlitRaw();
  testBlitUploadedAssetTextureWarAfterRenderRead();
  testExternalBlitSelfHealsWithoutLatching();
  testEvictionIntoWatermarksSoundAndSelfHealing();
  testFencePoolVisibilityAndDistinctConsumers();
  testCoalescedComputeAndExternalPresentNoFence();
  testDisjointSubresourceMipSliceBarrierElision();
  testPresentBlitFallbackAndNilDrawableWatermarkPreservation();
  testHasUnwaitedTrackedWriteQuery();
  testFragmentlessAndLazyBindKernelPartition();
  std::printf("tbdr_barrier_tracker_prop_spec: ALL PASS\n");
  return 0;
}
