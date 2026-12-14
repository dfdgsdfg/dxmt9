#pragma once

#include "device_c_chunk_registry.hpp"
#include "device_c_chunk_validate.hpp"
#include "metal/dxmt9_direct_encode_queue.hpp"
#include "dxmt9/core_snapshots.hpp"

struct D9CDevice;

namespace dxmt9::d3d9 {

// Call-local Unix adapter. Retain runs under the registry lock; projection and
// backing capture run only after the entire immutable wire stream validates.
struct DirectWireIngressHooks {
  WireObjectRegistry::RetainFn retain = nullptr;
  void (*release)(std::uint32_t, void*) noexcept = nullptr;
  core::Handle (*project)(std::uint32_t, void*) noexcept = nullptr;
  core::ChunkBufferBindingCaptureResult (*capture)(void*, std::span<const core::ChunkHandleEntry>,
                                                   std::vector<core::ChunkBufferBindingSnapshot>&,
                                                   std::uint64_t replayToken) = nullptr;
  void* context = nullptr;
  resources::ReplayTokenGuard (*beginReplayToken)(void*) noexcept = nullptr;
};

enum class DirectWireIngressStatus {
  Accepted,
  InvalidWire,
  UnresolvedHandle,
  MissingSnapshot,
  NoStorage,
  QueueRejected,
  AllocationFailed,
};

DirectWireIngressStatus prepareDirectWireChunk(std::span<const std::byte> blob,
                                               const CommandChunkEnvelope& envelope,
                                               const WireObjectRegistry& registry,
                                               const DirectWireIngressHooks& hooks,
                                               direct_wire::DirectWireSlabPool& pool,
                                               direct_wire::ValidatedWireChunk& out) noexcept;
DirectWireIngressStatus submitDirectWireChunk(direct_wire::ValidatedWireChunk&& chunk,
                                              direct_wire::DirectEncodeQueue& queue,
                                              bool waitIfFull,
                                              std::uint64_t* outPresentOrdinal = nullptr,
                                              std::uint64_t* outFifoOrdinal = nullptr) noexcept;

std::int32_t commitDirectWireChunk(D9CDevice* device, const D9CCommandChunk& chunk,
                                   direct_wire::DirectWireSlabPool& pool,
                                   direct_wire::DirectEncodeQueue& queue, bool waitIfFull,
                                   std::uint64_t* outPresentOrdinal = nullptr) noexcept;

std::int32_t commitDirectWireSharedCommandSlot(
    D9CDevice* device, std::uint32_t slotIndex, std::uint32_t wireBytes,
    const D9CCommandChunkProducerIdentity& producerIdentity, direct_wire::DirectEncodeQueue& queue,
    bool waitIfFull, bool deferredSectionValidation,
    std::uint64_t* outPresentOrdinal = nullptr) noexcept;

// Encode-worker-only consumer for SharedCommandRing. Never call from PE
// threads; PE barriers must call `waitForSharedCommandRingIngested()`.
std::int32_t ingestPendingSharedCommandSlots(D9CDevice* device, bool waitIfFull,
                                             std::uint64_t* outPresentOrdinal = nullptr,
                                             std::size_t* outIngestedCount = nullptr) noexcept;

// Blocks until the encode worker has ingested all SharedCommandRing slots up
// to the current `producerSeq` (or fail-stop/shutdown). Zero-lock fast path
// when `consumerSeq >= producerSeq`.
std::int32_t waitForSharedCommandRingIngested(D9CDevice* device,
                                              std::uint64_t* outPresentOrdinal = nullptr) noexcept;

bool ingestSharedCommandRingFromWorker(void* ctx) noexcept;

}  // namespace dxmt9::d3d9
