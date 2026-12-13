#include "dxmt9_direct_wire_storage.hpp"
#include "dxmt9_direct_wire_predicates.hpp"
#include "dxmt9/assert.hpp"
#include "dxmt9/device_c.h"

#include <exception>
#include <new>
#include <utility>

namespace dxmt9::direct_wire {
namespace {
void requireOwnership(bool valid) noexcept {
  DXMT_ASSERT(valid);
  if (!valid) std::terminate();
}
}  // namespace

DirectWireSlab DirectWireSlab::adoptExternal(std::byte* data, std::size_t size,
                                             std::size_t capacity, std::size_t slotId,
                                             ExternalReleaseFn releaseFn, void* releaseCtx,
                                             std::shared_ptr<void> lifetimeOwner) noexcept {
  DirectWireSlab slab;
  if (!data || size == 0u || size > capacity || !releaseFn) {
    return slab;
  }
  slab.data_ = data;
  slab.size_ = size;
  slab.capacity_ = capacity;
  slab.id_ = slotId;
  slab.externalReleaseFn_ = releaseFn;
  slab.externalReleaseCtx_ = releaseCtx;
  slab.externalOwner_ = std::move(lifetimeOwner);
  return slab;
}

DirectWireSlab::~DirectWireSlab() {
  reset();
}
DirectWireSlab::DirectWireSlab(DirectWireSlab&& other) noexcept {
  *this = std::move(other);
}
DirectWireSlab& DirectWireSlab::operator=(DirectWireSlab&& other) noexcept {
  if (this == &other) return *this;
  reset();
  pool_ = std::exchange(other.pool_, nullptr);
  data_ = std::exchange(other.data_, nullptr);
  size_ = std::exchange(other.size_, 0);
  capacity_ = std::exchange(other.capacity_, 0);
  id_ = std::exchange(other.id_, 0);
  externalReleaseFn_ = std::exchange(other.externalReleaseFn_, nullptr);
  externalReleaseCtx_ = std::exchange(other.externalReleaseCtx_, nullptr);
  externalOwner_ = std::move(other.externalOwner_);
  activeReader_ = std::exchange(other.activeReader_, false);
  decodeFinished_ = std::exchange(other.decodeFinished_, false);
  return *this;
}
void DirectWireSlab::reset() noexcept {
  if (empty()) return;
  // Also handles synchronous ingress rollback, where decode never started.
  requireOwnership(!activeReader_);
  decodeFinished_ = true;
  if (pool_) {
    requireOwnership(pool_->release(std::move(*this)));
    return;
  }
  const auto releaseFn = std::exchange(externalReleaseFn_, nullptr);
  void* releaseCtx = std::exchange(externalReleaseCtx_, nullptr);
  const auto slotId = id_;
  auto owner = std::move(externalOwner_);
  data_ = nullptr;
  size_ = capacity_ = id_ = 0u;
  activeReader_ = decodeFinished_ = false;
  if (releaseFn) {
    releaseFn(releaseCtx, slotId);
  }
}
bool DirectWireSlab::beginRead() noexcept {
  if (empty() || activeReader_ || decodeFinished_) return false;
  activeReader_ = true;
  return true;
}
bool DirectWireSlab::endRead() noexcept {
  if (!activeReader_) return false;
  activeReader_ = false;
  return true;
}
bool DirectWireSlab::finishDecode() noexcept {
  if (empty() || activeReader_) return false;
  decodeFinished_ = true;
  return true;
}

DirectWireSlabPool::DirectWireSlabPool(std::size_t count) : slots_(count) {}
DirectWireSlabPool::~DirectWireSlabPool() {
  requireOwnership(inUse_ == 0);
}
std::optional<DirectWireSlab> DirectWireSlabPool::tryAcquire(std::size_t bytes) {
  DirectWireSlab slab;
  if (tryAcquire(bytes, slab) != SlabAcquireStatus::Acquired) return std::nullopt;
  return slab;
}
SlabAcquireStatus DirectWireSlabPool::tryAcquire(std::size_t bytes, DirectWireSlab& out) {
  if (bytes == 0 || bytes > D9C_COMMAND_CHUNK_MAX_TOTAL_WIRE_BYTES)
    return SlabAcquireStatus::InvalidSize;
  std::unique_lock lock(mutex_);
  // Prefer an already-large-enough free slab, avoiding cold growth caused
  // merely by a different release order.
  std::size_t chosen = slots_.size();
  for (std::size_t i = 0; i < slots_.size(); ++i) {
    if (slots_[i].inUse) continue;
    if (chosen == slots_.size()) chosen = i;
    if (slots_[i].capacity >= bytes) {
      chosen = i;
      break;
    }
  }
  if (chosen == slots_.size()) return SlabAcquireStatus::Exhausted;
  auto& slot = slots_[chosen];
  if (slot.capacity < bytes) {
    std::unique_ptr<std::byte[]> storage(new (std::nothrow) std::byte[bytes]);
    if (!storage) return SlabAcquireStatus::AllocationFailed;
    slot.bytes = std::move(storage);
    slot.capacity = bytes;
    ++allocations_;
  }
  slot.inUse = true;
  ++inUse_;
  DirectWireSlab slab;
  slab.pool_ = this;
  slab.data_ = slot.bytes.get();
  slab.size_ = bytes;
  slab.capacity_ = slot.capacity;
  slab.id_ = chosen;
  lock.unlock();
  out = std::move(slab);
  return SlabAcquireStatus::Acquired;
}
bool DirectWireSlabPool::waitForFreeSlot(std::chrono::milliseconds timeout) {
  std::unique_lock lock(mutex_);
  if (inUse_ < slots_.size()) {
    return true;
  }
  ++waiters_;
  freeCv_.wait_for(lock, timeout, [&] { return inUse_ < slots_.size(); });
  --waiters_;
  return inUse_ < slots_.size();
}
bool DirectWireSlabPool::release(DirectWireSlab&& slab) noexcept {
  std::lock_guard lock(mutex_);
  if (slab.pool_ != this || slab.id_ >= slots_.size() ||
      !canReleaseWireSlabAfterDecode(slab.decodeFinished_, slab.activeReader_))
    return false;
  auto& slot = slots_[slab.id_];
  if (!slot.inUse || slot.bytes.get() != slab.data_) return false;
  slot.inUse = false;
  --inUse_;
  if (waiters_ > 0u) {
    freeCv_.notify_all();
  }
  slab.pool_ = nullptr;
  slab.data_ = nullptr;
  slab.size_ = slab.capacity_ = slab.id_ = 0;
  slab.activeReader_ = slab.decodeFinished_ = false;
  return true;
}
std::size_t DirectWireSlabPool::inUseCount() const {
  std::lock_guard lock(mutex_);
  return inUse_;
}
std::size_t DirectWireSlabPool::freeCount() const {
  std::lock_guard lock(mutex_);
  return slots_.size() - inUse_;
}
std::size_t DirectWireSlabPool::allocationCount() const {
  std::lock_guard lock(mutex_);
  return allocations_;
}

DirectWireOwner::DirectWireOwner(DirectWireOwner&& other) noexcept {
  *this = std::move(other);
}
DirectWireOwner& DirectWireOwner::operator=(DirectWireOwner&& other) noexcept {
  if (this == &other) return *this;
  reset();
  token_ = std::exchange(other.token_, nullptr);
  release_ = std::exchange(other.release_, nullptr);
  return *this;
}
void DirectWireOwner::reset() noexcept {
  const auto release = std::exchange(release_, nullptr);
  void* token = std::exchange(token_, nullptr);
  if (release) release(token);
}

DirectWireCompletionRecord::~DirectWireCompletionRecord() {
  requireOwnership(!pending_);
}
DirectWireCompletionRecord::DirectWireCompletionRecord(
    DirectWireCompletionRecord&& other) noexcept {
  *this = std::move(other);
}
DirectWireCompletionRecord& DirectWireCompletionRecord::operator=(
    DirectWireCompletionRecord&& other) noexcept {
  if (this == &other) return *this;
  requireOwnership(!pending_);
  handles_ = std::move(other.handles_);
  fallbackOwners_ = std::move(other.fallbackOwners_);
  snapshots_ = std::move(other.snapshots_);
  overrideResidencies_ = std::move(other.overrideResidencies_);
  deferredRingAdvances_ = std::move(other.deferredRingAdvances_);
  chunkSeqId = std::exchange(other.chunkSeqId, 0);
  presentOrdinal = std::exchange(other.presentOrdinal, 0);
  producerSeq = std::exchange(other.producerSeq, 0);
  hasPresent = std::exchange(other.hasPresent, false);
  terminalFailure = std::exchange(other.terminalFailure, false);
  prefixDrained = std::exchange(other.prefixDrained, false);
  pending_ = std::exchange(other.pending_, false);
  return *this;
}
bool DirectWireCompletionRecord::retire(std::uint64_t completedSeqId) noexcept {
  if (!pending_) return true;
  if (!canRetireChunkCompletion(completedSeqId, chunkSeqId, terminalFailure, prefixDrained))
    return false;
  handles_.clear();
  fallbackOwners_.clear();
  for (auto& snapshot : snapshots_) {
    snapshot.residency.reset();
    snapshot.sharedResidency.reset();
  }
  snapshots_.clear();
  overrideResidencies_.clear();
  for (auto& adv : deferredRingAdvances_) {
    if (adv.ringHeader && adv.advanceConsumerCursor != d3d9::kSharedUploadNoAdvance) {
      if (adv.consumerTracker) {
        adv.consumerTracker->completeDeferredUpload(adv.advanceConsumerCursor, adv.ringHeader);
      } else {
        std::uint64_t prev = __atomic_load_n(&adv.ringHeader->consumerCursor, __ATOMIC_RELAXED);
        while (adv.advanceConsumerCursor > prev &&
               !__atomic_compare_exchange_n(&adv.ringHeader->consumerCursor, &prev,
                                            adv.advanceConsumerCursor, /*weak=*/true,
                                            __ATOMIC_RELEASE, __ATOMIC_RELAXED)) {
        }
      }
    }
    adv.ringOwner.reset();
  }
  deferredRingAdvances_.clear();
  pending_ = false;
  return true;
}
void DirectWireCompletionRecord::swapVectorsInto(ValidatedWireChunk& chunk) noexcept {
  if (pending_) return;
  chunk.handles.swap(handles_);
  chunk.fallbackOwners.swap(fallbackOwners_);
  chunk.bufferSnapshots.swap(snapshots_);
  chunk.handles.clear();
  chunk.fallbackOwners.clear();
  chunk.bufferSnapshots.clear();
}
bool ValidatedWireChunk::splitForCompletion(DirectWireCompletionRecord& destination) noexcept {
  if (slab.empty() || !destination.empty() || !slab.finishDecode()) return false;
  if (slab.pool_) {
    if (!slab.pool_->release(std::move(slab))) return false;
  } else {
    slab.reset();
  }
  destination.handles_.swap(handles);
  destination.fallbackOwners_.swap(fallbackOwners);
  destination.snapshots_.swap(bufferSnapshots);
  destination.overrideResidencies_.clear();
  destination.deferredRingAdvances_.clear();
  for (auto& up : inStreamUploads) {
    for (auto& ov : up.overrides) {
      if (ov.sharedResidency) {
        destination.overrideResidencies_.push_back(std::move(ov.sharedResidency));
      }
    }
    if (up.deferConsumerAdvanceToGpu && up.ringHeader &&
        up.advanceConsumerCursor != d3d9::kSharedUploadNoAdvance) {
      if (up.consumerTracker) {
        up.consumerTracker->noteDeferredUpload(up.advanceConsumerCursor);
      }
      destination.deferredRingAdvances_.push_back(DeferredRingConsumerAdvance{
          .ringOwner = std::move(up.ringOwner),
          .ringHeader = up.ringHeader,
          .consumerTracker = up.consumerTracker,
          .advanceConsumerCursor = up.advanceConsumerCursor,
      });
    }
  }
  inStreamUploads.clear();
  destination.chunkSeqId = std::exchange(chunkSeqId, 0);
  destination.presentOrdinal = std::exchange(presentOrdinal, 0);
  destination.producerSeq = std::exchange(producerSeq, 0);
  destination.hasPresent = std::exchange(hasPresent, false);
  destination.terminalFailure = destination.prefixDrained = false;
  destination.pending_ = true;
  hasReadback = false;
  recordCount = handleCount = 0;
  return true;
}
std::optional<DirectWireCompletionRecord> ValidatedWireChunk::splitForCompletion() noexcept {
  DirectWireCompletionRecord completion;
  if (!splitForCompletion(completion)) return std::nullopt;
  return completion;
}

}  // namespace dxmt9::direct_wire
