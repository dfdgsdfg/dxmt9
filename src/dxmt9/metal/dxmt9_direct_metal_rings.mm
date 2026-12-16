#import <Metal/Metal.h>
#import <objc/runtime.h>

#include "dxmt9_direct_metal_backend_internal.hpp"
#include "dxmt9_direct_metal_draw_internal.hpp"
#include "metal_base/dxmt9_metal_direct.hpp"
#include "dxmt9_direct_wire_error.hpp"
#include "dxmt9_direct_wire_draw_adapter.hpp"
#include "shader/dxmt9_draw_state.hpp"
#include "shader/dxmt9_ffp_shaders.hpp"
#include "perf/dxmt9_debug_trace.hpp"
#include "shader/dxmt9_shader_decoder.hpp"
#include "shader/dxmt9_shader_translator.hpp"
#include "shader/dxmt9_draw_shader.hpp"
#include "shader/dxmt9_shader_sources.hpp"
#include "shader/dxmt9_vs_const_banks.hpp"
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
  for (const auto& s : ring.currentCbSpans) {
    clampSpan(s.begin, s.end);
  }
  for (std::uint32_t i = 0u; i < ring.cbReusedSpanCount; ++i) {
    clampSpan(ring.cbReusedSpans[i].begin, ring.cbReusedSpans[i].end);
  }
  ring.safeEnd = safeEnd;
}

void MetalDirectBackendOps::retireRingCbSpans(SharedBumpRingState& ring, std::uint64_t committedSeq,
                                              bool tailCommit, bool drainedCompleted) noexcept {
  if (drainedCompleted) {
    ring.currentCbSpans.clear();
    for (const auto& buf : ring.currentCbRetired) {
      queue_.residencySet().removeAllocation(buf.handle);
    }
    ring.currentCbRetired.clear();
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
    for (auto& oldBuf : ring.currentCbRetired) {
      if (oldBuf) {
        ring.retired.push_back({std::move(oldBuf), committedSeq});
      }
    }
    ring.lastCommittedSeq = std::max(ring.lastCommittedSeq, committedSeq);
  }
  ring.currentCbSpans.clear();
  ring.currentCbRetired.clear();
  ring.cbStart = ring.cursor;
  ring.cbHasSpan = false;
  ring.cbReusedSpanCount = 0u;
  recomputeRingSafeEnd(ring);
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
  hasBoundLodBias_ = false;
  hasBoundVolatile_ = false;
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
  while (!ring.inFlight.empty() && ring.inFlight.front().seqId <= completedSeq) {
    ring.inFlight.pop_front();
  }
  while (!ring.retired.empty() && ring.retired.front().seqId <= completedSeq) {
    queue_.residencySet().removeAllocation(ring.retired.front().buffer.handle);
    ring.retired.pop_front();
  }
  const auto overlapsAny = [&](std::size_t begin, std::size_t end) noexcept -> bool {
    for (const auto& s : ring.inFlight) {
      if (begin < s.end && end > s.begin) return true;
    }
    for (const auto& s : ring.currentCbSpans) {
      if (begin < s.end && end > s.begin) return true;
    }
    for (std::uint32_t i = 0u; i < ring.cbReusedSpanCount; ++i) {
      if (begin < ring.cbReusedSpans[i].end && end > ring.cbReusedSpans[i].begin) {
        return true;
      }
    }
    if (ring.cbHasSpan && begin < ring.cursor && end > ring.cbStart) {
      return true;
    }
    return false;
  };

  bool needGrow = !ring.contents || cand > ring.capacity || requiredTail > ring.capacity - cand ||
                  overlapsAny(cand, cand + alignedBytes);
  if (needGrow && ring.contents && requiredTail <= ring.capacity &&
      !overlapsAny(0u, alignedBytes)) {
    for (std::uint32_t i = 0u; i < ring.cbReusedSpanCount; ++i) {
      const auto& sp = ring.cbReusedSpans[i];
      if (sp.end > sp.begin) {
        ring.currentCbSpans.push_back({sp.begin, sp.end, 0u});
      }
    }
    if (ring.cbHasSpan && ring.cursor > ring.cbStart) {
      ring.currentCbSpans.push_back({ring.cbStart, ring.cursor, 0u});
    }
    ring.cursor = 0u;
    ring.cbStart = 0u;
    ring.cbHasSpan = false;
    ring.cbReusedSpanCount = 0u;
    ++ring.wrapEpoch;
    cand = 0u;
    if (work) ++work->ringWraps;
    needGrow = false;
  }
  if (needGrow) {
    std::size_t newCap =
        std::max<std::size_t>(ring.initialCapacity, ring.capacity ? ring.capacity * 2u : 0u);
    while (newCap < requiredTail) {
      newCap *= 2u;
    }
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
    if (ring.buffer) {
      if (ring.cbHasSpan || ring.cbReusedSpanCount > 0u || !ring.currentCbSpans.empty()) {
        ring.currentCbRetired.push_back(std::move(ring.buffer));
      } else {
        const std::uint64_t retireSeq =
            !ring.inFlight.empty() ? ring.inFlight.back().seqId : ring.lastCommittedSeq;
        if (retireSeq > completedSeq) {
          ring.retired.push_back({std::move(ring.buffer), retireSeq});
        } else {
          queue_.residencySet().removeAllocation(ring.buffer.handle);
        }
      }
    }
    ring.inFlight.clear();
    ring.currentCbSpans.clear();
    ring.contents = static_cast<std::byte*>(newPtr);
    ring.gpuAddress = static_cast<std::uint64_t>([newBuf.get() gpuAddress]);
    ring.buffer = metal_direct::adoptNewRetained<metal_base::MtlBufferHandle>(newBuf.release());
    queue_.residencySet().addAllocation(ring.buffer.handle);
    if (work) ++work->ringGrows;
    ring.capacity = newCap;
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
    dst[i * 3u + 0u] = 0u;
    dst[i * 3u + 1u] = static_cast<std::uint16_t>(i + 1u);
    dst[i * 3u + 2u] = static_cast<std::uint16_t>(i + 2u);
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
