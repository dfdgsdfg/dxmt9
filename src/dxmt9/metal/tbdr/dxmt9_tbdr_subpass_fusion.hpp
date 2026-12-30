#pragma once

// @formal-binding: domain=pass_lowering lean=Dxmt9TbdrValidator.FusionValidator tla=formal/tla/direct_wire/PassStoreElisionRefinement.tla

#include "d3d9_uma_const_ring.hpp"
#include "metal/tbdr/dxmt9_chunk_pass_dag.hpp"
#include "metal/generated/dxmt9_tbdr_pass_tables.generated.hpp"
#include "metal_base/generated/dxmt9_state_tables.generated.hpp"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>

namespace dxmt9::direct_wire {

// Resource read/write footprint extracted from a ChunkPassDag::DagEvent for
// dependency-safe pass reordering (shadow-map hoisting) and TBDR subpass fusion.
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
  if (ev.kind != ChunkPassDag::EventKind::Pass || ev.hitQuery || ev.isLookahead ||
      ev.openAtChunkEnd || ev.splitByPerN) {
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
  if (ev.kind != ChunkPassDag::EventKind::Pass || ev.hitQuery || ev.readsAllTextures ||
      ev.isLookahead || ev.openAtChunkEnd || ev.splitByPerN) {
    return false;
  }
  std::uint32_t rtCount = 0u;
  for (std::uint64_t rtH : ev.rtHandles) {
    if (rtH != 0u) ++rtCount;
  }
  // Pure depth-only shadow / Z-prepass (0 color RTs, writes depth).
  return ev.dsHandle != 0u && ev.writesDepth && rtCount == 0u;
}

struct PassReorderPlan {
  static constexpr std::size_t kMaxEvents = ChunkPassDag::kMaxEvents;

  std::array<std::uint16_t, kMaxEvents> order{};
  std::uint32_t count = 0u;
  std::uint32_t hoistedPassCount = 0u;
  std::uint32_t coalescedSplitCount = 0u;
};

// Computes a dependency-safe shadow-map pass hoisting schedule for `events`.
// Hoists independent shadow/depth-only passes as early as possible within a
// barrier-free segment to:
//   1. Unblock earlier GPU shadow rasterization overlap before consumer draws,
//   2. Coalesce same-RT+DS passes that were split by an interleaved shadow pass.
inline PassReorderPlan planShadowPassHoist(
    std::span<const ChunkPassDag::DagEvent> events) noexcept {
  PassReorderPlan plan{};
  const std::uint32_t n =
      static_cast<std::uint32_t>(std::min<std::size_t>(events.size(), PassReorderPlan::kMaxEvents));
  plan.count = n;
  for (std::uint32_t i = 0u; i < n; ++i) {
    plan.order[i] = static_cast<std::uint16_t>(i);
  }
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

  auto sameRtDsTargets = [](const ChunkPassDag::DagEvent& a,
                            const ChunkPassDag::DagEvent& b) noexcept -> bool {
    if (a.kind != ChunkPassDag::EventKind::Pass || b.kind != ChunkPassDag::EventKind::Pass) {
      return false;
    }
    return a.rtHandles == b.rtHandles && a.dsHandle == b.dsHandle;
  };

  for (std::uint32_t pos = firstCandidate; pos < n; ++pos) {
    const std::uint16_t origIdx = plan.order[pos];
    const auto& ev = events[origIdx];
    if (!isShadowOrDepthOnlyPass(ev)) continue;

    // Find the earliest position `dest` before `pos` such that `ev` has ZERO
    // RAW/WAR/WAW hazards with every event currently at `[dest, pos)`.
    std::uint32_t dest = pos;
    while (dest > 0u) {
      const std::uint16_t prevOrig = plan.order[dest - 1u];
      if (passesHaveHazard(footprints[prevOrig], footprints[origIdx])) {
        break;
      }
      // Do not hoist a shadow pass past another shadow pass (preserve deterministic order).
      if (isShadowOrDepthOnlyPass(events[prevOrig])) {
        break;
      }
      --dest;
    }

    if (dest < pos) {
      const bool bridgedSameTargets =
          (pos + 1u < n) &&
          sameRtDsTargets(events[plan.order[pos - 1u]], events[plan.order[pos + 1u]]) &&
          !sameRtDsTargets(events[plan.order[pos - 1u]], ev);

      for (std::uint32_t k = pos; k > dest; --k) {
        plan.order[k] = plan.order[k - 1u];
      }
      plan.order[dest] = origIdx;
      ++plan.hoistedPassCount;
      if (bridgedSameTargets) {
        ++plan.coalescedSplitCount;
      }
    }
  }
  return plan;
}

// Independently verifies that `plan` is a valid permutation of `0..events.size()-1`
// and that EVERY inverted pair (i < j in original order, placed j before i in plan)
// has strictly zero RAW/WAR/WAW hazards.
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

// ---------------------------------------------------------------------------
// Metal 4 Multi-RT (up to 4) x Multi-Subpass (up to 4) TBDR Fusion Planner
// ---------------------------------------------------------------------------
// Fuses consecutive producer->consumer passes (e.g. 2-pass post-process or
// 3-RT G-Buffer -> Lighting -> ToneMap) into a SINGLE Metal 4 render pass using
// `MTL4RenderPassDescriptor.supportColorAttachmentMapping = YES`,
// `MTL4RenderPipelineDescriptor.colorAttachmentMappingState = Inherited`, and
// `[MTL4RenderCommandEncoder setColorAttachmentMap:]`.
//
// Two bandwidth-saving modes (both proven bit-exact):
//   1. Store-Eliding Fusion (`!physicalLiveAfterChain[p]`): intermediate RT gets
//      `MTLStoreActionDontCare` (eliminates DRAM write + DRAM read + pass split).
//   2. Store-Keeping Fusion (`physicalLiveAfterChain[p] == true`): intermediate RT
//      keeps `MTLStoreActionStore` and `write_mask = 0` on tile-read slots
//      (eliminates DRAM texture read + render-pass split + F->F barrier while
//      preserving exact DRAM contents for subsequent passes).
//
// Strict WAR alias guard: NO subpass may write a physical attachment whose
// owning texture was sampled externally by any earlier subpass (prevents
// ping-pong Metal render-target / sampled-texture aliasing).

static constexpr std::uint8_t kInvalidPhysicalAttachment = 0xffu;
static constexpr std::uint8_t kMaxPhysicalColorAttachments = 8u;

struct SubpassSurfaceMeta {
  std::uint64_t handle = 0u;
  std::uint64_t owningTex = 0u;
  std::uint32_t width = 0u;
  std::uint32_t height = 0u;
  std::uint8_t sampleCount = 1u;
  bool pixelAligned1To1Consumer =
      false;                      // proven 1:1 fullscreen UV sampling (no filter/neighborhood)
  bool liveAfterConsumer = true;  // true if any later pass/present/blit reads this texture
};

static constexpr std::uint8_t kMaxFusedSubpasses = 4u;
static constexpr std::uint8_t kMaxTileReadsPerSubpass = 4u;

struct MultiSubpassStageInput {
  ChunkPassDag::DagEvent pass{};
  std::array<SubpassSurfaceMeta, 4> rts{};
  std::array<std::uint64_t, kMaxTileReadsPerSubpass> tileReadOwningIds{};
  std::uint8_t tileReadCount = 0u;
  std::uint8_t clearAspects = 0u;
  bool readsOnlyPixelAligned1To1 = false;
  bool usesVertexSampleOnFused = false;
  bool hasSrgbWrite = false;
};

struct MultiSubpassFusionRequest {
  std::array<MultiSubpassStageInput, kMaxFusedSubpasses> stages{};
  std::uint8_t stageCount = 0u;
};

struct MultiSubpassFusionPlan {
  bool eligible = false;
  bool rejectedByWarAlias = false;
  std::uint8_t stageCount = 0u;
  std::uint8_t physicalColorCount = 0u;
  std::array<std::uint64_t, kMaxPhysicalColorAttachments> physicalRtHandles{};
  std::array<std::uint64_t, kMaxPhysicalColorAttachments> physicalOwningIds{};
  std::array<bool, kMaxPhysicalColorAttachments> physicalLiveAfterChain{};
  // Per-subpass logical [0..7] -> physical [0..7] color attachment mapping.
  std::array<std::array<std::uint8_t, kMaxPhysicalColorAttachments>, kMaxFusedSubpasses>
      logicalToPhysical{};
  // Per-subpass logical color slot assigned for each tile-read input [0..tileReadCount).
  std::array<std::array<std::uint8_t, kMaxTileReadsPerSubpass>, kMaxFusedSubpasses>
      tileReadLogicalSlot{};
  std::array<std::uint8_t, kMaxFusedSubpasses> tileReadCount{};
  // Physical color attachment bitmask consumed via on-chip tile memory `[[color(k)]]`.
  std::uint8_t consumedViaTilePhysicalMask = 0u;
  // Physical color attachment bitmask whose storeAction becomes MTLStoreActionDontCare.
  // Strictly a subset of `consumedViaTilePhysicalMask` with `!physicalLiveAfterChain[p]`.
  std::uint8_t elidedStorePhysicalMask = 0u;

  MultiSubpassFusionPlan() noexcept {
    for (auto& row : logicalToPhysical) {
      row.fill(kInvalidPhysicalAttachment);
    }
    for (auto& row : tileReadLogicalSlot) {
      row.fill(kInvalidPhysicalAttachment);
    }
  }
};

inline MultiSubpassFusionPlan planMultiSubpassTbdrFusion(
    const MultiSubpassFusionRequest& req) noexcept {
  MultiSubpassFusionPlan plan{};
  if (req.stageCount < 2u || req.stageCount > kMaxFusedSubpasses) {
    return plan;
  }

  std::uint32_t refW = 0u, refH = 0u;
  std::uint8_t refSamples = 0u;
  std::uint64_t refDs = 0u;
  std::uint64_t refDsOwningTex = 0u;

  auto findPhysicalByOwning = [&](std::uint64_t owningId) noexcept -> std::uint8_t {
    if (owningId == 0u) return kInvalidPhysicalAttachment;
    for (std::uint8_t p = 0u; p < plan.physicalColorCount; ++p) {
      if (plan.physicalOwningIds[p] == owningId) return p;
    }
    return kInvalidPhysicalAttachment;
  };

  auto assignPhysical = [&](std::uint64_t rtHandle, std::uint64_t owningId,
                            const SubpassSurfaceMeta& meta) noexcept -> std::uint8_t {
    if (rtHandle == 0u || owningId == 0u || meta.width == 0u || meta.height == 0u ||
        meta.sampleCount == 0u) {
      return kInvalidPhysicalAttachment;
    }
    if (refW == 0u) {
      refW = meta.width;
      refH = meta.height;
      refSamples = meta.sampleCount;
    } else if (meta.width != refW || meta.height != refH || meta.sampleCount != refSamples) {
      return kInvalidPhysicalAttachment;
    }
    for (std::uint8_t p = 0u; p < plan.physicalColorCount; ++p) {
      if (plan.physicalRtHandles[p] == rtHandle) {
        plan.physicalLiveAfterChain[p] = plan.physicalLiveAfterChain[p] || meta.liveAfterConsumer;
        return p;
      }
      if (plan.physicalOwningIds[p] == owningId) {
        return kInvalidPhysicalAttachment;  // distinct surface handles aliasing same owning tex
      }
    }
    if (plan.physicalColorCount >= kMaxPhysicalColorAttachments) {
      return kInvalidPhysicalAttachment;
    }
    const std::uint8_t slot = plan.physicalColorCount++;
    plan.physicalRtHandles[slot] = rtHandle;
    plan.physicalOwningIds[slot] = owningId;
    plan.physicalLiveAfterChain[slot] = meta.liveAfterConsumer;
    return slot;
  };

  std::uint8_t writtenByEarlierMask = 0u;
  std::uint8_t consumedViaTileMask = 0u;
  // Track external textures sampled by earlier subpasses to forbid WAR aliasing
  // (a later subpass writing a texture that an earlier subpass sampled externally).
  std::array<std::uint64_t, 64> earlierExternalSampled{};
  std::uint8_t earlierExternalSampledCount = 0u;
  auto wasSampledExternallyEarlier = [&](std::uint64_t owningId) noexcept -> bool {
    if (owningId == 0u) return false;
    for (std::uint8_t i = 0u; i < earlierExternalSampledCount; ++i) {
      if (earlierExternalSampled[i] == owningId) return true;
    }
    return false;
  };
  auto addExternalSample = [&](std::uint64_t owningId) noexcept -> bool {
    if (owningId == 0u) return true;
    if (wasSampledExternallyEarlier(owningId)) return true;
    if (earlierExternalSampledCount >= earlierExternalSampled.size()) return false;
    earlierExternalSampled[earlierExternalSampledCount++] = owningId;
    return true;
  };

  for (std::uint8_t sp = 0u; sp < req.stageCount; ++sp) {
    const auto& st = req.stages[sp];
    const auto& ev = st.pass;
    if (ev.kind != ChunkPassDag::EventKind::Pass || ev.hitQuery || ev.readsAllTextures ||
        ev.isLookahead || ev.splitByPerN || st.hasSrgbWrite ||
        (sp + 1u < req.stageCount && ev.openAtChunkEnd)) {
      return MultiSubpassFusionPlan{};
    }
    if (ev.dsHandle != 0u) {
      const std::uint64_t dsOwn = (ev.dsOwningTex != 0u) ? ev.dsOwningTex : ev.dsHandle;
      if (wasSampledExternallyEarlier(dsOwn)) {
        MultiSubpassFusionPlan warReject{};
        warReject.rejectedByWarAlias = true;
        return warReject;
      }
      if (refDs == 0u) {
        refDs = ev.dsHandle;
        refDsOwningTex = dsOwn;
      } else if (ev.dsHandle != refDs) {
        return MultiSubpassFusionPlan{};
      } else if ((st.clearAspects & 6u) != 0u) {
        // Cannot mid-pass clear a depth/stencil attachment already used by an
        // earlier subpass in the same fused Metal render pass.
        return MultiSubpassFusionPlan{};
      }
    }
    if (st.tileReadCount > kMaxTileReadsPerSubpass) {
      return MultiSubpassFusionPlan{};
    }
    if (sp == 0u && st.tileReadCount != 0u) {
      return MultiSubpassFusionPlan{};
    }
    if (sp > 0u) {
      if (st.tileReadCount == 0u || !st.readsOnlyPixelAligned1To1 || st.usesVertexSampleOnFused) {
        return MultiSubpassFusionPlan{};
      }
    }

    // Verify every sampled texture written by an earlier subpass is explicitly tile-read,
    // forbid sampling the attached shared DS inside the merged render pass, and record
    // external sampled textures for WAR alias checking against later subpasses.
    for (std::uint8_t k = 0u; k < ev.sampledTexCount && k < ev.sampledTexIds.size(); ++k) {
      const std::uint64_t sid = ev.sampledTexIds[k];
      if (refDsOwningTex != 0u && sid == refDsOwningTex) {
        return MultiSubpassFusionPlan{};
      }
      const std::uint8_t p = findPhysicalByOwning(sid);
      if (p != kInvalidPhysicalAttachment &&
          (writtenByEarlierMask & static_cast<std::uint8_t>(1u << p)) != 0u) {
        bool inTileReads = false;
        for (std::uint8_t r = 0u; r < st.tileReadCount; ++r) {
          if (st.tileReadOwningIds[r] == sid) {
            inTileReads = true;
            break;
          }
        }
        if (!inTileReads) {
          return MultiSubpassFusionPlan{};
        }
      } else {
        if (!addExternalSample(sid)) {
          return MultiSubpassFusionPlan{};
        }
      }
    }

    // Map this subpass's output RTs at logical slots 0..3.
    std::uint8_t stageWriteMask = 0u;
    std::uint8_t maxOutSlot = 0u;
    bool anyOut = false;
    for (std::uint8_t s = 0u; s < 4u; ++s) {
      if (ev.rtHandles[s] == 0u) continue;
      const std::uint64_t owning =
          (st.rts[s].owningTex != 0u) ? st.rts[s].owningTex : ev.rtOwningTex[s];
      // Strict WAR alias guard: cannot write an RT that any earlier subpass (or this
      // subpass) sampled externally as a texture inside the same Metal render pass.
      if (wasSampledExternallyEarlier(owning)) {
        MultiSubpassFusionPlan warReject{};
        warReject.rejectedByWarAlias = true;
        return warReject;
      }
      const std::uint8_t phys = assignPhysical(ev.rtHandles[s], owning, st.rts[s]);
      if (phys == kInvalidPhysicalAttachment) {
        return MultiSubpassFusionPlan{};
      }
      // Cannot mid-pass clear a color attachment already written by an earlier
      // subpass (e.g. ping-pong RT0 -> RT1 -> Clear(RT0)+RT0).
      if ((st.clearAspects & 1u) != 0u &&
          (writtenByEarlierMask & static_cast<std::uint8_t>(1u << phys)) != 0u) {
        return MultiSubpassFusionPlan{};
      }
      plan.logicalToPhysical[sp][s] = phys;
      stageWriteMask |= static_cast<std::uint8_t>(1u << phys);
      maxOutSlot = s;
      anyOut = true;
    }
    if (!anyOut) {
      return MultiSubpassFusionPlan{};
    }

    // Map this subpass's tile-read inputs to disjoint logical slots right after outputs.
    std::uint8_t nextLogical = static_cast<std::uint8_t>(maxOutSlot + 1u);
    std::uint8_t stageTileReadMask = 0u;
    for (std::uint8_t r = 0u; r < st.tileReadCount; ++r) {
      const std::uint64_t readOwn = st.tileReadOwningIds[r];
      const std::uint8_t phys = findPhysicalByOwning(readOwn);
      if (phys == kInvalidPhysicalAttachment ||
          (writtenByEarlierMask & static_cast<std::uint8_t>(1u << phys)) == 0u) {
        return MultiSubpassFusionPlan{};
      }
      // Cannot simultaneously read and write the same physical RT in one subpass.
      if ((stageWriteMask & static_cast<std::uint8_t>(1u << phys)) != 0u) {
        return MultiSubpassFusionPlan{};
      }
      if ((stageTileReadMask & static_cast<std::uint8_t>(1u << phys)) != 0u) {
        return MultiSubpassFusionPlan{};  // duplicate tile read
      }
      if (nextLogical >= kMaxPhysicalColorAttachments) {
        return MultiSubpassFusionPlan{};
      }
      plan.logicalToPhysical[sp][nextLogical] = phys;
      plan.tileReadLogicalSlot[sp][r] = nextLogical;
      stageTileReadMask |= static_cast<std::uint8_t>(1u << phys);
      consumedViaTileMask |= static_cast<std::uint8_t>(1u << phys);
      ++nextLogical;
    }
    plan.tileReadCount[sp] = st.tileReadCount;
    writtenByEarlierMask |= stageWriteMask;
  }

  // Must eliminate at least one DRAM texture read via on-chip tile memory `[[color(k)]]`.
  if (consumedViaTileMask == 0u) {
    return MultiSubpassFusionPlan{};
  }

  // Only physical attachments that were written, consumed via tile memory, AND
  // dead after the entire fused chain are eligible for MTLStoreActionDontCare.
  // Live physical attachments keep MTLStoreActionStore (Store-Keeping Subpass Fusion).
  std::uint8_t elidedMask = 0u;
  for (std::uint8_t p = 0u; p < plan.physicalColorCount; ++p) {
    const std::uint8_t bit = static_cast<std::uint8_t>(1u << p);
    if ((consumedViaTileMask & bit) != 0u && !plan.physicalLiveAfterChain[p]) {
      elidedMask |= bit;
    }
  }

  plan.stageCount = req.stageCount;
  plan.consumedViaTilePhysicalMask = consumedViaTileMask;
  plan.elidedStorePhysicalMask = elidedMask;
  plan.eligible = true;
  return plan;
}

inline bool verifyMultiSubpassFusionPlan(const MultiSubpassFusionRequest& req,
                                         const MultiSubpassFusionPlan& plan) noexcept {
  if (!plan.eligible) return true;
  if (plan.stageCount != req.stageCount || plan.stageCount < 2u ||
      plan.stageCount > kMaxFusedSubpasses) {
    return false;
  }
  if (plan.physicalColorCount == 0u || plan.physicalColorCount > kMaxPhysicalColorAttachments) {
    return false;
  }
  if (plan.consumedViaTilePhysicalMask == 0u) {
    return false;
  }
  if ((plan.elidedStorePhysicalMask & ~plan.consumedViaTilePhysicalMask) != 0u) {
    return false;
  }
  for (std::uint8_t p = 0u; p < plan.physicalColorCount; ++p) {
    if ((plan.elidedStorePhysicalMask & static_cast<std::uint8_t>(1u << p)) != 0u &&
        plan.physicalLiveAfterChain[p]) {
      return false;  // NEVER elide a live attachment
    }
  }
  std::uint64_t sharedDsOwningId = 0u;
  for (std::uint8_t sp = 0u; sp < plan.stageCount; ++sp) {
    if (req.stages[sp].hasSrgbWrite) return false;
    const auto& ev = req.stages[sp].pass;
    if (ev.dsHandle != 0u) {
      const std::uint64_t dsOwn = (ev.dsOwningTex != 0u) ? ev.dsOwningTex : ev.dsHandle;
      if (sharedDsOwningId == 0u) {
        sharedDsOwningId = dsOwn;
      } else if (sharedDsOwningId != dsOwn) {
        return false;
      } else if ((req.stages[sp].clearAspects & 6u) != 0u) {
        return false;
      }
    }
  }
  std::uint8_t earlierWrittenVerifyMask = 0u;
  for (std::uint8_t sp = 0u; sp < plan.stageCount; ++sp) {
    std::uint8_t seenPhys = 0u;
    std::uint8_t stageOutPhys = 0u;
    for (std::uint8_t l = 0u; l < kMaxPhysicalColorAttachments; ++l) {
      const std::uint8_t phys = plan.logicalToPhysical[sp][l];
      if (phys == kInvalidPhysicalAttachment) continue;
      if (phys >= plan.physicalColorCount) return false;
      if ((seenPhys & static_cast<std::uint8_t>(1u << phys)) != 0u) return false;
      seenPhys |= static_cast<std::uint8_t>(1u << phys);
      if (l < 4u && req.stages[sp].pass.rtHandles[l] != 0u) {
        if ((req.stages[sp].clearAspects & 1u) != 0u &&
            (earlierWrittenVerifyMask & static_cast<std::uint8_t>(1u << phys)) != 0u) {
          return false;
        }
        stageOutPhys |= static_cast<std::uint8_t>(1u << phys);
      }
    }
    earlierWrittenVerifyMask |= stageOutPhys;
    // Verify no subpass samples ANY physical attachment (or shared DS) as an external
    // texture (every reference to a physical color attachment MUST go through
    // `tileReadOwningIds`).
    const auto& st = req.stages[sp];
    const auto& ev = st.pass;
    for (std::uint8_t k = 0u; k < ev.sampledTexCount && k < ev.sampledTexIds.size(); ++k) {
      const std::uint64_t sid = ev.sampledTexIds[k];
      if (sharedDsOwningId != 0u && sid == sharedDsOwningId) {
        return false;  // Cannot sample attached shared DS inside merged render pass!
      }
      for (std::uint8_t p = 0u; p < plan.physicalColorCount; ++p) {
        if (plan.physicalOwningIds[p] != sid) continue;
        bool isTileReadHere = false;
        for (std::uint8_t r = 0u; r < st.tileReadCount; ++r) {
          if (st.tileReadOwningIds[r] == sid) {
            isTileReadHere = true;
            break;
          }
        }
        if (!isTileReadHere) {
          return false;  // WAR or external-sample alias on a physical attachment!
        }
      }
    }
  }
  return true;
}

// Pure 1:1 pixel-aligned fullscreen geometry verifiers for TBDR Subpass Fusion.
// Proves mathematically that every rasterized fragment at Metal pixel center
// `(px + 0.5, py + 0.5)` interpolates UV = `((px + 0.5) / W, (py + 0.5) / H)`
// within < 1/100 texel so replacing `tex.sample(samp, uv)` with on-chip
// `[[color(k)]]` is bit-exact for both POINT and LINEAR filtering.
inline bool isPositionTQuadPixelAligned1To1(const std::byte* vertexBytes, std::size_t byteSize,
                                            std::uint32_t stride, std::uint32_t vertexCount,
                                            std::uint32_t posOffset, std::uint32_t uvOffset,
                                            std::uint32_t rtWidth, std::uint32_t rtHeight,
                                            float psScaleU = 1.0f, float psBiasU = 0.0f,
                                            float psScaleV = 1.0f, float psBiasV = 0.0f) noexcept {
  if (!vertexBytes || vertexCount < 3u || vertexCount > 6u || rtWidth == 0u || rtHeight == 0u) {
    return false;
  }
  if (!std::isfinite(psScaleU) || !std::isfinite(psBiasU) || !std::isfinite(psScaleV) ||
      !std::isfinite(psBiasV)) {
    return false;
  }
  if (stride < posOffset + 16u || stride < uvOffset + 8u) {
    return false;
  }
  if (static_cast<std::size_t>(vertexCount) * static_cast<std::size_t>(stride) > byteSize) {
    return false;
  }
  const float invW = 1.0f / static_cast<float>(rtWidth);
  const float invH = 1.0f / static_cast<float>(rtHeight);
  const float tolU = 0.01f * invW;
  const float tolV = 0.01f * invH;
  float firstRhw = 0.0f;
  for (std::uint32_t v = 0u; v < vertexCount; ++v) {
    const std::byte* base = vertexBytes + static_cast<std::size_t>(v) * stride;
    float pos[4]{};
    float uv[2]{};
    std::memcpy(pos, base + posOffset, sizeof(pos));
    std::memcpy(uv, base + uvOffset, sizeof(uv));
    if (!std::isfinite(pos[0]) || !std::isfinite(pos[1]) || !std::isfinite(pos[3]) ||
        !std::isfinite(uv[0]) || !std::isfinite(uv[1]) || pos[3] <= 1.0e-6f) {
      return false;
    }
    if (v == 0u) {
      firstRhw = pos[3];
    } else if (std::fabs(pos[3] - firstRhw) > 1.0e-5f * firstRhw) {
      return false;  // perspective-varying rhw breaks affine screen-space UV interpolation
    }
    // D3D9 POSITIONT maps (x, y) -> Metal screenPosition = (x + 0.5, y + 0.5).
    const float expectedU = (pos[0] + 0.5f) * invW;
    const float expectedV = (pos[1] + 0.5f) * invH;
    const float finalU = uv[0] * psScaleU + psBiasU;
    const float finalV = uv[1] * psScaleV + psBiasV;
    if (std::fabs(finalU - expectedU) > tolU || std::fabs(finalV - expectedV) > tolV) {
      return false;
    }
  }
  return true;
}

// Vertex shader position transform classification matching
// `Dxmt9CrossValidator.ShaderUsageFacts.VsPosTransform`.
enum class VsPosTransformKind : std::uint8_t {
  None = 0u,
  DirectNdc = 1u,
  ColMajorMat4 = 2u,
  RowMajorMat4 = 3u,
  DirectNdcW1 = 4u,
  RowMajorMat4W1 = 5u,
};

struct VsPosTransform {
  VsPosTransformKind kind = VsPosTransformKind::None;
  std::array<std::uint16_t, 4> constRegs{0u, 0u, 0u, 0u};

  constexpr bool isValid() const noexcept {
    return generated::tbdrVsPosTransformIsValid(static_cast<std::uint8_t>(kind));
  }
  constexpr bool isDirectNdc() const noexcept {
    return generated::tbdrVsPosTransformIsDirectNdc(static_cast<std::uint8_t>(kind));
  }
  constexpr bool isMatrix() const noexcept {
    return generated::tbdrVsPosTransformIsMatrix(static_cast<std::uint8_t>(kind));
  }
  constexpr bool forcesWOne() const noexcept {
    return generated::tbdrVsPosTransformForcesWOne(static_cast<std::uint8_t>(kind));
  }
};

// Reads a single live VS float constant register `c[reg]` without materializing
// the full 4 KiB constant bank. Honors `umaFlat[0]` + `umaFlatOverlay[0]`,
// `umaVsBanks`, and `vsConstF` identically to `DirectEncodeState::copyUmaFlatTo`
// / `materializeUmaBankToShadow`.
inline bool tryReadLiveVsConstF(const DirectEncodeState& s, std::uint16_t reg,
                                float out[4]) noexcept {
  if (reg >= 256u) return false;
  const std::byte* src = nullptr;
  if (s.umaFlat[0].live) {
    const auto& slot = s.umaFlat[0];
    if (!s.umaConstRingCpuData || slot.bytes != sizeof(s.vsConstF) ||
        slot.physOffset > s.umaConstRingCapacity ||
        slot.bytes > s.umaConstRingCapacity - slot.physOffset) {
      return false;
    }
    const auto& range = s.umaFlatOverlay[0];
    if (!generated::umaFlatOverlayBoundsValid(range.minDirtyReg, range.maxDirtyReg, slot.bytes)) {
      return false;
    }
    if (reg >= range.minDirtyReg && reg < range.maxDirtyReg) {
      src = reinterpret_cast<const std::byte*>(s.vsConstF[reg].data());
    } else {
      src = s.umaConstRingCpuData + slot.physOffset + static_cast<std::size_t>(reg) * 16u;
    }
  } else {
    for (std::uint32_t b = 0u; b < d3d9::kUmaVsBankCount; ++b) {
      const auto& slot = s.umaVsBanks[b];
      if (!slot.live) continue;
      const std::uint32_t start = d3d9::umaBankStartReg(0u, b);
      const std::uint32_t count = d3d9::umaBankRegCount(0u, b);
      if (reg >= start && reg < start + count) {
        const std::uint64_t off = static_cast<std::uint64_t>(reg - start) * 16u;
        if (!s.umaConstRingCpuData || slot.physOffset > s.umaConstRingCapacity ||
            slot.bytes > s.umaConstRingCapacity - slot.physOffset || off + 16u > slot.bytes) {
          return false;
        }
        src = s.umaConstRingCpuData + slot.physOffset + off;
        break;
      }
    }
    if (!src) {
      src = reinterpret_cast<const std::byte*>(s.vsConstF[reg].data());
    }
  }
  std::memcpy(out, src, 16u);
  return std::isfinite(out[0]) && std::isfinite(out[1]) && std::isfinite(out[2]) &&
         std::isfinite(out[3]);
}

inline bool tryResolveVsPosMatrix(const DirectEncodeState& s, const VsPosTransform& xf,
                                  std::array<std::array<float, 4>, 4>& outRegs) noexcept {
  if (!xf.isMatrix()) {
    outRegs = {{
        {1.0f, 0.0f, 0.0f, 0.0f},
        {0.0f, 1.0f, 0.0f, 0.0f},
        {0.0f, 0.0f, 1.0f, 0.0f},
        {0.0f, 0.0f, 0.0f, 1.0f},
    }};
    return xf.isDirectNdc();
  }
  for (std::size_t i = 0u; i < 4u; ++i) {
    if (!tryReadLiveVsConstF(s, xf.constRegs[i], outRegs[i].data())) return false;
  }
  return true;
}

inline bool transformVsPosToClip(const VsPosTransform& xf,
                                 const std::array<std::array<float, 4>, 4>& mat,
                                 const float inPos[4], float outClip[4]) noexcept {
  if (xf.kind == VsPosTransformKind::DirectNdc) {
    outClip[0] = inPos[0];
    outClip[1] = inPos[1];
    outClip[2] = inPos[2];
    outClip[3] = inPos[3];
  } else if (xf.kind == VsPosTransformKind::DirectNdcW1) {
    outClip[0] = inPos[0];
    outClip[1] = inPos[1];
    outClip[2] = inPos[2];
    outClip[3] = 1.0f;
  } else if (xf.kind == VsPosTransformKind::ColMajorMat4) {
    for (std::size_t c = 0u; c < 4u; ++c) {
      outClip[c] =
          inPos[0] * mat[0][c] + inPos[1] * mat[1][c] + inPos[2] * mat[2][c] + inPos[3] * mat[3][c];
    }
  } else if (xf.kind == VsPosTransformKind::RowMajorMat4) {
    for (std::size_t r = 0u; r < 4u; ++r) {
      outClip[r] =
          inPos[0] * mat[r][0] + inPos[1] * mat[r][1] + inPos[2] * mat[r][2] + inPos[3] * mat[r][3];
    }
  } else if (xf.kind == VsPosTransformKind::RowMajorMat4W1) {
    for (std::size_t r = 0u; r < 4u; ++r) {
      outClip[r] = inPos[0] * mat[r][0] + inPos[1] * mat[r][1] + inPos[2] * mat[r][2] + mat[r][3];
    }
  } else {
    return false;
  }
  return std::isfinite(outClip[0]) && std::isfinite(outClip[1]) && std::isfinite(outClip[2]) &&
         std::isfinite(outClip[3]) && outClip[3] > 1.0e-5f;
}

inline bool isTransformedNdcQuadPixelAligned1To1(
    const std::byte* vertexBytes, std::size_t byteSize, std::uint32_t stride,
    std::uint32_t vertexCount, std::uint32_t posOffset, std::uint32_t posComps,
    const VsPosTransform& xf, const std::array<std::array<float, 4>, 4>& mat,
    std::uint32_t uvOffset, std::uint32_t rtWidth, std::uint32_t rtHeight, float psScaleU = 1.0f,
    float psBiasU = 0.0f, float psScaleV = 1.0f, float psBiasV = 0.0f) noexcept {
  if (!vertexBytes || !xf.isValid() || vertexCount < 3u || vertexCount > 6u || rtWidth == 0u ||
      rtHeight == 0u || posComps < 2u || posComps > 4u) {
    return false;
  }
  if (!std::isfinite(psScaleU) || !std::isfinite(psBiasU) || !std::isfinite(psScaleV) ||
      !std::isfinite(psBiasV)) {
    return false;
  }
  const std::uint32_t posBytes = posComps * 4u;
  if (stride < posOffset + posBytes || stride < uvOffset + 8u) {
    return false;
  }
  if (static_cast<std::size_t>(vertexCount) * static_cast<std::size_t>(stride) > byteSize) {
    return false;
  }
  const float invW = 1.0f / static_cast<float>(rtWidth);
  const float invH = 1.0f / static_cast<float>(rtHeight);
  const float tolU = 0.01f * invW;
  const float tolV = 0.01f * invH;
  float firstW = 0.0f;
  for (std::uint32_t v = 0u; v < vertexCount; ++v) {
    const std::byte* base = vertexBytes + static_cast<std::size_t>(v) * stride;
    float pos[4]{0.0f, 0.0f, 0.0f, 1.0f};
    float clip[4]{};
    float uv[2]{};
    std::memcpy(pos, base + posOffset, posBytes);
    std::memcpy(uv, base + uvOffset, sizeof(uv));
    if (!std::isfinite(pos[0]) || !std::isfinite(pos[1]) || !std::isfinite(pos[2]) ||
        !std::isfinite(pos[3]) || !std::isfinite(uv[0]) || !std::isfinite(uv[1])) {
      return false;
    }
    if (!transformVsPosToClip(xf, mat, pos, clip)) {
      return false;
    }
    if (xf.isDirectNdc()) {
      if (std::fabs(clip[3] - 1.0f) > 1.0e-5f) return false;
    } else if (v == 0u) {
      firstW = clip[3];
    } else if (std::fabs(clip[3] - firstW) > 1.0e-5f * firstW) {
      return false;
    }
    const float ndcX = clip[0] / clip[3];
    const float ndcY = clip[1] / clip[3];
    // Programmable VS applies halfPixelFixup(W, H) = (+1/W, -1/H) per CoordSemantics.lean:116.
    // Metal screen_x = ((ndcX + 1/W) + 1) * 0.5 * W -> u = (ndcX * 0.5 + 0.5) + 0.5 / W.
    // Metal screen_y = (1 - (ndcY - 1/H)) * 0.5 * H -> v = (-ndcY * 0.5 + 0.5) + 0.5 / H.
    const float expectedU = (ndcX * 0.5f + 0.5f) + 0.5f * invW;
    const float expectedV = (-ndcY * 0.5f + 0.5f) + 0.5f * invH;
    const float finalU = uv[0] * psScaleU + psBiasU;
    const float finalV = uv[1] * psScaleV + psBiasV;
    if (std::fabs(finalU - expectedU) > tolU || std::fabs(finalV - expectedV) > tolV) {
      return false;
    }
  }
  return true;
}

inline bool isNdcPassThroughQuadPixelAligned1To1(const std::byte* vertexBytes, std::size_t byteSize,
                                                 std::uint32_t stride, std::uint32_t vertexCount,
                                                 std::uint32_t posOffset, bool posHasW,
                                                 std::uint32_t uvOffset, std::uint32_t rtWidth,
                                                 std::uint32_t rtHeight, float psScaleU = 1.0f,
                                                 float psBiasU = 0.0f, float psScaleV = 1.0f,
                                                 float psBiasV = 0.0f) noexcept {
  const VsPosTransform xf{.kind = VsPosTransformKind::DirectNdc};
  const std::array<std::array<float, 4>, 4> identity{};
  return isTransformedNdcQuadPixelAligned1To1(vertexBytes, byteSize, stride, vertexCount, posOffset,
                                              posHasW ? 4u : 3u, xf, identity, uvOffset, rtWidth,
                                              rtHeight, psScaleU, psBiasU, psScaleV, psBiasV);
}

inline bool isIndexedPositionTQuadPixelAligned1To1(
    const std::byte* vertexBytes, std::size_t vertexByteSize, std::uint32_t stride,
    std::int32_t baseVertex, const std::byte* indexBytes, std::size_t indexByteSize,
    bool indexIs32Bit, std::uint32_t startIndex, std::uint32_t indexCount, std::uint32_t posOffset,
    std::uint32_t uvOffset, std::uint32_t rtWidth, std::uint32_t rtHeight, float psScaleU = 1.0f,
    float psBiasU = 0.0f, float psScaleV = 1.0f, float psBiasV = 0.0f) noexcept {
  if (!vertexBytes || !indexBytes || indexCount < 3u || indexCount > 6u || rtWidth == 0u ||
      rtHeight == 0u) {
    return false;
  }
  if (!std::isfinite(psScaleU) || !std::isfinite(psBiasU) || !std::isfinite(psScaleV) ||
      !std::isfinite(psBiasV)) {
    return false;
  }
  if (stride < posOffset + 16u || stride < uvOffset + 8u) {
    return false;
  }
  const std::size_t idxElemSize = indexIs32Bit ? 4u : 2u;
  const std::uint64_t endIdx =
      static_cast<std::uint64_t>(startIndex) + static_cast<std::uint64_t>(indexCount);
  if (endIdx * idxElemSize > indexByteSize) {
    return false;
  }
  const float invW = 1.0f / static_cast<float>(rtWidth);
  const float invH = 1.0f / static_cast<float>(rtHeight);
  const float tolU = 0.01f * invW;
  const float tolV = 0.01f * invH;
  float firstRhw = 0.0f;
  for (std::uint32_t k = 0u; k < indexCount; ++k) {
    const std::byte* idxPtr = indexBytes + (static_cast<std::size_t>(startIndex) + k) * idxElemSize;
    std::uint32_t rawIdx = 0u;
    if (indexIs32Bit) {
      std::memcpy(&rawIdx, idxPtr, 4u);
    } else {
      std::uint16_t raw16 = 0u;
      std::memcpy(&raw16, idxPtr, 2u);
      rawIdx = raw16;
    }
    const std::int64_t vertIdx =
        static_cast<std::int64_t>(baseVertex) + static_cast<std::int64_t>(rawIdx);
    if (vertIdx < 0) return false;
    const std::uint64_t vertOff = static_cast<std::uint64_t>(vertIdx) * stride;
    if (vertOff + stride > vertexByteSize) return false;
    const std::byte* base = vertexBytes + vertOff;
    float pos[4]{};
    float uv[2]{};
    std::memcpy(pos, base + posOffset, sizeof(pos));
    std::memcpy(uv, base + uvOffset, sizeof(uv));
    if (!std::isfinite(pos[0]) || !std::isfinite(pos[1]) || !std::isfinite(pos[3]) ||
        !std::isfinite(uv[0]) || !std::isfinite(uv[1]) || pos[3] <= 1.0e-6f) {
      return false;
    }
    if (k == 0u) {
      firstRhw = pos[3];
    } else if (std::fabs(pos[3] - firstRhw) > 1.0e-5f * firstRhw) {
      return false;
    }
    const float expectedU = (pos[0] + 0.5f) * invW;
    const float expectedV = (pos[1] + 0.5f) * invH;
    const float finalU = uv[0] * psScaleU + psBiasU;
    const float finalV = uv[1] * psScaleV + psBiasV;
    if (std::fabs(finalU - expectedU) > tolU || std::fabs(finalV - expectedV) > tolV) {
      return false;
    }
  }
  return true;
}

inline bool isIndexedTransformedNdcQuadPixelAligned1To1(
    const std::byte* vertexBytes, std::size_t vertexByteSize, std::uint32_t stride,
    std::int32_t baseVertex, const std::byte* indexBytes, std::size_t indexByteSize,
    bool indexIs32Bit, std::uint32_t startIndex, std::uint32_t indexCount, std::uint32_t posOffset,
    std::uint32_t posComps, const VsPosTransform& xf,
    const std::array<std::array<float, 4>, 4>& mat, std::uint32_t uvOffset, std::uint32_t rtWidth,
    std::uint32_t rtHeight, float psScaleU = 1.0f, float psBiasU = 0.0f, float psScaleV = 1.0f,
    float psBiasV = 0.0f) noexcept {
  if (!vertexBytes || !indexBytes || !xf.isValid() || indexCount < 3u || indexCount > 6u ||
      rtWidth == 0u || rtHeight == 0u || posComps < 2u || posComps > 4u) {
    return false;
  }
  if (!std::isfinite(psScaleU) || !std::isfinite(psBiasU) || !std::isfinite(psScaleV) ||
      !std::isfinite(psBiasV)) {
    return false;
  }
  const std::uint32_t posBytes = posComps * 4u;
  if (stride < posOffset + posBytes || stride < uvOffset + 8u) {
    return false;
  }
  const std::size_t idxElemSize = indexIs32Bit ? 4u : 2u;
  const std::uint64_t endIdx =
      static_cast<std::uint64_t>(startIndex) + static_cast<std::uint64_t>(indexCount);
  if (endIdx * idxElemSize > indexByteSize) {
    return false;
  }
  const float invW = 1.0f / static_cast<float>(rtWidth);
  const float invH = 1.0f / static_cast<float>(rtHeight);
  const float tolU = 0.01f * invW;
  const float tolV = 0.01f * invH;
  float firstW = 0.0f;
  for (std::uint32_t k = 0u; k < indexCount; ++k) {
    const std::byte* idxPtr = indexBytes + (static_cast<std::size_t>(startIndex) + k) * idxElemSize;
    std::uint32_t rawIdx = 0u;
    if (indexIs32Bit) {
      std::memcpy(&rawIdx, idxPtr, 4u);
    } else {
      std::uint16_t raw16 = 0u;
      std::memcpy(&raw16, idxPtr, 2u);
      rawIdx = raw16;
    }
    const std::int64_t vertIdx =
        static_cast<std::int64_t>(baseVertex) + static_cast<std::int64_t>(rawIdx);
    if (vertIdx < 0) return false;
    const std::uint64_t vertOff = static_cast<std::uint64_t>(vertIdx) * stride;
    if (vertOff + stride > vertexByteSize) return false;
    const std::byte* base = vertexBytes + vertOff;
    float pos[4]{0.0f, 0.0f, 0.0f, 1.0f};
    float clip[4]{};
    float uv[2]{};
    std::memcpy(pos, base + posOffset, posBytes);
    std::memcpy(uv, base + uvOffset, sizeof(uv));
    if (!std::isfinite(pos[0]) || !std::isfinite(pos[1]) || !std::isfinite(pos[2]) ||
        !std::isfinite(pos[3]) || !std::isfinite(uv[0]) || !std::isfinite(uv[1])) {
      return false;
    }
    if (!transformVsPosToClip(xf, mat, pos, clip)) {
      return false;
    }
    if (xf.isDirectNdc()) {
      if (std::fabs(clip[3] - 1.0f) > 1.0e-5f) return false;
    } else if (k == 0u) {
      firstW = clip[3];
    } else if (std::fabs(clip[3] - firstW) > 1.0e-5f * firstW) {
      return false;
    }
    const float ndcX = clip[0] / clip[3];
    const float ndcY = clip[1] / clip[3];
    const float expectedU = (ndcX * 0.5f + 0.5f) + 0.5f * invW;
    const float expectedV = (-ndcY * 0.5f + 0.5f) + 0.5f * invH;
    const float finalU = uv[0] * psScaleU + psBiasU;
    const float finalV = uv[1] * psScaleV + psBiasV;
    if (std::fabs(finalU - expectedU) > tolU || std::fabs(finalV - expectedV) > tolV) {
      return false;
    }
  }
  return true;
}

inline bool isIndexedNdcPassThroughQuadPixelAligned1To1(
    const std::byte* vertexBytes, std::size_t vertexByteSize, std::uint32_t stride,
    std::int32_t baseVertex, const std::byte* indexBytes, std::size_t indexByteSize,
    bool indexIs32Bit, std::uint32_t startIndex, std::uint32_t indexCount, std::uint32_t posOffset,
    bool posHasW, std::uint32_t uvOffset, std::uint32_t rtWidth, std::uint32_t rtHeight,
    float psScaleU = 1.0f, float psBiasU = 0.0f, float psScaleV = 1.0f,
    float psBiasV = 0.0f) noexcept {
  const VsPosTransform xf{.kind = VsPosTransformKind::DirectNdc};
  const std::array<std::array<float, 4>, 4> identity{};
  return isIndexedTransformedNdcQuadPixelAligned1To1(
      vertexBytes, vertexByteSize, stride, baseVertex, indexBytes, indexByteSize, indexIs32Bit,
      startIndex, indexCount, posOffset, posHasW ? 4u : 3u, xf, identity, uvOffset, rtWidth,
      rtHeight, psScaleU, psBiasU, psScaleV, psBiasV);
}

// ---------------------------------------------------------------------------
// Proven Convex Fullscreen Coverage Geometry Check (1-tri or 2-tri quad)
// ---------------------------------------------------------------------------
// Returns true iff the given 1-triangle (3 vertices) or 2-triangle (TriangleList
// 6 vertices or TriangleStrip 4 vertices) in pixel coordinates covers ALL FOUR
// pixel centers of `[0.5, rtWidth - 0.5] x [0.5, rtHeight - 0.5]` as a single
// convex region (so by convexity EVERY pixel center in `[0, rtWidth) x [0, rtHeight)`
// is guaranteed rasterized with zero gaps or cracks).
// Delegates directly to Lean-generated `TbdrPassKernel.alphaTestIsAlwaysPass` (R-VERIF-12.5).
inline constexpr bool alphaTestIsAlwaysPass(std::uint32_t alphaTestEnable,
                                            std::uint32_t alphaFunc) noexcept {
  return generated::alphaTestIsAlwaysPass(alphaTestEnable, alphaFunc);
}

// Delegates directly to Lean-generated `DepthStencilSemantics.stencilTestIsAlwaysPass`
// (R-VERIF-12.5 / R-VERIF-33.3).
inline constexpr bool stencilTestIsAlwaysPass(std::uint32_t stencilEnable,
                                              std::uint32_t stencilFunc,
                                              std::uint32_t twoSidedEnable, std::uint32_t ccwFunc,
                                              std::uint32_t cullMode = 1u) noexcept {
  return convert::generated::stencilTestIsAlwaysPass(stencilEnable != 0u, stencilFunc,
                                                     twoSidedEnable != 0u, cullMode, ccwFunc);
}

// Delegates directly to Lean-generated `TbdrPassKernel.blendIsOpaqueOverwrite` (R-VERIF-12.5).
// D3DBLEND_ZERO = 1, D3DBLEND_ONE = 2, D3DBLENDOP_ADD = 1.
inline constexpr bool blendIsOpaqueOverwrite(std::uint32_t blendEnable, std::uint32_t srcBlend,
                                             std::uint32_t dstBlend, std::uint32_t blendOp,
                                             std::uint32_t sepAlphaEnable,
                                             std::uint32_t srcBlendAlpha,
                                             std::uint32_t dstBlendAlpha,
                                             std::uint32_t blendOpAlpha) noexcept {
  return generated::blendIsOpaqueOverwrite(blendEnable, srcBlend, dstBlend, blendOp, sepAlphaEnable,
                                           srcBlendAlpha, dstBlendAlpha, blendOpAlpha);
}

// Returns true iff a 1-triangle (3 pts) or 2-triangle (4 pts strip / 6 pts list)
// draw in Metal screen-space pixels completely covers every pixel center
// `[0.5, W - 0.5] x [0.5, H - 0.5]` of an `rtWidth x rtHeight` target under
// the given D3D9 cull mode (1=NONE, 2=CW, 3=CCW).
inline bool isFullscreenRectCoveredByPixels(std::span<const std::array<float, 2>> pts,
                                            bool isTriangleStrip, std::uint32_t rtWidth,
                                            std::uint32_t rtHeight,
                                            std::uint32_t cullMode = 1u) noexcept {
  if (rtWidth == 0u || rtHeight == 0u) return false;
  if (cullMode != 1u && cullMode != 2u && cullMode != 3u) return false;
  using Pt2d = std::array<double, 2>;
  auto toDouble = [](const std::array<float, 2>& p) noexcept -> Pt2d {
    return {static_cast<double>(p[0]), static_cast<double>(p[1])};
  };
  auto cross2 = [](const Pt2d& a, const Pt2d& b, const Pt2d& p) noexcept -> double {
    return (b[0] - a[0]) * (p[1] - a[1]) - (b[1] - a[1]) * (p[0] - a[0]);
  };
  auto windingVisible = [&](double signedArea) noexcept -> bool {
    if (!std::isfinite(signedArea) || std::fabs(signedArea) < 1.0e-3) return false;
    // In screen space (+X right, +Y down), CW winding has signedArea > 0.
    // D3DCULL_CCW (3) culls CCW (keeps CW > 0); D3DCULL_CW (2) culls CW (keeps CCW < 0).
    return generated::cullModeAllowsSignedArea(cullMode, signedArea > 0.0, signedArea < 0.0);
  };
  // Use double-precision edge functions with ZERO outward slack (`>= 0.0` / `<= 0.0`)
  // so slightly undersized quads can never be misclassified as covering the viewport.
  auto pointInTri = [&](const Pt2d& a, const Pt2d& b, const Pt2d& c,
                        const Pt2d& p) noexcept -> bool {
    const double area = cross2(a, b, c);
    if (!std::isfinite(area) || std::fabs(area) < 1.0e-3) return false;
    const double e0 = cross2(a, b, p);
    const double e1 = cross2(b, c, p);
    const double e2 = cross2(c, a, p);
    if (area > 0.0) {
      return e0 >= 0.0 && e1 >= 0.0 && e2 >= 0.0;
    }
    return e0 <= 0.0 && e1 <= 0.0 && e2 <= 0.0;
  };
  auto samePt = [](const Pt2d& a, const Pt2d& b) noexcept -> bool {
    return std::fabs(a[0] - b[0]) <= 1.0e-5 && std::fabs(a[1] - b[1]) <= 1.0e-5;
  };

  // Check all 4 outer pixel centers under Metal's top-left rasterization rule:
  // top/left edges must cover exact (0.5, 0.5) with zero inward slack, while
  // right/bottom edges require strict overshoot (+0.05 px) past (W - 0.5, H - 0.5).
  const double x0 = 0.5;
  const double y0 = 0.5;
  const double x1 = static_cast<double>(rtWidth) - 0.45;
  const double y1 = static_cast<double>(rtHeight) - 0.45;
  const std::array<Pt2d, 4> corners = {{
      {x0, y0},
      {x1, y0},
      {x1, y1},
      {x0, y1},
  }};

  // 1-triangle fullscreen draw (e.g. oversized [-1,-1], [3,-1], [-1,3]).
  if (pts.size() == 3u) {
    const Pt2d p0 = toDouble(pts[0]);
    const Pt2d p1 = toDouble(pts[1]);
    const Pt2d p2 = toDouble(pts[2]);
    if (!windingVisible(cross2(p0, p1, p2))) return false;
    for (const auto& c : corners) {
      if (!pointInTri(p0, p1, p2, c)) return false;
    }
    return true;
  }

  // 2-triangle fullscreen quad: TriangleStrip(4 verts) or TriangleList(6 verts).
  std::array<Pt2d, 3> t0{};
  std::array<Pt2d, 3> t1{};
  if (isTriangleStrip && pts.size() == 4u) {
    t0 = {toDouble(pts[0]), toDouble(pts[1]), toDouble(pts[2])};
    // Odd triangle in a triangle strip has reversed vertex order {v1, v3, v2}.
    t1 = {toDouble(pts[1]), toDouble(pts[3]), toDouble(pts[2])};
  } else if (!isTriangleStrip && pts.size() == 6u) {
    t0 = {toDouble(pts[0]), toDouble(pts[1]), toDouble(pts[2])};
    t1 = {toDouble(pts[3]), toDouble(pts[4]), toDouble(pts[5])};
  } else {
    return false;
  }
  if (!windingVisible(cross2(t0[0], t0[1], t0[2])) ||
      !windingVisible(cross2(t1[0], t1[1], t1[2]))) {
    return false;
  }

  // Verify the two triangles share an exact diagonal edge {d0, d1} with opposite
  // vertices opp0 (in t0) and opp1 (in t1) strictly on opposite sides of the diagonal
  // so their union is a gap-free convex quad.
  int sharedInT0[2] = {-1, -1};
  int sharedInT1[2] = {-1, -1};
  int sharedCount = 0;
  for (int i = 0; i < 3; ++i) {
    for (int j = 0; j < 3; ++j) {
      if (samePt(t0[i], t1[j])) {
        if (sharedCount < 2) {
          sharedInT0[sharedCount] = i;
          sharedInT1[sharedCount] = j;
        }
        ++sharedCount;
        break;
      }
    }
  }
  if (sharedCount != 2) return false;
  const int opp0Idx = 3 - sharedInT0[0] - sharedInT0[1];
  const int opp1Idx = 3 - sharedInT1[0] - sharedInT1[1];
  const auto& d0 = t0[sharedInT0[0]];
  const auto& d1 = t0[sharedInT0[1]];
  const auto& opp0 = t0[opp0Idx];
  const auto& opp1 = t1[opp1Idx];
  const double side0 = cross2(d0, d1, opp0);
  const double side1 = cross2(d0, d1, opp1);
  if (!std::isfinite(side0) || !std::isfinite(side1) || side0 * side1 >= -1.0e-3) {
    return false;
  }

  // Order the quad perimeter as Q = (d0 -> opp0 -> d1 -> opp1). When Q is
  // strictly convex (all 4 consecutive vertex turns share the same strict sign),
  // test the 4 outer perimeter edges directly so corners landing on the shared
  // internal diagonal can never be falsely rejected by FMA rounding cracks.
  const std::array<Pt2d, 4> quad = {{d0, opp0, d1, opp1}};
  const double turn0 = cross2(quad[0], quad[1], quad[2]);
  const double turn1 = cross2(quad[1], quad[2], quad[3]);
  const double turn2 = cross2(quad[2], quad[3], quad[0]);
  const double turn3 = cross2(quad[3], quad[0], quad[1]);
  const bool convexPos = turn0 > 1.0e-3 && turn1 > 1.0e-3 && turn2 > 1.0e-3 && turn3 > 1.0e-3;
  const bool convexNeg = turn0 < -1.0e-3 && turn1 < -1.0e-3 && turn2 < -1.0e-3 && turn3 < -1.0e-3;
  if (convexPos || convexNeg) {
    for (const auto& c : corners) {
      for (std::size_t i = 0u; i < 4u; ++i) {
        const double edge = cross2(quad[i], quad[(i + 1u) & 3u], c);
        if (convexPos ? (edge < 0.0) : (edge > 0.0)) {
          return false;
        }
      }
    }
    return true;
  }

  return false;
}

// Pure FFP 1:1 tile-input texcoord index predicate for TBDR subpass fusion.
// Returns the vertex/VS-output texcoord index (0..7) read unmodified by FFP
// pixel stage `stage`, or nullopt if the stage perturbs or generates UVs
// (BumpEnvMap, point sprites, texture transform matrix, or FFP texgen).
inline std::optional<std::int8_t> ffpStageTileInputTexcoordIndex(
    std::uint32_t colorOp, std::uint32_t texCoordIndex, std::uint32_t texTransformFlags,
    bool pointSpriteEnable, bool hasProgrammableVs, std::uint32_t stage) noexcept {
  const std::uint8_t ord = generated::ffpStageTileInputTexcoordOrd(
      colorOp, texCoordIndex, texTransformFlags, pointSpriteEnable, hasProgrammableVs, stage);
  if (ord == 0xffu) return std::nullopt;
  return static_cast<std::int8_t>(ord);
}

}  // namespace dxmt9::direct_wire
