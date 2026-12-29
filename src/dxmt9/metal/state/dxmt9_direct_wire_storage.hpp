#pragma once

#include "dxmt9/core_constants.hpp"
#include "dxmt9/device_c.h"
#include "d3d9_shared_upload_ring.hpp"
#include "resources/policy/dxmt9_buffer_upload_types.hpp"
#include "resources/policy/dxmt9_replay_waterline.hpp"

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <vector>

namespace dxmt9::direct_wire {

class DirectWireSlabPool;

// Pool must outlive its handles. Reader scopes are exclusive to the Encode
// consumer; raw data views must not escape beginRead()/endRead().
class DirectWireSlab {
public:
  using ExternalReleaseFn = void (*)(void* ctx, std::size_t slotId) noexcept;

  DirectWireSlab() = default;
  ~DirectWireSlab();
  DirectWireSlab(const DirectWireSlab&) = delete;
  DirectWireSlab& operator=(const DirectWireSlab&) = delete;
  DirectWireSlab(DirectWireSlab&& other) noexcept;
  DirectWireSlab& operator=(DirectWireSlab&& other) noexcept;
  static DirectWireSlab adoptExternal(std::byte* data, std::size_t size, std::size_t capacity,
                                      std::size_t slotId, ExternalReleaseFn releaseFn,
                                      void* releaseCtx) noexcept;
  std::byte* data() noexcept { return data_; }
  const std::byte* data() const noexcept { return data_; }
  std::size_t size() const noexcept { return size_; }
  std::size_t capacity() const noexcept { return capacity_; }
  std::size_t slabId() const noexcept { return id_; }
  bool empty() const noexcept { return data_ == nullptr; }
  bool beginRead() noexcept;
  bool endRead() noexcept;
  bool finishDecode() noexcept;

private:
  friend class DirectWireSlabPool;
  friend struct ValidatedWireChunk;
  void reset() noexcept;
  DirectWireSlabPool* pool_ = nullptr;
  std::byte* data_ = nullptr;
  std::size_t size_ = 0, capacity_ = 0, id_ = 0;
  ExternalReleaseFn externalReleaseFn_ = nullptr;
  void* externalReleaseCtx_ = nullptr;
  bool activeReader_ = false, decodeFinished_ = false;
};

enum class SlabAcquireStatus { Acquired, InvalidSize, Exhausted, AllocationFailed };

class DirectWireSlabPool {
public:
  static constexpr std::size_t kDefaultSlabCount = 32;  // kCommandChunkCount
  explicit DirectWireSlabPool(std::size_t count = kDefaultSlabCount);
  ~DirectWireSlabPool();
  DirectWireSlabPool(const DirectWireSlabPool&) = delete;
  DirectWireSlabPool& operator=(const DirectWireSlabPool&) = delete;
  std::optional<DirectWireSlab> tryAcquire(std::size_t bytes);
  SlabAcquireStatus tryAcquire(std::size_t bytes, DirectWireSlab& out);
  std::size_t slotCount() const noexcept { return slots_.size(); }
  bool waitForFreeSlot(std::chrono::milliseconds timeout);
  // On rejection the caller retains ownership, including active reader state.
  bool release(DirectWireSlab&& slab) noexcept;
  std::size_t inUseCount() const;
  std::size_t freeCount() const;
  std::size_t allocationCount() const;

private:
  struct Slot {
    std::unique_ptr<std::byte[]> bytes;
    std::size_t capacity = 0;
    bool inUse = false;
  };
  mutable std::mutex mutex_;
  std::condition_variable freeCv_;
  std::vector<Slot> slots_;
  std::size_t inUse_ = 0, allocations_ = 0, waiters_ = 0;
};

// Unix-only ownership token, never a PE pointer or a wire ABI field. Callback
// must not throw. Moving disarms the source; pre-admission rollback is RAII.
class DirectWireOwner {
public:
  using Release = void (*)(void*) noexcept;
  DirectWireOwner() = default;
  DirectWireOwner(void* token, Release release) noexcept : token_(token), release_(release) {}
  ~DirectWireOwner() { reset(); }
  DirectWireOwner(const DirectWireOwner&) = delete;
  DirectWireOwner& operator=(const DirectWireOwner&) = delete;
  DirectWireOwner(DirectWireOwner&& other) noexcept;
  DirectWireOwner& operator=(DirectWireOwner&& other) noexcept;
  void reset() noexcept;

private:
  void* token_ = nullptr;
  Release release_ = nullptr;
};

struct DirectWireHandleRef {
  core::Handle handle{};
  std::uint32_t kind = 0, objectId = 0, generation = 0;
};
static_assert(std::is_trivially_destructible_v<DirectWireHandleRef>);

struct DirectWireBufferSnapshot {
  core::Handle buffer{};
  std::uint32_t objectId = 0, generation = 0;
  std::uint64_t backingIdentity = 0, contentsAddress = 0, gpuAddress = 0;
  std::uint64_t offset = 0, size = 0, contentRevision = 0;
  DirectWireOwner residency;
};

struct DeferredRingConsumerAdvance {
  D9CSharedUploadRingHeader* ringHeader = nullptr;
  d3d9::SharedUploadRingConsumerTracker* consumerTracker = nullptr;
  std::uint64_t advanceConsumerCursor = d3d9::kSharedUploadNoAdvance;
};
static_assert(std::is_trivially_destructible_v<DeferredRingConsumerAdvance>);

struct DirectTextureUploadOp {
  core::TextureHandle texture{};
  std::uint32_t subresource = 0u;
  std::uint32_t width = 0u;
  std::uint32_t height = 0u;
  std::uint32_t rowPitch = 0u;
  std::uint32_t ringOffset = 0u;
  std::uint32_t byteSize = 0u;
  std::uint64_t ringMetalBufferHandle = 0u;
  std::uint32_t ringDataBaseOffset = 0u;
};

struct DirectInStreamUpload {
  std::uint32_t recordIndex = 0u;
  D9CSharedUploadRingHeader* ringHeader = nullptr;
  d3d9::SharedUploadRingConsumerTracker* consumerTracker = nullptr;
  const std::uint8_t* ringData = nullptr;
  std::uint32_t ringCapacity = 0u;
  std::uint64_t advanceConsumerCursor = d3d9::kSharedUploadNoAdvance;
  std::uint64_t totalBytes = 0u;
  bool deferConsumerAdvanceToGpu = false;
  std::vector<DirectBufferUploadCopy> copies;
  std::vector<DirectBufferUploadOverride> overrides;
  std::vector<DirectTextureUploadOp> textureUploads;
  std::vector<core::Handle> touchedBuffers;
};

struct ValidatedWireChunk;
class DirectWireCompletionRecord {
public:
  DirectWireCompletionRecord() = default;
  // Destroying or overwriting live GPU ownership is a fatal owner error,
  // NOT an implicit successful completion. Call retire() after the fence.
  ~DirectWireCompletionRecord();
  DirectWireCompletionRecord(const DirectWireCompletionRecord&) = delete;
  DirectWireCompletionRecord& operator=(const DirectWireCompletionRecord&) = delete;
  DirectWireCompletionRecord(DirectWireCompletionRecord&& other) noexcept;
  DirectWireCompletionRecord& operator=(DirectWireCompletionRecord&& other) noexcept;
  bool retire(std::uint64_t completedSeqId) noexcept;
  void swapVectorsInto(ValidatedWireChunk& chunk) noexcept;
  bool empty() const noexcept { return !pending_; }
  std::span<const DirectWireHandleRef> handles() const noexcept { return handles_; }
  std::span<const DirectWireBufferSnapshot> bufferSnapshots() const noexcept { return snapshots_; }
  std::uint64_t chunkSeqId = 0, presentOrdinal = 0, producerSeq = 0;
  bool hasPresent = false, terminalFailure = false, prefixDrained = false;

private:
  friend struct ValidatedWireChunk;
  std::vector<DirectWireHandleRef> handles_;
  std::vector<DirectWireOwner> fallbackOwners_;
  std::vector<DirectWireBufferSnapshot> snapshots_;
  std::vector<DeferredRingConsumerAdvance> deferredRingAdvances_;
  bool pending_ = false;
};

struct DirectUpdateTextureDirtyBox {
  std::uint32_t left = 0u;
  std::uint32_t top = 0u;
  std::uint32_t front = 0u;
  std::uint32_t right = 0u;
  std::uint32_t bottom = 0u;
  std::uint32_t back = 0u;
  bool dirty = false;
};

struct DirectUpdateTextureDirtySubresource {
  std::vector<DirectUpdateTextureDirtyBox> boxes;
};

struct DirectUpdateTextureDirtySnapshot {
  std::uint32_t recordIndex = 0u;
  core::Handle srcTextureHandle{};
  bool allDirty = false;
  std::uint32_t slices = 0u;
  std::uint32_t levels = 0u;
  std::vector<DirectUpdateTextureDirtySubresource> subresources;
};

[[nodiscard]] inline const DirectUpdateTextureDirtySnapshot* findUpdateTextureDirtySnapshot(
    std::span<const DirectUpdateTextureDirtySnapshot> snapshots,
    std::uint32_t recordIndex) noexcept {
  for (const auto& s : snapshots) {
    if (s.recordIndex == recordIndex) return &s;
  }
  return nullptr;
}

struct ValidatedWireChunk {
  ValidatedWireChunk() = default;
  ValidatedWireChunk(const ValidatedWireChunk&) = delete;
  ValidatedWireChunk& operator=(const ValidatedWireChunk&) = delete;
  ValidatedWireChunk(ValidatedWireChunk&&) noexcept = default;
  ValidatedWireChunk& operator=(ValidatedWireChunk&&) noexcept = default;
  DirectWireSlab slab;
  // Ingress sizes/reuses these before capture; split swaps with an empty
  // retired completion record so both sides can recycle capacity without malloc.
  std::vector<DirectWireHandleRef> handles;
  std::vector<DirectWireOwner> fallbackOwners;
  std::vector<DirectWireBufferSnapshot> bufferSnapshots;
  std::vector<DirectInStreamUpload> inStreamUploads;
  std::vector<DirectUpdateTextureDirtySnapshot> updateTextureDirtySnapshots;
  resources::ReplayTokenGuard replayToken;
  std::uint64_t chunkSeqId = 0, presentOrdinal = 0, producerSeq = 0;
  bool hasPresent = false, hasReadback = false;
  std::uint32_t recordCount = 0, handleCount = 0;
  using DeferredValidateFn = bool (*)(
      std::span<const std::byte> slab, std::uint32_t recordCount, std::uint32_t handleCount,
      const D9CCommandChunkProducerIdentity& producerIdentity) noexcept;
  bool sectionsValidated = true;
  D9CCommandChunkProducerIdentity producerIdentity{};
  DeferredValidateFn deferredValidateFn = nullptr;
  bool splitForCompletion(DirectWireCompletionRecord& destination) noexcept;
  std::optional<DirectWireCompletionRecord> splitForCompletion() noexcept;
};

struct ChunkLookaheadView {
  std::span<const std::byte> slab{};
  std::span<const DirectWireHandleRef> handles{};
  std::uint32_t recordCount = 0u;
  bool hasPresent = false;
  bool hasReadback = false;
  std::uint64_t chunkSeqId = 0u;
  bool sectionsValidated = false;
  std::span<const DirectWireBufferSnapshot> bufferSnapshots{};
  std::span<const DirectInStreamUpload> inStreamUploads{};
};

}  // namespace dxmt9::direct_wire
