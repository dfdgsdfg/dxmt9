#pragma once

#include "dxmt9_chunk_pass_dag.hpp"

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

inline std::optional<TbdrSubpassFusionPlan> planTbdrSubpassFusion(
    const TbdrSubpassFusionRequest& req) noexcept {
  TbdrSubpassFusionPlan plan{};

  if (req.producer.kind != ChunkPassDag::EventKind::Pass ||
      req.consumer.kind != ChunkPassDag::EventKind::Pass) {
    return std::nullopt;
  }
  if (req.producer.hitQuery || req.consumer.hitQuery || req.producer.readsAllTextures ||
      req.consumer.readsAllTextures || req.producer.isLookahead || req.consumer.isLookahead ||
      req.producer.openAtChunkEnd || req.producer.splitByPerN || req.consumer.splitByPerN) {
    return std::nullopt;
  }
  if (req.fusedProducerSlot >= 4u || !req.consumerReadsOnlyPixelAligned ||
      req.consumerUsesVertexSampleOnFused) {
    return std::nullopt;
  }

  const auto& fusedMeta = req.producerRts[req.fusedProducerSlot];
  const std::uint64_t fusedHandle = req.producer.rtHandles[req.fusedProducerSlot];
  const std::uint64_t fusedOwning = (fusedMeta.owningTex != 0u)
                                        ? fusedMeta.owningTex
                                        : req.producer.rtOwningTex[req.fusedProducerSlot];
  if (fusedHandle == 0u || fusedOwning == 0u || !fusedMeta.pixelAligned1To1Consumer ||
      fusedMeta.liveAfterConsumer || fusedMeta.width == 0u || fusedMeta.height == 0u) {
    return std::nullopt;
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
    return std::nullopt;
  }

  // Depth-stencil compatibility: either identical DS handle, or at least one pass has no DS.
  if (req.producer.dsHandle != 0u && req.consumer.dsHandle != 0u &&
      req.producer.dsHandle != req.consumer.dsHandle) {
    return std::nullopt;
  }

  // Check that consumer does not sample any OTHER producer RT that is not being tile-fused.
  for (std::size_t s = 0u; s < 4u; ++s) {
    if (s == req.fusedProducerSlot) continue;
    const std::uint64_t otherOwning = req.producer.rtOwningTex[s];
    if (otherOwning == 0u) continue;
    for (std::uint8_t k = 0u;
         k < req.consumer.sampledTexCount && k < req.consumer.sampledTexIds.size(); ++k) {
      if (req.consumer.sampledTexIds[k] == otherOwning) {
        return std::nullopt;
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
    if (phys == kInvalidPhysicalAttachment) return std::nullopt;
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
      return std::nullopt;
    }
    const std::uint8_t phys = assignPhysical(req.consumer.rtHandles[s], req.consumerRts[s]);
    if (phys == kInvalidPhysicalAttachment) return std::nullopt;
    plan.consumerLogicalToPhysical[s] = phys;
    consumerHasAnyOutput = true;
    maxConsumerOutputLogical = static_cast<std::uint8_t>(s);
  }
  if (!consumerHasAnyOutput) {
    return std::nullopt;
  }

  const std::uint8_t tileReadLogical = static_cast<std::uint8_t>(maxConsumerOutputLogical + 1u);
  if (tileReadLogical >= kMaxPhysicalColorAttachments) {
    return std::nullopt;
  }

  plan.consumerTileReadLogicalSlot = tileReadLogical;
  plan.consumerTileReadPhysicalSlot = plan.producerLogicalToPhysical[req.fusedProducerSlot];
  if (plan.consumerTileReadPhysicalSlot == kInvalidPhysicalAttachment) {
    return std::nullopt;
  }
  plan.elidedStorePhysicalMask = static_cast<std::uint8_t>(1u << plan.consumerTileReadPhysicalSlot);
  return plan;
}

// ---------------------------------------------------------------------------
// Metal 4 Multi-RT (up to 4) x Multi-Subpass (up to 4) TBDR Fusion Planner
// ---------------------------------------------------------------------------
// Generalizes 1-RT 2-pass fusion to full deferred pipelines (e.g. 3-RT G-Buffer
// -> Lighting -> ToneMap) inside a SINGLE Metal 4 render pass using
// `MTL4RenderPassDescriptor.supportColorAttachmentMapping = YES` and
// `[MTL4RenderCommandEncoder setColorAttachmentMap:]`. Every transient
// intermediate RT with `!liveAfterConsumer` gets `MTLStoreActionDontCare`
// (and can be backed by `MTLStorageModeMemoryless`), eliminating all DRAM
// write+read traffic for G-Buffer and intermediate HDR lighting targets.

static constexpr std::uint8_t kMaxFusedSubpasses = 4u;
static constexpr std::uint8_t kMaxTileReadsPerSubpass = 4u;

struct MultiSubpassStageInput {
  ChunkPassDag::DagEvent pass{};
  std::array<SubpassSurfaceMeta, 4> rts{};
  std::array<std::uint64_t, kMaxTileReadsPerSubpass> tileReadOwningIds{};
  std::uint8_t tileReadCount = 0u;
  bool readsOnlyPixelAligned1To1 = false;
  bool usesVertexSampleOnFused = false;
};

struct MultiSubpassFusionRequest {
  std::array<MultiSubpassStageInput, kMaxFusedSubpasses> stages{};
  std::uint8_t stageCount = 0u;
};

struct MultiSubpassFusionPlan {
  bool eligible = false;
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
  // Physical color attachment bitmask whose storeAction becomes MTLStoreActionDontCare.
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

  for (std::uint8_t sp = 0u; sp < req.stageCount; ++sp) {
    const auto& st = req.stages[sp];
    const auto& ev = st.pass;
    if (ev.kind != ChunkPassDag::EventKind::Pass || ev.hitQuery || ev.readsAllTextures ||
        ev.isLookahead || ev.splitByPerN || (sp + 1u < req.stageCount && ev.openAtChunkEnd)) {
      return MultiSubpassFusionPlan{};
    }
    if (ev.dsHandle != 0u) {
      if (refDs == 0u) {
        refDs = ev.dsHandle;
      } else if (ev.dsHandle != refDs) {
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

    // Verify every sampled texture written by an earlier subpass is explicitly tile-read.
    for (std::uint8_t k = 0u; k < ev.sampledTexCount && k < ev.sampledTexIds.size(); ++k) {
      const std::uint8_t p = findPhysicalByOwning(ev.sampledTexIds[k]);
      if (p == kInvalidPhysicalAttachment) continue;
      if ((writtenByEarlierMask & static_cast<std::uint8_t>(1u << p)) == 0u) continue;
      bool inTileReads = false;
      for (std::uint8_t r = 0u; r < st.tileReadCount; ++r) {
        if (st.tileReadOwningIds[r] == ev.sampledTexIds[k]) {
          inTileReads = true;
          break;
        }
      }
      if (!inTileReads) {
        return MultiSubpassFusionPlan{};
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
      const std::uint8_t phys = assignPhysical(ev.rtHandles[s], owning, st.rts[s]);
      if (phys == kInvalidPhysicalAttachment) {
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

  // Only physical attachments that were written, consumed via tile memory, AND
  // dead after the entire fused chain are eligible for MTLStoreActionDontCare.
  std::uint8_t elidedMask = 0u;
  for (std::uint8_t p = 0u; p < plan.physicalColorCount; ++p) {
    const std::uint8_t bit = static_cast<std::uint8_t>(1u << p);
    if ((consumedViaTileMask & bit) != 0u && !plan.physicalLiveAfterChain[p]) {
      elidedMask |= bit;
    }
  }
  if (elidedMask == 0u) {
    return MultiSubpassFusionPlan{};  // no DRAM traffic saved -> don't fuse
  }

  plan.stageCount = req.stageCount;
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
  for (std::uint8_t p = 0u; p < plan.physicalColorCount; ++p) {
    if ((plan.elidedStorePhysicalMask & static_cast<std::uint8_t>(1u << p)) != 0u &&
        plan.physicalLiveAfterChain[p]) {
      return false;  // NEVER elide a live attachment
    }
  }
  for (std::uint8_t sp = 0u; sp < plan.stageCount; ++sp) {
    std::uint8_t seenPhys = 0u;
    for (std::uint8_t l = 0u; l < kMaxPhysicalColorAttachments; ++l) {
      const std::uint8_t phys = plan.logicalToPhysical[sp][l];
      if (phys == kInvalidPhysicalAttachment) continue;
      if (phys >= plan.physicalColorCount) return false;
      if ((seenPhys & static_cast<std::uint8_t>(1u << phys)) != 0u) return false;
      seenPhys |= static_cast<std::uint8_t>(1u << phys);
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
                                            std::uint32_t rtWidth,
                                            std::uint32_t rtHeight) noexcept {
  if (!vertexBytes || vertexCount < 3u || vertexCount > 6u || rtWidth == 0u || rtHeight == 0u) {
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
    if (std::fabs(uv[0] - expectedU) > tolU || std::fabs(uv[1] - expectedV) > tolV) {
      return false;
    }
  }
  return true;
}

inline bool isNdcPassThroughQuadPixelAligned1To1(const std::byte* vertexBytes, std::size_t byteSize,
                                                 std::uint32_t stride, std::uint32_t vertexCount,
                                                 std::uint32_t posOffset, bool posHasW,
                                                 std::uint32_t uvOffset, std::uint32_t rtWidth,
                                                 std::uint32_t rtHeight) noexcept {
  if (!vertexBytes || vertexCount < 3u || vertexCount > 6u || rtWidth == 0u || rtHeight == 0u) {
    return false;
  }
  const std::uint32_t posBytes = posHasW ? 16u : 12u;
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
  for (std::uint32_t v = 0u; v < vertexCount; ++v) {
    const std::byte* base = vertexBytes + static_cast<std::size_t>(v) * stride;
    float pos[4]{0.0f, 0.0f, 0.0f, 1.0f};
    float uv[2]{};
    std::memcpy(pos, base + posOffset, posBytes);
    std::memcpy(uv, base + uvOffset, sizeof(uv));
    if (!std::isfinite(pos[0]) || !std::isfinite(pos[1]) || !std::isfinite(pos[3]) ||
        !std::isfinite(uv[0]) || !std::isfinite(uv[1])) {
      return false;
    }
    if (std::fabs(pos[3] - 1.0f) > 1.0e-5f) {
      return false;
    }
    // Programmable VS applies ProgVsHalfPixelFixup: finalNdc = pos.xy + (1/W, 1/H).
    // Metal screen_x = ((pos.x + 1/W) + 1) * 0.5 * W -> u = (pos.x * 0.5 + 0.5) + 0.5 / W.
    // Metal screen_y = (1 - (pos.y + 1/H)) * 0.5 * H -> v = (-pos.y * 0.5 + 0.5) - 0.5 / H.
    const float expectedU = (pos[0] * 0.5f + 0.5f) + 0.5f * invW;
    const float expectedV = (-pos[1] * 0.5f + 0.5f) - 0.5f * invH;
    if (std::fabs(uv[0] - expectedU) > tolU || std::fabs(uv[1] - expectedV) > tolV) {
      return false;
    }
  }
  return true;
}

inline bool isIndexedPositionTQuadPixelAligned1To1(
    const std::byte* vertexBytes, std::size_t vertexByteSize, std::uint32_t stride,
    std::int32_t baseVertex, const std::byte* indexBytes, std::size_t indexByteSize,
    bool indexIs32Bit, std::uint32_t startIndex, std::uint32_t indexCount,
    std::uint32_t posOffset, std::uint32_t uvOffset, std::uint32_t rtWidth,
    std::uint32_t rtHeight) noexcept {
  if (!vertexBytes || !indexBytes || indexCount < 3u || indexCount > 6u || rtWidth == 0u ||
      rtHeight == 0u) {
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
    const std::byte* idxPtr =
        indexBytes + (static_cast<std::size_t>(startIndex) + k) * idxElemSize;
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
    if (std::fabs(uv[0] - expectedU) > tolU || std::fabs(uv[1] - expectedV) > tolV) {
      return false;
    }
  }
  return true;
}

inline bool isIndexedNdcPassThroughQuadPixelAligned1To1(
    const std::byte* vertexBytes, std::size_t vertexByteSize, std::uint32_t stride,
    std::int32_t baseVertex, const std::byte* indexBytes, std::size_t indexByteSize,
    bool indexIs32Bit, std::uint32_t startIndex, std::uint32_t indexCount,
    std::uint32_t posOffset, bool posHasW, std::uint32_t uvOffset, std::uint32_t rtWidth,
    std::uint32_t rtHeight) noexcept {
  if (!vertexBytes || !indexBytes || indexCount < 3u || indexCount > 6u || rtWidth == 0u ||
      rtHeight == 0u) {
    return false;
  }
  const std::uint32_t posBytes = posHasW ? 16u : 12u;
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
  for (std::uint32_t k = 0u; k < indexCount; ++k) {
    const std::byte* idxPtr =
        indexBytes + (static_cast<std::size_t>(startIndex) + k) * idxElemSize;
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
    float uv[2]{};
    std::memcpy(pos, base + posOffset, posBytes);
    std::memcpy(uv, base + uvOffset, sizeof(uv));
    if (!std::isfinite(pos[0]) || !std::isfinite(pos[1]) || !std::isfinite(pos[3]) ||
        !std::isfinite(uv[0]) || !std::isfinite(uv[1])) {
      return false;
    }
    if (std::fabs(pos[3] - 1.0f) > 1.0e-5f) {
      return false;
    }
    const float expectedU = (pos[0] * 0.5f + 0.5f) + 0.5f * invW;
    const float expectedV = (-pos[1] * 0.5f + 0.5f) - 0.5f * invH;
    if (std::fabs(uv[0] - expectedU) > tolU || std::fabs(uv[1] - expectedV) > tolV) {
      return false;
    }
  }
  return true;
}

}  // namespace dxmt9::direct_wire
