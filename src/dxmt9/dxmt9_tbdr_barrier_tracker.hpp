#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace dxmt9::direct_wire {

// Pure, bounded, zero-allocation intra-CommandBuffer resource hazard tracker
// for Apple Silicon TBDR (Metal 3 MTLFence + Metal 4 stage barriers).
//
// Models RAW (read-after-write), WAR (write-after-read), and WAW
// (write-after-write) dependencies across untracked MTLHeap / MTLTexture
// resources within a single command buffer using monotonic barrier epochs.
// Formally verified by `specs/verification/TbdrBarrierLiveness.tla`.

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

  void reset() noexcept {
    count_ = 0u;
    overflowed_ = false;
    currentEpoch_ = 0u;
    waitedEpochBlit_ = 0u;
    waitedEpochVertex_ = 0u;
    waitedEpochFragment_ = 0u;
    lastRenderReadEpoch_ = 0u;
    activePassReadStages_ = cb_stage::None;
    globalWrittenStages_ = cb_stage::None;
    globalReadStages_ = cb_stage::None;
    anyFenceUpdated_ = false;
  }

  bool anyFenceUpdated() const noexcept { return anyFenceUpdated_; }
  std::uint32_t currentEpoch() const noexcept { return currentEpoch_; }
  std::uint32_t waitedEpochForStage(std::uint8_t stage) const noexcept {
    if (stage == cb_stage::Blit) return waitedEpochBlit_;
    if (stage == cb_stage::Vertex) return waitedEpochVertex_;
    if (stage == cb_stage::Fragment) return waitedEpochFragment_;
    return 0u;
  }

  // Compute the minimal barrier required before opening a render pass that
  // writes `writeIds` (color/depth/stencil attachments) and samples
  // `sampledIds`. If `sampledUnknown` is true (e.g. DAG unavailable or
  // overflowed), conservatively protects against any prior unwaited writes.
  CbBarrierPlan planRenderPass(std::span<const std::uint64_t> writeIds,
                               std::span<const std::uint64_t> sampledIds,
                               bool sampledUnknown,
                               bool hasVertexSampledTex) noexcept {
    CbBarrierPlan plan{};
    if (!anyFenceUpdated_ || currentEpoch_ == 0u) {
      return plan;
    }

    auto requireBarrier = [&](std::uint8_t prod, std::uint8_t cons) noexcept {
      if (prod == cb_stage::None || cons == cb_stage::None) return;
      plan.waitNeeded = true;
      plan.producerStages |= prod;
      plan.consumerStages |= cons;
    };

    if (overflowed_) {
      if (waitedEpochFragment_ < currentEpoch_) {
        requireBarrier(globalWrittenStages_ | globalReadStages_,
                       hasVertexSampledTex ? cb_stage::AllRender : cb_stage::Fragment);
      }
      if (hasVertexSampledTex && waitedEpochVertex_ < currentEpoch_) {
        requireBarrier(globalWrittenStages_, cb_stage::Vertex);
      }
      advanceWaitedStages(plan);
      return plan;
    }

    // 1. Attachment WAW / Load-after-Write / WAR hazards occur in Fragment
    //    (attachment load/store/raster stage on Apple Silicon TBDR).
    for (std::uint64_t id : writeIds) {
      if (id == 0u) continue;
      const Entry* e = find(id);
      if (!e) continue;
      if (e->lastWriteEpoch > waitedEpochFragment_) {
        requireBarrier(e->lastWriteStages, cb_stage::Fragment);
      }
      if (e->lastReadEpoch > waitedEpochFragment_) {
        requireBarrier(e->lastReadStages, cb_stage::Fragment);
      }
    }

    // 2. Sampled-texture RAW hazards.
    if (sampledUnknown) {
      const std::uint8_t cons =
          hasVertexSampledTex ? cb_stage::AllRender : cb_stage::Fragment;
      const std::uint32_t minWaited = hasVertexSampledTex
          ? (waitedEpochVertex_ < waitedEpochFragment_ ? waitedEpochVertex_ : waitedEpochFragment_)
          : waitedEpochFragment_;
      if (globalWrittenStages_ != cb_stage::None && minWaited < currentEpoch_) {
        requireBarrier(globalWrittenStages_, cons);
      }
    } else {
      const std::uint8_t sampleCons =
          hasVertexSampledTex ? cb_stage::AllRender : cb_stage::Fragment;
      for (std::uint64_t id : sampledIds) {
        if (id == 0u) continue;
        const Entry* e = find(id);
        if (!e) continue;
        if (e->lastWriteEpoch > waitedEpochFragment_) {
          requireBarrier(e->lastWriteStages, cb_stage::Fragment);
        }
        if (hasVertexSampledTex && e->lastWriteEpoch > waitedEpochVertex_) {
          requireBarrier(e->lastWriteStages, cb_stage::Vertex);
        }
      }
      (void)sampleCons;
    }

    advanceWaitedStages(plan);
    return plan;
  }

  // On-demand guard called before a draw inside an open render pass when
  // binding a sampled texture (`vertexStage == true` for vertex texture fetch).
  // Guarantees zero missed RAW hazards even if the pass opened without DAG hints
  // or a draw dynamically introduces a texture not seen at pass-open time.
  CbBarrierPlan planDrawSampledTexture(std::uint64_t owningTexId,
                                       bool vertexStage) noexcept {
    CbBarrierPlan plan{};
    if (owningTexId == 0u || !anyFenceUpdated_ || currentEpoch_ == 0u) {
      return plan;
    }
    const std::uint8_t cons = vertexStage ? cb_stage::Vertex : cb_stage::Fragment;
    const std::uint32_t waited = vertexStage ? waitedEpochVertex_ : waitedEpochFragment_;
    if (waited >= currentEpoch_) {
      return plan;
    }
    if (overflowed_) {
      if (globalWrittenStages_ != cb_stage::None) {
        plan.waitNeeded = true;
        plan.producerStages = globalWrittenStages_;
        plan.consumerStages = cons;
        advanceWaitedStages(plan);
      }
      return plan;
    }
    const Entry* e = find(owningTexId);
    if (e && e->lastWriteEpoch > waited) {
      plan.waitNeeded = true;
      plan.producerStages = e->lastWriteStages;
      plan.consumerStages = cons;
      advanceWaitedStages(plan);
    }
    return plan;
  }

  // Compute minimal barrier before a blit/compute copy reading `readId`
  // (optional) and writing `writeId` (optional).
  CbBarrierPlan planBlit(std::uint64_t readId, std::uint64_t writeId) noexcept {
    CbBarrierPlan plan{};
    if (!anyFenceUpdated_ || currentEpoch_ == 0u) {
      return plan;
    }
    if (overflowed_) {
      if (waitedEpochBlit_ < currentEpoch_) {
        plan.waitNeeded = true;
        plan.producerStages = globalWrittenStages_ | globalReadStages_;
        plan.consumerStages = cb_stage::Blit;
        advanceWaitedStages(plan);
      }
      return plan;
    }
    if (readId != 0u) {
      if (const Entry* e = find(readId); e && e->lastWriteEpoch > waitedEpochBlit_) {
        plan.waitNeeded = true;
        plan.producerStages |= e->lastWriteStages;
        plan.consumerStages |= cb_stage::Blit;
      }
    }
    if (writeId != 0u) {
      if (const Entry* e = find(writeId); e) {
        if (e->lastWriteEpoch > waitedEpochBlit_) {
          plan.waitNeeded = true;
          plan.producerStages |= e->lastWriteStages;
          plan.consumerStages |= cb_stage::Blit;
        }
        if (e->lastReadEpoch > waitedEpochBlit_) {
          plan.waitNeeded = true;
          plan.producerStages |= e->lastReadStages;
          plan.consumerStages |= cb_stage::Blit;
        }
      } else if ((globalReadStages_ & cb_stage::AllRender) != cb_stage::None &&
                 waitedEpochBlit_ < lastRenderReadEpoch_) {
        // Non-RT/DS asset texture reads are not inserted into entries_ to avoid
        // overflowing tracking capacity; conservatively guard the first blit
        // write after a render pass that sampled textures against prior render
        // reads, without re-barriering subsequent independent blits.
        plan.waitNeeded = true;
        plan.producerStages |= (globalReadStages_ & cb_stage::AllRender);
        plan.consumerStages |= cb_stage::Blit;
      }
    }
    advanceWaitedStages(plan);
    return plan;
  }

  // Record the completion of a render pass (after updateFence on Metal 3 or
  // endEncoding on Metal 4). Advances currentEpoch_ so future dependent passes
  // observe the writes/reads.
  void recordRenderPass(std::span<const std::uint64_t> writeIds,
                        std::span<const std::uint64_t> sampledIds,
                        bool sampledUnknown,
                        bool hasVertexSampledTex) noexcept {
    ++currentEpoch_;
    anyFenceUpdated_ = true;
    globalWrittenStages_ |= cb_stage::Fragment;
    if (sampledUnknown) {
      globalReadStages_ |= hasVertexSampledTex ? cb_stage::AllRender : cb_stage::Fragment;
      lastRenderReadEpoch_ = currentEpoch_;
      overflowed_ = true;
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
      }
    }
    if (!sampledUnknown) {
      const std::uint8_t rstage =
          hasVertexSampledTex ? cb_stage::AllRender : cb_stage::Fragment;
      for (std::uint64_t id : sampledIds) {
        if (id == 0u) continue;
        globalReadStages_ |= rstage;
        lastRenderReadEpoch_ = currentEpoch_;
        if (Entry* e = findOrInsert(id)) {
          e->lastReadEpoch = currentEpoch_;
          e->lastReadStages |= rstage;
        }
      }
    }
  }

  // Record a draw-time sampled texture read inside an active render pass.
  // Callers may set `trackResource == false` for immutable non-RT/DS asset
  // textures so static material textures do not overflow `entries_` (blit
  // writes to untracked textures still observe `lastRenderReadEpoch_`).
  void recordActivePassSampledTexture(std::uint64_t owningTexId,
                                      bool vertexStage,
                                      bool trackResource = true) noexcept {
    if (owningTexId == 0u) return;
    const std::uint8_t rstage = vertexStage ? cb_stage::Vertex : cb_stage::Fragment;
    globalReadStages_ |= rstage;
    activePassReadStages_ |= rstage;
    if (!trackResource) return;
    if (Entry* e = findOrInsert(owningTexId)) {
      e->lastReadEpoch = currentEpoch_ + 1u;
      e->lastReadStages |= rstage;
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
      }
    }
    if (writeId != 0u) {
      globalWrittenStages_ |= cb_stage::Blit;
      if (Entry* e = findOrInsert(writeId)) {
        e->lastWriteEpoch = currentEpoch_;
        e->lastWriteStages |= cb_stage::Blit;
      }
    }
  }

 private:
  struct Entry {
    std::uint64_t id = 0u;
    std::uint32_t lastWriteEpoch = 0u;
    std::uint32_t lastReadEpoch = 0u;
    std::uint8_t lastWriteStages = cb_stage::None;
    std::uint8_t lastReadStages = cb_stage::None;
  };

  const Entry* find(std::uint64_t id) const noexcept {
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
      overflowed_ = true;
      return nullptr;
    }
    Entry& e = entries_[count_++];
    e = Entry{.id = id};
    return &e;
  }

  void advanceWaitedStages(const CbBarrierPlan& plan) noexcept {
    if (!plan.waitNeeded) return;
    if ((plan.consumerStages & cb_stage::Blit) != 0u) {
      waitedEpochBlit_ = currentEpoch_;
    }
    if ((plan.consumerStages & cb_stage::Vertex) != 0u) {
      waitedEpochVertex_ = currentEpoch_;
    }
    if ((plan.consumerStages & cb_stage::Fragment) != 0u) {
      waitedEpochFragment_ = currentEpoch_;
    }
  }

  std::array<Entry, kMaxTrackedResources> entries_{};
  std::size_t count_ = 0u;
  bool overflowed_ = false;
  bool anyFenceUpdated_ = false;
  std::uint32_t currentEpoch_ = 0u;
  std::uint32_t waitedEpochBlit_ = 0u;
  std::uint32_t waitedEpochVertex_ = 0u;
  std::uint32_t waitedEpochFragment_ = 0u;
  std::uint32_t lastRenderReadEpoch_ = 0u;
  std::uint8_t activePassReadStages_ = cb_stage::None;
  std::uint8_t globalWrittenStages_ = cb_stage::None;
  std::uint8_t globalReadStages_ = cb_stage::None;
};

}  // namespace dxmt9::direct_wire
