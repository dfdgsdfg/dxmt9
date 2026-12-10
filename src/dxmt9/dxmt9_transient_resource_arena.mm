#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#include "dxmt9_transient_resource_arena.hpp"

#include "dxmt9/copy_materialization_ledger.hpp"
#include "dxmt9_metal_direct.hpp"
#include "dxmt9_perf_counters.hpp"
#include "dxmt9_residency_set.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <utility>

namespace dxmt9::transient {

namespace {

constexpr std::size_t kInitialSlabCapacity = 8ull << 20;

std::atomic_uint64_t gTransientLabelCounter{0};

std::size_t alignUp(std::size_t value, std::size_t alignment) {
  if (alignment <= 1) {
    return value;
  }
  return (value + alignment - 1) & ~(alignment - 1);
}

std::size_t nextPowerOfTwo(std::size_t value) {
  if (value <= 1) {
    return 1;
  }
  --value;
  for (std::size_t shift = 1; shift < sizeof(std::size_t) * 8; shift <<= 1) {
    value |= value >> shift;
  }
  return value + 1;
}

bool forceDedicatedTransientUploads() {
  static const bool value = [] {
    const char* env = std::getenv("DXMT_DEBUG_FORCE_TRANSIENT_DEDICATED");
    return env && env[0] != '\0' && std::strcmp(env, "0") != 0;
  }();
  return value;
}

}  // namespace

ResourceArena::~ResourceArena() {
  purgeAll();
}

void ResourceArena::init(WMT::Device device,
                         ResidencySetTracker* residencySet) noexcept {
  device_ = device;
  residencySet_ = residencySet;
}

void ResourceArena::purgeAll() noexcept {
  std::lock_guard lock(mutex_);
  if (residencySet_) {
    if (slab_) {
      residencySet_->removeAllocation(slab_.handle);
    }
    for (const auto& rb : retainedBuffers_) {
      if (rb.buffer) {
        residencySet_->removeAllocation(rb.buffer.handle);
      }
    }
    for (const auto& fs : freeSlabs_) {
      if (fs.buffer) {
        residencySet_->removeAllocation(fs.buffer.handle);
      }
    }
  }
  slabAllocations_.clear();
  slab_ = nullptr;
  slabContents_ = nullptr;
  slabCapacity_ = 0;
  slabCursor_ = 0;
  highWaterSlabCapacity_ = 0;
  retainedBuffers_.clear();
  freeSlabs_.clear();
  retainedSamplers_.clear();
}

void ResourceArena::reclaimUnlocked(std::uint64_t completedSeqId) {
  while (!slabAllocations_.empty() &&
         slabAllocations_.front().seqId <= completedSeqId) {
    slabAllocations_.pop_front();
  }
  if (slabAllocations_.empty()) {
    slabCursor_ = 0;
  }

  constexpr std::size_t kMaxPooledSlabs = 2u;
  while (!retainedBuffers_.empty() &&
         retainedBuffers_.front().seqId <= completedSeqId) {
    auto rb = std::move(retainedBuffers_.front());
    retainedBuffers_.pop_front();
    if (rb.reusableSlab && rb.buffer && rb.contents &&
        rb.capacity >= kInitialSlabCapacity && freeSlabs_.size() < kMaxPooledSlabs) {
      freeSlabs_.push_back(PooledSlab{
          .buffer = std::move(rb.buffer),
          .contents = rb.contents,
          .capacity = rb.capacity,
      });
    } else if (residencySet_ && rb.buffer) {
      residencySet_->removeAllocation(rb.buffer.handle);
    }
  }

  while (!retainedSamplers_.empty() &&
         retainedSamplers_.front().seqId <= completedSeqId) {
    retainedSamplers_.pop_front();
  }
}

void ResourceArena::reclaim(std::uint64_t completedSeqId) {
  std::lock_guard lock(mutex_);
  reclaimUnlocked(completedSeqId);
}

bool ResourceArena::canPlaceO1Unlocked(
    std::size_t offset, std::size_t alignedSize) const noexcept {
  if (alignedSize > slabCapacity_ || offset > slabCapacity_ - alignedSize) {
    return false;
  }
  if (slabAllocations_.empty()) {
    return true;
  }
  const std::size_t head = slabAllocations_.front().offset;
  const std::size_t backOffset = slabAllocations_.back().offset;
  const std::size_t tailEnd = backOffset + slabAllocations_.back().size;
  if (head <= backOffset) {
    // Non-wrapped live interval [head, tailEnd).
    return offset >= tailEnd || (offset + alignedSize) <= head;
  }
  // Wrapped live intervals [head, slabCapacity_) U [0, tailEnd).
  return offset >= tailEnd && (offset + alignedSize) <= head;
}

bool ResourceArena::ensureSlabUnlocked(std::size_t minimumCapacity) {
  if (slab_) {
    return slabCapacity_ >= minimumCapacity && slabContents_ != nullptr;
  }

  constexpr std::size_t kMaxGeometricSlab = 64u * 1024u * 1024u;
  const std::size_t targetFloor =
      std::max(kInitialSlabCapacity, std::min(kMaxGeometricSlab, highWaterSlabCapacity_));
  const std::size_t desiredCapacity =
      nextPowerOfTwo(std::max(targetFloor, minimumCapacity));

  for (auto it = freeSlabs_.begin(); it != freeSlabs_.end(); ++it) {
    if (it->capacity >= minimumCapacity && it->buffer && it->contents) {
      slab_ = std::move(it->buffer);
      slabContents_ = it->contents;
      slabCapacity_ = it->capacity;
      slabCursor_ = 0;
      freeSlabs_.erase(it);
      return true;
    }
  }

  const std::size_t capacity = desiredCapacity;
  void* contents = nullptr;
  auto buffer = metal_direct::newBufferDirect(
      device_, capacity,
      MTLResourceStorageModeShared | MTLResourceHazardTrackingModeUntracked,
      &contents);
  if (!buffer || !contents) {
    return false;
  }

  perf::countMetalBuffer(capacity);
  @autoreleasepool {
    const auto id = gTransientLabelCounter.fetch_add(1, std::memory_order_relaxed);
    [metal_direct::mtlBuffer(WMT::Buffer{buffer.handle})
        setLabel:[NSString stringWithFormat:@"dxmt9-transient-slab-%llu-cap%zu",
                                            static_cast<unsigned long long>(id),
                                            capacity]];
  }
  slab_ = std::move(buffer);
  if (residencySet_ && slab_) {
    residencySet_->addAllocation(slab_.handle);
  }
  slabContents_ = static_cast<std::byte*>(contents);
  slabCapacity_ = capacity;
  highWaterSlabCapacity_ = std::max(highWaterSlabCapacity_, capacity);
  slabCursor_ = 0;
  return true;
}

bool ResourceArena::rotateSlabUnlocked(std::size_t minimumCapacity, std::uint64_t seqId) {
  constexpr std::size_t kMaxGeometricSlab = 64u * 1024u * 1024u;
  const std::size_t prevCap = slabCapacity_;
  if (slab_) {
    if (!slabAllocations_.empty()) {
      retainedBuffers_.push_back(RetainedBuffer{
          .buffer = std::move(slab_),
          .contents = slabContents_,
          .capacity = slabCapacity_,
          .seqId = seqId,
          .reusableSlab = true,
      });
    } else if (slabCapacity_ >= kInitialSlabCapacity && freeSlabs_.size() < 2u) {
      freeSlabs_.push_back(PooledSlab{
          .buffer = std::move(slab_),
          .contents = slabContents_,
          .capacity = slabCapacity_,
      });
    } else {
      if (residencySet_) {
        residencySet_->removeAllocation(slab_.handle);
      }
      slab_ = nullptr;
    }
  }
  slabContents_ = nullptr;
  slabCapacity_ = 0;
  slabCursor_ = 0;
  slabAllocations_.clear();
  if (prevCap > 0u && prevCap < kMaxGeometricSlab) {
    highWaterSlabCapacity_ = std::max(
        highWaterSlabCapacity_, std::min(kMaxGeometricSlab, prevCap * 2u));
  }
  return ensureSlabUnlocked(minimumCapacity);
}

BufferSlice ResourceArena::uploadBuffer(std::span<const std::byte> bytes,
                                        std::size_t alignment,
                                        std::uint64_t seqId,
                                        std::uint64_t completedSeqId) {
  if (!device_ || bytes.empty()) {
    return {};
  }
  const bool measure = perf::enabled();
  const auto uploadStarted = measure ? std::chrono::steady_clock::now()
                                     : std::chrono::steady_clock::time_point{};
  const auto recordUploadTime = [&] {
    if (!measure) return;
    const auto elapsed = std::chrono::steady_clock::now() - uploadStarted;
    perf::countTransientUploadCpuTime(
        static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed).count()),
        bytes.size());
  };

  std::lock_guard lock(mutex_);
  reclaimUnlocked(completedSeqId);

  auto uploadDedicated = [&]() -> BufferSlice {
    auto buffer = metal_direct::newBufferWithBytesDirect(
        device_, bytes.data(), bytes.size(),
        MTLResourceStorageModeShared | MTLResourceHazardTrackingModeUntracked);
    if (!buffer) {
      recordUploadTime();
      return {};
    }
    // `newBufferWithBytes` performs the implicit byte transfer, but its
    // duration also includes Metal allocation/driver work. Record bytes and
    // calls without attributing that API latency to copy_ns.
    if (auto* ledger = dxmt9::core::activeCopyMaterializationLedger(
            dxmt9::core::CopyMaterializationOwner::Unix)) {
      ledger->record(dxmt9::core::CopyMaterializationClass::GpuUploadCopy,
                     bytes.size());
    }
    perf::countMetalBuffer(bytes.size());
    @autoreleasepool {
      [metal_direct::mtlBuffer(WMT::Buffer{buffer.handle})
          setLabel:[NSString stringWithFormat:@"dxmt9-transient-dedicated-seq%llu-bytes%zu",
                                              static_cast<unsigned long long>(seqId),
                                              bytes.size()]];
    }
    retainedBuffers_.push_back(RetainedBuffer{
        .buffer = std::move(buffer),
        .seqId = seqId,
    });
    if (residencySet_ && retainedBuffers_.back().buffer) {
      residencySet_->addAllocation(retainedBuffers_.back().buffer.handle);
    }
    auto slice = BufferSlice{
        .buffer = WMT::Buffer{retainedBuffers_.back().buffer.handle},
        .offset = 0,
        .size = bytes.size(),
    };
    recordUploadTime();
    return slice;
  };

  alignment = std::max<std::size_t>(alignment, 1);
  if (forceDedicatedTransientUploads()) {
    return uploadDedicated();
  }
  const std::size_t alignedSize = alignUp(bytes.size(), alignment);
  if (!ensureSlabUnlocked(alignedSize)) {
    return uploadDedicated();
  }

  std::size_t offset = alignUp(slabCursor_, alignment);
  if (!canPlaceO1Unlocked(offset, alignedSize)) {
    offset = 0;
    if (!canPlaceO1Unlocked(offset, alignedSize)) {
      if (!rotateSlabUnlocked(alignedSize, seqId)) {
        return uploadDedicated();
      }
      offset = alignUp(slabCursor_, alignment);
      if (!canPlaceO1Unlocked(offset, alignedSize)) {
        return uploadDedicated();
      }
    }
  }

  if (auto* ledger = dxmt9::core::activeCopyMaterializationLedger(
          dxmt9::core::CopyMaterializationOwner::Unix)) {
    dxmt9::core::CopyMaterializationEvent uploadEvent(
        ledger, dxmt9::core::CopyMaterializationClass::GpuUploadCopy,
        bytes.size());
    std::memcpy(slabContents_ + offset, bytes.data(), bytes.size());
  } else {
    std::memcpy(slabContents_ + offset, bytes.data(), bytes.size());
  }
  slabAllocations_.push_back(BufferAllocation{
      .offset = offset,
      .size = alignedSize,
      .seqId = seqId,
  });
  slabCursor_ = offset + alignedSize;

  auto slice = BufferSlice{
      .buffer = WMT::Buffer{slab_.handle},
      .offset = offset,
      .size = bytes.size(),
  };
  recordUploadTime();
  return slice;
}

std::vector<BufferSlice> ResourceArena::uploadBufferBatch(
    std::span<const std::span<const std::byte>> payloads,
    std::size_t alignment,
    std::uint64_t seqId,
    std::uint64_t completedSeqId) {
  std::vector<BufferSlice> result;
  if (!device_ || payloads.empty()) {
    return result;
  }
  result.reserve(payloads.size());

  const bool measure = perf::enabled();
  const auto uploadStarted = measure ? std::chrono::steady_clock::now()
                                     : std::chrono::steady_clock::time_point{};
  std::size_t totalBytes = 0;
  if (measure) {
    for (const auto& p : payloads) totalBytes += p.size();
  }

  std::lock_guard lock(mutex_);
  reclaimUnlocked(completedSeqId);

  alignment = std::max<std::size_t>(alignment, 1);

  for (const auto& bytes : payloads) {
    if (bytes.empty()) {
      result.push_back(BufferSlice{});
      continue;
    }
    const std::size_t alignedSize = alignUp(bytes.size(), alignment);

    auto uploadDedicated = [&]() -> BufferSlice {
      auto buffer = metal_direct::newBufferWithBytesDirect(
          device_, bytes.data(), bytes.size(),
          MTLResourceStorageModeShared | MTLResourceHazardTrackingModeUntracked);
      if (!buffer) return {};
      if (auto* ledger = dxmt9::core::activeCopyMaterializationLedger(
              dxmt9::core::CopyMaterializationOwner::Unix)) {
        ledger->record(dxmt9::core::CopyMaterializationClass::GpuUploadCopy,
                       bytes.size());
      }
      perf::countMetalBuffer(bytes.size());
      @autoreleasepool {
        [metal_direct::mtlBuffer(WMT::Buffer{buffer.handle})
            setLabel:[NSString stringWithFormat:@"dxmt9-transient-dedicated-seq%llu-bytes%zu",
                                                static_cast<unsigned long long>(seqId),
                                                bytes.size()]];
      }
      retainedBuffers_.push_back(RetainedBuffer{
          .buffer = std::move(buffer), .seqId = seqId});
      if (residencySet_ && retainedBuffers_.back().buffer) {
        residencySet_->addAllocation(retainedBuffers_.back().buffer.handle);
      }
      return BufferSlice{
          .buffer = WMT::Buffer{retainedBuffers_.back().buffer.handle},
          .offset = 0,
          .size = bytes.size(),
      };
    };

    if (forceDedicatedTransientUploads()) {
      result.push_back(uploadDedicated());
      continue;
    }

    if (!ensureSlabUnlocked(alignedSize)) {
      result.push_back(uploadDedicated());
      continue;
    }
    std::size_t offset = alignUp(slabCursor_, alignment);
    if (!canPlaceO1Unlocked(offset, alignedSize)) {
      offset = 0;
      if (!canPlaceO1Unlocked(offset, alignedSize)) {
        if (!rotateSlabUnlocked(alignedSize, seqId)) {
          result.push_back(uploadDedicated());
          continue;
        }
        offset = alignUp(slabCursor_, alignment);
        if (!canPlaceO1Unlocked(offset, alignedSize)) {
          result.push_back(uploadDedicated());
          continue;
        }
      }
    }
    if (auto* ledger = dxmt9::core::activeCopyMaterializationLedger(
            dxmt9::core::CopyMaterializationOwner::Unix)) {
      dxmt9::core::CopyMaterializationEvent uploadEvent(
          ledger, dxmt9::core::CopyMaterializationClass::GpuUploadCopy,
          bytes.size());
      std::memcpy(slabContents_ + offset, bytes.data(), bytes.size());
    } else {
      std::memcpy(slabContents_ + offset, bytes.data(), bytes.size());
    }
    slabAllocations_.push_back(BufferAllocation{
        .offset = offset, .size = alignedSize, .seqId = seqId});
    slabCursor_ = offset + alignedSize;
    result.push_back(BufferSlice{
        .buffer = WMT::Buffer{slab_.handle},
        .offset = offset,
        .size = bytes.size(),
    });
  }

  if (measure) {
    const auto elapsed = std::chrono::steady_clock::now() - uploadStarted;
    perf::countTransientUploadCpuTime(
        static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed).count()),
        totalBytes);
  }
  return result;
}

BufferReservation ResourceArena::reserveBuffer(std::size_t size,
                                               std::size_t alignment,
                                               std::uint64_t seqId,
                                               std::uint64_t completedSeqId) {
  BufferReservation reservation{};
  if (!device_ || size == 0) {
    return reservation;
  }
  const auto uploadStarted = std::chrono::steady_clock::now();
  const auto recordUploadTime = [&] {
    const auto elapsed = std::chrono::steady_clock::now() - uploadStarted;
    perf::countTransientUploadCpuTime(
        static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed).count()),
        size);
  };

  std::lock_guard lock(mutex_);
  reclaimUnlocked(completedSeqId);

  alignment = std::max<std::size_t>(alignment, 1);
  const std::size_t alignedSize = alignUp(size, alignment);

  auto reserveDedicated = [&]() -> BufferReservation {
    void* contents = nullptr;
    auto buffer = metal_direct::newBufferDirect(
        device_, size,
        MTLResourceStorageModeShared | MTLResourceHazardTrackingModeUntracked,
        &contents);
    if (!buffer || !contents) {
      recordUploadTime();
      return {};
    }
    perf::countMetalBuffer(size);
    @autoreleasepool {
      [metal_direct::mtlBuffer(WMT::Buffer{buffer.handle})
          setLabel:[NSString stringWithFormat:@"dxmt9-transient-reserved-seq%llu-bytes%zu",
                                              static_cast<unsigned long long>(seqId),
                                              size]];
    }
    retainedBuffers_.push_back(RetainedBuffer{
        .buffer = std::move(buffer),
        .seqId = seqId,
    });
    if (residencySet_ && retainedBuffers_.back().buffer) {
      residencySet_->addAllocation(retainedBuffers_.back().buffer.handle);
    }
    BufferReservation r{};
    r.slice = BufferSlice{
        .buffer = WMT::Buffer{retainedBuffers_.back().buffer.handle},
        .offset = 0,
        .size = size,
    };
    r.contents = static_cast<std::byte*>(contents);
    r.backingLength = size;
    recordUploadTime();
    return r;
  };

  if (forceDedicatedTransientUploads()) {
    return reserveDedicated();
  }
  if (!ensureSlabUnlocked(alignedSize)) {
    return reserveDedicated();
  }

  std::size_t offset = alignUp(slabCursor_, alignment);
  if (!canPlaceO1Unlocked(offset, alignedSize)) {
    offset = 0;
    if (!canPlaceO1Unlocked(offset, alignedSize)) {
      if (!rotateSlabUnlocked(alignedSize, seqId)) {
        return reserveDedicated();
      }
      offset = alignUp(slabCursor_, alignment);
      if (!canPlaceO1Unlocked(offset, alignedSize)) {
        return reserveDedicated();
      }
    }
  }

  slabAllocations_.push_back(BufferAllocation{
      .offset = offset,
      .size = alignedSize,
      .seqId = seqId,
  });
  slabCursor_ = offset + alignedSize;

  reservation.slice = BufferSlice{
      .buffer = WMT::Buffer{slab_.handle},
      .offset = offset,
      .size = size,
  };
  reservation.contents = slabContents_ + offset;
  reservation.backingLength = slabCapacity_;
  recordUploadTime();
  return reservation;
}

void ResourceArena::retainSamplerForSeq(WMT::Reference<WMT::SamplerState> sampler,
                                        std::uint64_t seqId) {
  if (!sampler) {
    return;
  }
  std::lock_guard lock(mutex_);
  retainedSamplers_.push_back(RetainedSampler{
      .sampler = std::move(sampler),
      .seqId = seqId,
  });
}

}  // namespace dxmt9::transient
