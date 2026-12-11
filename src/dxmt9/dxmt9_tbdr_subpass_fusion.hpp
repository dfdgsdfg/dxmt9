#pragma once

#include "dxmt9_chunk_pass_dag.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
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
  // Classic depth-only shadow pass (0 color RTs, writes depth) OR single-RT
  // shadow-map pass (e.g. R32F/G16R16F variance/linear depth) with depth write.
  return ev.dsHandle != 0u && ev.writesDepth && rtCount <= 1u;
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
  if (n < 2u) return plan;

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

  for (std::uint32_t pos = 1u; pos < n; ++pos) {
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
// Metal 4 1:1 TBDR Subpass Fusion Planner
// ---------------------------------------------------------------------------
// Fuses consecutive producer->consumer passes into a single Metal 4 render pass
// using `MTL4RenderPassDescriptor.supportColorAttachmentMapping = YES`,
// `MTL4RenderPipelineDescriptor.colorAttachmentMappingState = Inherited`, and
// `[MTL4RenderCommandEncoder setColorAttachmentMap:]`, allowing the consumer
// fragment shader to read the dead producer RT directly from Apple Silicon
// on-chip tile memory (`[[color(k)]]`) with `MTLStoreActionDontCare` (zero DRAM
// write and zero DRAM read for the transient intermediate RT).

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

struct TbdrSubpassFusionRequest {
  ChunkPassDag::DagEvent producer{};
  ChunkPassDag::DagEvent consumer{};
  std::array<SubpassSurfaceMeta, 4> producerRts{};
  std::array<SubpassSurfaceMeta, 4> consumerRts{};
  std::uint8_t fusedProducerSlot = 0u;  // producer logical RT slot consumed via tile memory
  bool consumerReadsOnlyPixelAligned = false;
  bool consumerUsesVertexSampleOnFused = false;
};

struct TbdrSubpassFusionPlan {
  bool eligible = false;
  std::uint8_t physicalColorCount = 0u;
  std::array<std::uint64_t, kMaxPhysicalColorAttachments> physicalRtHandles{};
  // Logical -> physical color attachment map for subpass 0 (producer) and subpass 1 (consumer).
  std::array<std::uint8_t, 4> producerLogicalToPhysical{
      kInvalidPhysicalAttachment, kInvalidPhysicalAttachment, kInvalidPhysicalAttachment,
      kInvalidPhysicalAttachment};
  std::array<std::uint8_t, 4> consumerLogicalToPhysical{
      kInvalidPhysicalAttachment, kInvalidPhysicalAttachment, kInvalidPhysicalAttachment,
      kInvalidPhysicalAttachment};
  // Logical color slot in consumer fragment shader bound to tile-read `[[color(k)]]`
  // and its corresponding physical attachment index in the fused pass.
  std::uint8_t consumerTileReadLogicalSlot = kInvalidPhysicalAttachment;
  std::uint8_t consumerTileReadPhysicalSlot = kInvalidPhysicalAttachment;
  // Physical color attachment bitmask whose storeAction becomes MTLStoreActionDontCare
  // because the intermediate RT is completely consumed in on-chip tile memory and dead after.
  std::uint8_t elidedStorePhysicalMask = 0u;
};

inline TbdrSubpassFusionPlan planTbdrSubpassFusion(const TbdrSubpassFusionRequest& req) noexcept {
  TbdrSubpassFusionPlan plan{};

  if (req.producer.kind != ChunkPassDag::EventKind::Pass ||
      req.consumer.kind != ChunkPassDag::EventKind::Pass) {
    return plan;
  }
  if (req.producer.hitQuery || req.consumer.hitQuery || req.producer.readsAllTextures ||
      req.consumer.readsAllTextures || req.producer.isLookahead || req.consumer.isLookahead ||
      req.producer.openAtChunkEnd || req.producer.splitByPerN || req.consumer.splitByPerN) {
    return plan;
  }
  if (req.fusedProducerSlot >= 4u || !req.consumerReadsOnlyPixelAligned ||
      req.consumerUsesVertexSampleOnFused) {
    return plan;
  }

  const auto& fusedMeta = req.producerRts[req.fusedProducerSlot];
  const std::uint64_t fusedHandle = req.producer.rtHandles[req.fusedProducerSlot];
  const std::uint64_t fusedOwning = (fusedMeta.owningTex != 0u)
                                        ? fusedMeta.owningTex
                                        : req.producer.rtOwningTex[req.fusedProducerSlot];
  if (fusedHandle == 0u || fusedOwning == 0u || !fusedMeta.pixelAligned1To1Consumer ||
      fusedMeta.liveAfterConsumer || fusedMeta.width == 0u || fusedMeta.height == 0u) {
    return plan;
  }

  // Consumer MUST actually sample the fused producer owning texture.
  bool consumerSamplesFused = false;
  for (std::uint8_t k = 0u;
       k < req.consumer.sampledTexCount && k < req.consumer.sampledTexIds.size(); ++k) {
    if (req.consumer.sampledTexIds[k] == fusedOwning) {
      consumerSamplesFused = true;
      break;
    }
  }
  if (!consumerSamplesFused) {
    return plan;
  }

  // Depth-stencil compatibility: either identical DS handle, or at least one pass has no DS.
  if (req.producer.dsHandle != 0u && req.consumer.dsHandle != 0u &&
      req.producer.dsHandle != req.consumer.dsHandle) {
    return plan;
  }

  // Check that consumer does not sample any OTHER producer RT that is not being tile-fused.
  for (std::size_t s = 0u; s < 4u; ++s) {
    if (s == req.fusedProducerSlot) continue;
    const std::uint64_t otherOwning = req.producer.rtOwningTex[s];
    if (otherOwning == 0u) continue;
    for (std::uint8_t k = 0u;
         k < req.consumer.sampledTexCount && k < req.consumer.sampledTexIds.size(); ++k) {
      if (req.consumer.sampledTexIds[k] == otherOwning) {
        return plan;
      }
    }
  }

  // Build deduplicated physical attachment table (all attachments must match width/height/MSAA).
  auto assignPhysical = [&](std::uint64_t rtHandle,
                            const SubpassSurfaceMeta& meta) noexcept -> std::uint8_t {
    if (rtHandle == 0u) return kInvalidPhysicalAttachment;
    if (meta.width != fusedMeta.width || meta.height != fusedMeta.height ||
        meta.sampleCount != fusedMeta.sampleCount) {
      return kInvalidPhysicalAttachment;
    }
    for (std::uint8_t p = 0u; p < plan.physicalColorCount; ++p) {
      if (plan.physicalRtHandles[p] == rtHandle) {
        return p;
      }
    }
    if (plan.physicalColorCount >= kMaxPhysicalColorAttachments) {
      return kInvalidPhysicalAttachment;
    }
    const std::uint8_t slot = plan.physicalColorCount++;
    plan.physicalRtHandles[slot] = rtHandle;
    return slot;
  };

  for (std::size_t s = 0u; s < 4u; ++s) {
    if (req.producer.rtHandles[s] == 0u) continue;
    const std::uint8_t phys = assignPhysical(req.producer.rtHandles[s], req.producerRts[s]);
    if (phys == kInvalidPhysicalAttachment) return TbdrSubpassFusionPlan{};
    plan.producerLogicalToPhysical[s] = phys;
  }

  std::uint8_t maxConsumerOutputLogical = 0u;
  bool consumerHasAnyOutput = false;
  for (std::size_t s = 0u; s < 4u; ++s) {
    if (req.consumer.rtHandles[s] == 0u) continue;
    // Refuse aliasing a consumer write target onto the dead fused source unless
    // the consumer explicitly overwrites a distinct output target.
    if (req.consumer.rtHandles[s] == fusedHandle ||
        (req.consumer.rtOwningTex[s] != 0u && req.consumer.rtOwningTex[s] == fusedOwning)) {
      return TbdrSubpassFusionPlan{};
    }
    const std::uint8_t phys = assignPhysical(req.consumer.rtHandles[s], req.consumerRts[s]);
    if (phys == kInvalidPhysicalAttachment) return TbdrSubpassFusionPlan{};
    plan.consumerLogicalToPhysical[s] = phys;
    consumerHasAnyOutput = true;
    maxConsumerOutputLogical = static_cast<std::uint8_t>(s);
  }
  if (!consumerHasAnyOutput) {
    return TbdrSubpassFusionPlan{};
  }

  const std::uint8_t tileReadLogical = static_cast<std::uint8_t>(maxConsumerOutputLogical + 1u);
  if (tileReadLogical >= kMaxPhysicalColorAttachments) {
    return TbdrSubpassFusionPlan{};
  }

  plan.consumerTileReadLogicalSlot = tileReadLogical;
  plan.consumerTileReadPhysicalSlot = plan.producerLogicalToPhysical[req.fusedProducerSlot];
  if (plan.consumerTileReadPhysicalSlot == kInvalidPhysicalAttachment) {
    return TbdrSubpassFusionPlan{};
  }
  plan.elidedStorePhysicalMask = static_cast<std::uint8_t>(1u << plan.consumerTileReadPhysicalSlot);
  plan.eligible = true;
  return plan;
}

}  // namespace dxmt9::direct_wire
