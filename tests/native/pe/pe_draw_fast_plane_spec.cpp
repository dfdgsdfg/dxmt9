// @formal-binding: domain=pe lean=Dxmt9Semantics.PeRecorderSemantics tla=formal/tla/pe/PeDrawFastPlaneAndUmaCache.tla
//
// F-REC-1.9 unit & differential specification for
// `UmaConstRingAllocator::tryAllocateFastCachedNv`, monotonic
// `refreshCachedCompleted`, rollback, and `PeNvDrawFastOutcome`.

#include "pe/abi/d3d9_pe_nv_plane.hpp"
#include "wire/d3d9_uma_const_ring.hpp"

#include <cstdint>
#include <cstdio>
#include <cstdlib>

namespace {

using dxmt9::d3d9::kUmaConstRingAlign;
using dxmt9::d3d9::UmaConstRingAllocator;
using dxmt9::d3d9::pe::PeNvDrawFastCommitIntent;
using dxmt9::d3d9::pe::PeNvDrawFastFallback;
using dxmt9::d3d9::pe::PeNvDrawFastOutcome;

void check(bool cond, const char* msg) {
  if (!cond) {
    std::fprintf(stderr, "FAIL: %s\n", msg);
    std::abort();
  }
}

void testFastCachedNvParityAndRollback() {
  constexpr std::uint32_t kCap = 1024u;
  constexpr std::uint32_t kSpan = kUmaConstRingAlign;  // 256B

  UmaConstRingAllocator fast{.capacity = kCap};
  UmaConstRingAllocator ref{.capacity = kCap};

  std::uint64_t gpuCompleted = 0u;
  std::uint32_t atomicRefreshes = 0u;

  for (int i = 0; i < 40; ++i) {
    const std::uint64_t saved = fast.writeCursor;
    auto fastRes = fast.tryAllocateFastCachedNv(kSpan);
    if (!fastRes.ok) {
      check(fast.writeCursor == saved, "failed fast alloc must not advance writeCursor");
      ++atomicRefreshes;
      fast.refreshCachedCompleted(gpuCompleted);
      fastRes = fast.tryAllocateFastCachedNv(kSpan);
    }

    const auto refRes = ref.tryAllocateCached(kSpan, [&]() noexcept { return gpuCompleted; });
    check(fastRes.ok == refRes.ok, "fast vs ref ok parity");
    if (fastRes.ok) {
      check(fastRes.cursor == refRes.cursor, "cursor parity");
      check(fastRes.physOffset == refRes.physOffset, "physOffset parity");
      check(fastRes.cursor + kSpan <= gpuCompleted + kCap, "never exceeds gpu waterline");
    }

    // Simulate rollback on every 5th draw and assert cursor returns cleanly.
    if (fastRes.ok && (i % 5) == 0) {
      fast.writeCursor = saved;
      ref.writeCursor = saved;
    }

    // Periodically advance GPU completion.
    if ((i % 3) == 2) {
      gpuCompleted += kSpan;
    }
  }
  check(atomicRefreshes > 0u, "exercised cached miss refresh path");
}

void testRefreshCachedCompletedIsMonotonic() {
  UmaConstRingAllocator alloc{.writeCursor = 512u, .cachedCompleted = 256u, .capacity = 1024u};
  alloc.refreshCachedCompleted(128u);
  check(alloc.cachedCompleted == 256u, "stale gpuCompleted must not regress cachedCompleted");
  alloc.refreshCachedCompleted(512u);
  check(alloc.cachedCompleted == 512u, "newer gpuCompleted advances cachedCompleted");
}

void testDrawFastOutcomePodContract() {
  const auto local = PeNvDrawFastOutcome::committedLocal();
  check(local.isCommittedLocal(), "committedLocal verdict");

  const auto commit = PeNvDrawFastOutcome::needsCommit(PeNvDrawFastCommitIntent{
      .publishedUmaCursor = 512u,
      .requiresUmaProducerPublish = true,
  });
  check(commit.isNeedsCommit() && commit.commit.publishedUmaCursor == 512u &&
            commit.commit.requiresUmaProducerPublish,
        "needsCommit intent preserved");

  const auto fallback =
      PeNvDrawFastOutcome::needsFallback(PeNvDrawFastFallback::UmaCursorRefreshNeeded);
  check(fallback.isNeedsFallback() &&
            fallback.fallback == PeNvDrawFastFallback::UmaCursorRefreshNeeded,
        "needsFallback reason preserved");
}

}  // namespace

int main() {
  testFastCachedNvParityAndRollback();
  testRefreshCachedCompletedIsMonotonic();
  testDrawFastOutcomePodContract();
  std::puts("dxmt9-pe-draw-fast-plane-spec: PASS");
  return 0;
}
