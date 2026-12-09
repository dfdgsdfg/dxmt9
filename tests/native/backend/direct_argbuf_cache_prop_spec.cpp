#include "dxmt9_direct_argbuf_cache.hpp"

#include <array>
#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <map>
#include <random>
#include <utility>
#include <vector>

namespace {

using dxmt9::direct_wire::DirectArgbufTableCache;

using TableVec = std::vector<std::uint64_t>;

void require(bool cond, const char* msg) {
  if (!cond) {
    std::fprintf(stderr, "direct_argbuf_cache_prop_spec failed: %s\n", msg);
    std::abort();
  }
}

}  // namespace

int main() {
  // 1. Explicit hash-collision rejection test
  {
    DirectArgbufTableCache cache;
    std::array<std::uint64_t, 4> a{0x1000u, 0x2000u, 0x3000u, 0x4000u};
    std::array<std::uint64_t, 4> b{0x1000u, 0x2000u, 0x9999u, 0x4000u};
    constexpr std::uint64_t forcedCollisionHash = 0xdeadbeefULL;
    cache.insert(a.data(), 4u, forcedCollisionHash, 11u, 64u);

    std::uint64_t outH = 0u, outOff = 0u;
    require(cache.lookup(a.data(), 4u, forcedCollisionHash, outH, outOff),
            "collision entry A must hit");
    require(outH == 11u && outOff == 64u, "entry A handle/offset mismatch");
    require(!cache.lookup(b.data(), 4u, forcedCollisionHash, outH, outOff),
            "collision entry B must not false-hit A");

    cache.insert(b.data(), 4u, forcedCollisionHash, 22u, 128u);
    require(cache.lookup(a.data(), 4u, forcedCollisionHash, outH, outOff),
            "entry A must still hit after B insert");
    require(outH == 11u && outOff == 64u, "entry A handle/offset mismatch after B");
    require(cache.lookup(b.data(), 4u, forcedCollisionHash, outH, outOff),
            "entry B must hit after insert");
    require(outH == 22u && outOff == 128u, "entry B handle/offset mismatch");

    cache.clear();
    require(!cache.lookup(a.data(), 4u, forcedCollisionHash, outH, outOff),
            "entry A must clear on CB boundary");
    require(!cache.lookup(b.data(), 4u, forcedCollisionHash, outH, outOff),
            "entry B must clear on CB boundary");
  }

  // 2. Ring eviction (> kCapacity = 16 distinct entries in one CB epoch)
  {
    DirectArgbufTableCache cache;
    for (std::uint64_t i = 0u; i < 20u; ++i) {
      std::array<std::uint64_t, 4> t{0x100u + i, 0x200u, 0x300u, 0x400u};
      const auto h = DirectArgbufTableCache::computeHash(t.data(), 4u);
      cache.insert(t.data(), 4u, h, 100u + i, i * 32u);
    }
    for (std::uint64_t i = 4u; i < 20u; ++i) {
      std::array<std::uint64_t, 4> t{0x100u + i, 0x200u, 0x300u, 0x400u};
      const auto h = DirectArgbufTableCache::computeHash(t.data(), 4u);
      std::uint64_t outH = 0u, outOff = 0u;
      require(cache.lookup(t.data(), 4u, h, outH, outOff),
              "recent 16 entries must remain cached");
      require(outH == 100u + i && outOff == i * 32u,
              "cached handle/offset mismatch after eviction");
    }
    for (std::uint64_t i = 0u; i < 4u; ++i) {
      std::array<std::uint64_t, 4> t{0x100u + i, 0x200u, 0x300u, 0x400u};
      const auto h = DirectArgbufTableCache::computeHash(t.data(), 4u);
      std::uint64_t outH = 0u, outOff = 0u;
      require(!cache.lookup(t.data(), 4u, h, outH, outOff),
              "oldest 4 entries must be evicted");
    }
  }

  // 3. Seeded randomized property test across 350 trials & CB boundaries
  std::mt19937_64 rng(0x3a2b0fc9uLL);
  DirectArgbufTableCache cache;
  std::map<TableVec, std::pair<std::uint64_t, std::uint64_t>> oracle;
  std::uint64_t nextOffset = 0u;
  std::uint64_t bufEpochHandle = 1000u;
  std::uint32_t hits = 0u;
  std::uint32_t misses = 0u;

  std::vector<TableVec> workingSet;
  for (int trial = 0; trial < 350; ++trial) {
    if (trial > 0 && (rng() % 25u) == 0u) {
      cache.clear();
      oracle.clear();
      workingSet.clear();
      ++bufEpochHandle;
      nextOffset = 0u;
    }

    std::array<std::uint64_t, DirectArgbufTableCache::kMaxSlots> slots{};
    std::uint32_t slotCount = 0u;
    if (!workingSet.empty() && (rng() % 10u) < 7u) {
      const auto& picked = workingSet[rng() % workingSet.size()];
      slotCount = static_cast<std::uint32_t>(picked.size());
      for (std::uint32_t s = 0u; s < slotCount; ++s) {
        slots[s] = picked[s];
      }
    } else {
      slotCount = (rng() % 3u == 0u) ? 4u : 36u;
      for (std::uint32_t s = 0u; s < slotCount; ++s) {
        const std::uint64_t choice = rng() % 6u;
        slots[s] = 0x10000000ull + (static_cast<std::uint64_t>(s) << 8u) + choice;
      }
      if (workingSet.size() < 20u) {
        workingSet.emplace_back(slots.data(), slots.data() + slotCount);
      }
    }

    const auto hash = DirectArgbufTableCache::computeHash(slots.data(), slotCount);
    TableVec keyVec(slots.data(), slots.data() + slotCount);
    std::uint64_t outH = 0u, outOff = 0u;
    const bool hit = cache.lookup(slots.data(), slotCount, hash, outH, outOff);
    const auto oracleIt = oracle.find(keyVec);
    if (hit) {
      require(oracleIt != oracle.end(), "cache hit missing from CB-epoch oracle");
      require(outH == oracleIt->second.first, "cache hit buffer handle mismatch");
      require(outOff == oracleIt->second.second, "cache hit buffer offset mismatch");
      ++hits;
    } else {
      const std::uint64_t assignedOff = nextOffset;
      nextOffset += static_cast<std::uint64_t>(slotCount) * 8u;
      cache.insert(slots.data(), slotCount, hash, bufEpochHandle, assignedOff);
      oracle[keyVec] = {bufEpochHandle, assignedOff};
      ++misses;
    }
  }

  require(hits > 0u && misses > 0u, "randomized property test must cover both hits and misses");
  std::printf("direct_argbuf_cache_prop_spec: 350 trials passed (hits=%u, misses=%u)\n",
              hits, misses);
  return 0;
}
