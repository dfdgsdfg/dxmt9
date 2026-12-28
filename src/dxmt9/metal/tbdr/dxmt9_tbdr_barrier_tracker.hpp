#pragma once

// @formal-binding: domain=pass_lowering lean=Dxmt9Pass.PassAndBarrier tla=formal/tla/direct_wire/TbdrBarrierLiveness.tla

#include "metal/generated/dxmt9_tbdr_pass_tables.generated.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace dxmt9::direct_wire {

// Pure, bounded, zero-allocation queue-wide Metal 4 resource hazard tracker
// for Apple Silicon TBDR (`barrierAfterQueueStages:beforeStages:`).
//
// Models RAW (read-after-write), WAR (write-after-read), and WAW
// (write-after-write) dependencies across untracked MTLHeap / MTLTexture
// resources using a 3x3 (consumerStage x producerStage) monotonic barrier epoch
// matrix so waiting e.g. Fragment->Fragment never falsely marks Blit->Fragment
// as satisfied. Formally verified by `formal/tla/TbdrBarrierLiveness.tla`.

namespace cb_stage {
inline constexpr std::uint8_t None = 0u;
inline constexpr std::uint8_t Blit = 1u << 0;
inline constexpr std::uint8_t Vertex = 1u << 1;
inline constexpr std::uint8_t Fragment = 1u << 2;
inline constexpr std::uint8_t AllRender = Vertex | Fragment;
inline constexpr std::uint8_t All = Blit | Vertex | Fragment;
}  // namespace cb_stage

struct CbFenceWait {
  std::uint8_t fenceSlot = 0u;
  std::uint8_t consumerStages = cb_stage::None;
};

struct CbBarrierPlan {
  bool waitNeeded = false;
  bool needsDeviceVisibility = false;
  std::uint8_t producerStages = cb_stage::None;
  std::uint8_t consumerStages = cb_stage::None;
  // Subset of `producerStages` requiring MTL4VisibilityOptionDevice (RAW/WAW);
  // producer stages absent from this mask are execution-only WAR (`None`).
  std::uint8_t deviceVisProducerStages = cb_stage::None;
  std::uint8_t fenceWaitCount = 0u;
  std::array<CbFenceWait, 8> fenceWaits{};

  bool hasAnySync() const noexcept { return waitNeeded || fenceWaitCount > 0u; }
};

struct CbFenceUpdate {
  bool updateNeeded = false;
  std::uint8_t fenceSlot = 0u;
  std::uint8_t producerStages = cb_stage::None;
};

class CbHazardTracker {
public:
  static constexpr std::size_t kMaxTrackedResources = 128u;
  static constexpr std::size_t kNumStages = 3u;  // 0=Blit, 1=Vertex, 2=Fragment
  static constexpr std::size_t kFencePoolSize = 128u;
  static constexpr std::size_t kHashTableSize = 256u;
  static constexpr std::uint8_t kEmptyHashSlot = 0xffu;
  static constexpr std::uint64_t kAllSubresourcesMask = ~0ull;

  // Encodes `(mipLevel, slice)` into a disjoint 64-bit subresource mask:
  // - Cubemaps/arrays (`slice < 6`, `mipLevel < 10`): unique bits 0..59.
  // - 2D textures (`slice == 0`, `mipLevel` 10..13): unique bits 60..63.
  // - Anything beyond fails closed to `kAllSubresourcesMask`.
  static constexpr std::uint64_t subresourceMask(std::uint32_t mipLevel,
                                                 std::uint32_t slice) noexcept {
    return generated::tbdrSubresourceMask(mipLevel, slice);
  }

  CbHazardTracker() noexcept { hashIndex_.fill(kEmptyHashSlot); }

  void setFencePoolEnabled(bool enabled) noexcept { fencePoolEnabled_ = enabled; }
  bool fencePoolEnabled() const noexcept { return fencePoolEnabled_; }

  void reset() noexcept {
    count_ = 0u;
    hashIndex_.fill(kEmptyHashSlot);
    currentEpoch_ = 0u;
    for (auto& row : waitedExec_) {
      row.fill(0u);
    }
    for (auto& row : waitedDeviceVis_) {
      row.fill(0u);
    }
    untrackedWriteEpoch_.fill(0u);
    untrackedReadEpoch_.fill(0u);
    latestWriteEpoch_.fill(0u);
    fenceSlotEpoch_.fill(0u);
    fenceSlotStages_.fill(cb_stage::None);
    clearActiveEncoderFenceMask();
    lastRenderReadEpoch_ = 0u;
    lastRenderPassEpoch_ = 0u;
    bufferPatchWriteEpoch_ = 0u;
    activePassReadStages_ = cb_stage::None;
    activeComputeHasWork_ = false;
    globalReadStages_ = cb_stage::None;
    anyFenceUpdated_ = false;
    committedCbHead_ = 0u;
    committedCbCount_ = 0u;
    gpuCompletedEpoch_ = 0u;
  }

  bool anyFenceUpdated() const noexcept { return anyFenceUpdated_; }
  std::uint64_t currentEpoch() const noexcept { return currentEpoch_; }
  std::uint64_t gpuCompletedEpoch() const noexcept { return gpuCompletedEpoch_; }
  std::size_t trackedEntryCount() const noexcept { return count_; }
  bool hasUnwaitedTrackedWrite(std::uint64_t owningTexId) const noexcept {
    if (owningTexId == 0u || !anyFenceUpdated_ || currentEpoch_ == 0u) return false;
    const Entry* e = find(owningTexId);
    return e != nullptr && e->lastWriteStages != cb_stage::None && e->lastWriteEpoch != 0u &&
           !allConsumersWaitedWrite(*e);
  }

  std::uint64_t waitedEpochForStagePair(std::uint8_t consumerStage, std::uint8_t producerStage,
                                        bool deviceVisibility = true) const noexcept {
    const int c = stageIndex(consumerStage);
    const int p = stageIndex(producerStage);
    if (c < 0 || p < 0) return 0u;
    return deviceVisibility ? waitedDeviceVis_[c][p] : waitedExec_[c][p];
  }

  // Called when a Metal 4 command buffer commits on the single MTL4CommandQueue.
  // Tracks `(submittedMetal4Seq, currentEpoch_)` and advances all consumer
  // `waited_[c][p]` watermarks whenever prior CBs have retired on the GPU
  // (`cbSeq <= completedMetal4Seq`), allowing static upload / completed pass
  // entries to compact out of `entries_[128]` cleanly instead of saturating and
  // degrading the 128-slot MTLFence pool into queue-wide device barriers.
  void onCommandBufferCommitted(std::uint64_t submittedMetal4Seq = 0u,
                                std::uint64_t completedMetal4Seq = 0u) noexcept {
    if (submittedMetal4Seq != 0u && currentEpoch_ > 0u) {
      if (committedCbCount_ < kMaxCommittedCbHistory) {
        const std::size_t tail =
            (committedCbHead_ + committedCbCount_) & (kMaxCommittedCbHistory - 1u);
        committedCbSeq_[tail] = submittedMetal4Seq;
        committedCbEpoch_[tail] = currentEpoch_;
        ++committedCbCount_;
      } else if (generated::cbWaterlineCanRetireCommitted(committedCbSeq_[committedCbHead_],
                                                          completedMetal4Seq)) {
        gpuCompletedEpoch_ = generated::cbWaterlineAdvanceEpoch(
            gpuCompletedEpoch_, committedCbEpoch_[committedCbHead_]);
        committedCbSeq_[committedCbHead_] = submittedMetal4Seq;
        committedCbEpoch_[committedCbHead_] = currentEpoch_;
        committedCbHead_ = (committedCbHead_ + 1u) & (kMaxCommittedCbHistory - 1u);
      }
    }
    if (completedMetal4Seq != 0u) {
      while (committedCbCount_ > 0u && generated::cbWaterlineCanRetireCommitted(
                                           committedCbSeq_[committedCbHead_], completedMetal4Seq)) {
        gpuCompletedEpoch_ = generated::cbWaterlineAdvanceEpoch(
            gpuCompletedEpoch_, committedCbEpoch_[committedCbHead_]);
        committedCbHead_ = (committedCbHead_ + 1u) & (kMaxCommittedCbHistory - 1u);
        --committedCbCount_;
      }
      if (gpuCompletedEpoch_ > 0u) {
        for (auto& row : waitedExec_) {
          for (auto& w : row) {
            if (gpuCompletedEpoch_ > w) w = gpuCompletedEpoch_;
          }
        }
        for (auto& row : waitedDeviceVis_) {
          for (auto& w : row) {
            if (gpuCompletedEpoch_ > w) w = gpuCompletedEpoch_;
          }
        }
      }
    }
    if (count_ == 0u) return;
    std::size_t writeIdx = 0u;
    for (std::size_t i = 0u; i < count_; ++i) {
      const auto& e = entries_[i];
      const bool writeLive = e.lastWriteStages != cb_stage::None && !allConsumersWaitedWrite(e);
      const bool readLive = e.lastReadStages != cb_stage::None && !allConsumersWaitedRead(e);
      if (writeLive || readLive) {
        if (writeIdx != i) entries_[writeIdx] = e;
        ++writeIdx;
      }
    }
    if (writeIdx != count_) {
      count_ = writeIdx;
      rebuildHashTable();
    }
  }

  // Record an out-of-band blit/copy committed on the same MTL4CommandQueue
  // (e.g., Initializer zero-init or mipgen) so subsequent dependent render/blit
  // passes wait on MTLStageBlit via barrierAfterQueueStages. Uses a bounded
  // per-stage watermark rather than a sticky global latch so once each consumer
  // stage waits past this epoch, independent passes incur zero barriers.
  void recordExternalBlit() noexcept {
    ++currentEpoch_;
    anyFenceUpdated_ = true;
    untrackedWriteEpoch_[0] = currentEpoch_;
    latestWriteEpoch_[0] = currentEpoch_;
  }

  // Compute the minimal barrier required before opening a render pass that
  // writes `writeIds` (color/depth/stencil attachments) and samples
  // `sampledIds`. If `sampledUnknown` is true (e.g. DAG unavailable),
  // conservatively protects this pass against prior unwaited writes without
  // poisoning subsequent passes.
  CbBarrierPlan planRenderPass(std::span<const std::uint64_t> writeIds,
                               std::span<const std::uint64_t> sampledIds, bool sampledUnknown,
                               bool hasVertexSampledTex,
                               std::span<const std::uint64_t> writeSubMasks = {},
                               bool advanceWatermarks = true) noexcept {
    CbBarrierPlan plan{};
    if (!anyFenceUpdated_ || currentEpoch_ == 0u) {
      return plan;
    }

    // 1. Attachment WAW / Load-after-Write / WAR hazards occur in Fragment
    //    (attachment load/store/raster stage on Apple Silicon TBDR).
    //    Disjoint subresources (e.g. cubemap faces 0..5 or independent mips)
    //    skip false WAW/WAR barriers while whole-texture sampling still joins
    //    against every dirty subresource via `kAllSubresourcesMask`.
    if (!writeIds.empty()) {
      addUnwaitedWatermarks(plan, cb_stage::Fragment, untrackedWriteEpoch_,
                            /*needsVis=*/true);
      addUnwaitedWatermarks(plan, cb_stage::Fragment, untrackedReadEpoch_,
                            /*needsVis=*/false);
    }
    for (std::size_t i = 0u; i < writeIds.size(); ++i) {
      const std::uint64_t id = writeIds[i];
      if (id == 0u) continue;
      Entry* e = findMutable(id);
      if (!e) continue;
      const std::uint64_t wMask = (i < writeSubMasks.size() && writeSubMasks[i] != 0u)
                                      ? writeSubMasks[i]
                                      : kAllSubresourcesMask;
      if ((e->writtenSubresourceMask & wMask) != 0u) {
        addTrackedWriteHazard(plan, cb_stage::Fragment, *e);
      }
      if ((e->readSubresourceMask & wMask) != 0u) {
        addTrackedReadHazard(plan, cb_stage::Fragment, *e);
      }
    }

    // 2. Sampled-texture RAW hazards.
    if (sampledUnknown) {
      addUnwaitedWatermarks(plan, cb_stage::Fragment, latestWriteEpoch_, /*needsVis=*/true);
      if (hasVertexSampledTex) {
        addUnwaitedWatermarks(plan, cb_stage::Vertex, latestWriteEpoch_, /*needsVis=*/true);
      }
    } else {
      if (!sampledIds.empty()) {
        addUnwaitedWatermarks(plan, cb_stage::Fragment, untrackedWriteEpoch_,
                              /*needsVis=*/true);
        if (hasVertexSampledTex) {
          addUnwaitedWatermarks(plan, cb_stage::Vertex, untrackedWriteEpoch_,
                                /*needsVis=*/true);
        }
      }
      for (std::uint64_t id : sampledIds) {
        if (id == 0u) continue;
        Entry* e = findMutable(id);
        if (!e) continue;
        addTrackedWriteHazard(plan, cb_stage::Fragment, *e);
        if (hasVertexSampledTex) {
          addTrackedWriteHazard(plan, cb_stage::Vertex, *e);
        }
      }
    }

    // 3. Ordered GPU partial-patch buffer blit -> subsequent Vertex fetch RAW.
    if (bufferPatchWriteEpoch_ > 0u) {
      addUnwaited(plan, cb_stage::Vertex, cb_stage::Blit, bufferPatchWriteEpoch_,
                  /*needsVis=*/true);
    }

    if (advanceWatermarks) {
      advanceWaitedStages(plan);
    }
    return plan;
  }

  // On-demand guard called before a draw inside an open render pass when
  // binding a sampled texture (`vertexStage == true` for vertex texture fetch).
  // Guarantees zero missed RAW hazards even if the pass opened without DAG hints
  // or a draw dynamically introduces a texture not seen at pass-open time.
  CbBarrierPlan planDrawSampledTexture(std::uint64_t owningTexId, bool vertexStage) noexcept {
    CbBarrierPlan plan{};
    if (owningTexId == 0u || !anyFenceUpdated_ || currentEpoch_ == 0u) {
      return plan;
    }
    const std::uint8_t cons = vertexStage ? cb_stage::Vertex : cb_stage::Fragment;
    addUnwaitedWatermarks(plan, cons, untrackedWriteEpoch_, /*needsVis=*/true);
    if (Entry* e = findMutable(owningTexId); e) {
      addTrackedWriteHazard(plan, cons, *e);
    }
    advanceWaitedStages(plan);
    return plan;
  }

  // Compute minimal barrier before a blit/compute copy reading `readId`
  // (optional) and writing `writeId` (optional). When `writeEverReadByGpu` is
  // false (freshly created texture never sampled/rendered by GPU), skip
  // conservative WAR fallback waits against prior render reads.
  CbBarrierPlan planBlit(std::uint64_t readId, std::uint64_t writeId,
                         bool writeEverReadByGpu = true,
                         std::uint64_t readSubMask = kAllSubresourcesMask,
                         std::uint64_t writeSubMask = kAllSubresourcesMask,
                         bool advanceWatermarks = true) noexcept {
    CbBarrierPlan plan{};
    if (!anyFenceUpdated_ || currentEpoch_ == 0u) {
      return plan;
    }
    const std::uint64_t effReadMask = (readSubMask != 0u) ? readSubMask : kAllSubresourcesMask;
    const std::uint64_t effWriteMask = (writeSubMask != 0u) ? writeSubMask : kAllSubresourcesMask;
    if (readId != 0u) {
      addUnwaitedWatermarks(plan, cb_stage::Blit, untrackedWriteEpoch_, /*needsVis=*/true);
      if (Entry* e = findMutable(readId); e) {
        if ((e->writtenSubresourceMask & effReadMask) != 0u) {
          addTrackedWriteHazard(plan, cb_stage::Blit, *e);
        }
      }
    }
    if (writeId != 0u) {
      addUnwaitedWatermarks(plan, cb_stage::Blit, untrackedWriteEpoch_, /*needsVis=*/true);
      if (writeEverReadByGpu) {
        addUnwaitedWatermarks(plan, cb_stage::Blit, untrackedReadEpoch_, /*needsVis=*/false);
      }
      if (Entry* e = findMutable(writeId); e) {
        if ((e->writtenSubresourceMask & effWriteMask) != 0u) {
          addTrackedWriteHazard(plan, cb_stage::Blit, *e);
        }
        if ((e->readSubresourceMask & effWriteMask) != 0u) {
          addTrackedReadHazard(plan, cb_stage::Blit, *e);
        }
      } else if (writeEverReadByGpu &&
                 (globalReadStages_ & cb_stage::AllRender) != cb_stage::None) {
        // Non-RT/DS asset texture reads are not inserted into entries_ to avoid
        // overflowing tracking capacity; conservatively guard the first blit
        // write after a render pass that sampled textures against prior render
        // reads, without re-barriering subsequent independent blits.
        addUnwaited(plan, cb_stage::Blit, globalReadStages_ & cb_stage::AllRender,
                    lastRenderReadEpoch_, /*needsVis=*/false);
      }
    }
    if (advanceWatermarks) {
      advanceWaitedStages(plan);
    }
    return plan;
  }

  // Commit watermarks for a previously peeked (`advanceWatermarks=false`) plan
  // once the corresponding pass/blit actually encoded (A7-P1-M1).
  void commitBarrierPlan(const CbBarrierPlan& plan) noexcept { advanceWaitedStages(plan); }

  static constexpr std::uint64_t kBufferHazardIdTag = 1ull << 63;

  // Compute barrier before an inline GPU buffer partial-patch copy:
  // - WAR against any prior render pass's Vertex stage reads of VBs/IBs
  //   (`MTL4VisibilityOptionNone`, execution-only).
  // - Per-buffer WAW against a prior partial-patch Blit write to the same
  //   buffer (`MTL4VisibilityOptionDevice`), skipping unrelated disjoint buffers.
  CbBarrierPlan planBufferPatchBlit(std::uint64_t bufferId = 0u) noexcept {
    CbBarrierPlan plan{};
    if (!anyFenceUpdated_ || currentEpoch_ == 0u) {
      return plan;
    }
    if (lastRenderPassEpoch_ > 0u) {
      addUnwaited(plan, cb_stage::Blit, cb_stage::Vertex, lastRenderPassEpoch_,
                  /*needsVis=*/false);
    }
    if (bufferId != 0u) {
      addUnwaitedWatermarks(plan, cb_stage::Blit, untrackedWriteEpoch_, /*needsVis=*/true);
      if (Entry* e = findMutable(bufferId | kBufferHazardIdTag); e) {
        addTrackedWriteHazard(plan, cb_stage::Blit, *e);
      }
    } else if (bufferPatchWriteEpoch_ > 0u) {
      addUnwaited(plan, cb_stage::Blit, cb_stage::Blit, bufferPatchWriteEpoch_,
                  /*needsVis=*/true);
    }
    advanceWaitedStages(plan);
    return plan;
  }

  void recordActiveComputeBufferPatch(std::uint64_t bufferId = 0u) noexcept {
    const std::uint64_t targetEpoch = currentEpoch_ + 1u;
    activeComputeHasWork_ = true;
    anyFenceUpdated_ = true;
    bufferPatchWriteEpoch_ = std::max(bufferPatchWriteEpoch_, targetEpoch);
    latestWriteEpoch_[0] = std::max(latestWriteEpoch_[0], targetEpoch);
    if (bufferId != 0u) {
      if (Entry* e = findOrInsert(bufferId | kBufferHazardIdTag)) {
        e->lastWriteEpoch = targetEpoch;
        e->lastWriteStages = cb_stage::Blit;
      } else {
        untrackedWriteEpoch_[0] = std::max(untrackedWriteEpoch_[0], targetEpoch);
      }
    }
  }

  // Record the completion of a render pass (immediately before endEncoding on
  // Metal 4 so the returned CbFenceUpdate can be encoded via updateFence:).
  // Advances currentEpoch_ so future dependent passes observe the writes/reads.
  CbFenceUpdate recordRenderPass(std::span<const std::uint64_t> writeIds,
                                 std::span<const std::uint64_t> sampledIds, bool sampledUnknown,
                                 bool hasVertexSampledTex, bool emitFence = true,
                                 std::span<const std::uint64_t> writeSubMasks = {}) noexcept {
    ++currentEpoch_;
    anyFenceUpdated_ = true;
    lastRenderPassEpoch_ = currentEpoch_;
    latestWriteEpoch_[2] = currentEpoch_;
    const bool hadVertexRead =
        hasVertexSampledTex || (activePassReadStages_ & cb_stage::Vertex) != 0u;
    if (sampledUnknown) {
      const std::uint8_t rstage = hasVertexSampledTex ? cb_stage::AllRender : cb_stage::Fragment;
      globalReadStages_ |= rstage;
      lastRenderReadEpoch_ = currentEpoch_;
      bumpStageWatermarks(untrackedReadEpoch_, rstage, currentEpoch_);
    }
    if (activePassReadStages_ != cb_stage::None) {
      globalReadStages_ |= activePassReadStages_;
      lastRenderReadEpoch_ = currentEpoch_;
      activePassReadStages_ = cb_stage::None;
    }
    for (std::size_t i = 0u; i < writeIds.size(); ++i) {
      const std::uint64_t id = writeIds[i];
      if (id == 0u) continue;
      const std::uint64_t wMask = (i < writeSubMasks.size() && writeSubMasks[i] != 0u)
                                      ? writeSubMasks[i]
                                      : kAllSubresourcesMask;
      if (Entry* e = findOrInsert(id)) {
        recordEntryWrite(*e, cb_stage::Fragment, currentEpoch_, wMask);
      } else {
        untrackedWriteEpoch_[2] = std::max(untrackedWriteEpoch_[2], currentEpoch_);
      }
    }
    if (!sampledUnknown) {
      const std::uint8_t rstage = hasVertexSampledTex ? cb_stage::AllRender : cb_stage::Fragment;
      for (std::uint64_t id : sampledIds) {
        if (id == 0u) continue;
        globalReadStages_ |= rstage;
        lastRenderReadEpoch_ = currentEpoch_;
        if (Entry* e = findOrInsert(id)) {
          recordEntryRead(*e, rstage, currentEpoch_, emitFence, kAllSubresourcesMask);
        } else {
          bumpStageWatermarks(untrackedReadEpoch_, rstage, currentEpoch_);
        }
      }
    }
    clearActiveEncoderFenceMask();
    if (fencePoolEnabled_ && emitFence) {
      const std::uint8_t slot = generated::tbdrFenceSlotForEpoch(currentEpoch_);
      const std::uint8_t prodStages = hadVertexRead ? cb_stage::AllRender : cb_stage::Fragment;
      fenceSlotEpoch_[slot] = currentEpoch_;
      fenceSlotStages_[slot] = prodStages;
      return CbFenceUpdate{true, slot, prodStages};
    }
    return {};
  }

  // Record a draw-time sampled texture read inside an active render pass.
  // Callers may set `trackResource == false` for immutable non-RT/DS asset
  // textures so static material textures do not overflow `entries_` (blit
  // writes to untracked textures still observe `lastRenderReadEpoch_`).
  void recordActivePassSampledTexture(std::uint64_t owningTexId, bool vertexStage,
                                      bool trackResource = true) noexcept {
    if (owningTexId == 0u) return;
    const std::uint8_t rstage = vertexStage ? cb_stage::Vertex : cb_stage::Fragment;
    globalReadStages_ |= rstage;
    activePassReadStages_ |= rstage;
    // If the resource is already tracked (e.g. from a prior inline upload blit),
    // ALWAYS record the render-pass read even when `trackResource == false` so
    // a subsequent blit overwrite sees the Fragment/Vertex -> Blit WAR hazard.
    Entry* e = trackResource ? findOrInsert(owningTexId) : findMutable(owningTexId);
    if (e) {
      recordEntryRead(*e, rstage, currentEpoch_ + 1u);
    } else if (trackResource) {
      bumpStageWatermarks(untrackedReadEpoch_, rstage, currentEpoch_ + 1u);
    }
  }

  // Record a blit/copy inside an open coalesced compute encoder. Call
  // `finishComputeEncoder()` once immediately before `[comp endEncoding]` to
  // advance `currentEpoch_` and update a single MTLFence for the whole batch.
  void recordActiveComputeBlit(std::uint64_t readId, std::uint64_t writeId,
                               std::uint64_t readSubMask = kAllSubresourcesMask,
                               std::uint64_t writeSubMask = kAllSubresourcesMask) noexcept {
    const std::uint64_t targetEpoch = currentEpoch_ + 1u;
    activeComputeHasWork_ = true;
    anyFenceUpdated_ = true;
    const std::uint64_t effReadMask = (readSubMask != 0u) ? readSubMask : kAllSubresourcesMask;
    const std::uint64_t effWriteMask = (writeSubMask != 0u) ? writeSubMask : kAllSubresourcesMask;
    if (readId != 0u) {
      globalReadStages_ |= cb_stage::Blit;
      if (Entry* e = findOrInsert(readId)) {
        recordEntryRead(*e, cb_stage::Blit, targetEpoch, true, effReadMask);
      } else {
        untrackedReadEpoch_[0] = std::max(untrackedReadEpoch_[0], targetEpoch);
      }
    }
    if (writeId != 0u) {
      latestWriteEpoch_[0] = std::max(latestWriteEpoch_[0], targetEpoch);
      if (Entry* e = findOrInsert(writeId)) {
        recordEntryWrite(*e, cb_stage::Blit, targetEpoch, effWriteMask);
      } else {
        untrackedWriteEpoch_[0] = std::max(untrackedWriteEpoch_[0], targetEpoch);
      }
    }
  }

  CbFenceUpdate finishComputeEncoder() noexcept {
    clearActiveEncoderFenceMask();
    if (!activeComputeHasWork_) {
      return {};
    }
    activeComputeHasWork_ = false;
    ++currentEpoch_;
    anyFenceUpdated_ = true;
    if (fencePoolEnabled_) {
      const std::uint8_t slot = generated::tbdrFenceSlotForEpoch(currentEpoch_);
      fenceSlotEpoch_[slot] = currentEpoch_;
      fenceSlotStages_[slot] = cb_stage::Blit;
      return CbFenceUpdate{true, slot, cb_stage::Blit};
    }
    return {};
  }

  // Record completion of a standalone blit/compute copy.
  CbFenceUpdate recordBlit(std::uint64_t readId, std::uint64_t writeId, bool emitFence = true,
                           std::uint64_t readSubMask = kAllSubresourcesMask,
                           std::uint64_t writeSubMask = kAllSubresourcesMask) noexcept {
    ++currentEpoch_;
    anyFenceUpdated_ = true;
    clearActiveEncoderFenceMask();
    const std::uint64_t effReadMask = (readSubMask != 0u) ? readSubMask : kAllSubresourcesMask;
    const std::uint64_t effWriteMask = (writeSubMask != 0u) ? writeSubMask : kAllSubresourcesMask;
    if (readId != 0u) {
      globalReadStages_ |= cb_stage::Blit;
      if (Entry* e = findOrInsert(readId)) {
        recordEntryRead(*e, cb_stage::Blit, currentEpoch_, emitFence, effReadMask);
      } else {
        untrackedReadEpoch_[0] = std::max(untrackedReadEpoch_[0], currentEpoch_);
      }
    }
    if (writeId != 0u) {
      latestWriteEpoch_[0] = currentEpoch_;
      if (Entry* e = findOrInsert(writeId)) {
        recordEntryWrite(*e, cb_stage::Blit, currentEpoch_, effWriteMask);
      } else {
        untrackedWriteEpoch_[0] = std::max(untrackedWriteEpoch_[0], currentEpoch_);
      }
    }
    if (fencePoolEnabled_ && emitFence) {
      const std::uint8_t slot = generated::tbdrFenceSlotForEpoch(currentEpoch_);
      fenceSlotEpoch_[slot] = currentEpoch_;
      fenceSlotStages_[slot] = cb_stage::Blit;
      return CbFenceUpdate{true, slot, cb_stage::Blit};
    }
    return {};
  }

private:
  static constexpr std::size_t kMaxTrackedReadEpochs = 8u;

  struct Entry {
    std::uint64_t id = 0u;
    std::uint64_t lastWriteEpoch = 0u;
    std::uint64_t lastReadEpoch = 0u;
    std::uint64_t writtenSubresourceMask = kAllSubresourcesMask;
    std::uint64_t readSubresourceMask = kAllSubresourcesMask;
    std::uint8_t lastWriteStages = cb_stage::None;
    std::uint8_t lastReadStages = cb_stage::None;
    std::uint8_t readEpochCount = 0u;
    bool readFallbackNeeded = false;
    bool writeMultiDisjoint = false;
    std::array<std::uint64_t, kMaxTrackedReadEpochs> readEpochs{};
    std::array<std::uint8_t, kMaxTrackedReadEpochs> readEpochStages{};
  };

  static constexpr int stageIndex(std::uint8_t stage) noexcept {
    if (stage == cb_stage::Blit) return 0;
    if (stage == cb_stage::Vertex) return 1;
    if (stage == cb_stage::Fragment) return 2;
    return -1;
  }

  static void bumpStageWatermarks(std::array<std::uint64_t, kNumStages>& watermarks,
                                  std::uint8_t stageMask, std::uint64_t epoch) noexcept {
    for (std::size_t p = 0u; p < kNumStages; ++p) {
      if ((stageMask & (1u << p)) != 0u && epoch > watermarks[p]) {
        watermarks[p] = epoch;
      }
    }
  }

  bool consumerWaitedProducers(std::uint8_t consStage, std::uint8_t prodMask, std::uint64_t epoch,
                               bool needsVis) const noexcept {
    const int c = stageIndex(consStage);
    if (c < 0) return true;
    const auto& table = needsVis ? waitedDeviceVis_ : waitedExec_;
    for (std::size_t p = 0u; p < kNumStages; ++p) {
      if ((prodMask & (1u << p)) == 0u) continue;
      if (!generated::tbdrBarrierIsSatisfied(table[c][p], epoch)) return false;
    }
    return true;
  }

  bool allConsumersWaitedWrite(const Entry& e) const noexcept {
    if (e.lastWriteStages == cb_stage::None || e.lastWriteEpoch == 0u) return true;
    for (std::size_t c = 0u; c < kNumStages; ++c) {
      const std::uint8_t cBit = static_cast<std::uint8_t>(1u << c);
      if (!consumerWaitedProducers(cBit, e.lastWriteStages, e.lastWriteEpoch, /*needsVis=*/true))
        return false;
    }
    return true;
  }

  bool allConsumersWaitedStageMask(std::uint8_t prodMask, std::uint64_t epoch,
                                   bool needsVis = false) const noexcept {
    if (prodMask == cb_stage::None || epoch == 0u) return true;
    for (std::size_t c = 0u; c < kNumStages; ++c) {
      const std::uint8_t cBit = static_cast<std::uint8_t>(1u << c);
      if (!consumerWaitedProducers(cBit, prodMask, epoch, needsVis)) return false;
    }
    return true;
  }

  bool allConsumersWaitedRead(const Entry& e) const noexcept {
    return allConsumersWaitedStageMask(e.lastReadStages, e.lastReadEpoch, /*needsVis=*/false);
  }

  void recordEntryWrite(Entry& e, std::uint8_t wstage, std::uint64_t epoch,
                        std::uint64_t subMask = kAllSubresourcesMask) noexcept {
    const std::uint64_t effMask = (subMask != 0u) ? subMask : kAllSubresourcesMask;
    if (e.lastWriteEpoch == 0u || allConsumersWaitedWrite(e)) {
      e.lastWriteEpoch = epoch;
      e.lastWriteStages = wstage;
      e.writtenSubresourceMask = effMask;
      e.writeMultiDisjoint = false;
    } else {
      const bool disjoint = (e.writtenSubresourceMask & effMask) == 0u;
      e.lastWriteEpoch = std::max(e.lastWriteEpoch, epoch);
      e.lastWriteStages |= wstage;
      e.writtenSubresourceMask |= effMask;
      if (disjoint || e.writtenSubresourceMask != effMask) {
        e.writeMultiDisjoint = true;
      }
    }
  }

  void recordEntryRead(Entry& e, std::uint8_t rstage, std::uint64_t epoch, bool hasFence = true,
                       std::uint64_t subMask = kAllSubresourcesMask) noexcept {
    const std::uint64_t effMask = (subMask != 0u) ? subMask : kAllSubresourcesMask;
    if (e.lastReadEpoch == 0u || allConsumersWaitedRead(e)) {
      e.readEpochCount = 0u;
      e.readFallbackNeeded = !hasFence;
      e.lastReadStages = rstage;
      e.readSubresourceMask = effMask;
      if (hasFence) {
        e.readEpochs[0] = epoch;
        e.readEpochStages[0] = rstage;
        e.readEpochCount = 1u;
      }
    } else {
      e.lastReadStages |= rstage;
      e.readSubresourceMask |= effMask;
      if (!hasFence) {
        e.readFallbackNeeded = true;
      } else if (!e.readFallbackNeeded) {
        bool merged = false;
        for (std::uint8_t i = 0u; i < e.readEpochCount; ++i) {
          if (e.readEpochs[i] == epoch) {
            e.readEpochStages[i] |= rstage;
            merged = true;
            break;
          }
        }
        if (!merged) {
          if (e.readEpochCount == kMaxTrackedReadEpochs) {
            // Prune any read epochs already satisfied by global/GPU completion
            // watermarks before spilling to queue-wide barrier fallback.
            std::uint8_t kept = 0u;
            for (std::uint8_t i = 0u; i < e.readEpochCount; ++i) {
              if (!allConsumersWaitedStageMask(e.readEpochStages[i], e.readEpochs[i])) {
                if (kept != i) {
                  e.readEpochs[kept] = e.readEpochs[i];
                  e.readEpochStages[kept] = e.readEpochStages[i];
                }
                ++kept;
              }
            }
            e.readEpochCount = kept;
          }
          if (e.readEpochCount < kMaxTrackedReadEpochs) {
            e.readEpochs[e.readEpochCount] = epoch;
            e.readEpochStages[e.readEpochCount] = rstage;
            ++e.readEpochCount;
          } else {
            e.readFallbackNeeded = true;
          }
        }
      }
    }
    e.lastReadEpoch = std::max(e.lastReadEpoch, epoch);
  }

  bool isEncoderFenceBitSet(int c, std::uint8_t slot) const noexcept {
    return (activeEncoderFenceMask_[c][slot >> 6] & (1ull << (slot & 63u))) != 0u;
  }

  void setEncoderFenceBit(int c, std::uint8_t slot) noexcept {
    activeEncoderFenceMask_[c][slot >> 6] |= (1ull << (slot & 63u));
  }

  void clearActiveEncoderFenceMask() noexcept {
    for (auto& bits : activeEncoderFenceMask_) {
      bits.fill(0u);
    }
  }

  static std::size_t hashId(std::uint64_t id) noexcept {
    const std::uint64_t mixed = id * 0x9e3779b97f4a7c15ull;
    return static_cast<std::size_t>((mixed ^ (mixed >> 32)) & (kHashTableSize - 1u));
  }

  void rebuildHashTable() noexcept {
    hashIndex_.fill(kEmptyHashSlot);
    for (std::size_t i = 0u; i < count_; ++i) {
      std::size_t h = hashId(entries_[i].id);
      while (hashIndex_[h] != kEmptyHashSlot) {
        h = (h + 1u) & (kHashTableSize - 1u);
      }
      hashIndex_[h] = static_cast<std::uint8_t>(i);
    }
  }

  bool tryAddFenceWait(CbBarrierPlan& plan, std::uint8_t consStage, std::uint64_t eventEpoch,
                       std::uint8_t prodMask) noexcept {
    if (!fencePoolEnabled_ || eventEpoch == 0u) return false;
    const int c = stageIndex(consStage);
    if (c < 0) return false;
    const std::uint8_t slot = generated::tbdrFenceSlotForEpoch(eventEpoch);
    if (fenceSlotEpoch_[slot] != eventEpoch || (fenceSlotStages_[slot] & prodMask) != prodMask) {
      return false;
    }
    if (isEncoderFenceBitSet(c, slot)) {
      return true;
    }
    for (std::uint8_t i = 0u; i < plan.fenceWaitCount; ++i) {
      if (plan.fenceWaits[i].fenceSlot == slot) {
        plan.fenceWaits[i].consumerStages |= consStage;
        setEncoderFenceBit(c, slot);
        return true;
      }
    }
    if (plan.fenceWaitCount >= plan.fenceWaits.size()) {
      return false;
    }
    plan.fenceWaits[plan.fenceWaitCount++] = CbFenceWait{slot, consStage};
    setEncoderFenceBit(c, slot);
    return true;
  }

  void addTrackedWriteHazard(CbBarrierPlan& plan, std::uint8_t consStage, Entry& e) noexcept {
    if (e.lastWriteStages == cb_stage::None || e.lastWriteEpoch == 0u) return;
    if (consumerWaitedProducers(consStage, e.lastWriteStages, e.lastWriteEpoch,
                                /*needsVis=*/true)) {
      return;
    }
    // When multiple disjoint subresource writes executed concurrently without
    // a barrier between them, a single-fence wait on the latest epoch cannot
    // guarantee completion of earlier parallel writers; use a queue-stage
    // barrier covering all producer stages in `e.lastWriteStages`.
    const std::uint8_t writeSlot = generated::tbdrFenceSlotForEpoch(e.lastWriteEpoch);
    if (generated::tbdrCanUseSingleFenceForWrite(fencePoolEnabled_, e.writeMultiDisjoint,
                                                 fenceSlotEpoch_[writeSlot], e.lastWriteEpoch,
                                                 fenceSlotStages_[writeSlot], e.lastWriteStages) &&
        tryAddFenceWait(plan, consStage, e.lastWriteEpoch, e.lastWriteStages)) {
      return;
    }
    addUnwaitedHazard(plan, consStage, e.lastWriteStages, e.lastWriteEpoch,
                      generated::TbdrHazardKind::Raw);
  }

  void addTrackedReadHazard(CbBarrierPlan& plan, std::uint8_t consStage, Entry& e) noexcept {
    if (e.lastReadStages == cb_stage::None || e.lastReadEpoch == 0u) return;
    if (consumerWaitedProducers(consStage, e.lastReadStages, e.lastReadEpoch,
                                /*needsVis=*/false)) {
      return;
    }
    if (fencePoolEnabled_ && !e.readFallbackNeeded && e.readEpochCount > 0u) {
      // Check if every unwaited reader epoch has a valid fence slot and fits in plan.fenceWaits.
      const int c = stageIndex(consStage);
      bool allFenceable = (c >= 0);
      std::uint8_t newSlotsNeeded = 0u;
      std::array<std::uint64_t, 2> seenNewMask{};
      for (std::uint8_t i = 0u; allFenceable && i < e.readEpochCount; ++i) {
        if (consumerWaitedProducers(consStage, e.readEpochStages[i], e.readEpochs[i],
                                    /*needsVis=*/false)) {
          continue;
        }
        const std::uint8_t slot = generated::tbdrFenceSlotForEpoch(e.readEpochs[i]);
        if (fenceSlotEpoch_[slot] != e.readEpochs[i] ||
            (fenceSlotStages_[slot] & e.readEpochStages[i]) != e.readEpochStages[i]) {
          allFenceable = false;
          break;
        }
        if (isEncoderFenceBitSet(c, slot)) continue;
        bool alreadyInPlan = false;
        for (std::uint8_t j = 0u; j < plan.fenceWaitCount; ++j) {
          if (plan.fenceWaits[j].fenceSlot == slot) {
            alreadyInPlan = true;
            break;
          }
        }
        const std::uint64_t slotBit = 1ull << (slot & 63u);
        if (!alreadyInPlan && (seenNewMask[slot >> 6] & slotBit) == 0u) {
          seenNewMask[slot >> 6] |= slotBit;
          ++newSlotsNeeded;
        }
      }
      if (allFenceable && static_cast<std::size_t>(plan.fenceWaitCount) + newSlotsNeeded <=
                              plan.fenceWaits.size()) {
        for (std::uint8_t i = 0u; i < e.readEpochCount; ++i) {
          if (consumerWaitedProducers(consStage, e.readEpochStages[i], e.readEpochs[i],
                                      /*needsVis=*/false)) {
            continue;
          }
          (void)tryAddFenceWait(plan, consStage, e.readEpochs[i], e.readEpochStages[i]);
        }
        return;
      }
    }
    addUnwaitedHazard(plan, consStage, e.lastReadStages, e.lastReadEpoch,
                      generated::TbdrHazardKind::War);
  }

  void addUnwaitedHazard(CbBarrierPlan& plan, std::uint8_t consStage, std::uint8_t prodMask,
                         std::uint64_t eventEpoch,
                         generated::TbdrHazardKind hazardKind) const noexcept {
    addUnwaited(plan, consStage, prodMask, eventEpoch,
                generated::tbdrHazardNeedsDeviceVisibility(hazardKind));
  }

  void addUnwaitedWatermarks(CbBarrierPlan& plan, std::uint8_t consStage,
                             const std::array<std::uint64_t, kNumStages>& watermarks,
                             bool needsVis) const noexcept {
    for (std::size_t p = 0u; p < kNumStages; ++p) {
      if (watermarks[p] > 0u) {
        addUnwaited(plan, consStage, static_cast<std::uint8_t>(1u << p), watermarks[p], needsVis);
      }
    }
  }

  void addUnwaited(CbBarrierPlan& plan, std::uint8_t consStage, std::uint8_t prodMask,
                   std::uint64_t eventEpoch, bool needsVis) const noexcept {
    if (prodMask == cb_stage::None || eventEpoch == 0u) return;
    const int c = stageIndex(consStage);
    if (c < 0) return;
    const auto& table = needsVis ? waitedDeviceVis_ : waitedExec_;
    for (std::size_t p = 0u; p < kNumStages; ++p) {
      const std::uint8_t pBit = static_cast<std::uint8_t>(1u << p);
      if ((prodMask & pBit) == 0u) continue;
      const auto sync =
          dxmt9::direct_wire::generated::decideTbdrBarrierSync(eventEpoch, table[c][p], needsVis);
      if (sync.waitNeeded) {
        plan.waitNeeded = true;
        if (sync.needsDeviceVisibility) {
          plan.needsDeviceVisibility = true;
          plan.deviceVisProducerStages |= pBit;
        }
        plan.producerStages |= pBit;
        plan.consumerStages |= consStage;
      }
    }
  }

  const Entry* find(std::uint64_t id) const noexcept {
    if (count_ == 0u) return nullptr;
    std::size_t h = hashId(id);
    for (std::size_t probe = 0u; probe < kHashTableSize; ++probe) {
      const std::uint8_t idx = hashIndex_[h];
      if (idx == kEmptyHashSlot) return nullptr;
      if (entries_[idx].id == id) return &entries_[idx];
      h = (h + 1u) & (kHashTableSize - 1u);
    }
    return nullptr;
  }

  Entry* findMutable(std::uint64_t id) noexcept {
    if (count_ == 0u) return nullptr;
    std::size_t h = hashId(id);
    for (std::size_t probe = 0u; probe < kHashTableSize; ++probe) {
      const std::uint8_t idx = hashIndex_[h];
      if (idx == kEmptyHashSlot) return nullptr;
      if (entries_[idx].id == id) return &entries_[idx];
      h = (h + 1u) & (kHashTableSize - 1u);
    }
    return nullptr;
  }

  Entry* findOrInsert(std::uint64_t id) noexcept {
    std::size_t h = hashId(id);
    std::size_t emptySlot = kHashTableSize;
    for (std::size_t probe = 0u; probe < kHashTableSize; ++probe) {
      const std::uint8_t idx = hashIndex_[h];
      if (idx == kEmptyHashSlot) {
        emptySlot = h;
        break;
      }
      if (entries_[idx].id == id) return &entries_[idx];
      h = (h + 1u) & (kHashTableSize - 1u);
    }
    if (count_ >= kMaxTrackedResources) {
      // First look for a fully satisfied entry we can recycle without raising
      // any watermark; otherwise evict the oldest entry by folding its live
      // write/read epochs into the sound per-stage watermarks.
      std::size_t victim = 0u;
      std::uint64_t oldestEpoch = ~0ull;
      for (std::size_t i = 0u; i < count_; ++i) {
        const auto& e = entries_[i];
        const bool writeLive = e.lastWriteStages != cb_stage::None && !allConsumersWaitedWrite(e);
        const bool readLive = e.lastReadStages != cb_stage::None && !allConsumersWaitedRead(e);
        if (!writeLive && !readLive) {
          entries_[i] = Entry{.id = id};
          rebuildHashTable();
          return &entries_[i];
        }
        const std::uint64_t maxEp = std::max(e.lastWriteEpoch, e.lastReadEpoch);
        if (maxEp < oldestEpoch) {
          oldestEpoch = maxEp;
          victim = i;
        }
      }
      const auto& old = entries_[victim];
      if (old.lastWriteStages != cb_stage::None && !allConsumersWaitedWrite(old)) {
        bumpStageWatermarks(untrackedWriteEpoch_, old.lastWriteStages, old.lastWriteEpoch);
      }
      if (old.lastReadStages != cb_stage::None && !allConsumersWaitedRead(old)) {
        bumpStageWatermarks(untrackedReadEpoch_, old.lastReadStages, old.lastReadEpoch);
      }
      entries_[victim] = Entry{.id = id};
      rebuildHashTable();
      return &entries_[victim];
    }
    const std::size_t newIdx = count_++;
    Entry& e = entries_[newIdx];
    e = Entry{.id = id};
    if (emptySlot < kHashTableSize) {
      hashIndex_[emptySlot] = static_cast<std::uint8_t>(newIdx);
    } else {
      rebuildHashTable();
    }
    return &e;
  }

  void advanceWaitedStages(const CbBarrierPlan& plan) noexcept {
    if (!plan.waitNeeded) return;
    for (std::size_t c = 0u; c < kNumStages; ++c) {
      if ((plan.consumerStages & (1u << c)) == 0u) continue;
      for (std::size_t p = 0u; p < kNumStages; ++p) {
        const std::uint8_t pBit = static_cast<std::uint8_t>(1u << p);
        if ((plan.producerStages & pBit) == 0u) continue;
        waitedExec_[c][p] = generated::tbdrNextWaitedExecEpoch(waitedExec_[c][p], currentEpoch_,
                                                               plan.waitNeeded, true, true);
        // Only advance device-visibility watermarks when this barrier actually
        // flushes/invalidates device memory for producer stage `p`. An
        // execution-only WAR barrier (`MTL4VisibilityOptionNone`) must never
        // satisfy a prior RAW/WAW device-visibility requirement.
        waitedDeviceVis_[c][p] = generated::tbdrNextWaitedDeviceVisEpoch(
            waitedDeviceVis_[c][p], currentEpoch_, plan.waitNeeded, true, true,
            plan.needsDeviceVisibility, (plan.deviceVisProducerStages & pBit) != 0u);
      }
    }
  }

  std::array<Entry, kMaxTrackedResources> entries_{};
  std::array<std::uint8_t, kHashTableSize> hashIndex_{};
  std::size_t count_ = 0u;
  bool fencePoolEnabled_ = false;
  bool anyFenceUpdated_ = false;
  bool activeComputeHasWork_ = false;
  std::uint64_t currentEpoch_ = 0u;
  std::array<std::array<std::uint64_t, kNumStages>, kNumStages> waitedExec_{};
  std::array<std::array<std::uint64_t, kNumStages>, kNumStages> waitedDeviceVis_{};
  std::array<std::uint64_t, kNumStages> untrackedWriteEpoch_{};
  std::array<std::uint64_t, kNumStages> untrackedReadEpoch_{};
  std::array<std::uint64_t, kNumStages> latestWriteEpoch_{};
  std::array<std::uint64_t, kFencePoolSize> fenceSlotEpoch_{};
  std::array<std::uint8_t, kFencePoolSize> fenceSlotStages_{};
  std::array<std::array<std::uint64_t, 2>, kNumStages> activeEncoderFenceMask_{};
  std::uint64_t lastRenderReadEpoch_ = 0u;
  std::uint64_t lastRenderPassEpoch_ = 0u;
  std::uint64_t bufferPatchWriteEpoch_ = 0u;
  std::uint8_t activePassReadStages_ = cb_stage::None;
  std::uint8_t globalReadStages_ = cb_stage::None;
  static constexpr std::size_t kMaxCommittedCbHistory = 32u;
  std::array<std::uint64_t, kMaxCommittedCbHistory> committedCbSeq_{};
  std::array<std::uint64_t, kMaxCommittedCbHistory> committedCbEpoch_{};
  std::size_t committedCbHead_ = 0u;
  std::size_t committedCbCount_ = 0u;
  std::uint64_t gpuCompletedEpoch_ = 0u;
};

}  // namespace dxmt9::direct_wire
