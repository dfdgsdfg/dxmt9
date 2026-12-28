#import <Metal/Metal.h>
#import <objc/runtime.h>

#include "metal/encoder/dxmt9_direct_metal_backend_internal.hpp"
#include "metal/encoder/dxmt9_direct_metal_draw_internal.hpp"
#include "metal_base/dxmt9_metal_direct.hpp"
#include "metal/abi/dxmt9_direct_wire_error.hpp"
#include "metal/abi/dxmt9_direct_wire_draw_adapter.hpp"
#include "shader/abi/dxmt9_draw_state.hpp"
#include "shader/msl/dxmt9_ffp_shaders.hpp"
#include "perf/dxmt9_debug_trace.hpp"
#include "shader/d3dbc/dxmt9_shader_decoder.hpp"
#include "shader/service/dxmt9_shader_translator.hpp"
#include "shader/service/dxmt9_draw_shader.hpp"
#include "shader/msl/dxmt9_shader_sources.hpp"
#include "shader/abi/dxmt9_vs_const_banks.hpp"
#include "d3d9_uma_const_ring.hpp"
#include "perf/dxmt9_perf_counters.hpp"
#include "metal_base/dxmt9_metal_labels.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <limits>

namespace dxmt9::direct_wire {

using namespace core;

bool MetalDirectBackendOps::reserveUpTransient(std::size_t bytes, std::size_t align,
                                               metal_base::MtlBufferRef& outBuffer,
                                               std::uint64_t& outOffset, std::byte*& outContents) {
  align = std::max<std::size_t>(align, 16u);
  const std::size_t alignedBytes =
      std::max<std::size_t>(align, (bytes + align - 1u) & ~(align - 1u));
  return reserveConstBump(bytes, align, alignedBytes, outBuffer, outOffset, outContents);
}

bool MetalDirectBackendOps::resolveSharedUp(const D9CCommandChunkWireUmaUp& slice,
                                            DirectUpData& data) const {
  if (!umaConstRingHeader_ || !umaConstRingCpuData_ || !umaConstRingBuffer_.handle ||
      umaConstRingGpuDataAddr_ < sizeof(D9CSharedConstRingHeader) ||
      umaConstRingGpuDataAddr_ > UINT64_MAX - umaConstRingCapacity_ ||
      __atomic_load_n(&umaConstRingHeader_->failStop, __ATOMIC_ACQUIRE) != 0u)
    return false;
  const auto layout = d3d9::umaUpLayout(slice.vertexBytes, slice.indexBytes);
  const auto published = __atomic_load_n(&umaConstRingHeader_->producerCursor, __ATOMIC_ACQUIRE);
  const auto completed =
      __atomic_load_n(&umaConstRingHeader_->gpuCompletedCursor, __ATOMIC_ACQUIRE);
  if (!layout.live(slice.ringCursor, umaConstRingCapacity_, completed, published)) return false;
  const auto offset = static_cast<std::uint32_t>(slice.ringCursor & (umaConstRingCapacity_ - 1u));
  const auto* vertex = umaConstRingCpuData_ + offset;
  data.vertex = {vertex, slice.vertexBytes};
  if (slice.indexBytes) data.index = {vertex + layout.indexOffset, slice.indexBytes};
  data.sharedEnd = slice.ringCursor + layout.span;
  data.vertexOffset = offset;
  data.indexOffset = offset + layout.indexOffset;
  return true;
}

void MetalDirectBackendOps::recomputeRingSafeEnd(SharedBumpRingState& ring) noexcept {
  if (!ring.contents) {
    ring.safeEnd = 0u;
    return;
  }
  std::size_t safeEnd = ring.capacity;
  const auto clampSpan = [&](std::size_t begin, std::size_t end) noexcept {
    if (end <= ring.cursor) return;
    const std::size_t limit = (begin <= ring.cursor) ? ring.cursor : begin;
    if (limit < safeEnd) safeEnd = limit;
  };
  for (const auto& s : ring.inFlight) {
    clampSpan(s.begin, s.end);
  }
  for (const auto& s : ring.orphanInFlight) {
    clampSpan(s.begin, s.end);
  }
  for (const auto& s : ring.currentCbSpans) {
    clampSpan(s.begin, s.end);
  }
  for (std::uint32_t i = 0u; i < ring.cbReusedSpanCount; ++i) {
    clampSpan(ring.cbReusedSpans[i].begin, ring.cbReusedSpans[i].end);
  }
  ring.safeEnd = safeEnd;
}

void MetalDirectBackendOps::drainCompletedRingSegments(SharedBumpRingState& ring,
                                                       std::uint64_t completedSeq) noexcept {
  const std::uint64_t completedOrphanId = queue_.orphanBlitCompletedAcquire();
  while (!ring.retired.empty() && ring.retired.front().seqId <= completedSeq &&
         ring.retired.front().orphanId <= completedOrphanId) {
    auto entry = std::move(ring.retired.front());
    ring.retired.pop_front();
    if (shouldPoolCompletedRingSegment(entry.capacity, ring.capacity, ring.initialCapacity,
                                       ring.maxSegmentCapacity, ring.freePool.size(),
                                       kDefaultMaxPooledRingSegments)) {
      ring.freePool.push_back(
          {std::move(entry.buffer), entry.contents, entry.gpuAddress, entry.capacity, entry.seqId});
    } else {
      queue_.residencySet().removeAllocation(entry.buffer.handle);
    }
  }
  if (!ring.freePool.empty()) {
    std::size_t writeIdx = 0u;
    for (std::size_t i = 0u; i < ring.freePool.size(); ++i) {
      if (isPooledSegmentExpired(completedSeq, ring.freePool[i].retiredSeq,
                                 kDefaultPooledRingIdleTtlSeqs)) {
        queue_.residencySet().removeAllocation(ring.freePool[i].buffer.handle);
      } else {
        if (writeIdx != i) ring.freePool[writeIdx] = std::move(ring.freePool[i]);
        ++writeIdx;
      }
    }
    ring.freePool.resize(writeIdx);
  }
}

void MetalDirectBackendOps::retireRingCbSpans(SharedBumpRingState& ring, std::uint64_t committedSeq,
                                              bool tailCommit, bool drainedCompleted) noexcept {
  if (drainedCompleted) {
    ring.currentCbSpans.clear();
    for (const auto& seg : ring.currentCbRetired) {
      queue_.residencySet().removeAllocation(seg.buffer.handle);
    }
    ring.currentCbRetired.clear();
    for (const auto& retired : ring.retired) {
      queue_.residencySet().removeAllocation(retired.buffer.handle);
    }
    ring.retired.clear();
    for (const auto& seg : ring.freePool) {
      queue_.residencySet().removeAllocation(seg.buffer.handle);
    }
    ring.freePool.clear();
    ring.inFlight.clear();
    ring.orphanInFlight.clear();
    ring.cbStart = ring.cursor;
    ring.cbHasSpan = false;
    ring.cbReusedSpanCount = 0u;
    ++ring.wrapEpoch;
    recomputeRingSafeEnd(ring);
    return;
  }
  if (!tailCommit) {
    for (std::uint32_t i = 0u; i < ring.cbReusedSpanCount; ++i) {
      const auto& sp = ring.cbReusedSpans[i];
      if (sp.end > sp.begin) {
        ring.currentCbSpans.push_back({sp.begin, sp.end, 0u});
      }
    }
    if (ring.cbHasSpan && ring.cursor > ring.cbStart) {
      ring.currentCbSpans.push_back({ring.cbStart, ring.cursor, 0u});
    }
    ring.cbStart = ring.cursor;
    ring.cbHasSpan = false;
    ring.cbReusedSpanCount = 0u;
    recomputeRingSafeEnd(ring);
    return;
  }
  if (committedSeq != 0u) {
    for (auto& span : ring.currentCbSpans) {
      if (span.end > span.begin) {
        ring.inFlight.push_back({span.begin, span.end, committedSeq});
      }
    }
    for (std::uint32_t i = 0u; i < ring.cbReusedSpanCount; ++i) {
      const auto& sp = ring.cbReusedSpans[i];
      if (sp.end > sp.begin) {
        ring.inFlight.push_back({sp.begin, sp.end, committedSeq});
      }
    }
    if (ring.cbHasSpan && ring.cursor > ring.cbStart) {
      ring.inFlight.push_back({ring.cbStart, ring.cursor, committedSeq});
    }
    for (auto& oldSeg : ring.currentCbRetired) {
      if (oldSeg.buffer) {
        ring.retired.push_back({std::move(oldSeg.buffer), oldSeg.contents, oldSeg.gpuAddress,
                                oldSeg.capacity, committedSeq, 0u});
      }
    }
    ring.lastCommittedSeq = std::max(ring.lastCommittedSeq, committedSeq);
  }
  ring.currentCbSpans.clear();
  ring.currentCbRetired.clear();
  ring.cbStart = ring.cursor;
  ring.cbHasSpan = false;
  ring.cbReusedSpanCount = 0u;
  if (!ring.retired.empty() || !ring.freePool.empty()) {
    drainCompletedRingSegments(ring, queue_.completedSeqIdAcquire());
  }
  recomputeRingSafeEnd(ring);
}

void MetalDirectBackendOps::retireRingCbSpansForOrphan(SharedBumpRingState& ring,
                                                       std::uint64_t orphanId) noexcept {
  if (orphanId != 0u) {
    for (auto& span : ring.currentCbSpans) {
      if (span.end > span.begin) {
        ring.orphanInFlight.push_back({span.begin, span.end, orphanId});
      }
    }
    for (std::uint32_t i = 0u; i < ring.cbReusedSpanCount; ++i) {
      const auto& sp = ring.cbReusedSpans[i];
      if (sp.end > sp.begin) {
        ring.orphanInFlight.push_back({sp.begin, sp.end, orphanId});
      }
    }
    if (ring.cbHasSpan && ring.cursor > ring.cbStart) {
      ring.orphanInFlight.push_back({ring.cbStart, ring.cursor, orphanId});
    }
    for (auto& oldSeg : ring.currentCbRetired) {
      if (oldSeg.buffer) {
        ring.retired.push_back({std::move(oldSeg.buffer), oldSeg.contents, oldSeg.gpuAddress,
                                oldSeg.capacity, 0u, orphanId});
      }
    }
    ring.lastCommittedOrphanId = std::max(ring.lastCommittedOrphanId, orphanId);
  }
  ring.currentCbSpans.clear();
  ring.currentCbRetired.clear();
  ring.cbStart = ring.cursor;
  ring.cbHasSpan = false;
  ring.cbReusedSpanCount = 0u;
  if (!ring.retired.empty() || !ring.freePool.empty()) {
    drainCompletedRingSegments(ring, queue_.completedSeqIdAcquire());
  }
  recomputeRingSafeEnd(ring);
}

void MetalDirectBackendOps::retireCbRingSpansForOrphan(std::uint64_t orphanId) noexcept {
  retireRingCbSpansForOrphan(constRing_, orphanId);
  retireRingCbSpansForOrphan(texUploadRing_, orphanId);
  ++activeCbEpoch_;
  fastConstClean_ = {};
  if (lastConstShadowWrapEpoch_ != constRing_.wrapEpoch) {
    bindingShadow_.invalidateAllConsts();
    lastConstShadowWrapEpoch_ = constRing_.wrapEpoch;
  }
  hasBoundFfpVs_ = false;
  hasBoundFfpPs_ = false;
  lastFfpPsPreTransformed_ = false;
  hasBoundLodBias_ = false;
  hasBoundVsVolatile_ = false;
  hasBoundFsVolatile_ = false;
  deferredLodBiasDirty_ = false;
  deferredFsVolatileDirty_ = false;
}

void MetalDirectBackendOps::syncSharedConstRingBinding() noexcept {
  const std::uint64_t epoch = queue_.sharedConstRingEpoch();
  if (__builtin_expect(epoch == umaConstRingEpoch_, 1)) return;
  auto binding = queue_.sharedConstRing();
  if (activeEncodeState_) {
    // Resolve logical values before releasing either owner of the old mapping.
    activeEncodeState_->setUmaConstRing(binding.cpuData, binding.capacity);
  }
  if (umaConstRingHeader_ != binding.header) {
    umaConstRingHighWater_ = activeCbMaxUmaConstCursor_ = 0u;
    fastConstClean_ = {};
    uploadedConstBuffer_ = {};
  }
  umaConstRingHeader_ = binding.header;
  umaConstRingCpuData_ = binding.cpuData;
  umaConstRingGpuDataAddr_ = binding.gpuDataAddr;
  umaConstRingBuffer_ = metal_base::MtlBufferRef{binding.metalBufferHandle};
  umaConstRingCapacity_ = binding.capacity;
  umaConstRingMemOwner_ = std::move(binding.memoryOwner);
  umaConstRingBufOwner_ = std::move(binding.metalBufferOwner);
  umaConstRingEpoch_ = epoch;
}

void MetalDirectBackendOps::materializeStageUmaBanksToShadow(DirectEncodeState& state,
                                                             std::uint32_t stage) noexcept {
  if (stage > 1u) return;
  const std::uint32_t bankCount = d3d9::umaBankCount(stage);
  for (std::uint32_t b = 0u; b < bankCount; ++b) {
    auto& slot = (stage == 0u) ? state.umaVsBanks[b] : state.umaPsBanks[b];
    if (!slot.live) continue;
    (void)state.materializeUmaBankToShadow(stage, b);
    const std::uint32_t startReg = d3d9::umaBankStartReg(stage, b);
    const std::uint32_t regCount = d3d9::umaBankRegCount(stage, b);
    for (std::uint32_t r = 0u; r < regCount; ++r) {
      const std::uint32_t reg = startReg + r;
      const std::uint64_t bit = 1ull << (reg & 63u);
      everWrittenConstFloatMask_[stage][reg >> 6u] |= bit;
      staleBankConstFloatMask_[stage][reg >> 6u] |= bit;
      staleFlatConstFloatMask_[stage][reg >> 6u] |= bit;
      state.dirtyConstFloatMask[stage][reg >> 6u] &= ~bit;
    }
    if (stage == 0u) {
      uploadedVsBankBuffer_[b] = {};
      uploadedVsBankSeq_[b] = 0u;
    } else {
      uploadedPsBankBuffer_[b] = {};
      uploadedPsBankSeq_[b] = 0u;
    }
    fastConstClean_[stage] = false;
  }
}

void MetalDirectBackendOps::materializeStageUmaFlatToShadow(DirectEncodeState& state,
                                                            std::uint32_t stage) noexcept {
  if (stage > 1u || !state.umaFlat[stage].live) return;
  (void)state.materializeUmaFlatToShadow(stage);
  if (stage == 0u) {
    everWrittenConstFloatMask_[0].fill(~0ull);
    staleBankConstFloatMask_[0].fill(~0ull);
    staleFlatConstFloatMask_[0].fill(~0ull);
    state.dirtyConstFloatMask[0].fill(0ull);
    for (std::uint32_t b = 0u; b < uniform::kVsDirectBankCount; ++b) {
      uploadedVsBankBuffer_[b] = {};
      uploadedVsBankSeq_[b] = 0u;
    }
  } else {
    constexpr std::array<std::uint64_t, 4> kPsFull{~0ull, ~0ull, ~0ull, 0x00000000ffffffffull};
    everWrittenConstFloatMask_[1] = kPsFull;
    staleBankConstFloatMask_[1] = kPsFull;
    staleFlatConstFloatMask_[1] = kPsFull;
    state.dirtyConstFloatMask[1].fill(0ull);
    for (std::uint32_t b = 0u; b < uniform::kPsConstBankCount; ++b) {
      uploadedPsBankBuffer_[b] = {};
      uploadedPsBankSeq_[b] = 0u;
    }
  }
  uploadedConstBuffer_[stage] = {};
  uploadedConstSeq_[stage] = 0u;
  fastConstClean_[stage] = false;
}

void MetalDirectBackendOps::retireUmaConstRingAtCbCommit(CbCompletionPayload* payload) noexcept {
  if (!umaConstRingHeader_ || umaConstRingCapacity_ == 0u) return;
  if (activeCbMaxUmaConstCursor_ > umaConstRingHighWater_) {
    umaConstRingHighWater_ = activeCbMaxUmaConstCursor_;
  }
  if (activeEncodeState_ && activeEncodeState_->umaConstRingHighWater > umaConstRingHighWater_) {
    umaConstRingHighWater_ = activeEncodeState_->umaConstRingHighWater;
  }
  std::uint64_t safeRelease = umaConstRingHighWater_;
  if (activeEncodeState_) {
    auto promoteOrPinStage = [&](std::uint32_t stage) noexcept {
      const std::uint32_t count = d3d9::umaBankCount(stage);
      for (std::uint32_t b = 0u; b < count; ++b) {
        auto& slot =
            (stage == 0u) ? activeEncodeState_->umaVsBanks[b] : activeEncodeState_->umaPsBanks[b];
        if (!slot.live) continue;
        if (d3d9::shouldPromoteStaticUmaBank(umaConstRingHighWater_, slot.cursor,
                                             umaConstRingCapacity_)) {
          (void)activeEncodeState_->materializeUmaBankToShadow(stage, b);
          const std::uint32_t startReg = d3d9::umaBankStartReg(stage, b);
          const std::uint32_t regCount = d3d9::umaBankRegCount(stage, b);
          for (std::uint32_t r = 0u; r < regCount; ++r) {
            const std::uint32_t reg = startReg + r;
            const std::uint64_t bit = 1ull << (reg & 63u);
            everWrittenConstFloatMask_[stage][reg >> 6u] |= bit;
            staleBankConstFloatMask_[stage][reg >> 6u] |= bit;
            staleFlatConstFloatMask_[stage][reg >> 6u] |= bit;
            activeEncodeState_->dirtyConstFloatMask[stage][reg >> 6u] &= ~bit;
          }
          if (stage == 0u) {
            uploadedVsBankBuffer_[b] = {};
            uploadedVsBankSeq_[b] = 0u;
          } else {
            uploadedPsBankBuffer_[b] = {};
            uploadedPsBankSeq_[b] = 0u;
          }
          fastConstClean_[stage] = false;
        } else if (slot.cursor < safeRelease) {
          safeRelease = slot.cursor;
        }
      }
      auto& flatSlot = activeEncodeState_->umaFlat[stage];
      if (flatSlot.live) {
        if (d3d9::shouldPromoteStaticUmaBank(umaConstRingHighWater_, flatSlot.cursor,
                                             umaConstRingCapacity_)) {
          materializeStageUmaFlatToShadow(*activeEncodeState_, stage);
        } else if (flatSlot.cursor < safeRelease) {
          safeRelease = flatSlot.cursor;
        }
      }
    };
    promoteOrPinStage(0u);
    promoteOrPinStage(1u);
  }
  activeCbMaxUmaConstCursor_ = 0u;
  if (payload && safeRelease > 0u) {
    payload->umaConstRingHeader = umaConstRingHeader_;
    payload->umaConstRingReleaseCursor = safeRelease;
  }
}

void MetalDirectBackendOps::releaseUmaConstRingOnDrain() noexcept {
  if (!umaConstRingHeader_) return;
  if (activeCbMaxUmaConstCursor_ > umaConstRingHighWater_) {
    umaConstRingHighWater_ = activeCbMaxUmaConstCursor_;
  }
  if (activeEncodeState_) {
    if (activeEncodeState_->umaConstRingHighWater > umaConstRingHighWater_) {
      umaConstRingHighWater_ = activeEncodeState_->umaConstRingHighWater;
    }
    materializeStageUmaFlatToShadow(*activeEncodeState_, 0u);
    materializeStageUmaFlatToShadow(*activeEncodeState_, 1u);
    materializeStageUmaBanksToShadow(*activeEncodeState_, 0u);
    materializeStageUmaBanksToShadow(*activeEncodeState_, 1u);
  }
  activeCbMaxUmaConstCursor_ = 0u;
  if (umaConstRingHighWater_ > 0u) {
    std::uint64_t cur = __atomic_load_n(&umaConstRingHeader_->gpuCompletedCursor, __ATOMIC_RELAXED);
    while (umaConstRingHighWater_ > cur &&
           !__atomic_compare_exchange_n(&umaConstRingHeader_->gpuCompletedCursor, &cur,
                                        umaConstRingHighWater_, true, __ATOMIC_RELEASE,
                                        __ATOMIC_RELAXED)) {
    }
  }
}

void MetalDirectBackendOps::retireCbRingSpans(std::uint64_t committedSeq, bool tailCommit,
                                              bool drainedCompleted) noexcept {
  retireRingCbSpans(constRing_, committedSeq, tailCommit, drainedCompleted);
  retireRingCbSpans(texUploadRing_, committedSeq, tailCommit, drainedCompleted);
  ++activeCbEpoch_;
  fastConstClean_ = {};
  // Metal 4 argument tables retain valid GPU addresses across non-wrap CBs;
  // only invalidate table const shadows if constRing_ wrapped/grew.
  if (lastConstShadowWrapEpoch_ != constRing_.wrapEpoch) {
    bindingShadow_.invalidateAllConsts();
    lastConstShadowWrapEpoch_ = constRing_.wrapEpoch;
  }
  hasBoundFfpVs_ = false;
  hasBoundFfpPs_ = false;
  lastFfpPsPreTransformed_ = false;
  hasBoundLodBias_ = false;
  hasBoundVsVolatile_ = false;
  hasBoundFsVolatile_ = false;
  deferredLodBiasDirty_ = false;
  deferredFsVolatileDirty_ = false;
}

bool MetalDirectBackendOps::reserveRingBump(SharedBumpRingState& ring, std::size_t bytes,
                                            std::size_t align, std::size_t validationTail,
                                            metal_base::MtlBufferRef& outBuffer,
                                            std::uint64_t& outOffset, std::byte*& outContents) {
  align = std::max<std::size_t>(align, 16u);
  const std::size_t alignedBytes =
      std::max<std::size_t>(align, (bytes + align - 1u) & ~(align - 1u));
  const std::size_t requiredTail = std::max(alignedBytes, validationTail);
  const auto alignUp = [align](std::size_t v) noexcept -> std::size_t {
    return (v + align - 1u) & ~(align - 1u);
  };
  std::size_t cand = alignUp(ring.cursor);
  if (ring.contents && cand <= ring.safeEnd && requiredTail <= ring.safeEnd - cand) {
    if (!ring.cbHasSpan) {
      ring.cbStart = cand;
      ring.cbHasSpan = true;
    }
    outBuffer = metal_base::MtlBufferRef{ring.buffer.handle};
    outOffset = cand;
    outContents = ring.contents + cand;
    ring.cursor = cand + alignedBytes;
    return true;
  }

  // Only time the slow path of the shared local constant/UP bump ring.
  auto* const work = &ring == &constRing_ ? presentWork_ : nullptr;
  const auto start = perf::PresentWork::start(work);
  const auto completedSeq = queue_.completedSeqIdAcquire();
  const auto completedOrphanId = queue_.orphanBlitCompletedAcquire();
  while (!ring.inFlight.empty() && ring.inFlight.front().seqId <= completedSeq) {
    ring.inFlight.pop_front();
  }
  while (!ring.orphanInFlight.empty() && ring.orphanInFlight.front().seqId <= completedOrphanId) {
    ring.orphanInFlight.pop_front();
  }
  drainCompletedRingSegments(ring, completedSeq);

  std::array<BumpRingSpan, 64u> stackSpans{};
  std::vector<BumpRingSpan> heapSpans{};
  std::size_t spanCount = 0u;
  const auto pushSpan = [&](std::size_t begin, std::size_t end) {
    if (begin >= end) return;
    if (heapSpans.empty() && spanCount < stackSpans.size()) {
      stackSpans[spanCount++] = {begin, end};
      return;
    }
    if (heapSpans.empty()) {
      heapSpans.reserve(spanCount + 16u);
      heapSpans.insert(heapSpans.end(), stackSpans.begin(), stackSpans.begin() + spanCount);
    }
    heapSpans.push_back({begin, end});
  };
  for (const auto& s : ring.inFlight)
    pushSpan(s.begin, s.end);
  for (const auto& s : ring.orphanInFlight)
    pushSpan(s.begin, s.end);
  for (const auto& s : ring.currentCbSpans)
    pushSpan(s.begin, s.end);
  for (std::uint32_t i = 0u; i < ring.cbReusedSpanCount; ++i)
    pushSpan(ring.cbReusedSpans[i].begin, ring.cbReusedSpans[i].end);
  if (ring.cbHasSpan && ring.cursor > ring.cbStart) pushSpan(ring.cbStart, ring.cursor);
  const std::span<const BumpRingSpan> protectedSpans =
      heapSpans.empty() ? std::span<const BumpRingSpan>(stackSpans.data(), spanCount)
                        : std::span<const BumpRingSpan>(heapSpans.data(), heapSpans.size());

  bool needGrow = true;
  if (ring.contents) {
    if (const auto fwdCand = findFreeAlignedOffset(cand, ring.capacity, align, alignedBytes,
                                                   requiredTail, protectedSpans)) {
      if (*fwdCand != cand) {
        if (ring.cbHasSpan && ring.cursor > ring.cbStart) {
          ring.currentCbSpans.push_back({ring.cbStart, ring.cursor, 0u});
          ring.cbHasSpan = false;
        }
        cand = *fwdCand;
      }
      needGrow = false;
    } else if (const auto wrapCand = findFreeAlignedOffset(0u, ring.capacity, align, alignedBytes,
                                                           requiredTail, protectedSpans)) {
      for (std::uint32_t i = 0u; i < ring.cbReusedSpanCount; ++i) {
        const auto& sp = ring.cbReusedSpans[i];
        if (sp.end > sp.begin) {
          ring.currentCbSpans.push_back({sp.begin, sp.end, 0u});
        }
      }
      if (ring.cbHasSpan && ring.cursor > ring.cbStart) {
        ring.currentCbSpans.push_back({ring.cbStart, ring.cursor, 0u});
      }
      ring.cursor = *wrapCand;
      ring.cbStart = *wrapCand;
      ring.cbHasSpan = false;
      ring.cbReusedSpanCount = 0u;
      ++ring.wrapEpoch;
      cand = *wrapCand;
      if (work) ++work->ringWraps;
      needGrow = false;
    }
  }
  if (needGrow) {
    // Prefer an already-resident completed segment from freePool before allocating.
    std::size_t bestPoolIdx = ring.freePool.size();
    std::size_t bestPoolCap = std::numeric_limits<std::size_t>::max();
    for (std::size_t i = 0u; i < ring.freePool.size(); ++i) {
      const std::size_t cap = ring.freePool[i].capacity;
      if (cap >= requiredTail && cap < bestPoolCap) {
        bestPoolCap = cap;
        bestPoolIdx = i;
      }
    }

    metal_base::MtlBufferHandle nextBuffer{};
    std::byte* nextContents = nullptr;
    std::uint64_t nextGpuAddr = 0u;
    std::size_t nextCap = 0u;
    bool allocatedFresh = false;
    if (bestPoolIdx < ring.freePool.size()) {
      auto seg = std::move(ring.freePool[bestPoolIdx]);
      ring.freePool.erase(ring.freePool.begin() + static_cast<std::ptrdiff_t>(bestPoolIdx));
      nextBuffer = std::move(seg.buffer);
      nextContents = seg.contents;
      nextGpuAddr = seg.gpuAddress;
      nextCap = seg.capacity;
    } else {
      const std::size_t newCap = computeNextRingSegmentCapacity(
          ring.capacity, ring.initialCapacity, ring.maxSegmentCapacity, requiredTail);
      id<MTLDevice> dev = metal_direct::mtlDevice(queue_.device());
      auto newBuf = metal_direct::adoptObjC(
          dev ? [dev newBufferWithLength:newCap
                                 options:MTLResourceStorageModeShared |
                                         MTLResourceHazardTrackingModeUntracked]
              : nil);
      void* newPtr = newBuf ? [newBuf.get() contents] : nullptr;
      if (!newBuf || !newPtr) {
        return false;
      }
      @autoreleasepool {
        [newBuf.get() setLabel:[NSString stringWithUTF8String:ring.label]];
      }
      nextContents = static_cast<std::byte*>(newPtr);
      nextGpuAddr = static_cast<std::uint64_t>([newBuf.get() gpuAddress]);
      nextBuffer = metal_direct::adoptNewRetained<metal_base::MtlBufferHandle>(newBuf.release());
      nextCap = newCap;
      allocatedFresh = true;
    }

    if (ring.buffer) {
      if (ring.cbHasSpan || ring.cbReusedSpanCount > 0u || !ring.currentCbSpans.empty()) {
        ring.currentCbRetired.push_back(
            {std::move(ring.buffer), ring.contents, ring.gpuAddress, ring.capacity, 0u});
      } else {
        const std::uint64_t retireSeq =
            !ring.inFlight.empty() ? ring.inFlight.back().seqId : ring.lastCommittedSeq;
        const std::uint64_t retireOrphan = !ring.orphanInFlight.empty()
                                               ? ring.orphanInFlight.back().seqId
                                               : ring.lastCommittedOrphanId;
        if (retireSeq > completedSeq || retireOrphan > completedOrphanId) {
          ring.retired.push_back({std::move(ring.buffer), ring.contents, ring.gpuAddress,
                                  ring.capacity, retireSeq, retireOrphan});
        } else if (shouldPoolCompletedRingSegment(ring.capacity, nextCap, ring.initialCapacity,
                                                  ring.maxSegmentCapacity, ring.freePool.size(),
                                                  kDefaultMaxPooledRingSegments)) {
          ring.freePool.push_back({std::move(ring.buffer), ring.contents, ring.gpuAddress,
                                   ring.capacity, completedSeq});
        } else {
          queue_.residencySet().removeAllocation(ring.buffer.handle);
        }
      }
    }
    ring.inFlight.clear();
    ring.orphanInFlight.clear();
    ring.currentCbSpans.clear();
    ring.contents = nextContents;
    ring.gpuAddress = nextGpuAddr;
    ring.buffer = std::move(nextBuffer);
    if (allocatedFresh) {
      queue_.residencySet().addAllocation(ring.buffer.handle);
      if (work) ++work->ringGrows;
    } else if (work) {
      ++work->ringWraps;
    }
    ring.capacity = nextCap;
    ring.cursor = 0u;
    ring.cbStart = 0u;
    ring.cbHasSpan = false;
    ring.cbReusedSpanCount = 0u;
    ++ring.wrapEpoch;
    cand = 0u;
  }
  if (!ring.cbHasSpan) {
    ring.cbStart = cand;
    ring.cbHasSpan = true;
  }
  outBuffer = metal_base::MtlBufferRef{ring.buffer.handle};
  outOffset = cand;
  outContents = ring.contents + cand;
  ring.cursor = cand + alignedBytes;
  recomputeRingSafeEnd(ring);
  if (work) {
    ++work->ringSlow;
    work->ringNs += perf::PresentWork::elapsedNs(start);
  }
  return true;
}

bool MetalDirectBackendOps::reserveConstBump(std::size_t bytes, std::size_t align,
                                             std::size_t validationTail,
                                             metal_base::MtlBufferRef& outBuffer,
                                             std::uint64_t& outOffset, std::byte*& outContents) {
  return reserveRingBump(constRing_, bytes, align, validationTail, outBuffer, outOffset,
                         outContents);
}

bool MetalDirectBackendOps::ensureDirectVsBankDummy() {
  if (directVsBankDummyBuffer_) {
    return true;
  }
  id<MTLDevice> dev = metal_direct::mtlDevice(queue_.device());
  if (!dev) return false;
  const std::size_t bufLen = uniform::kVsConstBankMaxBytes;
  id<MTLBuffer> buf = [dev
      newBufferWithLength:bufLen
                  options:MTLResourceStorageModeShared | MTLResourceHazardTrackingModeUntracked];
  if (!buf) return false;
  if (void* ptr = [buf contents]) {
    std::memset(ptr, 0, bufLen);
  }
  [buf setLabel:@"direct_wire_vs_bank_dummy"];
  directVsBankDummyBuffer_ = metal_direct::adoptNewRetained<metal_base::MtlBufferHandle>(buf);
  directVsBankDummyGpuAddr_ = static_cast<std::uint64_t>([buf gpuAddress]);
  queue_.residencySet().addAllocation(directVsBankDummyBuffer_.handle);
  return true;
}

bool MetalDirectBackendOps::ensureStaticFanIndexBuffer(std::uint32_t primitiveCount) {
  if (primitiveCount == 0u || primitiveCount > kStaticFanMaxU16Prims) return false;
  if (staticFanIndexBuffer_ && staticFanCapacityPrims_ >= primitiveCount) return true;
  const std::size_t len = std::size_t{kStaticFanMaxU16Prims} * 3u * sizeof(std::uint16_t);
  auto buf = metal_direct::adoptObjC([metal_direct::mtlDevice(queue_.device())
      newBufferWithLength:len
                  options:MTLResourceStorageModeShared | MTLResourceHazardTrackingModeUntracked]);
  auto* dst = buf ? static_cast<std::uint16_t*>([buf.get() contents]) : nullptr;
  if (!buf || !dst) {
    staticFanIndexBuffer_ = {};
    staticFanCapacityPrims_ = 0;
    return false;
  }
  for (std::uint32_t i = 0; i < kStaticFanMaxU16Prims; ++i) {
    // Rotate fan triplet so D3D9's provoking vertex (i + 1) sits in
    // Metal's first-vertex slot while preserving winding.
    dst[i * 3u + 0u] = static_cast<std::uint16_t>(i + 1u);
    dst[i * 3u + 1u] = static_cast<std::uint16_t>(i + 2u);
    dst[i * 3u + 2u] = 0u;
  }
  [buf.get() setLabel:@"direct_wire_static_fan_ib"];
  staticFanIndexGpuAddr_ = static_cast<std::uint64_t>([buf.get() gpuAddress]);
  staticFanIndexBytes_ = static_cast<std::uint64_t>(len);
  staticFanIndexBuffer_ =
      metal_direct::adoptNewRetained<metal_base::MtlBufferHandle>(buf.release());
  queue_.residencySet().addAllocation(staticFanIndexBuffer_.handle);
  staticFanCapacityPrims_ = kStaticFanMaxU16Prims;
  return true;
}

}  // namespace dxmt9::direct_wire
