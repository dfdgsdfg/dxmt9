#include "device_c_provider.hpp"
#include "device_c_direct_wire_ingress.hpp"
#include "dxmt9/dxmt9_device.hpp"

extern "C" int32_t dxmt9c_device_commit_chunk(
    D9CDevice* d, const D9CCommandChunk* chunk) {
  if (!d || !chunk) return dxmt9::core::D3DERR_INVALIDCALL;
  const auto upper = d->dev().upperDevice();
  if (!upper || !upper->directEncodeQueue())
    return dxmt9::core::D3DERR_DEVICELOST;
  if (!d->directWireSlabPool) return dxmt9::core::D3DERR_INVALIDCALL;
  return dxmt9::d3d9::commitDirectWireChunk(d, *chunk,
      *d->directWireSlabPool, *upper->directEncodeQueue(), true);
}

extern "C" int32_t dxmt9c_device_commit_chunk_segmented(
    D9CDevice* d, const D9CCommandChunkSegmentedTransportV1* transport) {
  if (!d || !transport ||
      d->commandChunkTransport != D9C_COMMAND_CHUNK_TRANSPORT_SEGMENTED_V1)
    return dxmt9::core::D3DERR_INVALIDCALL;
  const auto upper = d->dev().upperDevice();
  if (!upper || !upper->directEncodeQueue())
    return dxmt9::core::D3DERR_DEVICELOST;
  if (!d->directWireSlabPool) return dxmt9::core::D3DERR_INVALIDCALL;
  return dxmt9::d3d9::commitDirectWireChunk(d, *transport,
      *d->directWireSlabPool, *upper->directEncodeQueue(), true);
}
