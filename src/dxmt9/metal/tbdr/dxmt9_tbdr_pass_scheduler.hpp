#pragma once

// @formal-binding: domain=pass_lowering lean=Dxmt9TbdrValidator.ReorderValidator tla=formal/tla/direct_wire/TbdrPassScheduleRefinement.tla

#include "metal/tbdr/dxmt9_chunk_pass_dag.hpp"
#include "metal/generated/dxmt9_tbdr_pass_tables.generated.hpp"
#include "dxmt9/assert.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace dxmt9::direct_wire {

struct SubpassFeedSummary {
  bool feedsRt = false;
  bool fedRejectPsCoord = false;
  bool fedRejectVs = false;
};

inline SubpassFeedSummary summarizeSubpassFeed(const ChunkPassDag::DagEvent& producer,
                                               const ChunkPassDag::DagEvent& consumer) noexcept {
  SubpassFeedSummary out{};
  for (std::size_t s = 0u; s < producer.rtOwningTex.size(); ++s) {
    const auto own = producer.rtOwningTex[s];
    if (own == 0u) continue;
    if ((producer.colorWrittenMask & (1u << s)) == 0u && (producer.pendingClearAspects & 1u) == 0u)
      continue;
    for (std::size_t k = 0u; k < consumer.sampledTexCount && k < consumer.sampledTexIds.size();
         ++k) {
      if (consumer.sampledTexIds[k] != own) continue;
      out.feedsRt = true;
      const std::uint32_t bit = 1u << k;
      if ((consumer.sampledTexRejectPsCoordMask & bit) != 0u) out.fedRejectPsCoord = true;
      if ((consumer.sampledTexRejectVsMask & bit) != 0u) out.fedRejectVs = true;
    }
  }
  return out;
}

inline bool subpassFeedsTexture(const ChunkPassDag::DagEvent& producer,
                                const ChunkPassDag::DagEvent& consumer) noexcept {
  return summarizeSubpassFeed(producer, consumer).feedsRt;
}

// Resource read/write footprint extracted from a ChunkPassDag::DagEvent for
// dependency-safe pass scheduling and TBDR subpass fusion.
struct PassResourceFootprint {
  static constexpr std::size_t kMaxWrites = 5u;  // up to 4 color RTs + 1 DS
  static constexpr std::size_t kMaxReads = 25u;  // up to 20 sampled + 4 loaded RTs + 1 loaded DS

  std::array<std::uint64_t, kMaxWrites> writes{};
  std::uint8_t writeCount = 0u;
  std::array<std::uint64_t, kMaxReads> reads{};
  std::uint8_t readCount = 0u;
  bool readsAll = false;
  bool isOpaqueBarrier = false;

  void addWrite(std::uint64_t owningId) noexcept {
    if (owningId == 0u) return;
    for (std::uint8_t i = 0u; i < writeCount; ++i) {
      if (writes[i] == owningId) return;
    }
    if (writeCount < kMaxWrites) {
      writes[writeCount++] = owningId;
    }
  }

  void addRead(std::uint64_t owningId) noexcept {
    if (owningId == 0u) return;
    for (std::uint8_t i = 0u; i < readCount; ++i) {
      if (reads[i] == owningId) return;
    }
    if (readCount < kMaxReads) {
      reads[readCount++] = owningId;
    }
  }

  bool writesResource(std::uint64_t owningId) const noexcept {
    if (owningId == 0u) return false;
    for (std::uint8_t i = 0u; i < writeCount; ++i) {
      if (writes[i] == owningId) return true;
    }
    return false;
  }

  bool readsResource(std::uint64_t owningId) const noexcept {
    if (owningId == 0u) return false;
    if (readsAll) return true;
    for (std::uint8_t i = 0u; i < readCount; ++i) {
      if (reads[i] == owningId) return true;
    }
    return false;
  }
};

inline PassResourceFootprint extractPassFootprint(const ChunkPassDag::DagEvent& ev) noexcept {
  PassResourceFootprint fp{};
  if (ev.kind != ChunkPassDag::EventKind::Pass || ev.hitQuery || ev.hasInPassClear ||
      ev.isLookahead || ev.openAtChunkEnd || ev.splitByPerN) {
    fp.isOpaqueBarrier = true;
    fp.readsAll = true;
    return fp;
  }

  fp.readsAll = ev.readsAllTextures;
  for (std::size_t s = 0u; s < ev.rtHandles.size(); ++s) {
    if (ev.rtHandles[s] == 0u) continue;
    const std::uint64_t id = (ev.rtOwningTex[s] != 0u) ? ev.rtOwningTex[s] : ev.rtHandles[s];
    fp.addWrite(id);
    if ((ev.pendingClearAspects & 1u) == 0u) {
      fp.addRead(id);
    }
  }
  if (ev.dsHandle != 0u) {
    const std::uint64_t dsId = (ev.dsOwningTex != 0u) ? ev.dsOwningTex : ev.dsHandle;
    if (ev.writesDepth || ev.writesStencil || (ev.pendingClearAspects & (2u | 4u)) != 0u) {
      fp.addWrite(dsId);
    }
    if ((ev.usesDepth && (ev.pendingClearAspects & 2u) == 0u) ||
        (ev.usesStencil && (ev.pendingClearAspects & 4u) == 0u)) {
      fp.addRead(dsId);
    }
  }
  for (std::uint8_t k = 0u; k < ev.sampledTexCount && k < ev.sampledTexIds.size(); ++k) {
    fp.addRead(ev.sampledTexIds[k]);
  }
  return fp;
}

// Returns true iff two passes conflict via RAW, WAR, or WAW hazard (or either is opaque).
inline bool passesHaveHazard(const PassResourceFootprint& earlier,
                             const PassResourceFootprint& later) noexcept {
  if (earlier.isOpaqueBarrier || later.isOpaqueBarrier) return true;
  if (earlier.readsAll && later.writeCount > 0u) return true;
  if (later.readsAll && earlier.writeCount > 0u) return true;

  // RAW: earlier writes R, later reads R.
  for (std::uint8_t i = 0u; i < earlier.writeCount; ++i) {
    if (later.readsResource(earlier.writes[i])) return true;
    // WAW: earlier writes R, later writes R.
    if (later.writesResource(earlier.writes[i])) return true;
  }
  // WAR: earlier reads R, later writes R.
  for (std::uint8_t i = 0u; i < later.writeCount; ++i) {
    if (earlier.readsResource(later.writes[i])) return true;
  }
  return false;
}

// Returns true when `ev` is a self-contained shadow / depth-only pass eligible
// for hoisting ahead of independent earlier passes (or out from between two passes
// sharing the same main RT+DS).
inline bool isShadowOrDepthOnlyPass(const ChunkPassDag::DagEvent& ev) noexcept {
  if (ev.kind != ChunkPassDag::EventKind::Pass || ev.hitQuery || ev.hasInPassClear ||
      ev.readsAllTextures || ev.isLookahead || ev.openAtChunkEnd || ev.splitByPerN) {
    return false;
  }
  std::uint32_t rtCount = 0u;
  for (std::uint64_t rtH : ev.rtHandles) {
    if (rtH != 0u) ++rtCount;
  }
  // Pure depth-only shadow / Z-prepass (0 color RTs, writes depth).
  return ev.dsHandle != 0u && ev.writesDepth && rtCount == 0u;
}

enum class PassScheduleMode : std::uint8_t {
  ShadowHoistOnly = 0u,
  Full = 1u,
};

struct PassReorderPlan {
  static constexpr std::size_t kMaxEvents = ChunkPassDag::kMaxEvents;

  std::array<std::uint16_t, kMaxEvents> order{};
  std::uint32_t count = 0u;
  std::uint32_t hoistedPassCount = 0u;
  std::uint32_t coalescedSplitCount = 0u;
  std::uint32_t reorderedPassCount = 0u;
  std::uint32_t fusionUnlockedPairCount = 0u;
};

inline PassReorderPlan makeIdentityReorderPlan(std::uint32_t n) noexcept {
  PassReorderPlan plan{};
  plan.count = n;
  for (std::uint32_t i = 0u; i < n; ++i) {
    plan.order[i] = static_cast<std::uint16_t>(i);
  }
  return plan;
}

inline bool isNonIdentityPlan(const PassReorderPlan& plan, std::uint32_t n) noexcept {
  if (plan.count != n) return false;
  for (std::uint32_t i = 0u; i < n; ++i) {
    if (plan.order[i] != i) return true;
  }
  return false;
}

namespace scheduler_detail {

inline bool isNonOpaquePassEvent(const ChunkPassDag::DagEvent& ev) noexcept {
  return ev.kind == ChunkPassDag::EventKind::Pass && !ev.hitQuery && !ev.hasInPassClear &&
         !ev.isLookahead && !ev.splitByPerN;
}

inline std::array<std::uint64_t, 4> effectiveBoundRtHandles(
    const ChunkPassDag::DagEvent& ev) noexcept {
  std::array<std::uint64_t, 4> out{};
  for (std::size_t s = 0u; s < out.size(); ++s) {
    out[s] = (ev.boundRtHandles[s] != 0u) ? ev.boundRtHandles[s] : ev.rtHandles[s];
  }
  return out;
}

inline bool sameRtDsSrgbTargets(const ChunkPassDag::DagEvent& a,
                                const ChunkPassDag::DagEvent& b) noexcept {
  if (a.kind != ChunkPassDag::EventKind::Pass || b.kind != ChunkPassDag::EventKind::Pass) {
    return false;
  }
  return effectiveBoundRtHandles(a) == effectiveBoundRtHandles(b) && a.dsHandle == b.dsHandle &&
         a.srgbWriteEnable == b.srgbWriteEnable;
}

inline bool sameRtDsTargetsOnly(const ChunkPassDag::DagEvent& a,
                                const ChunkPassDag::DagEvent& b) noexcept {
  if (a.kind != ChunkPassDag::EventKind::Pass || b.kind != ChunkPassDag::EventKind::Pass) {
    return false;
  }
  return effectiveBoundRtHandles(a) == effectiveBoundRtHandles(b) && a.dsHandle == b.dsHandle;
}

struct AttachmentOwnerSet {
  static constexpr std::size_t kMaxOwners = 64u;
  std::array<std::uint64_t, kMaxOwners> ids{};
  std::uint8_t count = 0u;
  bool overflow = false;

  void add(std::uint64_t id) noexcept {
    if (id == 0u || overflow) return;
    for (std::uint8_t i = 0u; i < count; ++i) {
      if (ids[i] == id) return;
    }
    if (count < kMaxOwners) {
      ids[count++] = id;
    } else {
      overflow = true;
    }
  }

  void addEventAttachments(const ChunkPassDag::DagEvent& ev) noexcept {
    for (std::size_t s = 0u; s < ev.rtHandles.size(); ++s) {
      if (ev.rtHandles[s] == 0u) continue;
      add((ev.rtOwningTex[s] != 0u) ? ev.rtOwningTex[s] : ev.rtHandles[s]);
    }
    if (ev.dsHandle != 0u) {
      add((ev.dsOwningTex != 0u) ? ev.dsOwningTex : ev.dsHandle);
    }
  }

  bool empty() const noexcept { return count == 0u && !overflow; }

  bool eventHasSelfRawHazard(const ChunkPassDag::DagEvent& ev) const noexcept {
    if (empty()) return false;
    if (ev.readsAllTextures || overflow) return true;
    for (std::uint8_t k = 0u; k < ev.sampledTexCount && k < ev.sampledTexIds.size(); ++k) {
      const std::uint64_t sid = ev.sampledTexIds[k];
      if (sid == 0u) continue;
      for (std::uint8_t i = 0u; i < count; ++i) {
        if (ids[i] == sid) return true;
      }
    }
    return false;
  }
};

inline bool isFusionPairStaticallyCompatible(const ChunkPassDag::DagEvent& prod,
                                             const ChunkPassDag::DagEvent& cons,
                                             const PassResourceFootprint& prodFp,
                                             const PassResourceFootprint& consFp) noexcept {
  if (prodFp.isOpaqueBarrier || consFp.isOpaqueBarrier) return false;
  if (prod.srgbWriteEnable || cons.srgbWriteEnable) return false;
  if (prod.readsAllTextures || cons.readsAllTextures) return false;
  if (prod.dsHandle != 0u && cons.dsHandle != 0u && prod.dsHandle != cons.dsHandle) return false;
  return subpassFeedsTexture(prod, cons);
}

inline std::uint32_t countNaiveGroups(std::span<const ChunkPassDag::DagEvent> events,
                                      std::span<const std::uint16_t> order,
                                      std::uint32_t n) noexcept {
  if (n == 0u) return 0u;
  std::uint32_t groups = 1u;
  AttachmentOwnerSet owners{};
  owners.addEventAttachments(events[order[0]]);
  for (std::uint32_t pos = 1u; pos < n; ++pos) {
    const std::uint16_t prevOrig = order[pos - 1u];
    const std::uint16_t curOrig = order[pos];
    const auto& prevEv = events[prevOrig];
    const auto& curEv = events[curOrig];
    const bool prevValid = isNonOpaquePassEvent(prevEv) && !prevEv.openAtChunkEnd;
    const bool curValid = isNonOpaquePassEvent(curEv);
    const bool canMerge = generated::tbdrCanCoalesceScheduledPair(
        prevValid, curValid, sameRtDsTargetsOnly(prevEv, curEv),
        prevEv.srgbWriteEnable == curEv.srgbWriteEnable, prevOrig < curOrig,
        curEv.pendingClearAspects != 0u, owners.eventHasSelfRawHazard(curEv), false);
    if (canMerge) {
      owners.addEventAttachments(curEv);
    } else {
      ++groups;
      owners = {};
      owners.addEventAttachments(curEv);
    }
  }
  return groups;
}

}  // namespace scheduler_detail

// ---------------------------------------------------------------------------
// Untrusted Heuristic Scheduler (NEVER trusted for correctness)
// ---------------------------------------------------------------------------
// Proposes a pass permutation using three heuristics:
//   Phase 1: Shadow / depth-only hoisting ahead of independent earlier passes.
//   Phase 2 (Full): Same-target (RT[0..3], DS, srgbWriteEnable) clustering.
//   Phase 3 (Full + fusion): Producer->consumer adjacency unlock for TBDR subpass
//     fusion (tries hoisting producer forward first to avoid inverted tails and
//     preserve store-eliding fusion, then falls back to moving consumer earlier).
//
// All proposals MUST pass `certifyPassSchedule()` before execution.
inline PassReorderPlan proposeTbdrPassSchedule(std::span<const ChunkPassDag::DagEvent> events,
                                               PassScheduleMode mode = PassScheduleMode::Full,
                                               bool enableFusionAdjacency = true) noexcept {
  const std::uint32_t n =
      static_cast<std::uint32_t>(std::min<std::size_t>(events.size(), PassReorderPlan::kMaxEvents));
  PassReorderPlan plan = makeIdentityReorderPlan(n);
  if (n < 2u) return plan;

  if (mode == PassScheduleMode::ShadowHoistOnly) {
    // Only a later shadow pass can move. Preserve the identity plan without
    // building resource footprints for color-only islands or a leading shadow.
    std::uint32_t firstCandidate = 1u;
    while (firstCandidate < n && !isShadowOrDepthOnlyPass(events[firstCandidate])) {
      ++firstCandidate;
    }
    if (firstCandidate >= n) return plan;

    std::array<PassResourceFootprint, PassReorderPlan::kMaxEvents> footprints{};
    for (std::uint32_t i = 0u; i < n; ++i) {
      footprints[i] = extractPassFootprint(events[i]);
    }

    for (std::uint32_t pos = firstCandidate; pos < n; ++pos) {
      const std::uint16_t origIdx = plan.order[pos];
      const auto& ev = events[origIdx];
      if (!isShadowOrDepthOnlyPass(ev)) continue;

      std::uint32_t dest = pos;
      while (dest > 0u) {
        const std::uint16_t prevOrig = plan.order[dest - 1u];
        if (passesHaveHazard(footprints[prevOrig], footprints[origIdx])) {
          break;
        }
        if (isShadowOrDepthOnlyPass(events[prevOrig])) {
          break;
        }
        --dest;
      }

      if (dest < pos) {
        const bool bridgedSameTargets =
            (pos + 1u < n) &&
            scheduler_detail::sameRtDsTargetsOnly(events[plan.order[pos - 1u]],
                                                  events[plan.order[pos + 1u]]) &&
            !scheduler_detail::sameRtDsTargetsOnly(events[plan.order[pos - 1u]], ev);

        for (std::uint32_t k = pos; k > dest; --k) {
          plan.order[k] = plan.order[k - 1u];
        }
        plan.order[dest] = origIdx;
        ++plan.hoistedPassCount;
        ++plan.reorderedPassCount;
        if (bridgedSameTargets) {
          ++plan.coalescedSplitCount;
        }
      }
    }
    return plan;
  }

  // Fast pre-scan: avoid footprint extraction when no heuristic can trigger.
  bool anyShadowCandidate = false;
  for (std::uint32_t i = 1u; i < n; ++i) {
    if (isShadowOrDepthOnlyPass(events[i])) {
      anyShadowCandidate = true;
      break;
    }
  }
  bool anyClusterCandidate = false;
  bool anyNonAdjFeed = false;
  if (!anyShadowCandidate && n >= 3u) {
    for (std::uint32_t j = 2u; j < n && (!anyClusterCandidate || !anyNonAdjFeed); ++j) {
      if (!scheduler_detail::isNonOpaquePassEvent(events[j])) continue;
      for (std::uint32_t i = 0u; i + 1u < j; ++i) {
        if (!scheduler_detail::isNonOpaquePassEvent(events[i])) continue;
        if (!anyClusterCandidate && events[j].pendingClearAspects == 0u &&
            scheduler_detail::sameRtDsSrgbTargets(events[i], events[j]) &&
            !scheduler_detail::sameRtDsSrgbTargets(events[j - 1u], events[j])) {
          anyClusterCandidate = true;
        }
        if (enableFusionAdjacency && !anyNonAdjFeed && subpassFeedsTexture(events[i], events[j]) &&
            !subpassFeedsTexture(events[j - 1u], events[j])) {
          anyNonAdjFeed = true;
        }
      }
    }
    if (!anyClusterCandidate && !anyNonAdjFeed) return plan;
  } else if (!anyShadowCandidate) {
    return plan;
  }

  std::array<PassResourceFootprint, PassReorderPlan::kMaxEvents> footprints{};
  for (std::uint32_t i = 0u; i < n; ++i) {
    footprints[i] = extractPassFootprint(events[i]);
  }

  // Phase 1: Shadow / depth-only hoisting.
  for (std::uint32_t pos = 1u; pos < n; ++pos) {
    const std::uint16_t origIdx = plan.order[pos];
    const auto& ev = events[origIdx];
    if (!isShadowOrDepthOnlyPass(ev)) continue;

    std::uint32_t dest = pos;
    while (dest > 0u) {
      const std::uint16_t prevOrig = plan.order[dest - 1u];
      if (passesHaveHazard(footprints[prevOrig], footprints[origIdx])) break;
      if (isShadowOrDepthOnlyPass(events[prevOrig])) break;
      --dest;
    }
    if (dest < pos) {
      for (std::uint32_t k = pos; k > dest; --k) {
        plan.order[k] = plan.order[k - 1u];
      }
      plan.order[dest] = origIdx;
      ++plan.hoistedPassCount;
      ++plan.reorderedPassCount;
    }
  }

  // Phase 2: Same-target (RT[0..3], DS, srgbWriteEnable) clustering.
  for (std::uint32_t pos = 2u; pos < n; ++pos) {
    const std::uint16_t origIdx = plan.order[pos];
    const auto& ev = events[origIdx];
    if (footprints[origIdx].isOpaqueBarrier || ev.pendingClearAspects != 0u ||
        isShadowOrDepthOnlyPass(ev)) {
      continue;
    }
    if (scheduler_detail::sameRtDsSrgbTargets(events[plan.order[pos - 1u]], ev)) {
      continue;
    }
    for (std::uint32_t step = pos - 1u; step > 0u; --step) {
      const std::uint32_t k = step - 1u;
      const std::uint16_t candOrig = plan.order[k];
      const auto& candEv = events[candOrig];
      if (candOrig >= origIdx || footprints[candOrig].isOpaqueBarrier) continue;
      if (!scheduler_detail::sameRtDsSrgbTargets(candEv, ev)) continue;

      scheduler_detail::AttachmentOwnerSet candOwners{};
      candOwners.addEventAttachments(candEv);
      if (candOwners.eventHasSelfRawHazard(ev)) continue;

      bool hazardFree = true;
      for (std::uint32_t m = k + 1u; m < pos; ++m) {
        if (passesHaveHazard(footprints[plan.order[m]], footprints[origIdx])) {
          hazardFree = false;
          break;
        }
      }
      if (!hazardFree) continue;

      for (std::uint32_t m = pos; m > k + 1u; --m) {
        plan.order[m] = plan.order[m - 1u];
      }
      plan.order[k + 1u] = origIdx;
      ++plan.reorderedPassCount;
      break;
    }
  }

  // Phase 3: Producer->consumer adjacency unlock for TBDR subpass fusion.
  if (enableFusionAdjacency) {
    for (std::uint32_t pos = 2u; pos < n; ++pos) {
      const std::uint16_t consOrig = plan.order[pos];
      const auto& consEv = events[consOrig];
      if (footprints[consOrig].isOpaqueBarrier || consEv.srgbWriteEnable ||
          consEv.readsAllTextures) {
        continue;
      }
      if (subpassFeedsTexture(events[plan.order[pos - 1u]], consEv)) continue;
      if (scheduler_detail::sameRtDsSrgbTargets(events[plan.order[pos - 1u]], consEv) &&
          consEv.pendingClearAspects == 0u) {
        continue;
      }
      for (std::uint32_t step = pos - 1u; step > 0u; --step) {
        const std::uint32_t k = step - 1u;
        const std::uint16_t prodOrig = plan.order[k];
        const auto& prodEv = events[prodOrig];
        if (!scheduler_detail::isFusionPairStaticallyCompatible(prodEv, consEv,
                                                                footprints[prodOrig],
                                                                footprints[consOrig])) {
          continue;
        }
        const auto& nextEv = events[plan.order[k + 1u]];
        if (scheduler_detail::sameRtDsSrgbTargets(prodEv, nextEv) ||
            subpassFeedsTexture(prodEv, nextEv)) {
          continue;
        }

        // Move 3b first: advance producer to `pos - 1` (avoids inverted tail after
        // the fused consumer so intermediate RT store elision remains eligible).
        bool canAdvanceProd =
            (k == 0u || !scheduler_detail::sameRtDsSrgbTargets(events[plan.order[k - 1u]], prodEv));
        if (canAdvanceProd) {
          for (std::uint32_t m = k + 1u; m < pos; ++m) {
            if (passesHaveHazard(footprints[prodOrig], footprints[plan.order[m]])) {
              canAdvanceProd = false;
              break;
            }
          }
        }
        if (canAdvanceProd) {
          for (std::uint32_t m = k; m + 1u < pos; ++m) {
            plan.order[m] = plan.order[m + 1u];
          }
          plan.order[pos - 1u] = prodOrig;
          ++plan.reorderedPassCount;
          ++plan.fusionUnlockedPairCount;
          break;
        }

        // Move 3a fallback: pull consumer backward to `k + 1` right after producer.
        bool canPullCons = true;
        for (std::uint32_t m = k + 1u; m < pos; ++m) {
          if (passesHaveHazard(footprints[plan.order[m]], footprints[consOrig])) {
            canPullCons = false;
            break;
          }
        }
        if (canPullCons) {
          for (std::uint32_t m = pos; m > k + 1u; --m) {
            plan.order[m] = plan.order[m - 1u];
          }
          plan.order[k + 1u] = consOrig;
          ++plan.reorderedPassCount;
          ++plan.fusionUnlockedPairCount;
          break;
        }
      }
    }
  }

  if (plan.reorderedPassCount > 0u) {
    const auto idPlan = makeIdentityReorderPlan(n);
    const std::uint32_t idGroups =
        scheduler_detail::countNaiveGroups(events, idPlan.order, n);
    const std::uint32_t newGroups =
        scheduler_detail::countNaiveGroups(events, plan.order, n);
    plan.coalescedSplitCount = (idGroups > newGroups) ? (idGroups - newGroups) : 0u;
  }
  return plan;
}

// Backwards-compatible shadow-only hoisting entry point.
inline PassReorderPlan planShadowPassHoist(
    std::span<const ChunkPassDag::DagEvent> events) noexcept {
  return proposeTbdrPassSchedule(events, PassScheduleMode::ShadowHoistOnly, false);
}

// ---------------------------------------------------------------------------
// Certified Safety Boundary (TCB — bound to Lean 4 & TLA+)
// ---------------------------------------------------------------------------

// Independently verifies that `plan` is a valid permutation of `0..events.size()-1`
// and that EVERY inverted pair (i < j in original order, placed j before i in plan)
// has strictly zero RAW/WAR/WAW or opaque hazards.
inline bool verifyPassReorderSafety(std::span<const ChunkPassDag::DagEvent> events,
                                    const PassReorderPlan& plan) noexcept {
  const std::uint32_t n =
      static_cast<std::uint32_t>(std::min<std::size_t>(events.size(), PassReorderPlan::kMaxEvents));
  if (plan.count != n) return false;

  std::array<bool, PassReorderPlan::kMaxEvents> seen{};
  std::array<std::uint32_t, PassReorderPlan::kMaxEvents> posOfOrig{};
  for (std::uint32_t p = 0u; p < n; ++p) {
    const std::uint16_t orig = plan.order[p];
    if (orig >= n || seen[orig]) return false;
    seen[orig] = true;
    posOfOrig[orig] = p;
  }

  std::array<PassResourceFootprint, PassReorderPlan::kMaxEvents> footprints{};
  for (std::uint32_t i = 0u; i < n; ++i) {
    footprints[i] = extractPassFootprint(events[i]);
  }

  for (std::uint32_t earlier = 0u; earlier < n; ++earlier) {
    for (std::uint32_t later = earlier + 1u; later < n; ++later) {
      if (posOfOrig[later] < posOfOrig[earlier]) {
        if (passesHaveHazard(footprints[earlier], footprints[later])) {
          return false;
        }
      }
    }
  }
  return true;
}

struct IslandSchedulePolicy {
  bool hasUmaConst = false;
  bool hasSharedUp = false;
  bool hasInOrderUpload = false;
  bool hasUmaRing = false;
  bool atomicSingleCb = false;
};

struct CertifiedPhysicalPassGroup {
  std::uint16_t beginPos = 0u;
  std::uint16_t endPos = 0u;
  bool hasInvertedTail = false;
  PassDagHints hints{};
};

struct CertifiedPassSchedule {
  static constexpr std::size_t kMaxEvents = ChunkPassDag::kMaxEvents;

  std::array<std::uint16_t, kMaxEvents> order{};
  std::array<CertifiedPhysicalPassGroup, kMaxEvents> groups{};
  std::uint32_t eventCount = 0u;
  std::uint32_t groupCount = 0u;
  bool isReordered = false;
  std::uint32_t hoistedShadowPassCount = 0u;
  std::uint32_t coalescedSplitCount = 0u;
  std::uint32_t reorderedPassCount = 0u;
  std::uint32_t fusionUnlockedPairCount = 0u;

  const CertifiedPhysicalPassGroup* findGroupForPos(std::uint32_t pos) const noexcept {
    for (std::uint32_t g = 0u; g < groupCount; ++g) {
      if (pos >= groups[g].beginPos && pos < groups[g].endPos) {
        return &groups[g];
      }
    }
    return nullptr;
  }
};

inline CertifiedPhysicalPassGroup synthesizePhysicalGroupHints(
    std::span<const ChunkPassDag::DagEvent> events,
    std::span<const std::uint16_t> order, std::uint32_t eventCount,
    std::uint32_t gBegin, std::uint32_t gEnd) noexcept {
  CertifiedPhysicalPassGroup grp{};
  grp.beginPos = static_cast<std::uint16_t>(gBegin);
  grp.endPos = static_cast<std::uint16_t>(gEnd);
  if (gBegin >= gEnd || gEnd > eventCount) return grp;

  const std::uint16_t tailOrig = order[gEnd - 1u];
  const auto& tailEv = events[tailOrig];
  bool hasInvertedTail = false;
  for (std::uint32_t tp = gEnd; tp < eventCount && !hasInvertedTail; ++tp) {
    if (order[tp] < tailOrig) {
      hasInvertedTail = true;
    } else {
      for (std::uint32_t m = gBegin; m < gEnd; ++m) {
        if (order[tp] < order[m]) {
          hasInvertedTail = true;
          break;
        }
      }
    }
  }
  grp.hasInvertedTail = hasInvertedTail;

  PassDagHints merged{};
  bool allValid = true;
  std::uint8_t colorWrittenMask = 0u;
  bool usesDepth = false;
  bool usesStencil = false;
  bool writesDepth = false;
  bool writesStencil = false;
  bool readsAll = false;
  bool hasVsSample = false;
  bool hasQuery = false;
  std::uint8_t sampledCount = 0u;
  std::array<std::uint64_t, 20> sampledIds{};

  for (std::uint32_t p = gBegin; p < gEnd; ++p) {
    const auto& ev = events[order[p]];
    allValid = allValid && ev.hints.valid;
    colorWrittenMask |= ev.colorWrittenMask;
    usesDepth = usesDepth || ev.usesDepth;
    usesStencil = usesStencil || ev.usesStencil;
    writesDepth = writesDepth || ev.writesDepth;
    writesStencil = writesStencil || ev.writesStencil;
    readsAll = readsAll || ev.readsAllTextures;
    hasVsSample = hasVsSample || ev.hasVertexSampledTex;
    hasQuery = hasQuery || ev.hitQuery;
    for (std::uint8_t k = 0u; k < ev.sampledTexCount && k < ev.sampledTexIds.size(); ++k) {
      ChunkPassDag::insertSampledTextureId(sampledIds, sampledCount, readsAll,
                                           ev.sampledTexIds[k]);
    }
  }

  const bool tailDsInactive = tailEv.dsHandle != 0u && !tailEv.usesDepth && !tailEv.usesStencil &&
                              !tailEv.writesDepth && !tailEv.writesStencil;
  const auto finalized = generated::tbdrFinalizeGroupStoreHints(
      allValid, hasInvertedTail, tailEv.hints.colorDiscardMask,
      tailDsInactive ? 0u : tailEv.hints.dsDiscardMask, tailEv.hints.deferColorStoreMask,
      tailDsInactive ? false : tailEv.hints.deferDsStore, tailEv.openAtChunkEnd);

  merged.valid = allValid;
  merged.colorWrittenMask = colorWrittenMask;
  merged.passUsesDepth = usesDepth;
  merged.passUsesStencil = usesStencil;
  merged.passWritesDepth = writesDepth;
  merged.passWritesStencil = writesStencil;
  merged.readsAllTextures = readsAll;
  merged.hasVertexSampledTex = hasVsSample;
  merged.hasQuery = hasQuery;
  merged.srgbWriteEnable = tailEv.srgbWriteEnable;
  merged.sampledTexCount = sampledCount;
  merged.sampledTexIds = sampledIds;
  merged.colorDiscardMask = finalized.colorDiscardMask;
  merged.dsDiscardMask = finalized.dsDiscardMask;
  merged.deferColorStoreMask = finalized.deferColorStoreMask;
  merged.deferDsStore = finalized.deferDsStore;
  merged.openAtChunkEnd = finalized.openAtChunkEnd;

  // TbdrPassScheduleRefinement / ReorderValidator invariant.
  DXMT9_ASSERT(!hasInvertedTail ||
               (merged.colorDiscardMask == 0u && merged.dsDiscardMask == 0u &&
                merged.deferColorStoreMask == 0u && !merged.deferDsStore &&
                !merged.openAtChunkEnd));
  grp.hints = merged;
  return grp;
}

inline CertifiedPassSchedule certifyPassOrder(std::span<const ChunkPassDag::DagEvent> events,
                                              const PassReorderPlan& proposal,
                                              const IslandSchedulePolicy& policy) noexcept {
  const std::uint32_t n =
      static_cast<std::uint32_t>(std::min<std::size_t>(events.size(), PassReorderPlan::kMaxEvents));
  CertifiedPassSchedule out{};
  out.eventCount = n;
  for (std::uint32_t i = 0u; i < n; ++i) {
    out.order[i] = static_cast<std::uint16_t>(i);
  }
  if (n == 0u) return out;

  const bool proposalDiffers = isNonIdentityPlan(proposal, n);
  const bool policyAllows = generated::tbdrAllowIslandSchedule(
      policy.hasUmaConst, policy.hasSharedUp, policy.hasInOrderUpload, policy.hasUmaRing,
      policy.atomicSingleCb);
  if (proposalDiffers && policyAllows && verifyPassReorderSafety(events, proposal)) {
    for (std::uint32_t i = 0u; i < n; ++i) {
      out.order[i] = proposal.order[i];
    }
    out.isReordered = true;
    // Compute telemetry strictly from the verified permutation rather than
    // trusting counters populated by the untrusted scheduler proposal.
    for (std::uint32_t p = 0u; p < n; ++p) {
      const std::uint16_t orig = out.order[p];
      if (orig != p) ++out.reorderedPassCount;
      if (isShadowOrDepthOnlyPass(events[orig]) && p < orig) {
        ++out.hoistedShadowPassCount;
      }
      if (p + 1u < n) {
        const std::uint16_t nextOrig = out.order[p + 1u];
        if (orig + 1u != nextOrig && subpassFeedsTexture(events[orig], events[nextOrig])) {
          ++out.fusionUnlockedPairCount;
        }
      }
    }
  }
  return out;
}

inline void certifyPassGroups(std::span<const ChunkPassDag::DagEvent> events,
                              CertifiedPassSchedule& out,
                              std::span<const bool> segHasClearBits = {},
                              bool fusionEnabled = true) noexcept {
  const std::uint32_t n = out.eventCount;
  out.groupCount = 0u;
  out.coalescedSplitCount = 0u;
  if (n == 0u) return;

  auto hasClearAt = [&](std::uint16_t origIdx) noexcept -> bool {
    if (events[origIdx].pendingClearAspects != 0u || events[origIdx].hasInPassClear) return true;
    return origIdx < segHasClearBits.size() && segHasClearBits[origIdx];
  };

  auto partitionIntoGroups = [&](std::span<const std::uint16_t> ord,
                                 std::array<CertifiedPhysicalPassGroup,
                                            CertifiedPassSchedule::kMaxEvents>* outGroups) noexcept
      -> std::uint32_t {
    std::uint32_t gCount = 0u;
    std::uint32_t gBegin = 0u;
    while (gBegin < n) {
      std::uint32_t gEnd = gBegin + 1u;
      scheduler_detail::AttachmentOwnerSet owners{};
      owners.addEventAttachments(events[ord[gBegin]]);
      while (gEnd < n) {
        const std::uint16_t prevOrig = ord[gEnd - 1u];
        const std::uint16_t curOrig = ord[gEnd];
        const auto& prevEv = events[prevOrig];
        const auto& curEv = events[curOrig];
        const bool prevValid = scheduler_detail::isNonOpaquePassEvent(prevEv) &&
                               !prevEv.openAtChunkEnd;
        const bool curValid = scheduler_detail::isNonOpaquePassEvent(curEv);
        const bool fusionEdge =
            fusionEnabled &&
            (subpassFeedsTexture(prevEv, curEv) ||
             (gEnd + 1u < n && subpassFeedsTexture(curEv, events[ord[gEnd + 1u]])));
        if (!generated::tbdrCanCoalesceScheduledPair(
                prevValid, curValid, scheduler_detail::sameRtDsTargetsOnly(prevEv, curEv),
                prevEv.srgbWriteEnable == curEv.srgbWriteEnable, prevOrig < curOrig,
                hasClearAt(curOrig), owners.eventHasSelfRawHazard(curEv), fusionEdge)) {
          break;
        }
        owners.addEventAttachments(curEv);
        ++gEnd;
      }
      if (outGroups != nullptr) {
        (*outGroups)[gCount] = synthesizePhysicalGroupHints(events, ord, n, gBegin, gEnd);
      }
      ++gCount;
      gBegin = gEnd;
    }
    return gCount;
  };

  out.groupCount = partitionIntoGroups(out.order, &out.groups);
  if (out.isReordered) {
    std::array<std::uint16_t, CertifiedPassSchedule::kMaxEvents> identityOrder{};
    for (std::uint32_t i = 0u; i < n; ++i) {
      identityOrder[i] = static_cast<std::uint16_t>(i);
    }
    const std::uint32_t idGroupCount = partitionIntoGroups(identityOrder, nullptr);
    out.coalescedSplitCount =
        (idGroupCount > out.groupCount) ? (idGroupCount - out.groupCount) : 0u;
  }
}

inline CertifiedPassSchedule certifyPassSchedule(
    std::span<const ChunkPassDag::DagEvent> events, const PassReorderPlan& proposal,
    const IslandSchedulePolicy& policy, std::span<const bool> segHasClearBits = {},
    bool fusionEnabled = true) noexcept {
  auto out = certifyPassOrder(events, proposal, policy);
  certifyPassGroups(events, out, segHasClearBits, fusionEnabled);
  return out;
}

}  // namespace dxmt9::direct_wire
