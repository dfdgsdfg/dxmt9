// SPDX-License-Identifier: LGPL-2.1-or-later
// Production-bound Ephyra fuzzer covering Areas 5 & 6:
//   - Area 5: DualComLifetime, ContainerSubresourceTable, LevelSurfaceCache,
//             SegmentedImmutableSlotTable
//   - Area 6: ManagedDirtyRangeMerger (byte-exact ground-truth oracle),
//             AppProfile catalog & RuntimeConfig application

#include "com_slots_lease_abi.h"

#include "config/app_profiles.hpp"
#include "config/runtime_config.hpp"
#include "pe/lifetime/d3d9_pe_dual_com_lifetime.hpp"
#include "pe/resources/d3d9_pe_level_surface_cache.hpp"
#include "resources/policy/dxmt9_managed_mutation_lease.hpp"
#include "resources/policy/dxmt9_segmented_slot_table.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace {

uint64_t xorshift64(uint64_t& state) noexcept {
  uint64_t x = state ? state : 0x9e3779b97f4a7c15ull;
  x ^= x << 13u;
  x ^= x >> 7u;
  x ^= x << 17u;
  state = x;
  return x;
}

struct FakeSubresource {
  uint32_t id = 0u;
  bool destroyed = false;
};

}  // namespace

extern "C" Dxmt9ComSlotsLeaseResult dxmt9_ephyra_com_slots_lease(
    const Dxmt9ComSlotsLeaseCommand* commands, size_t count) {
  Dxmt9ComSlotsLeaseResult res{};
  if (!commands && count != 0u) {
    res.error = 1u;
    return res;
  }

  auto fail = [&](uint32_t code, size_t step) {
    res.error = code;
    res.failed_step = static_cast<uint32_t>(step);
    return res;
  };

  using dxmt9::d3d9::pe::ContainerSubresourceTable;
  using dxmt9::d3d9::pe::DualComAction;
  using dxmt9::d3d9::pe::DualComLifetime;
  using dxmt9::d3d9::pe::LevelSurfaceCache;
  using dxmt9::d3d9::pe::planDualComTransition;
  using dxmt9::detail::SegmentedImmutableSlotTable;
  using dxmt9::resources::ManagedDirtyRangeMerger;
  using dxmt9::resources::ManagedPatchSlice;

  // Area 5a: DualComLifetime + shadow oracle
  std::unique_ptr<DualComLifetime> dualCom = std::make_unique<DualComLifetime>(1u, 0u);
  uint32_t refPub = 1u;
  uint32_t refPriv = 0u;
  int32_t parentHoldCount = 1;  // initial publicRefs==1 holds parent

  // Area 5b: ContainerSubresourceTable + LevelSurfaceCache
  ContainerSubresourceTable<FakeSubresource, 8u> subTable{};
  std::unordered_map<uint32_t, FakeSubresource*> subShadow{};
  size_t subCreated = 0u;
  size_t subDestroyed = 0u;

  LevelSurfaceCache<uint64_t> levelCache{};
  std::unordered_map<uint32_t, uint64_t> levelShadow{};

  // Area 5c: SegmentedImmutableSlotTable (small block size = 16 for frequent segment growth)
  SegmentedImmutableSlotTable<uint64_t, 16u, uint16_t> slotTable{};
  std::vector<uint64_t> slotShadow{};

  // Area 6a: ManagedDirtyRangeMerger + 4096B byte-exact ground-truth oracle
  constexpr size_t kBackingBytes = 4096u;
  std::array<uint8_t, kBackingBytes> backing{};
  for (size_t k = 0u; k < kBackingBytes; ++k) {
    backing[k] = static_cast<uint8_t>((k * 17u + 3u) & 0xffu);
  }
  std::array<uint8_t, kBackingBytes> expected = backing;
  ManagedDirtyRangeMerger merger{};

  for (size_t i = 0u; i < count; ++i) {
    const auto& cmd = commands[i];
    ++res.steps;
    uint64_t rng = cmd.seed ^ (static_cast<uint64_t>(i + 1u) * 0x9e3779b97f4a7c15ull);

    switch (cmd.op) {
      // =====================================================================
      // Area 5a: DualComLifetime
      // =====================================================================
      case 0u: {
        const uint32_t mode = cmd.a % 5u;
        if (refPub == 0u && refPriv == 0u) {
          // Verify terminal (0, 0) cannot be resurrected by any action!
          for (uint8_t act = 0u; act < 4u; ++act) {
            const auto plan = planDualComTransition(0u, 0u, static_cast<DualComAction>(act));
            if (plan.valid || plan.destroy || plan.acquireParents || plan.releaseParents) {
              return fail(10u, i);
            }
          }
          // Re-instantiate fresh object for continued fuzzing.
          dualCom = std::make_unique<DualComLifetime>(1u, 0u);
          refPub = 1u;
          refPriv = 0u;
          parentHoldCount = 1;
          break;
        }
        if (mode == 4u && refPriv > 0u) {
          // Test tryReleasePrivateNonTerminal
          const bool ok = dualCom->tryReleasePrivateNonTerminal();
          const bool wouldDestroy = (refPub == 0u && refPriv == 1u);
          if (ok == wouldDestroy) return fail(11u, i);
          if (ok) --refPriv;
          if (dualCom->publicRefs() != refPub || dualCom->privateRefs() != refPriv) {
            return fail(12u, i);
          }
          ++res.com_transitions;
          break;
        }
        const auto action = static_cast<DualComAction>(mode % 4u);
        if (action == DualComAction::ReleasePrivate && refPriv == 0u) {
          // Precondition: ReleasePrivate requires privateRefs > 0; check plan rejects cleanly.
          if (planDualComTransition(refPub, refPriv, action).valid) return fail(13u, i);
          break;
        }
        const auto tr = dualCom->transition(action);
        if (!tr.valid) return fail(14u, i);
        if (action == DualComAction::AcquirePublic) {
          const bool edge = (refPub == 0u);
          ++refPub;
          if (tr.acquireParents != edge || tr.releaseParents || tr.destroy) return fail(15u, i);
          if (edge) ++parentHoldCount;
        } else if (action == DualComAction::ReleasePublic) {
          if (refPub == 0u) {
            // Idempotent no-op when publicRefs == 0 && privateRefs > 0.
            if (tr.nextPublic != 0u || tr.releaseParents || tr.destroy) return fail(16u, i);
          } else {
            const bool edge = (refPub == 1u);
            --refPub;
            if (tr.releaseParents != edge) return fail(17u, i);
            if (edge) --parentHoldCount;
            const bool expectDestroy = (refPub == 0u && refPriv == 0u);
            if (tr.destroy != expectDestroy) return fail(18u, i);
          }
        } else if (action == DualComAction::AcquirePrivate) {
          ++refPriv;
          if (tr.acquireParents || tr.releaseParents || tr.destroy) return fail(19u, i);
        } else {
          --refPriv;
          const bool expectDestroy = (refPub == 0u && refPriv == 0u);
          if (tr.acquireParents || tr.releaseParents || tr.destroy != expectDestroy) {
            return fail(20u, i);
          }
        }
        if (dualCom->publicRefs() != refPub || dualCom->privateRefs() != refPriv) {
          return fail(21u, i);
        }
        if (parentHoldCount != (refPub > 0u ? 1 : 0)) return fail(22u, i);
        if (tr.destroy) ++res.com_destroys;
        ++res.com_transitions;
        break;
      }

      // =====================================================================
      // Area 5b: ContainerSubresourceTable + LevelSurfaceCache
      // =====================================================================
      case 1u: {
        const uint32_t idx = cmd.a % 32u;
        const bool doDestroyAll = (cmd.b & 7u) == 1u;
        auto createFn = [&]() noexcept -> FakeSubresource* {
          auto* p = new FakeSubresource{idx, false};
          ++subCreated;
          return p;
        };
        auto destroyFn = [&](FakeSubresource* p) noexcept {
          if (p) {
            ++subDestroyed;
            delete p;
          }
        };
        FakeSubresource* ptr = subTable.getOrCreate(idx, createFn, destroyFn);
        if (!ptr || ptr->id != idx) return fail(30u, i);
        if (const auto it = subShadow.find(idx); it != subShadow.end()) {
          if (it->second != ptr) return fail(31u, i);
          ++res.subresource_hits;
        } else {
          subShadow.emplace(idx, ptr);
        }

        // LevelSurfaceCache: test both cacheable (< 1024) and out-of-range (>= 1024).
        const uint32_t cacheIdx = ((cmd.c & 7u) == 7u) ? (1024u + idx) : idx;
        const uint64_t val = 0x10000ull + cacheIdx;
        const uint64_t* found = levelCache.find(cacheIdx);
        if (!LevelSurfaceCache<uint64_t>::cacheable(cacheIdx)) {
          if (found != nullptr) return fail(32u, i);
          if (levelCache.store(cacheIdx, val) != nullptr) return fail(33u, i);
        } else if (found != nullptr) {
          if (*found != levelShadow.at(cacheIdx)) return fail(34u, i);
          // Re-storing a different value MUST NOT overwrite the canonical entry.
          const uint64_t* dup = levelCache.store(cacheIdx, val + 999u);
          if (dup != found || *dup != levelShadow.at(cacheIdx)) return fail(35u, i);
          ++res.level_cache_hits;
        } else {
          const uint64_t* stored = levelCache.store(cacheIdx, val);
          if (!stored || *stored != val) return fail(36u, i);
          levelShadow.emplace(cacheIdx, val);
        }

        if (doDestroyAll) {
          subTable.destroyAll(destroyFn);
          if (subCreated != subDestroyed) return fail(37u, i);
          subShadow.clear();
          size_t released = 0u;
          levelCache.releaseAll([&](uint64_t&) { ++released; });
          if (released != levelShadow.size() || levelCache.resolvedCount() != 0u) {
            return fail(38u, i);
          }
          // Calling releaseAll a second time MUST be a safe no-op.
          levelCache.releaseAll([&](uint64_t&) { ++released; });
          if (released != levelShadow.size()) return fail(39u, i);
          levelShadow.clear();
        }
        break;
      }

      // =====================================================================
      // Area 5c: SegmentedImmutableSlotTable
      // =====================================================================
      case 2u: {
        const uint32_t batch = 1u + (cmd.a % 48u);
        for (uint32_t k = 0u; k < batch && slotShadow.size() < 256u; ++k) {
          const uint64_t payload = xorshift64(rng);
          const auto idxOpt = slotTable.append(payload);
          if (!idxOpt.has_value() || *idxOpt != slotShadow.size()) return fail(40u, i);
          slotShadow.push_back(payload);
          ++res.slot_table_appends;
        }
        if (slotTable.size() != slotShadow.size()) return fail(41u, i);
        // kInvalidIndex and OOB indices MUST return nullptr.
        if (slotTable.lookup(decltype(slotTable)::kInvalidIndex) != nullptr) return fail(42u, i);
        if (slotTable.lookup(static_cast<uint16_t>(slotShadow.size())) != nullptr) {
          return fail(43u, i);
        }
        // Spot-check random existing slots for exact immutability.
        for (size_t q = 0u; q < 8u && !slotShadow.empty(); ++q) {
          const uint16_t idx = static_cast<uint16_t>(xorshift64(rng) % slotShadow.size());
          const uint64_t* v = slotTable.lookup(idx);
          if (!v || *v != slotShadow[idx]) return fail(44u, i);
        }
        break;
      }

      // =====================================================================
      // Area 6a: ManagedDirtyRangeMerger Byte-Exact Ground-Truth Oracle
      // =====================================================================
      case 3u: {
        const uint32_t mode = cmd.a % 4u;
        if (mode != 1u) {
          // Perform 1..20 overlapping/adjacent/gapped range writes (forces kMaxSpans=16 merge).
          const uint32_t writes = 1u + static_cast<uint32_t>(xorshift64(rng) % 20u);
          for (uint32_t w = 0u; w < writes; ++w) {
            const size_t off = static_cast<size_t>(xorshift64(rng) % (kBackingBytes - 1u));
            const size_t maxLen = std::min<size_t>(256u, kBackingBytes - off);
            const size_t len = 1u + static_cast<size_t>(xorshift64(rng) % maxLen);
            std::vector<uint8_t> data(len);
            const uint8_t tag = static_cast<uint8_t>(xorshift64(rng) & 0xffu);
            for (size_t b = 0u; b < len; ++b) {
              data[b] = static_cast<uint8_t>((tag + b * 7u) & 0xffu);
            }
            merger.addRange(off, data, backing.data(), kBackingBytes);
            std::memcpy(expected.data() + off, data.data(), len);
            ++res.lease_ranges_merged;
          }
          // Verify sorted, strictly non-overlapping spans, bounded by kMaxSpans.
          const auto spans = merger.spans();
          if (spans.size() > ManagedDirtyRangeMerger::kMaxSpans) return fail(50u, i);
          uint64_t sumBytes = 0u;
          for (size_t s = 0u; s < spans.size(); ++s) {
            sumBytes += spans[s].data.size();
            if (spans[s].end() > kBackingBytes) return fail(51u, i);
            if (s > 0u && spans[s - 1u].end() > spans[s].offset) return fail(52u, i);
          }
          if (sumBytes != merger.totalBytes()) return fail(53u, i);
          // Verify seedFromStaged matches `expected` bit-for-bit on random query window!
          const size_t qOff = static_cast<size_t>(xorshift64(rng) % kBackingBytes);
          const size_t qLen = 1u + static_cast<size_t>(xorshift64(rng) % (kBackingBytes - qOff));
          std::vector<uint8_t> seeded(qLen, 0u);
          merger.seedFromStaged(qOff, qLen, seeded.data(), backing.data(), kBackingBytes);
          if (std::memcmp(seeded.data(), expected.data() + qOff, qLen) != 0) {
            return fail(54u, i);
          }
        } else {
          // takeCoalescedPayload applied onto `backing` MUST equal `expected` across ALL 4096 bytes!
          auto payload = merger.takeCoalescedPayload();
          if (!merger.empty() || merger.totalBytes() != 0u) return fail(55u, i);
          if (payload) {
            for (const auto& sl : payload->slices) {
              if (sl.dstOffset + sl.size > kBackingBytes ||
                  sl.srcOffset + sl.size > payload->bytes.size()) {
                return fail(56u, i);
              }
              std::memcpy(backing.data() + sl.dstOffset, payload->bytes.data() + sl.srcOffset,
                          sl.size);
            }
          }
          if (backing != expected) return fail(57u, i);
          ++res.lease_coalesced_verified;
        }
        break;
      }

      // =====================================================================
      // Area 6b: AppProfile Catalog & RuntimeConfig Application
      // =====================================================================
      case 4u: {
        const uint32_t mode = cmd.a % 3u;
        dxmt9::util::RuntimeConfig cfg{};
        if (mode == 0u) {
          // Known canonical profiles + Steam AppIDs.
          static constexpr const char* kKnownExes[] = {
              "gta_sa.exe", "gtaiv.exe", "csgo.exe", "borderlands2.exe", "nioh.exe",
          };
          const char* exe = kKnownExes[cmd.b % 5u];
          const auto* entry = dxmt9::util::findAppProfileByExe(exe, "");
          if (entry != nullptr) {
            if (!entry->id) return fail(60u, i);
            const auto* byId = dxmt9::util::findAppProfileById(entry->id);
            if (byId != entry) return fail(61u, i);
            if (entry->apply) entry->apply(cfg);
            ++res.profile_hits;
          }
          ++res.profile_lookups;
        } else if (mode == 1u) {
          // Random adversarial strings (including empty, long, non-ASCII, punctuation).
          const size_t len = static_cast<size_t>(xorshift64(rng) % 96u);
          std::string s(len, '\0');
          for (size_t k = 0u; k < len; ++k) {
            s[k] = static_cast<char>(1u + (xorshift64(rng) % 254u));
          }
          const auto* e1 = dxmt9::util::findAppProfileById(s);
          const auto* e2 = dxmt9::util::findAppProfileByExe(s, s);
          if (e1 && e1->apply) e1->apply(cfg);
          if (e2 && e2->apply) e2->apply(cfg);
          ++res.profile_lookups;
        } else {
          // Steam AppID lookup: 0 MUST return nullptr; random IDs must not crash.
          if (dxmt9::util::findAppProfileBySteamAppId(0u) != nullptr) return fail(62u, i);
          const auto* e = dxmt9::util::findAppProfileBySteamAppId(cmd.b);
          if (e && e->apply) e->apply(cfg);
          ++res.profile_lookups;
        }
        break;
      }

      default:
        subTable.destroyAll([&](FakeSubresource* p) noexcept {
          if (p) {
            ++subDestroyed;
            delete p;
          }
        });
        return fail(1u, i);
    }
  }

  // Clean up any remaining subresources and verify exact 1:1 accounting!
  subTable.destroyAll([&](FakeSubresource* p) noexcept {
    if (p) {
      ++subDestroyed;
      delete p;
    }
  });
  if (subCreated != subDestroyed) {
    res.error = 39u;
    res.failed_step = static_cast<uint32_t>(count);
  }
  return res;
}
