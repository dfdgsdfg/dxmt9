#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#include "dxmt9/device_c.h"
#include "device_c_common.hpp"
#include "dxmt9_direct_wire_storage.hpp"
#include "dxmt9_direct_encode_state.hpp"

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
  D9CDevice* dev = dxmt9c_factory_create_device(fac, 0u, &pp, 0x40u, nullptr);
  require(dev != nullptr, "device creation succeeded");
  require(dev->sharedUploadRing != nullptr, "sharedUploadRing allocated");
  require(dev->sharedUploadRing->metalBufferHandle != 0u,
          "sharedUploadRing must be wrapped as GPU-visible Metal buffer via newBufferWithBytesNoCopy");
  require(dev->sharedUploadRing->metalGpuAddress != 0u,
          "sharedUploadRing must expose non-zero cached gpuAddress");
  require(dev->sharedUploadRing->dataBaseOffset == sizeof(D9CSharedUploadRingHeader),
          "dataBaseOffset matches header size");

  // Verify CPU write into sharedUploadRing->data is immediately visible through
  // the Metal buffer's contents pointer (zero-copy UMA alias).
  id<MTLBuffer> mtlBuf =
      (__bridge id<MTLBuffer>)(void*)static_cast<std::uintptr_t>(dev->sharedUploadRing->metalBufferHandle);
  require(mtlBuf != nil, "Metal buffer handle valid");
  const auto* mtlBytes = static_cast<const std::uint8_t*>([mtlBuf contents]);
  require(mtlBytes != nullptr, "Metal buffer contents pointer non-null");
  const std::uint32_t sentinel = 0xDEADC0DEu;
  std::memcpy(dev->sharedUploadRing->data + 256u, &sentinel, sizeof(sentinel));
  std::uint32_t readBack = 0u;
  std::memcpy(&readBack,
              mtlBytes + dev->sharedUploadRing->dataBaseOffset + 256u,
              sizeof(readBack));
  require(readBack == sentinel,
          "CPU write into sharedUploadRing->data must alias GPU MTLBuffer zero-copy");

  // Verify DirectWireCompletionRecord defers consumerOffset advance until GPU
  // completion waterline passes chunkSeqId.
  auto* hdr = dev->sharedUploadRing->header;
  __atomic_store_n(&hdr->consumerOffset, 0u, __ATOMIC_RELEASE);
  dxmt9::direct_wire::ValidatedWireChunk chunk;
  dxmt9::direct_wire::DirectWireSlabPool slabPool(2u);
  require(slabPool.tryAcquire(64u, chunk.slab) ==
              dxmt9::direct_wire::SlabAcquireStatus::Acquired,
          "slab acquired");
  chunk.chunkSeqId = 7u;
  dxmt9::direct_wire::DirectInStreamUpload up{};
  up.recordIndex = 0u;
  up.ringOwner = dev->sharedUploadRing;
  up.ringHeader = hdr;
  up.ringData = dev->sharedUploadRing->data;
  up.ringCapacity = dev->sharedUploadRing->capacity;
  up.advanceConsumerOffset = 4096u;
  up.deferConsumerAdvanceToGpu = true;
  chunk.inStreamUploads.push_back(std::move(up));

  dxmt9::direct_wire::DirectWireCompletionRecord rec;
  require(chunk.splitForCompletion(rec), "splitForCompletion succeeded");
  require(__atomic_load_n(&hdr->consumerOffset, __ATOMIC_ACQUIRE) == 0u,
          "consumerOffset must NOT advance before GPU completion");
  require(!rec.retire(6u), "retire must refuse before waterline reaches chunkSeqId");
  require(__atomic_load_n(&hdr->consumerOffset, __ATOMIC_ACQUIRE) == 0u,
          "consumerOffset stays 0 when retire rejected");
  require(rec.retire(7u), "retire succeeds once completedSeqId >= chunkSeqId");
  require(__atomic_load_n(&hdr->consumerOffset, __ATOMIC_ACQUIRE) == 4096u,
          "consumerOffset advances atomically on GPU retirement");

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
  p.regs = {0, 0, 0, 0,  1, 2, 3, 4,  0, 0, 0, 0,  5, 6, 7, 8};

  require(state.applyConstantRecord(
              D9C_COMMAND_RECORD_SET_VS_CONST_F,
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
  require(state.applyConstantRecord(
              D9C_COMMAND_RECORD_SET_VS_CONST_F,
              std::as_bytes(std::span<const Payload>(&p, 1u))),
          "identical constant replay succeeded");
  require(state.vsConstVersion == prevVer && state.dirtyConstFloatMask[0][0] == 0ull,
          "identical constant replay must not bump version or dirty mask");
}

}  // namespace

int main() {
  @autoreleasepool {
    testSharedUploadRingGpuVisibleAndWaterlineRetire();
    testSinglePassConstantApplyMatchesExactDirtyMask();
  }
  std::printf("zero_copy_uma_ring_prop_spec: ALL PASS\n");
  return 0;
}
