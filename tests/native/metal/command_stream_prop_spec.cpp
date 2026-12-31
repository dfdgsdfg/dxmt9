// CommandStreamRefinement. The serial oracle never skips a shader read,
// reuses a live backing, or carries parameters from the preceding draw.
#include "metal/abi/dxmt9_deferred_cb_policy.hpp"
#include "metal/abi/dxmt9_direct_wire_predicates.hpp"
#include "pe/resources/d3d9_pe_buffer_hazard.hpp"
#include "pe/recorder/d3d9_pe_command_prefix.hpp"
#include "pe/state/d3d9_pe_const_shadow.hpp"
#include "pe/recorder/d3d9_pe_query_stall.hpp"
#include "pe/abi/d3d9_pe_shader_const_meta.hpp"
#include "perf/dxmt9_perf_counters.hpp"
#include "resources/policy/dxmt9_buffer_rename_ring.hpp"
#include "wire/d3d9_uma_const_ring.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <random>
#include <source_location>

namespace {
using namespace dxmt9;
using namespace dxmt9::d3d9;
using namespace dxmt9::d3d9::pe;

void check(bool value, std::source_location where = std::source_location::current()) {
  if (value) return;
  std::fprintf(stderr, "command stream property failed at %s:%u\n", where.file_name(),
               where.line());
  std::abort();
}

void testPrefix() {
  PeOcclusionHintBudget budget;
  check(!budget.groupPending());
  check(budget.onQualifiedEnd(true, 19u));
  check(budget.groupPending() && budget.readyForDraw());
  budget.onOcclusionBoundary(true);
  check(budget.groupPending() && !budget.readyForDraw());
  budget.onWriterClosed(true);
  check(!budget.groupPending());
  for (unsigned facts = 0; facts < 32u; ++facts) {
    for (unsigned n : {0u, 511u, 512u, 513u, 2047u}) {
      for (unsigned inFlight : {0u, 1u, 2u}) {
        for (unsigned cpuStreak : {0u, 1u, 2u, 3u}) {
          const auto cut =
              shouldPublishCommandPrefix(facts & 1u, n, facts & 2u, facts & 4u, facts & 8u, 8u,
                                         facts & 16u ? 7u : 8u, 4u + inFlight, 4u, cpuStreak);
          check(cut == (facts == 5u && n == 512u && inFlight == 0u &&
                        cpuStreak < kPrefixCpuBoundSuppressStreak));
        }
      }
    }
  }
  // Underflow-safe (completed ahead of submitted).
  check(shouldPublishCommandPrefix(true, 512u, false, true, false, 8u, 8u, 3u, 5u, 0u));
  check(!shouldPublishCommandPrefix(true, 512u, false, true, false, 8u, 8u, 3u, 5u, 2u));

  // PeCommandPrefixCadence: frame-0 stays 0, 2 idle presents suppress, busy resets.
  PeCommandPrefixCadence cadence;
  cadence.snapshotBeforePresentPublish(0u);
  cadence.onPresentPublished(0u);
  check(cadence.consecutiveGpuIdlePresents == 0u && !cadence.isCpuBoundSuppressed());
  cadence.snapshotBeforePresentPublish(1u);
  cadence.onPresentPublished(1u);
  check(cadence.consecutiveGpuIdlePresents == 1u && !cadence.isCpuBoundSuppressed());
  cadence.snapshotBeforePresentPublish(2u);
  cadence.onPresentPublished(2u);
  check(cadence.consecutiveGpuIdlePresents == 2u && cadence.isCpuBoundSuppressed());
  cadence.snapshotBeforePresentPublish(3u);
  cadence.onPresentPublished(3u);
  check(cadence.consecutiveGpuIdlePresents == 2u && cadence.isCpuBoundSuppressed());
  cadence.snapshotBeforePresentPublish(3u);
  cadence.onPresentPublished(4u);
  check(cadence.consecutiveGpuIdlePresents == 0u && !cadence.isCpuBoundSuppressed());
  cadence.snapshotBeforePresentPublish(5u);
  cadence.clearPendingSample();
  cadence.onPresentPublished(5u);
  check(cadence.consecutiveGpuIdlePresents == 0u && !cadence.isCpuBoundSuppressed());
  cadence.snapshotBeforePresentPublish(6u);
  cadence.onPresentPublished(6u);
  cadence.reset();
  check(cadence.consecutiveGpuIdlePresents == 0u && !cadence.pendingSampleValid);

  // Sync barrier suppresses only the barrier frame, then clears so clean
  // Presents advance back to CPU-bound suppression.
  cadence.snapshotBeforePresentPublish(0u);
  cadence.onPresentPublished(0u);
  cadence.snapshotBeforePresentPublish(1u);
  cadence.onPresentPublished(1u);
  cadence.noteSyncBarrier();
  cadence.snapshotBeforePresentPublish(2u);
  check(!cadence.pendingSampleValid);
  cadence.onPresentPublished(2u);
  check(!cadence.frameHadSyncBarrier && cadence.consecutiveGpuIdlePresents == 1u);
  cadence.snapshotBeforePresentPublish(3u);
  cadence.onPresentPublished(3u);
  check(cadence.consecutiveGpuIdlePresents == 2u && cadence.isCpuBoundSuppressed());
}

void testDeferredCbPolicy() {
  check(direct_wire::deferredCbWaitTimeoutMs(false, false) == 3u);
  check(direct_wire::deferredCbWaitTimeoutMs(false, true) == 3u);
  check(direct_wire::deferredCbWaitTimeoutMs(true, false) == 16u);
  check(direct_wire::deferredCbWaitTimeoutMs(true, true) == 48u);

  check(direct_wire::classifyDeferredCbPostChunkAction(true, 64u, 256u, true, true) ==
        direct_wire::DeferredCbPostChunkAction::FlushQueryCap);
  check(direct_wire::classifyDeferredCbPostChunkAction(false, 0u, 256u, false, false) ==
        direct_wire::DeferredCbPostChunkAction::FlushQueryCap);
  check(direct_wire::classifyDeferredCbPostChunkAction(true, 32u, 0u, false, false) ==
        direct_wire::DeferredCbPostChunkAction::KeepOpen);
  check(direct_wire::classifyDeferredCbPostChunkAction(false, 12u, 0u, false, false) ==
        direct_wire::DeferredCbPostChunkAction::FlushEarlyKick);
  check(direct_wire::classifyDeferredCbPostChunkAction(false, 12u, 0u, true, false) ==
        direct_wire::DeferredCbPostChunkAction::KeepOpen);
  check(direct_wire::classifyDeferredCbPostChunkAction(false, 12u, 0u, false, true) ==
        direct_wire::DeferredCbPostChunkAction::KeepOpen);
  check(direct_wire::classifyDeferredCbPostChunkAction(false, 11u, 0u, false, false) ==
        direct_wire::DeferredCbPostChunkAction::KeepOpen);
}

void testRepeatAndCounters() {
  for (unsigned f = 0; f < 256u; ++f) {
    check(direct_wire::canRepeatIndexed(f & 1u, f & 2u, f & 4u, f & 8u, f & 16u, f & 32u, f & 64u,
                                        f & 128u ? -1 : 123) == (f == 11u));
  }
  for (const bool wide : {false, true}) {
    for (const auto first : {0u, 1u, 31u, UINT32_MAX}) {
      for (const auto n : {0u, 1u, 100u, UINT32_MAX / 3u, UINT32_MAX / 3u + 1u, UINT32_MAX}) {
        const auto bytes = (std::uint64_t{first} + 3ull * n) * (wide ? 4u : 2u);
        check(direct_wire::indexedTrianglesFit(n, first, bytes, wide) ==
              (n != 0u && n <= UINT32_MAX / 3u));
        if (bytes) check(!direct_wire::indexedTrianglesFit(n, first, bytes - 1u, wide));
      }
    }
  }
  perf::DrawCounters counts;
  for (unsigned i = 0; i <= 6u; ++i)
    counts.record(i, i + 1u, (1ull << 32u) + i, i % 2u, i == 6u, i * 7u, i * 2u);
  check(counts.calls == 7u && counts.indexed == 3u && counts.expanded == 1u);
  check(counts.primitives == 28u && counts.triangles == 22u &&
        counts.vertices == (7ull << 32u) + 21u);
  check(counts.upVertexBytes == 147u && counts.upIndexBytes == 42u);
}

void testLiveConstants(std::mt19937& random) {
  for (unsigned stage : {0u, 1u}) {
    ConstShadow shadow;
    std::array<std::uint32_t, 256> cpu{}, gpu{};
    const auto limit = stage ? 224u : 256u;
    // Shader A reads its two ends, B reads a changed hole in the same or a
    // different bank. Rejected appends leave all previously dirty bits live.
    for (unsigned step = 0; step < 10000u; ++step) {
      const auto changed = random() % limit;
      cpu[changed] = random();
      shadow.markDirty(changed);
      const auto reg = step % 3u == 1u ? changed : random() % limit;
      const std::uint32_t words[] = {stage ? 0xffff0300u : 0xfffe0300u,
                                     0x03000002u,
                                     0x800f0000u,
                                     0xa0e40000u | std::uint32_t(reg),
                                     0xa0e40000u | (limit - 1u),
                                     0xffffu};
      const auto meta = analyzeD3dbcConstMeta(words, !stage, std::size(words));
      check(meta.maxConstF == limit && !meta.indexedFloat);
      const bool accept = (random() % 7u) != 0u;
      for (unsigned b = 0; b < umaBankCount(stage); ++b) {
        const auto base = umaBankStartReg(stage, b), count = umaBankRegCount(stage, b);
        bool serial = false;
        for (auto r = base; r < base + count; ++r)
          serial |= (r == reg || r == limit - 1u) && shadow.isDirty(r);
        const bool selected = meta.readsDirtyBank(shadow.dirtyWords, base, count);
        check(selected == serial);
        if (!accept || !selected) continue;
        std::copy_n(cpu.begin() + base, count, gpu.begin() + base);
        shadow.clearDirtyRange(base, base + count);
      }
      if (accept) check(cpu[reg] == gpu[reg] && cpu[limit - 1u] == gpu[limit - 1u]);
      for (unsigned i = 0; i < limit; ++i)
        check(cpu[i] == gpu[i] || shadow.isDirty(i));
    }
  }
  const std::uint32_t matrix[] = {0xfffe0300u, 0x03000014u, 0x800f0000u,
                                  0x90e40000u, 0xa0e4001eu, 0xffffu};
  const auto rows = analyzeD3dbcConstMeta(matrix, true, std::size(matrix));
  for (unsigned i = 0; i < 256u; ++i) {
    ConstShadow dirty;
    dirty.markDirty(i);
    check(rows.readsDirtyBank(dirty.dirtyWords, i & ~31u, 32u) == (i >= 30u && i < 34u));
  }
  // IF b0 ... ELSE ... ENDIF. Both arms contribute, with no control-flow
  // token mistaken for a register or a label.
  const std::uint32_t branches[] = {0xfffe0300u, 0x01000028u, 0xe0e40800u, 0x02000001u,
                                    0x800f0000u, 0xa0e40008u, 0x0000002au, 0x02000001u,
                                    0x800f0000u, 0xa0e40040u, 0x0000002bu, 0xffffu};
  const auto both = analyzeD3dbcConstMeta(branches, true, std::size(branches));
  check(!both.indexedFloat && both.maxConstF == 65u);
  for (unsigned i = 0; i < 256u; ++i) {
    ConstShadow dirty;
    dirty.markDirty(i);
    check(both.readsDirtyBank(dirty.dirtyWords, i & ~31u, 32u) == (i == 8u || i == 64u));
  }
  const std::uint32_t unknown[] = {0xfffe0300u, 0x01000031u, 0xa0e40000u, 0xffffu};
  check(analyzeD3dbcConstMeta(unknown, true, std::size(unknown)).indexedFloat);
  const std::uint32_t relative[] = {0xfffe0300u, 0x03000001u, 0x800f0000u,
                                    0xa0e42000u, 0xb0000000u, 0xffffu};
  check(analyzeD3dbcConstMeta(relative, true, std::size(relative)).indexedFloat);
  check(analyzeD3dbcConstMeta(relative, true, 3u).indexedFloat);
}

void testSlabs(std::mt19937& random) {
  constexpr auto kMaxSlabs = resources::kDirectRingMaxSlabs;
  for (auto size : {0u, 1u, 6u, 255u, 256u, 4096u, 4097u, 16383u, 16384u, 16385u, 262144u, 262145u,
                    1048576u, 1048577u, 2097152u, 2097153u, 4194304u, 4194305u}) {
    for (unsigned pages = 0; pages < (kMaxSlabs * 1024u * 1024u) / 16384u + 64u; ++pages) {
      const auto available = std::uint64_t{pages} * 16384u;
      const auto plan = resources::planDirectRing(size, available);
      const auto want = size <= 1048576u ? kMaxSlabs : size <= 2097152u ? 8u : 4u;
      unsigned best = 0u;
      if (size && size <= 4194304u) {
        for (unsigned count = 2u; count <= want; ++count) {
          const auto stride =
              size <= 16384u ? (size + 255u) / 256u * 256u : (size + 16383u) / 16384u * 16384u;
          if (stride * count <= available) best = count;
        }
      }
      check(plan.slabs == best && plan.vaBytes <= available && plan.vaBytes % 16384u == 0u);
      if (plan.packed.packed) {
        check(plan.packed.subStride >= size && plan.packed.subStride % 256u == 0u);
        check(plan.packed.subStride * plan.slabs <= plan.vaBytes);
      }
      if (plan.slabs) {
        check(plan.packed.packed == (size <= 16384u));
        check(resources::planDirectRing(size, plan.vaBytes - 1u).slabs < plan.slabs);
        check(resources::planDirectRing(size, plan.vaBytes).slabs == plan.slabs);
      }
    }
  }
  // Pressure-tiered global-budget DirectRing planner checks (GT2 32 slabs,
  // FFXI 16/8/4 step-down inside 160 MiB global VA budget).
  {
    constexpr std::uint64_t kBudget = resources::kDirectRingGlobalVaBudgetBytes;
    constexpr std::uint64_t kMiB = 1024ull * 1024ull;
    const auto gt2Plan = resources::planDirectRingWithBudget(768ull * 1024ull, 0ull, kBudget);
    check(gt2Plan.slabs == kMaxSlabs);
    check(gt2Plan.vaBytes == 24ull * kMiB);
    const auto modPlan =
        resources::planDirectRingWithBudget(768ull * 1024ull, 32ull * kMiB, kBudget);
    check(modPlan.slabs == 16u);
    const auto highPlan =
        resources::planDirectRingWithBudget(256ull * 1024ull, kBudget - 20ull * kMiB, kBudget);
    check(highPlan.slabs == 8u);
    const auto critPlan =
        resources::planDirectRingWithBudget(64ull * 1024ull, kBudget - 8ull * kMiB, kBudget);
    check(critPlan.slabs == 4u);
    // Boundary overshoot checks: no tier may overshoot its post-allocation ceiling.
    const auto noLowOvershoot1M =
        resources::planDirectRingWithBudget(1ull * kMiB, 31ull * kMiB + 768ull * 1024ull, kBudget);
    check(noLowOvershoot1M.slabs == 16u);
    const auto noLowOvershoot256K =
        resources::planDirectRingWithBudget(256ull * 1024ull, 28ull * kMiB, kBudget);
    check(noLowOvershoot256K.slabs == 16u &&
          28ull * kMiB + noLowOvershoot256K.vaBytes == 32ull * kMiB);
    const auto noModOvershoot =
        resources::planDirectRingWithBudget(256ull * 1024ull, 127ull * kMiB, kBudget);
    check(noModOvershoot.slabs == 8u);
    const auto noHighOvershoot =
        resources::planDirectRingWithBudget(256ull * 1024ull, 143ull * kMiB, kBudget);
    check(noHighOvershoot.slabs == 4u);
    // Overflow safety when usedBytes is near UINT64_MAX.
    constexpr std::uint64_t kMaxU64 = ~std::uint64_t{0u};
    const auto overflowSafe =
        resources::planDirectRingWithBudget(64ull * 1024ull, kMaxU64 - 1024ull, kMaxU64);
    check(overflowSafe.slabs == 0u);
    // Simulate 297 FFXI-style 24 KiB dynamic buffers (already 111.5 MiB at 16 slabs).
    std::uint64_t used = 0ull;
    for (unsigned bufIdx = 0u; bufIdx < 297u; ++bufIdx) {
      const auto p = resources::planDirectRingWithBudget(24ull * 1024ull, used, kBudget);
      check(p.slabs >= 2u);
      check(used + p.vaBytes <= kBudget);
      used += p.vaBytes;
    }
    check(used < kBudget);
  }
  for (unsigned count = 2; count <= kMaxSlabs; ++count) {
    std::array<std::uint64_t, kMaxSlabs> uses{};
    unsigned active = 0;
    bool mapped = true;
    std::uint64_t completed = 0;
    for (unsigned i = 1; i < 2000u; ++i) {
      if (mapped) uses[active] = i;
      if (random() % 5u == 0u) completed = i - 1u;
      const auto chosen = chooseRetiredSlab({uses.data(), count}, active, mapped, completed);
      if (chosen == count) {
        for (unsigned j = 0; j < count; ++j)
          check(uses[j] > completed || (mapped && j == active));
        mapped = false;
      } else {
        check(chosen < count && uses[chosen] <= completed && (!mapped || active != chosen));
        active = chosen;
        mapped = true;
      }
    }
  }
}

void testSnapshotRing(std::mt19937& random) {
  constexpr unsigned capacity = 4096u;
  check(!umaUpLayout(0u, 6u).span && !umaUpLayout(UINT32_MAX, 6u).span);
  check(!umaUpLayout(1u, UINT64_MAX).span);
  check(!umaUpLayout(60u, 6u).fits(UINT64_MAX - 255u, capacity));
  check(!umaUpLayout(240u, 18u).fits(capacity - 256u, capacity));
  check(!umaUpLayout(60u, 6u).fits(1u, capacity));
  check(!umaUpLayout(60u, 6u).live(0u, capacity, 0u, capacity + 256u));
  check(!umaUpLayout(60u, 6u).live(0u, capacity, 256u, 0u));
  UmaConstRingAllocator allocator{.capacity = capacity};
  std::deque<UmaConstRingAllocResult> inFlight;
  std::uint64_t completed = 0u;
  unsigned wraps = 0u, misses = 0u;
  for (unsigned step = 0; step < 20000u; ++step) {
    if (!inFlight.empty() && random() % 3u == 0u) {
      completed = inFlight.front().cursor + inFlight.front().alignedBytes;
      inFlight.pop_front();
    }
    const auto vertex = 1u + random() % 1300u;
    const auto index = step & 1u ? random() % 501u : 0u;
    const auto layout = umaUpLayout(vertex, index);
    check(layout.indexOffset >= vertex && layout.indexOffset % 16u == 0u);
    check(layout.span >= layout.indexOffset + index && layout.span % 256u == 0u);
    const auto before = allocator.writeCursor;
    auto allocation = allocator.tryAllocateCached(layout.span, [&] { return completed; });
    if (!allocation.ok) {
      check(allocator.writeCursor == before);
      ++misses;
      continue;
    }
    check(layout.live(allocation.cursor, capacity, completed, allocator.writeCursor));
    check(
        !layout.live(allocation.cursor, capacity, allocation.cursor + 256u, allocator.writeCursor));
    check(!layout.live(allocation.cursor, capacity, completed, allocator.writeCursor - 1u));
    for (const auto& prior : inFlight) {
      check(prior.physOffset + prior.alignedBytes <= allocation.physOffset ||
            allocation.physOffset + allocation.alignedBytes <= prior.physOffset);
    }
    if (allocation.cursor > before) ++wraps;
    if (step % 7u == 0u)
      allocator.writeCursor = before;
    else
      inFlight.push_back(allocation);
  }
  check(misses && wraps);
  allocator.writeCursor = UINT64_MAX - 255u;
  check(!allocator.tryAllocate(256u, allocator.writeCursor).ok);
  check(!allocator.tryAllocate(512u, allocator.writeCursor).ok);
}
}  // namespace

int main() {
  std::mt19937 random(0x61ea12u);
  testPrefix();
  testDeferredCbPolicy();
  testRepeatAndCounters();
  testLiveConstants(random);
  testSlabs(random);
  testSnapshotRing(random);
  std::puts("PASS: command stream refinement properties");
}
