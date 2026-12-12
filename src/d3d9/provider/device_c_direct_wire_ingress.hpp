#pragma once

#include "device_c_chunk_registry.hpp"
#include "device_c_chunk_validate.hpp"
#include "../dxmt9/metal/dxmt9_direct_encode_queue.hpp"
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
                                                   std::vector<core::ChunkBufferBindingSnapshot>&) =
      nullptr;
  void* context = nullptr;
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
DirectWireIngressStatus prepareDirectWireChunk(
    const D9CCommandChunkSegmentedTransportV1& transport, std::span<const std::byte> records,
    std::span<const std::byte> handles, std::span<const std::byte> payload,
    const WireObjectRegistry& registry, const DirectWireIngressHooks& hooks,
    direct_wire::DirectWireSlabPool& pool, direct_wire::ValidatedWireChunk& out) noexcept;
DirectWireIngressStatus submitDirectWireChunk(direct_wire::ValidatedWireChunk&& chunk,
                                              direct_wire::DirectEncodeQueue& queue,
                                              bool waitIfFull,
                                              std::uint64_t* outPresentOrdinal = nullptr,
                                              std::uint64_t* outFifoOrdinal = nullptr) noexcept;

// Explicit internal lane seam for T12. No environment selector or device-global
// mutable lane switch; ordinary exported commits continue using legacy replay.
std::int32_t commitDirectWireChunk(D9CDevice* device, const D9CCommandChunk& chunk,
                                   direct_wire::DirectWireSlabPool& pool,
                                   direct_wire::DirectEncodeQueue& queue, bool waitIfFull,
                                   std::uint64_t* outPresentOrdinal = nullptr) noexcept;
std::int32_t commitDirectWireChunk(D9CDevice* device,
                                   const D9CCommandChunkSegmentedTransportV1& transport,
                                   direct_wire::DirectWireSlabPool& pool,
                                   direct_wire::DirectEncodeQueue& queue, bool waitIfFull,
                                   std::uint64_t* outPresentOrdinal = nullptr) noexcept;

std::int32_t commitDirectWireChunkSegmentedDeferredValidation(
    D9CDevice* device, const D9CCommandChunkSegmentedTransportV1& transport,
    direct_wire::DirectWireSlabPool& pool, direct_wire::DirectEncodeQueue& queue, bool waitIfFull,
    std::uint64_t* outPresentOrdinal = nullptr) noexcept;

std::int32_t commitDirectWireSharedCommandSlot(
    D9CDevice* device, std::uint32_t slotIndex, std::uint32_t wireBytes,
    const D9CCommandChunkProducerIdentity& producerIdentity, direct_wire::DirectEncodeQueue& queue,
    bool waitIfFull, bool deferredSectionValidation,
    std::uint64_t* outPresentOrdinal = nullptr) noexcept;

std::int32_t ingestPendingSharedCommandSlots(D9CDevice* device, bool waitIfFull,
                                             std::uint64_t* outPresentOrdinal = nullptr,
                                             std::size_t* outIngestedCount = nullptr) noexcept;

bool ingestSharedCommandRingFromWorker(void* ctx) noexcept;

}  // namespace dxmt9::d3d9
