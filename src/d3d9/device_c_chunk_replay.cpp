#include "device_c_provider.hpp"
#include "device_c_direct_wire_ingress.hpp"
#include "dxmt9/dxmt9_device.hpp"
#include "util/log/log.hpp"
#include "util/config/config.hpp"

#include <cstdlib>

#ifdef __APPLE__
#include <pthread.h>
#endif

namespace {

void logCommitChunkEntry(D9CDevice* device, std::uint32_t recordCount,
                         std::uint32_t handleCount) {
  if (!dxmt9::util::shouldLog(dxmt9::util::LogLevel::Debug)) return;
  std::uint64_t nativeTid = 0;
#ifdef __APPLE__
  (void)pthread_threadid_np(nullptr, &nativeTid);
#endif
  dxmt9::util::logf(dxmt9::util::LogLevel::Debug, "dxmt9-device",
      "unix_commit_chunk_entry device=%p native_tid=0x%llx "
      "recordCount=%u handleCount=%u",
      static_cast<void*>(device), static_cast<unsigned long long>(nativeTid),
      recordCount, handleCount);
}

bool dxmt9ChunkWorkerValidateEnabled() noexcept {
  static const bool enabled = []() noexcept {
    const char* env = std::getenv("DXMT9_CHUNK_WORKER_VALIDATE");
    if (!env || !*env) return true;
    return dxmt9::util::getenvFlag("DXMT9_CHUNK_WORKER_VALIDATE");
  }();
  return enabled;
}

} // namespace

extern "C" int32_t dxmt9c_device_commit_chunk(
    D9CDevice* d, const D9CCommandChunk* chunk) {
  if (!d || !chunk) return dxmt9::core::D3DERR_INVALIDCALL;
  logCommitChunkEntry(d, chunk->recordCount, chunk->handleCount);
  const auto ingestHr = dxmt9::d3d9::ingestPendingSharedCommandSlots(d, true);
  if (ingestHr != dxmt9::core::D3D_OK) return ingestHr;
  const auto upper = d->dev().upperDevice();
  if (!upper || !upper->directEncodeQueue())
    return dxmt9::core::D3DERR_DEVICELOST;
  if (!d->directWireSlabPool) return dxmt9::core::D3DERR_INVALIDCALL;
  std::uint64_t presentOrdinal = 0;
  const auto hr = dxmt9::d3d9::commitDirectWireChunk(d, *chunk,
      *d->directWireSlabPool, *upper->directEncodeQueue(), true, &presentOrdinal);
  if (hr == dxmt9::core::D3D_OK && presentOrdinal != 0) {
    const auto& pp = d->dev().presentParameters();
    upper->waitPresentOrdinalBoundary(presentOrdinal, pp.backBufferCount,
        pp.presentationInterval != dxmt9::core::PresentInterval::Immediate);
  }
  return hr;
}

extern "C" int32_t dxmt9c_device_commit_chunk_segmented(
    D9CDevice* d, const D9CCommandChunkSegmentedTransportV1* transport) {
  if (!d || !transport ||
      d->commandChunkTransport != D9C_COMMAND_CHUNK_TRANSPORT_SEGMENTED_V1)
    return dxmt9::core::D3DERR_INVALIDCALL;
  logCommitChunkEntry(d, transport->header.recordCount, transport->header.handleCount);
  const auto ingestHr = dxmt9::d3d9::ingestPendingSharedCommandSlots(d, true);
  if (ingestHr != dxmt9::core::D3D_OK) return ingestHr;
  const auto upper = d->dev().upperDevice();
  if (!upper || !upper->directEncodeQueue())
    return dxmt9::core::D3DERR_DEVICELOST;
  if (!d->directWireSlabPool) return dxmt9::core::D3DERR_INVALIDCALL;
  std::uint64_t presentOrdinal = 0;
  const auto hr = dxmt9ChunkWorkerValidateEnabled()
      ? dxmt9::d3d9::commitDirectWireChunkSegmentedDeferredValidation(d, *transport,
            *d->directWireSlabPool, *upper->directEncodeQueue(), true, &presentOrdinal)
      : dxmt9::d3d9::commitDirectWireChunk(d, *transport,
            *d->directWireSlabPool, *upper->directEncodeQueue(), true, &presentOrdinal);
  if (hr == dxmt9::core::D3D_OK && presentOrdinal != 0) {
    const auto& pp = d->dev().presentParameters();
    upper->waitPresentOrdinalBoundary(presentOrdinal, pp.backBufferCount,
        pp.presentationInterval != dxmt9::core::PresentInterval::Immediate);
  }
  return hr;
}

extern "C" int32_t dxmt9c_device_commit_shared_command_slot(
    D9CDevice* d, uint32_t slotIndex, uint32_t wireBytes,
    const D9CCommandChunkProducerIdentity* producerIdentity) {
  if (!d || !producerIdentity) return dxmt9::core::D3DERR_INVALIDCALL;
  const auto upper = d->dev().upperDevice();
  if (!upper || !upper->directEncodeQueue())
    return dxmt9::core::D3DERR_DEVICELOST;
  std::uint64_t presentOrdinal = 0;
  const auto hr = dxmt9::d3d9::commitDirectWireSharedCommandSlot(
      d, slotIndex, wireBytes, *producerIdentity, *upper->directEncodeQueue(),
      true, dxmt9ChunkWorkerValidateEnabled(), &presentOrdinal);
  if (hr == dxmt9::core::D3D_OK && presentOrdinal != 0) {
    const auto& pp = d->dev().presentParameters();
    upper->waitPresentOrdinalBoundary(presentOrdinal, pp.backBufferCount,
        pp.presentationInterval != dxmt9::core::PresentInterval::Immediate);
  }
  return hr;
}
