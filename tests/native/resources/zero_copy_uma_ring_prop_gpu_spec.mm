#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#include "dxmt9/device_c.h"
#include "provider/wire/device_c_common.hpp"
#include "provider/ingress/device_c_direct_queue.hpp"
#include "metal/runtime/dxmt9_device.hpp"
#include "metal/state/dxmt9_direct_wire_storage.hpp"
#include "metal/state/dxmt9_direct_encode_state.hpp"
#include "resources/pool/dxmt9_resource_pool.hpp"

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
    return dxmt9c_factory_create_device2(fac, 0u, &pp, 0x40u, nullptr, 1u, &_dev) == 0 ? _dev
                                                                                       : nullptr;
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
    return dxmt9c_factory_create_device2(fac, 0u, &pp, 0x40u, nullptr, 1u, &_dev) == 0 ? _dev
                                                                                       : nullptr;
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
    return dxmt9c_factory_create_device2(fac, 0u, &pp, 0x40u, nullptr, 1u, &_dev) == 0 ? _dev
                                                                                       : nullptr;
  }());
  require(dev != nullptr, "device creation succeeded");

  using dxmt9::resources::kDirectRingMaxSlabs;
  using dxmt9::resources::preferredDirectRingSlabs;

  // 1) <= 256 KiB D3DUSAGE_DYNAMIC WITHOUT D3DUSAGE_WRITEONLY (0x200) -> max direct slabs
  constexpr std::uint32_t kSmallSize = 64u * 1024u;
  constexpr std::uint32_t kExpectedSmallSlabs = preferredDirectRingSlabs(kSmallSize);
  require(kExpectedSmallSlabs == kDirectRingMaxSlabs,
          "64 KiB tier must match Lean kDirectRingMaxSlabs");
  D9CBuffer* smallBuf =
      dxmt9c_device_create_vertex_buffer_shared(dev, kSmallSize, 0x200u, 0u, 0u, nullptr, nullptr);
  require(smallBuf != nullptr, "64 KiB dynamic (non-WriteOnly) VB created");
  D9CBufferDirectRingDesc smallRing{};
  require(dxmt9c_buffer_try_enable_direct_ring(smallBuf, &smallRing) == 0,
          "enableDirectRing succeeded for non-WriteOnly 64 KiB dynamic VB");
  require(smallRing.slabCount == kExpectedSmallSlabs,
          "64 KiB dynamic VB must match preferredDirectRingSlabs");
  for (std::uint32_t i = 0u; i < smallRing.slabCount; ++i) {
    require(smallRing.slabAddrs[i] != 0u, "each direct ring slab address must be non-null");
    for (std::uint32_t j = 0u; j < i; ++j) {
      require(smallRing.slabAddrs[i] != smallRing.slabAddrs[j],
              "all direct ring slab addresses must be distinct");
    }
    auto* ptr =
        reinterpret_cast<std::uint32_t*>(static_cast<std::uintptr_t>(smallRing.slabAddrs[i]));
    ptr[0] = 0x10000000u + i;
  }
  for (std::uint32_t i = 0u; i < smallRing.slabCount; ++i) {
    const auto* ptr =
        reinterpret_cast<const std::uint32_t*>(static_cast<std::uintptr_t>(smallRing.slabAddrs[i]));
    require(ptr[0] == 0x10000000u + i, "all direct ring slabs preserve independent UMA backing");
  }

  // 2) <= 1 MiB dynamic VB -> preferredDirectRingSlabs(512 KiB)
  constexpr std::uint32_t kMedSize = 512u * 1024u;
  D9CBuffer* medBuf =
      dxmt9c_device_create_vertex_buffer_shared(dev, kMedSize, 0x208u, 0u, 0u, nullptr, nullptr);
  require(medBuf != nullptr, "512 KiB dynamic VB created");
  D9CBufferDirectRingDesc medRing{};
  require(dxmt9c_buffer_try_enable_direct_ring(medBuf, &medRing) == 0,
          "enableDirectRing succeeded for 512 KiB dynamic VB");
  require(medRing.slabCount == preferredDirectRingSlabs(kMedSize),
          "512 KiB dynamic VB must match preferredDirectRingSlabs");

  // 3) <= 2 MiB dynamic VB -> preferredDirectRingSlabs(2 MiB)
  constexpr std::uint32_t kLargeSize = 2u * 1024u * 1024u;
  D9CBuffer* largeBuf =
      dxmt9c_device_create_vertex_buffer_shared(dev, kLargeSize, 0x208u, 0u, 0u, nullptr, nullptr);
  require(largeBuf != nullptr, "2 MiB dynamic VB created");
  D9CBufferDirectRingDesc largeRing{};
  require(dxmt9c_buffer_try_enable_direct_ring(largeBuf, &largeRing) == 0,
          "enableDirectRing succeeded for 2 MiB dynamic VB");
  require(largeRing.slabCount == preferredDirectRingSlabs(kLargeSize),
          "2 MiB dynamic VB must match preferredDirectRingSlabs");

  // 4) <= 4 MiB dynamic VB -> preferredDirectRingSlabs(3 MiB)
  constexpr std::uint32_t kXLargeSize = 3u * 1024u * 1024u;
  D9CBuffer* xlargeBuf =
      dxmt9c_device_create_vertex_buffer_shared(dev, kXLargeSize, 0x208u, 0u, 0u, nullptr, nullptr);
  require(xlargeBuf != nullptr, "3 MiB dynamic VB created");
  D9CBufferDirectRingDesc xlargeRing{};
  require(dxmt9c_buffer_try_enable_direct_ring(xlargeBuf, &xlargeRing) == 0,
          "enableDirectRing succeeded for 3 MiB dynamic VB");
  require(xlargeRing.slabCount == preferredDirectRingSlabs(kXLargeSize),
          "3 MiB dynamic VB must match preferredDirectRingSlabs");

  dxmt9c_buffer_release(xlargeBuf);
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
    return dxmt9c_factory_create_device2(fac, 0u, &pp, 0x40u, nullptr, 1u, &_dev) == 0 ? _dev
                                                                                       : nullptr;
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

void testSystemMemReadOnlyWritePropagatesToGpuBacking() {
  constexpr std::uint32_t kSize = 32u;
  constexpr std::uint32_t kFmtL8 = 50u;
  constexpr std::uint32_t kPoolSystemMem = 2u;
  constexpr std::uint32_t kLockReadOnly = 0x10u;
  constexpr std::uint32_t kLockNoDirtyUpdate = 0x8000u;

  D9CFactory* fac = dxmt9c_factory_create();
  require(fac != nullptr, "SYSTEMMEM test: factory creation succeeded");
  D9CPresentParams pp{};
  pp.backBufferWidth = 64u;
  pp.backBufferHeight = 64u;
  pp.backBufferFormat = 21u;  // A8R8G8B8
  pp.backBufferCount = 1u;
  pp.swapEffect = 1u;  // DISCARD
  pp.windowed = 1u;
  D9CDevice* dev = ([&]() -> D9CDevice* {
    D9CDevice* _dev = nullptr;
    return dxmt9c_factory_create_device2(fac, 0u, &pp, 0x40u, nullptr, 1u, &_dev) == 0 ? _dev
                                                                                       : nullptr;
  }());
  require(dev != nullptr, "SYSTEMMEM test: device creation succeeded");
  const auto upper = dev->dev().upperDevice();
  require(upper != nullptr, "SYSTEMMEM test: upper device available");

  D9CTexture* src = dxmt9c_device_create_texture_shared(dev, kSize, kSize, 1u, 0u, kFmtL8,
                                                        kPoolSystemMem, nullptr, nullptr);
  require(src != nullptr, "SYSTEMMEM test: L8 texture created");

  auto fillRows = [](const D9CLockedRect& lr, std::uint8_t value) {
    auto* base = static_cast<std::uint8_t*>(lr.bits);
    for (std::uint32_t y = 0u; y < kSize; ++y) {
      std::memset(base + static_cast<std::size_t>(y) * static_cast<std::size_t>(lr.pitch), value,
                  kSize);
    }
  };

  auto checkTexAll = [&](D9CTexture* tex, std::uint8_t expected, const char* label) {
    tex->waitAllPendingUploads();
    std::vector<std::uint8_t> readback(kSize * kSize, 0u);
    require(upper->readbackManagedTextureLevel(tex->obj->handle(), 0u, kSize, kSize, 1u, kSize,
                                               kSize * kSize, readback),
            label);
    for (std::uint8_t px : readback) {
      require(px == expected, label);
    }
  };

  // 1. Baseline write with D3DLOCK_NO_DIRTY_UPDATE (0x8000).
  D9CLockedRect lr{};
  require(dxmt9c_texture_lock_rect(src, 0u, &lr, nullptr, kLockNoDirtyUpdate) == 0,
          "SYSTEMMEM baseline lock");
  require(lr.bits != nullptr && lr.pitch >= static_cast<std::int32_t>(kSize),
          "SYSTEMMEM baseline locked rect valid");
  fillRows(lr, 0x22u);
  require(dxmt9c_texture_unlock_rect(src, 0u) == 0, "SYSTEMMEM baseline unlock");
  checkTexAll(src, 0x22u, "SYSTEMMEM baseline GPU backing == 0x22");

  // 2. Direct (no-shadow) D3DLOCK_READONLY write.
  lr = {};
  require(dxmt9c_texture_lock_rect(src, 0u, &lr, nullptr, kLockReadOnly) == 0,
          "SYSTEMMEM direct READONLY lock");
  require(lr.bits != nullptr && lr.pitch >= static_cast<std::int32_t>(kSize),
          "SYSTEMMEM direct READONLY locked rect valid");
  fillRows(lr, 0x77u);
  require(dxmt9c_texture_unlock_rect(src, 0u) == 0, "SYSTEMMEM direct READONLY unlock");
  checkTexAll(src, 0x77u, "SYSTEMMEM direct READONLY write GPU backing == 0x77");

  // 3. WoW64 shadow path (injected directly so native host tests do not need
  // sub-4GB mmap): size < Low4GBBlockPool::kMinBucketBytes (64 KiB) with
  // viaHeap=true so releaseLow4GB safely no-ops and shadowBuf owns the memory.
  std::vector<std::uint8_t> shadowBuf;
  auto attachShadow = [](D9CTexture* tex, const D9CLockedRect& lock,
                         std::vector<std::uint8_t>& buf) {
    const std::size_t bytes = static_cast<std::size_t>(lock.pitch) * kSize;
    buf.resize(bytes);
    std::memcpy(buf.data(), lock.bits, bytes);
    auto& sh = tex->acquireWow64Lock(0u);
    sh.shadow = dxmt9::d3d9::devicec::Low4GBAllocation{buf.data(), buf.size(), false, true, false};
    sh.nativePtr = lock.bits;
    sh.nativePitch = static_cast<std::uint32_t>(lock.pitch);
    sh.nativeSlicePitch = buf.size();
    sh.shadowSlicePitch = buf.size();
    sh.rowBytes = kSize;
    sh.rows = kSize;
    sh.slices = 1u;
    sh.active = true;
    sh.readOnly = true;
    sh.deferredNativeBacking = false;
  };
  auto fillShadowRows = [](std::vector<std::uint8_t>& buf, std::int32_t pitch, std::uint8_t value) {
    for (std::uint32_t y = 0u; y < kSize; ++y) {
      std::memset(buf.data() + static_cast<std::size_t>(y) * static_cast<std::size_t>(pitch), value,
                  kSize);
    }
  };

  // 3a. Unchanged shadow under D3DLOCK_READONLY keeps 0x77.
  lr = {};
  require(dxmt9c_texture_lock_rect(src, 0u, &lr, nullptr, kLockReadOnly) == 0,
          "SYSTEMMEM shadow unchanged READONLY lock");
  require(lr.bits != nullptr && static_cast<const std::uint8_t*>(lr.bits)[0] == 0x77u,
          "SYSTEMMEM shadow unchanged READONLY sees 0x77");
  attachShadow(src, lr, shadowBuf);
  require(dxmt9c_texture_unlock_rect(src, 0u) == 0, "SYSTEMMEM shadow unchanged READONLY unlock");
  require(src->findWow64Lock(0u) == nullptr, "SYSTEMMEM shadow unchanged lock released");
  checkTexAll(src, 0x77u, "SYSTEMMEM shadow unchanged READONLY keeps 0x77");

  // 3b. Modified shadow via dxmt9c_texture_unlock_rect under D3DLOCK_READONLY propagates 0xAA.
  lr = {};
  require(dxmt9c_texture_lock_rect(src, 0u, &lr, nullptr, kLockReadOnly) == 0,
          "SYSTEMMEM shadow modified READONLY lock");
  require(lr.bits != nullptr, "SYSTEMMEM shadow modified READONLY bits valid");
  attachShadow(src, lr, shadowBuf);
  fillShadowRows(shadowBuf, lr.pitch, 0xAAu);
  require(dxmt9c_texture_unlock_rect(src, 0u) == 0, "SYSTEMMEM shadow modified READONLY unlock");
  checkTexAll(src, 0xAAu, "SYSTEMMEM shadow modified READONLY texture unlock == 0xAA");

  // 4. Modified shadow via dxmt9c_surface_unlock_rect under D3DLOCK_READONLY propagates 0xCC.
  D9CSurface* surf = dxmt9c_texture_get_surface_level(src, 0u, nullptr);
  require(surf != nullptr, "SYSTEMMEM shadow get_surface_level");
  lr = {};
  require(dxmt9c_surface_lock_rect(surf, &lr, nullptr, kLockReadOnly) == 0,
          "SYSTEMMEM shadow surface READONLY lock");
  require(lr.bits != nullptr, "SYSTEMMEM shadow surface READONLY bits valid");
  attachShadow(src, lr, shadowBuf);
  fillShadowRows(shadowBuf, lr.pitch, 0xCCu);
  require(dxmt9c_surface_unlock_rect(surf) == 0, "SYSTEMMEM shadow surface READONLY unlock");
  checkTexAll(src, 0xCCu, "SYSTEMMEM shadow modified READONLY surface unlock == 0xCC");

  dxmt9c_surface_release(surf);
  dxmt9c_texture_release(src);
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
    testSystemMemReadOnlyWritePropagatesToGpuBacking();
  }
  std::printf("zero_copy_uma_ring_prop_spec: ALL PASS\n");
  return 0;
}
