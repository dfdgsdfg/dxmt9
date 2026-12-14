#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#include "dxmt9/device_c.h"
#include "provider/device_c_common.hpp"
#include "provider/device_c_direct_queue.hpp"
#include "metal/dxmt9_device.hpp"
#include "metal/dxmt9_direct_wire_storage.hpp"
#include "metal/dxmt9_direct_encode_state.hpp"
#include "resources/dxmt9_resource_pool.hpp"

#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace {

void require(bool cond, const char* msg) {
  if (!cond) {
    std::fprintf(stderr, "zero_copy_uma_ring_prop_spec FAILED: %s\n", msg);
    std::abort();
  }
}

void testSharedUploadRingGpuVisibleAndWaterlineRetire() {
  D9CFactory* fac = dxmt9c_factory_create();
  require(fac != nullptr, "factory creation succeeded");
  D9CPresentParams pp{};
  pp.backBufferWidth = 64u;
  pp.backBufferHeight = 64u;
  pp.backBufferFormat = 21u;  // A8R8G8B8
  pp.backBufferCount = 1u;
  pp.swapEffect = 1u;  // DISCARD
  pp.windowed = 1u;
  D9CDevice* dev = ([&]() -> D9CDevice* {
    D9CDevice* _dev = nullptr;
    return dxmt9c_factory_create_device2(fac, 0u, &pp, 0x40u, nullptr, &_dev) == 0 ? _dev : nullptr;
  }());
  require(dev != nullptr, "device creation succeeded");
  require(dev->sharedUploadRing != nullptr, "sharedUploadRing allocated");
  require(
      dev->sharedUploadRing->metalBufferHandle != 0u,
      "sharedUploadRing must be backed by a GPU-visible Metal buffer (mach_vm_remap UMA alias)");
  require(dev->sharedUploadRing->metalGpuAddress != 0u,
          "sharedUploadRing must expose non-zero cached gpuAddress");
  require(dev->sharedUploadRing->dataBaseOffset == sizeof(D9CSharedUploadRingHeader),
          "dataBaseOffset matches header size");

  // Verify CPU write into sharedUploadRing->data is immediately visible through
  // the Metal buffer's contents pointer (zero-copy UMA alias).
  id<MTLBuffer> mtlBuf = (__bridge id<MTLBuffer>)(void*)static_cast<std::uintptr_t>(
      dev->sharedUploadRing->metalBufferHandle);
  require(mtlBuf != nil, "Metal buffer handle valid");
  const auto* mtlBytes = static_cast<const std::uint8_t*>([mtlBuf contents]);
  require(mtlBytes != nullptr, "Metal buffer contents pointer non-null");
  const std::uint32_t sentinel = 0xDEADC0DEu;
  std::memcpy(dev->sharedUploadRing->data + 256u, &sentinel, sizeof(sentinel));
  std::uint32_t readBack = 0u;
  std::memcpy(&readBack, mtlBytes + dev->sharedUploadRing->dataBaseOffset + 256u, sizeof(readBack));
  require(readBack == sentinel,
          "CPU write into sharedUploadRing->data must alias GPU MTLBuffer zero-copy");

  // Verify DirectWireCompletionRecord defers consumerCursor advance until GPU
  // completion waterline passes chunkSeqId.
  auto* hdr = dev->sharedUploadRing->header;
  __atomic_store_n(&hdr->consumerCursor, 0u, __ATOMIC_RELEASE);
  dxmt9::direct_wire::ValidatedWireChunk chunk;
  dxmt9::direct_wire::DirectWireSlabPool slabPool(2u);
  require(slabPool.tryAcquire(64u, chunk.slab) == dxmt9::direct_wire::SlabAcquireStatus::Acquired,
          "slab acquired");
  chunk.chunkSeqId = 7u;
  dxmt9::direct_wire::DirectInStreamUpload up{};
  up.recordIndex = 0u;
  up.ringOwner = dev->sharedUploadRing;
  up.ringHeader = hdr;
  up.consumerTracker = &dev->sharedUploadRing->consumerTracker;
  up.ringData = dev->sharedUploadRing->data;
  up.ringCapacity = dev->sharedUploadRing->capacity;
  up.advanceConsumerCursor = 4096u;
  up.deferConsumerAdvanceToGpu = true;
  chunk.inStreamUploads.push_back(std::move(up));

  dxmt9::direct_wire::DirectWireCompletionRecord rec;
  require(chunk.splitForCompletion(rec), "splitForCompletion succeeded");
  require(__atomic_load_n(&hdr->consumerCursor, __ATOMIC_ACQUIRE) == 0u,
          "consumerCursor must NOT advance before GPU completion");
  require(!rec.retire(6u), "retire must refuse before waterline reaches chunkSeqId");
  require(__atomic_load_n(&hdr->consumerCursor, __ATOMIC_ACQUIRE) == 0u,
          "consumerCursor stays 0 when retire rejected");
  require(rec.retire(7u), "retire succeeds once completedSeqId >= chunkSeqId");
  require(__atomic_load_n(&hdr->consumerCursor, __ATOMIC_ACQUIRE) == 4096u,
          "consumerCursor advances atomically on GPU retirement");

  dxmt9c_device_release(dev);
  dxmt9c_factory_release(fac);
}

void testSinglePassConstantApplyMatchesExactDirtyMask() {
  dxmt9::direct_wire::DirectEncodeState state;
  state.bindToCurrentThread();
  state.reset();
  state.dirtyConstFloatMask = {};

  struct Payload {
    D9CCommandChunkWireConstantRange range;
    std::array<float, 16> regs;  // 4 float4 registers
  };
  Payload p{};
  p.range.startRegister = 4u;
  p.range.registerCount = 4u;
  p.regs = {0, 0, 0, 0, 1, 2, 3, 4, 0, 0, 0, 0, 5, 6, 7, 8};

  require(state.applyConstantRecord(D9C_COMMAND_RECORD_SET_VS_CONST_F,
                                    std::as_bytes(std::span<const Payload>(&p, 1u))),
          "applyConstantRecord succeeded");
  // Only registers 5 and 7 changed from initial 0; 4 and 6 stayed 0!
  const std::uint64_t expectedMask = (1ull << 5u) | (1ull << 7u);
  require(state.dirtyConstFloatMask[0][0] == expectedMask,
          "single-pass constant apply must mark exact changed register bits only");
  require(state.vsConstF[5][0] == 1.0f && state.vsConstF[7][3] == 8.0f,
          "changed registers copied accurately");

  // Re-applying identical values must be a no-op (no dirty bit / no version bump).
  state.dirtyConstFloatMask = {};
  const auto prevVer = state.vsConstVersion;
  require(state.applyConstantRecord(D9C_COMMAND_RECORD_SET_VS_CONST_F,
                                    std::as_bytes(std::span<const Payload>(&p, 1u))),
          "identical constant replay succeeded");
  require(state.vsConstVersion == prevVer && state.dirtyConstFloatMask[0][0] == 0ull,
          "identical constant replay must not bump version or dirty mask");
}

void testSegmentedDeferredChunkPreparesInStreamUpload() {
  D9CFactory* fac = dxmt9c_factory_create();
  require(fac != nullptr, "factory creation succeeded");
  D9CPresentParams pp{};
  pp.backBufferWidth = 64u;
  pp.backBufferHeight = 64u;
  pp.backBufferFormat = 21u;  // A8R8G8B8
  pp.backBufferCount = 1u;
  pp.swapEffect = 1u;  // DISCARD
  pp.windowed = 1u;
  D9CDevice* dev = ([&]() -> D9CDevice* {
    D9CDevice* _dev = nullptr;
    return dxmt9c_factory_create_device2(fac, 0u, &pp, 0x40u, nullptr, &_dev) == 0 ? _dev : nullptr;
  }());
  require(dev != nullptr, "device creation succeeded");
  require(dev->sharedUploadRing != nullptr, "sharedUploadRing allocated");

  // D3DPOOL_DEFAULT (0), D3DUSAGE_DYNAMIC | D3DUSAGE_WRITEONLY (0x208)
  D9CBuffer* buf =
      dxmt9c_device_create_vertex_buffer_shared(dev, 64u, 0x208u, 0u, 0u, nullptr, nullptr);
  require(buf != nullptr, "vertex buffer created");
  require(buf->wireIdentity.objectId != 0u && buf->wireIdentity.generation != 0u,
          "buffer wireIdentity populated");

  std::array<std::uint32_t, 16> sentinel{};
  sentinel.fill(0x5A3C1E7Fu);
  std::memcpy(dev->sharedUploadRing->data, sentinel.data(), sizeof(sentinel));
  dev->sharedUploadRing->consumerTracker.reset();
  __atomic_store_n(&dev->sharedUploadRing->header->consumerCursor, 0u, __ATOMIC_RELEASE);

  struct UploadPayload {
    D9CCommandRecordCommitSharedUploadRanges hdr{};
    D9CBufferRangeUpload range{};
  };
  alignas(8) UploadPayload payload{};
  payload.hdr.rangeCount = 1u;
  payload.hdr.reserved0 = 0u;
  payload.hdr.newProducerCursor = 64u;
  payload.range.objectId = buf->wireIdentity.objectId;
  payload.range.generation = buf->wireIdentity.generation;
  payload.range.dstOffset = 0u;
  payload.range.srcOffset = 0u;
  payload.range.size = 64u;
  payload.range.flags = D9C_BUFFER_RANGE_UPLOAD_FLAG_DISCARD;
  payload.range.reserved = 0u;

  constexpr std::uint32_t kRecordOffset = D9C_COMMAND_CHUNK_WIRE_HEADER_SIZE;
  constexpr std::uint32_t kHandleOffset = kRecordOffset + D9C_COMMAND_CHUNK_WIRE_RECORD_HEADER_SIZE;
  constexpr std::uint32_t kPayloadOffset = kHandleOffset;

  alignas(8) D9CCommandChunkWireRecordHeader record{};
  record.type = D9C_COMMAND_RECORD_COMMIT_SHARED_UPLOAD_RANGES;
  record.flags = D9C_COMMAND_CHUNK_RECORD_FLAG_NONE;
  record.payloadOffset = 0u;
  record.payloadSize = sizeof(payload);
  record.firstHandle = 0u;
  record.handleCount = 0u;

  D9CCommandChunkWireHeader header{};
  header.version = D9C_COMMAND_CHUNK_WIRE_VERSION;
  header.headerSize = D9C_COMMAND_CHUNK_WIRE_HEADER_SIZE;
  header.recordHeaderSize = D9C_COMMAND_CHUNK_WIRE_RECORD_HEADER_SIZE;
  header.handleEntrySize = D9C_COMMAND_CHUNK_WIRE_HANDLE_ENTRY_SIZE;
  header.recordTableOffset = kRecordOffset;
  header.recordCount = 1u;
  header.handleTableOffset = kHandleOffset;
  header.handleCount = 0u;
  header.payloadArenaOffset = kPayloadOffset;
  header.payloadArenaSize = sizeof(payload);

  std::vector<std::byte> wire(kPayloadOffset + sizeof(payload));
  std::memcpy(wire.data(), &header, sizeof(header));
  std::memcpy(wire.data() + kRecordOffset, &record, sizeof(record));
  std::memcpy(wire.data() + kPayloadOffset, &payload, sizeof(payload));

  const auto toHandle = [](const void* p) noexcept -> D9CWireHandle {
    const auto addr = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(p));
    return D9CWireHandle{static_cast<std::uint32_t>(addr & 0xffffffffull),
                         static_cast<std::uint32_t>(addr >> 32u)};
  };
  D9CCommandChunk chunk{};
  chunk.version = D9C_COMMAND_CHUNK_VERSION;
  chunk.recordCount = 1u;
  chunk.handleCount = 0u;
  chunk.recordBytes = static_cast<std::uint32_t>(wire.size());
  chunk.records = toHandle(wire.data());

  require(dxmt9c_device_commit_chunk(dev, &chunk) == 0,
          "contiguous commit with UploadCommit record succeeded");
  require(dxmt9::d3d9::drainDirectQueue(dev), "encode worker drained without fail-stop");

  const auto upper = dev->dev().upperDevice();
  require(
      upper && upper->directEncodeQueue() && !upper->directEncodeQueue()->isStoppedOrFailStopped(),
      "encode worker must not fail-stop on deferred segmented UploadCommit record");
  require(__atomic_load_n(&dev->sharedUploadRing->header->consumerCursor, __ATOMIC_ACQUIRE) == 64u,
          "shared upload ring consumerCursor advanced after deferred segmented upload commit");

  const auto* bufRecord = upper->pool()->findBuffer(buf->obj->handle().value);
  require(bufRecord != nullptr && bufRecord->contents != nullptr,
          "Metal buffer backing record must have non-null contents");
  require(std::memcmp(bufRecord->contents, sentinel.data(), sizeof(sentinel)) == 0,
          "uploaded sentinel bytes match in rotated Metal buffer after deferred segmented "
          "UploadCommit");

  dxmt9c_buffer_release(buf);
  dxmt9c_device_release(dev);
  dxmt9c_factory_release(fac);
}

void testSizeScaledDirectDynamicRing16SlabsAndNonWriteOnly() {
  D9CFactory* fac = dxmt9c_factory_create();
  require(fac != nullptr, "factory creation succeeded");
  D9CPresentParams pp{};
  pp.backBufferWidth = 64u;
  pp.backBufferHeight = 64u;
  pp.backBufferFormat = 21u;  // A8R8G8B8
  pp.backBufferCount = 1u;
  pp.swapEffect = 1u;  // DISCARD
  pp.windowed = 1u;
  D9CDevice* dev = ([&]() -> D9CDevice* {
    D9CDevice* _dev = nullptr;
    return dxmt9c_factory_create_device2(fac, 0u, &pp, 0x40u, nullptr, &_dev) == 0 ? _dev : nullptr;
  }());
  require(dev != nullptr, "device creation succeeded");

  // 1) <= 256 KiB D3DUSAGE_DYNAMIC WITHOUT D3DUSAGE_WRITEONLY (0x200) -> 16 slabs!
  D9CBuffer* smallBuf =
      dxmt9c_device_create_vertex_buffer_shared(dev, 64u * 1024u, 0x200u, 0u, 0u, nullptr, nullptr);
  require(smallBuf != nullptr, "64 KiB dynamic (non-WriteOnly) VB created");
  D9CBufferDirectRingDesc smallRing{};
  require(dxmt9c_buffer_try_enable_direct_ring(smallBuf, &smallRing) == 0,
          "enableDirectRing succeeded for non-WriteOnly 64 KiB dynamic VB");
  require(smallRing.slabCount == 16u, "64 KiB dynamic VB must allocate 16 direct slabs");
  for (std::uint32_t i = 0u; i < smallRing.slabCount; ++i) {
    require(smallRing.slabAddrs[i] != 0u, "each direct ring slab address must be non-null");
    for (std::uint32_t j = 0u; j < i; ++j) {
      require(smallRing.slabAddrs[i] != smallRing.slabAddrs[j],
              "all 16 direct ring slab addresses must be distinct");
    }
    auto* ptr =
        reinterpret_cast<std::uint32_t*>(static_cast<std::uintptr_t>(smallRing.slabAddrs[i]));
    ptr[0] = 0x10000000u + i;
  }
  for (std::uint32_t i = 0u; i < smallRing.slabCount; ++i) {
    const auto* ptr =
        reinterpret_cast<const std::uint32_t*>(static_cast<std::uintptr_t>(smallRing.slabAddrs[i]));
    require(ptr[0] == 0x10000000u + i, "all 16 direct ring slabs preserve independent UMA backing");
  }

  // 2) <= 1 MiB dynamic VB -> 8 slabs!
  D9CBuffer* medBuf = dxmt9c_device_create_vertex_buffer_shared(dev, 512u * 1024u, 0x208u, 0u, 0u,
                                                                nullptr, nullptr);
  require(medBuf != nullptr, "512 KiB dynamic VB created");
  D9CBufferDirectRingDesc medRing{};
  require(dxmt9c_buffer_try_enable_direct_ring(medBuf, &medRing) == 0,
          "enableDirectRing succeeded for 512 KiB dynamic VB");
  require(medRing.slabCount == 8u, "512 KiB dynamic VB must allocate 8 direct slabs");

  // 3) <= 4 MiB dynamic VB -> 4 slabs!
  D9CBuffer* largeBuf = dxmt9c_device_create_vertex_buffer_shared(dev, 2u * 1024u * 1024u, 0x208u,
                                                                  0u, 0u, nullptr, nullptr);
  require(largeBuf != nullptr, "2 MiB dynamic VB created");
  D9CBufferDirectRingDesc largeRing{};
  require(dxmt9c_buffer_try_enable_direct_ring(largeBuf, &largeRing) == 0,
          "enableDirectRing succeeded for 2 MiB dynamic VB");
  require(largeRing.slabCount == 4u, "2 MiB dynamic VB must allocate 4 direct slabs");

  dxmt9c_buffer_release(largeBuf);
  dxmt9c_buffer_release(medBuf);
  dxmt9c_buffer_release(smallBuf);
  dxmt9c_device_release(dev);
  dxmt9c_factory_release(fac);
}

void testUnadmittedTextureLockSkipsIngressDrain() {
  D9CFactory* fac = dxmt9c_factory_create();
  require(fac != nullptr, "factory creation succeeded");
  D9CPresentParams pp{};
  pp.backBufferWidth = 64u;
  pp.backBufferHeight = 64u;
  pp.backBufferFormat = 21u;  // A8R8G8B8
  pp.backBufferCount = 1u;
  pp.swapEffect = 1u;  // DISCARD
  pp.windowed = 1u;
  D9CDevice* dev = ([&]() -> D9CDevice* {
    D9CDevice* _dev = nullptr;
    return dxmt9c_factory_create_device2(fac, 0u, &pp, 0x40u, nullptr, &_dev) == 0 ? _dev : nullptr;
  }());
  require(dev != nullptr, "device creation succeeded");

  // Create a plain MANAGED texture (not RT/DS, never admitted to DirectWire).
  D9CTexture* tex =
      dxmt9c_device_create_texture_shared(dev, 32u, 32u, 1u, 0u, 21u, 1u, nullptr, nullptr);
  require(tex != nullptr, "MANAGED texture created");
  require(!tex->everAdmittedToDirectWire.load(std::memory_order_acquire),
          "fresh MANAGED texture must start unadmitted to DirectWire");

  D9CLockedRect locked{};
  require(dxmt9c_texture_lock_rect(tex, 0u, &locked, nullptr, 0u) == 0,
          "unadmitted MANAGED texture lock succeeded");
  require(locked.bits != nullptr && locked.pitch >= static_cast<std::int32_t>(32u * 4u),
          "locked rect valid");
  std::memset(locked.bits, 0x5Au, static_cast<std::size_t>(locked.pitch) * 32u);
  require(dxmt9c_texture_unlock_rect(tex, 0u) == 0, "unadmitted MANAGED texture unlock succeeded");

  // Also test read-only lock/unlock fast path after marking admitted.
  tex->everAdmittedToDirectWire.store(true, std::memory_order_release);
  D9CLockedRect roLocked{};
  require(dxmt9c_texture_lock_rect(tex, 0u, &roLocked, nullptr, 0x10u /*D3DLOCK_READONLY*/) == 0,
          "admitted MANAGED texture READONLY lock succeeded");
  require(roLocked.bits != nullptr, "read-only locked bits valid");
  require(static_cast<const std::uint8_t*>(roLocked.bits)[0] == 0x5Au,
          "read-only lock observes previously written texels");
  require(dxmt9c_texture_unlock_rect(tex, 0u) == 0,
          "admitted MANAGED texture READONLY unlock succeeded");

  dxmt9c_texture_release(tex);
  dxmt9c_device_release(dev);
  dxmt9c_factory_release(fac);
}

}  // namespace

int main() {
  @autoreleasepool {
    testSharedUploadRingGpuVisibleAndWaterlineRetire();
    testSinglePassConstantApplyMatchesExactDirtyMask();
    testSegmentedDeferredChunkPreparesInStreamUpload();
    testSizeScaledDirectDynamicRing16SlabsAndNonWriteOnly();
    testUnadmittedTextureLockSkipsIngressDrain();
  }
  std::printf("zero_copy_uma_ring_prop_spec: ALL PASS\n");
  return 0;
}
