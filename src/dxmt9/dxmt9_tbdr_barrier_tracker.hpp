#pragma once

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
// as satisfied. Formally verified by `specs/verification/tla/TbdrBarrierLiveness.tla`.

namespace cb_stage {
inline constexpr std::uint8_t None = 0u;
inline constexpr std::uint8_t Blit = 1u << 0;
inline constexpr std::uint8_t Vertex = 1u << 1;
inline constexpr std::uint8_t Fragment = 1u << 2;
inline constexpr std::uint8_t AllRender = Vertex | Fragment;
inline constexpr std::uint8_t All = Blit | Vertex | Fragment;
}  // namespace cb_stage

struct CbBarrierPlan {
  bool waitNeeded = false;
  std::uint8_t producerStages = cb_stage::None;
  std::uint8_t consumerStages = cb_stage::None;
};

class CbHazardTracker {
public:
  static constexpr std::size_t kMaxTrackedResources = 128u;
  static constexpr std::size_t kNumStages = 3u;  // 0=Blit, 1=Vertex, 2=Fragment

  void reset() noexcept {
    count_ = 0u;
    currentEpoch_ = 0u;
    for (auto& row : waited_) {
      row.fill(0u);
    }
    untrackedWriteEpoch_.fill(0u);
    untrackedReadEpoch_.fill(0u);
    latestWriteEpoch_.fill(0u);
    lastRenderReadEpoch_ = 0u;
    activePassReadStages_ = cb_stage::None;
    globalReadStages_ = cb_stage::None;
    anyFenceUpdated_ = false;
  }

  bool anyFenceUpdated() const noexcept { return anyFenceUpdated_; }
  std::uint64_t currentEpoch() const noexcept { return currentEpoch_; }

  std::uint64_t waitedEpochForStagePair(std::uint8_t consumerStage,
                                        std::uint8_t producerStage) const noexcept {
    const int c = stageIndex(consumerStage);
    const int p = stageIndex(producerStage);
    if (c < 0 || p < 0) return 0u;
    return waited_[c][p];
  }

  // Called when a Metal 4 command buffer commits on the single MTL4CommandQueue.
  // Because `barrierAfterQueueStages:` synchronizes across CB boundaries on the
  // same queue without MTLEvent drains, live unwaited resource epochs MUST
  // persist across CB commits. Compact entries whose recorded producer stages
  // have already been waited by all three consumer stages.
  void onCommandBufferCommitted() noexcept {
    if (count_ == 0u) return;
    std::size_t writeIdx = 0u;
    for (std::size_t i = 0u; i < count_; ++i) {
      const auto& e = entries_[i];
      const bool writeLive = e.lastWriteStages != cb_stage::None &&
                             !allConsumersWaitedProducers(e.lastWriteStages, e.lastWriteEpoch);
      const bool readLive = e.lastReadStages != cb_stage::None &&
                            !allConsumersWaitedProducers(e.lastReadStages, e.lastReadEpoch);
      if (writeLive || readLive) {
        if (writeIdx != i) entries_[writeIdx] = e;
        ++writeIdx;
      }
    }
    count_ = writeIdx;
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
                               bool hasVertexSampledTex) noexcept {
    CbBarrierPlan plan{};
    if (!anyFenceUpdated_ || currentEpoch_ == 0u) {
      return plan;
    }

    // 1. Attachment WAW / Load-after-Write / WAR hazards occur in Fragment
    //    (attachment load/store/raster stage on Apple Silicon TBDR).
    if (!writeIds.empty()) {
      addUnwaitedWatermarks(plan, cb_stage::Fragment, untrackedWriteEpoch_);
      addUnwaitedWatermarks(plan, cb_stage::Fragment, untrackedReadEpoch_);
    }
    for (std::uint64_t id : writeIds) {
      if (id == 0u) continue;
      const Entry* e = find(id);
      if (!e) continue;
      addUnwaited(plan, cb_stage::Fragment, e->lastWriteStages, e->lastWriteEpoch);
      addUnwaited(plan, cb_stage::Fragment, e->lastReadStages, e->lastReadEpoch);
    }

    // 2. Sampled-texture RAW hazards.
    if (sampledUnknown) {
      addUnwaitedWatermarks(plan, cb_stage::Fragment, latestWriteEpoch_);
      if (hasVertexSampledTex) {
        addUnwaitedWatermarks(plan, cb_stage::Vertex, latestWriteEpoch_);
      }
    } else {
      if (!sampledIds.empty()) {
        addUnwaitedWatermarks(plan, cb_stage::Fragment, untrackedWriteEpoch_);
        if (hasVertexSampledTex) {
          addUnwaitedWatermarks(plan, cb_stage::Vertex, untrackedWriteEpoch_);
        }
      }
      for (std::uint64_t id : sampledIds) {
        if (id == 0u) continue;
        const Entry* e = find(id);
        if (!e) continue;
        addUnwaited(plan, cb_stage::Fragment, e->lastWriteStages, e->lastWriteEpoch);
        if (hasVertexSampledTex) {
          addUnwaited(plan, cb_stage::Vertex, e->lastWriteStages, e->lastWriteEpoch);
        }
      }
    }

    advanceWaitedStages(plan);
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
    addUnwaitedWatermarks(plan, cons, untrackedWriteEpoch_);
    if (const Entry* e = find(owningTexId); e) {
      addUnwaited(plan, cons, e->lastWriteStages, e->lastWriteEpoch);
    }
    advanceWaitedStages(plan);
    return plan;
  }

  // Compute minimal barrier before a blit/compute copy reading `readId`
  // (optional) and writing `writeId` (optional).
  CbBarrierPlan planBlit(std::uint64_t readId, std::uint64_t writeId) noexcept {
    CbBarrierPlan plan{};
    if (!anyFenceUpdated_ || currentEpoch_ == 0u) {
      return plan;
    }
    if (readId != 0u) {
      addUnwaitedWatermarks(plan, cb_stage::Blit, untrackedWriteEpoch_);
      if (const Entry* e = find(readId); e) {
        addUnwaited(plan, cb_stage::Blit, e->lastWriteStages, e->lastWriteEpoch);
      }
    }
    if (writeId != 0u) {
      addUnwaitedWatermarks(plan, cb_stage::Blit, untrackedWriteEpoch_);
      addUnwaitedWatermarks(plan, cb_stage::Blit, untrackedReadEpoch_);
      if (const Entry* e = find(writeId); e) {
        addUnwaited(plan, cb_stage::Blit, e->lastWriteStages, e->lastWriteEpoch);
        addUnwaited(plan, cb_stage::Blit, e->lastReadStages, e->lastReadEpoch);
      } else if ((globalReadStages_ & cb_stage::AllRender) != cb_stage::None) {
        // Non-RT/DS asset texture reads are not inserted into entries_ to avoid
        // overflowing tracking capacity; conservatively guard the first blit
        // write after a render pass that sampled textures against prior render
        // reads, without re-barriering subsequent independent blits.
        addUnwaited(plan, cb_stage::Blit, globalReadStages_ & cb_stage::AllRender,
                    lastRenderReadEpoch_);
      }
    }
    advanceWaitedStages(plan);
    return plan;
  }

  // Record the completion of a render pass (after endEncoding on Metal 4).
  // Advances currentEpoch_ so future dependent passes observe the writes/reads.
  void recordRenderPass(std::span<const std::uint64_t> writeIds,
                        std::span<const std::uint64_t> sampledIds, bool sampledUnknown,
                        bool hasVertexSampledTex) noexcept {
    ++currentEpoch_;
    anyFenceUpdated_ = true;
    latestWriteEpoch_[2] = currentEpoch_;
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
    for (std::uint64_t id : writeIds) {
      if (id == 0u) continue;
      if (Entry* e = findOrInsert(id)) {
        e->lastWriteEpoch = currentEpoch_;
        e->lastWriteStages |= cb_stage::Fragment;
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
          e->lastReadEpoch = currentEpoch_;
          e->lastReadStages |= rstage;
        } else {
          bumpStageWatermarks(untrackedReadEpoch_, rstage, currentEpoch_);
        }
      }
    }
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
      e->lastReadEpoch = currentEpoch_ + 1u;
      e->lastReadStages |= rstage;
    } else if (trackResource) {
      bumpStageWatermarks(untrackedReadEpoch_, rstage, currentEpoch_ + 1u);
    }
  }

  // Record completion of a blit/compute copy.
  void recordBlit(std::uint64_t readId, std::uint64_t writeId) noexcept {
    ++currentEpoch_;
    anyFenceUpdated_ = true;
    if (readId != 0u) {
      globalReadStages_ |= cb_stage::Blit;
      if (Entry* e = findOrInsert(readId)) {
        e->lastReadEpoch = currentEpoch_;
        e->lastReadStages |= cb_stage::Blit;
      } else {
        untrackedReadEpoch_[0] = std::max(untrackedReadEpoch_[0], currentEpoch_);
      }
    }
    if (writeId != 0u) {
      latestWriteEpoch_[0] = currentEpoch_;
      if (Entry* e = findOrInsert(writeId)) {
        e->lastWriteEpoch = currentEpoch_;
        e->lastWriteStages |= cb_stage::Blit;
      } else {
        untrackedWriteEpoch_[0] = std::max(untrackedWriteEpoch_[0], currentEpoch_);
      }
    }
  }

private:
  struct Entry {
    std::uint64_t id = 0u;
    std::uint64_t lastWriteEpoch = 0u;
    std::uint64_t lastReadEpoch = 0u;
    std::uint8_t lastWriteStages = cb_stage::None;
    std::uint8_t lastReadStages = cb_stage::None;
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

  bool allConsumersWaitedProducers(std::uint8_t prodMask, std::uint64_t epoch) const noexcept {
    for (std::size_t p = 0u; p < kNumStages; ++p) {
      if ((prodMask & (1u << p)) == 0u) continue;
      for (std::size_t c = 0u; c < kNumStages; ++c) {
        if (waited_[c][p] < epoch) return false;
      }
    }
    return true;
  }

  void addUnwaitedWatermarks(
      CbBarrierPlan& plan, std::uint8_t consStage,
      const std::array<std::uint64_t, kNumStages>& watermarks) const noexcept {
    for (std::size_t p = 0u; p < kNumStages; ++p) {
      if (watermarks[p] > 0u) {
        addUnwaited(plan, consStage, static_cast<std::uint8_t>(1u << p), watermarks[p]);
      }
    }
  }

  void addUnwaited(CbBarrierPlan& plan, std::uint8_t consStage, std::uint8_t prodMask,
                   std::uint64_t eventEpoch) const noexcept {
    if (prodMask == cb_stage::None || eventEpoch == 0u) return;
    const int c = stageIndex(consStage);
    if (c < 0) return;
    for (std::size_t p = 0u; p < kNumStages; ++p) {
      const std::uint8_t pBit = static_cast<std::uint8_t>(1u << p);
      if ((prodMask & pBit) == 0u) continue;
      if (eventEpoch > waited_[c][p]) {
        plan.waitNeeded = true;
        plan.producerStages |= pBit;
        plan.consumerStages |= consStage;
      }
    }
  }

  const Entry* find(std::uint64_t id) const noexcept {
    for (std::size_t i = 0u; i < count_; ++i) {
      if (entries_[i].id == id) return &entries_[i];
    }
    return nullptr;
  }

  Entry* findMutable(std::uint64_t id) noexcept {
    for (std::size_t i = 0u; i < count_; ++i) {
      if (entries_[i].id == id) return &entries_[i];
    }
    return nullptr;
  }

  Entry* findOrInsert(std::uint64_t id) noexcept {
    for (std::size_t i = 0u; i < count_; ++i) {
      if (entries_[i].id == id) return &entries_[i];
    }
    if (count_ >= kMaxTrackedResources) {
      // First look for a fully satisfied entry we can recycle without raising
      // any watermark; otherwise evict the oldest entry by folding its live
      // write/read epochs into the sound per-stage watermarks.
      std::size_t victim = 0u;
      std::uint64_t oldestEpoch = ~0ull;
      for (std::size_t i = 0u; i < count_; ++i) {
        const auto& e = entries_[i];
        const bool writeLive = e.lastWriteStages != cb_stage::None &&
                               !allConsumersWaitedProducers(e.lastWriteStages, e.lastWriteEpoch);
        const bool readLive = e.lastReadStages != cb_stage::None &&
                              !allConsumersWaitedProducers(e.lastReadStages, e.lastReadEpoch);
        if (!writeLive && !readLive) {
          entries_[i] = Entry{.id = id};
          return &entries_[i];
        }
        const std::uint64_t maxEp = std::max(e.lastWriteEpoch, e.lastReadEpoch);
        if (maxEp < oldestEpoch) {
          oldestEpoch = maxEp;
          victim = i;
        }
      }
      const auto& old = entries_[victim];
      if (old.lastWriteStages != cb_stage::None) {
        bumpStageWatermarks(untrackedWriteEpoch_, old.lastWriteStages, old.lastWriteEpoch);
      }
      if (old.lastReadStages != cb_stage::None) {
        bumpStageWatermarks(untrackedReadEpoch_, old.lastReadStages, old.lastReadEpoch);
      }
      entries_[victim] = Entry{.id = id};
      return &entries_[victim];
    }
    Entry& e = entries_[count_++];
    e = Entry{.id = id};
    return &e;
  }

  void advanceWaitedStages(const CbBarrierPlan& plan) noexcept {
    if (!plan.waitNeeded) return;
    for (std::size_t c = 0u; c < kNumStages; ++c) {
      if ((plan.consumerStages & (1u << c)) == 0u) continue;
      for (std::size_t p = 0u; p < kNumStages; ++p) {
        if ((plan.producerStages & (1u << p)) == 0u) continue;
        if (currentEpoch_ > waited_[c][p]) {
          waited_[c][p] = currentEpoch_;
        }
      }
    }
  }

  std::array<Entry, kMaxTrackedResources> entries_{};
  std::size_t count_ = 0u;
  bool anyFenceUpdated_ = false;
  std::uint64_t currentEpoch_ = 0u;
  std::array<std::array<std::uint64_t, kNumStages>, kNumStages> waited_{};
  std::array<std::uint64_t, kNumStages> untrackedWriteEpoch_{};
  std::array<std::uint64_t, kNumStages> untrackedReadEpoch_{};
  std::array<std::uint64_t, kNumStages> latestWriteEpoch_{};
  std::uint64_t lastRenderReadEpoch_ = 0u;
  std::uint8_t activePassReadStages_ = cb_stage::None;
  std::uint8_t globalReadStages_ = cb_stage::None;
};

}  // namespace dxmt9::direct_wire
