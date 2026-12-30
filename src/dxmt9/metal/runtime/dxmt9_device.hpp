#pragma once

// Upper-runtime dxmt9::Device — mirrors dxmt's dxmt::Device.
//
// The COM factory, D3D9 device, and swap chains are **consumers** of this
// object: Factory(std::unique_ptr<Device>) takes ownership; child D3D9 objects
// hold a shared_ptr to it. The Device owns the retained Metal device, the
// command queue, and the Metal 4 backend implementation.

#include "metal_base/dxmt9_objc_handle.hpp"
#include "dxmt9/core.hpp"
#include "metal/abi/dxmt9_attachment_contents.hpp"
#include "metal/hal/dxmt9_command_queue.hpp"
#include "metal/abi/dxmt9_direct_wire_draw_adapter.hpp"
#include "metal/abi/dxmt9_direct_wire_query_adapter.hpp"

#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace dxmt9 {

namespace resources {
class Pool;
}
namespace pipeline {
class Cache;
}
namespace direct_wire {
struct DirectBufferUploadCopy;
struct DirectUpdateTextureDirtySnapshot;
}  // namespace direct_wire

// M6 — device capability snapshot. Computed once at device construction
// from MTL probes (supportsFamily / supportsCounterSampling). Cached on
// the Device so callers don't re-probe per-call. counterSampling* gates
// MTL counter sample buffer integrations; supportsAppleN gates GPU-
// family-specific code paths in the encoder and pipeline cache. All
// fields default to false on the test/no-device path.
struct DeviceCapabilities {
  bool counterSamplingAtStageBoundary = false;
  bool counterSamplingAtDrawBoundary = false;
  bool counterSamplingAtBlitBoundary = false;
  bool counterSamplingAtDispatchBoundary = false;
  bool counterSamplingAtTileDispatchBoundary = false;
  bool supportsApple7 = false;
  bool supportsApple8 = false;
  bool supportsApple9 = false;
};

class Device {
public:
  virtual ~Device() = default;

  // The retained Metal device.
  virtual metal_base::MtlDeviceRef metalDevice() {
    return metal_base::MtlDeviceRef{kNullObjHandle};
  }

  // The upper-runtime CommandQueue (owns the MTL4CommandQueue handle).
  // Matches dxmt::Device::queue() in public shape. Returns a null-valued
  // CommandQueue on test paths where no Metal device is available.
  virtual CommandQueue& queue() = 0;

  virtual direct_wire::DirectEncodeQueue* directEncodeQueue() noexcept { return nullptr; }
  virtual bool drainDirectEncodeQueue() { return true; }
  virtual bool recoverDirectEncodeQueueFromFailStop(void (*beforeWorkerRestart)(void*) noexcept,
                                                    void* ctx) {
    if (!drainDirectEncodeQueue()) return false;
    if (beforeWorkerRestart) beforeWorkerRestart(ctx);
    return true;
  }
  bool recoverDirectEncodeQueueFromFailStop() {
    return recoverDirectEncodeQueueFromFailStop(nullptr, nullptr);
  }
  virtual void retainDeviceLivedOwner(std::shared_ptr<void>) {}
  virtual void waitGpuIdleForTeardown() noexcept {}
  virtual void registerDirectAdapters(direct_wire::DirectDrawResourceAdapter,
                                      direct_wire::DirectQueryIssueAdapter,
                                      direct_wire::DirectPresentDescAdapter) {}
  virtual void unregisterDirectAdapters() noexcept {}
  virtual void resetDirectEncodeState() { resetDirectEncodeState({}); }
  virtual void resetDirectEncodeState(const direct_wire::DirectEncodeDefaults&) {}

  // Capability limits queried at construction.
  virtual const core::BackendLimits& limits() const = 0;
  virtual std::uint64_t registryId() const noexcept { return 1u; }

  // M6 — device capability snapshot, computed once at construction.
  // Test/stub paths return a zero-initialized DeviceCapabilities.
  virtual const DeviceCapabilities& capabilities() const {
    static const DeviceCapabilities kEmpty{};
    return kEmpty;
  }

  // Shader archive accessors — borrowed pointers used by Presenter to build
  // its present pipeline with cache persistence. May return nullptr on test
  // paths (StubDxmt9Device) or when the archive was not initialized.
  virtual metal_base::MtlArchiveHandle* shaderArchive() { return nullptr; }
  virtual const std::string* shaderArchivePath() { return nullptr; }

  // Resource pool accessor. CommandQueue reads this through the upper Device
  // at construction so its ctor signature stays narrow. Defaults to nullptr
  // for test paths (StubDxmt9Device) that don't construct a real CommandQueue.
  virtual resources::Pool* pool() { return nullptr; }

  // Device-level observers and frame-latency governor.
  virtual void setDeviceLostObserver(core::BackendDevice::DeviceLostObserver) {}
  virtual void setPresentationStatusObserver(core::BackendDevice::PresentationStatusObserver) {}
  virtual void setMaxFrameLatency(std::uint32_t /*latency*/) {}
  virtual std::uint32_t maxFrameLatency() const { return core::kDefaultFrameLatency; }

  // Resource lifecycle — previously on BackendDevice. Promoted so
  // core::Device can talk to dxmt9::Device directly instead of going
  // through the BackendDevice indirection. Default impls return empty
  // handles for test paths (StubDxmt9Device).
  virtual core::BufferHandle createBuffer(const core::BufferDesc&) { return {}; }
  virtual core::TextureHandle createTexture(const core::TextureDesc&) { return {}; }
  virtual core::SurfaceHandle createSurface(const core::SurfaceDesc&) { return {}; }
  virtual core::SurfaceHandle createSurfaceForTexture(core::TextureHandle, std::uint32_t,
                                                      const core::SurfaceDesc&) {
    return {};
  }
  virtual bool exportSharedBuffer(core::BufferHandle, SharedBufferBacking&) { return false; }
  virtual core::BufferHandle importSharedBuffer(const core::BufferDesc&,
                                                const SharedBufferBacking&) {
    return {};
  }
  virtual bool exportSharedTexture(core::TextureHandle, SharedTextureBacking&) { return false; }
  virtual core::TextureHandle importSharedTexture(const core::TextureDesc&,
                                                  const SharedTextureBacking&) {
    return {};
  }
  virtual std::uint32_t exportSharedTextureIoSurfaceId(core::TextureHandle) { return 0u; }
  virtual core::TextureHandle importSharedTextureFromIoSurfaceId(const core::TextureDesc&,
                                                                 std::uint32_t) {
    return {};
  }
  virtual core::TextureHandle createSharedMachTexture(const core::TextureDesc&, char[56]) {
    return {};
  }
  virtual core::TextureHandle importSharedMachTexture(const core::TextureDesc&, const char*) {
    return {};
  }
  virtual bool exportSharedSurface(core::SurfaceHandle, SharedSurfaceBacking&) { return false; }
  virtual core::SurfaceHandle importSharedSurface(const core::SurfaceDesc&,
                                                  const SharedSurfaceBacking&) {
    return {};
  }
  virtual void destroyBuffer(core::BufferHandle) {}
  virtual void destroyTexture(core::TextureHandle) {}
  virtual void destroySurface(core::SurfaceHandle) {}
  virtual void* mapBuffer(core::BufferHandle, std::uint32_t /*flags*/) { return nullptr; }
  virtual void unmapBuffer(core::BufferHandle) {}
  virtual void uploadBufferData(core::BufferHandle, std::span<const std::uint8_t>) {}
  virtual void uploadBufferDataRange(core::BufferHandle handle,
                                     std::span<const std::uint8_t> fullBytes, std::uint64_t offset,
                                     std::uint64_t byteCount) {
    (void)offset;
    (void)byteCount;
    uploadBufferData(handle, fullBytes);
  }
  virtual void uploadBufferDataSlice(core::BufferHandle handle, std::uint64_t offset,
                                     std::span<const std::uint8_t> rangeBytes) {
    (void)handle;
    (void)offset;
    (void)rangeBytes;
  }
  struct WrappedSharedRingBuffer {
    void* cpuPtr = nullptr;
    std::uint64_t metalHandle = 0u;
    std::uint64_t gpuAddress = 0u;
    std::shared_ptr<void> bufferOwner;
  };
  virtual bool wrapSharedMemoryAsMetalBuffer(void* /*pageAlignedPtr*/, std::size_t /*byteLength*/,
                                             WrappedSharedRingBuffer& /*out*/) {
    return false;
  }
  // Allocate a genuine GPU-visible StorageModeShared MTLBuffer directly (no
  // newBufferWithBytesNoCopy wrapper, so macOS/Rosetta 2 never installs write
  // traps on x86 stores). Callers may alias cpuPtr into low-4GB via mach_vm_remap.
  virtual bool allocateSharedMetalRingBuffer(std::size_t /*byteLength*/,
                                             WrappedSharedRingBuffer& /*out*/) {
    return false;
  }
  virtual void setSharedConstRing(D9CSharedConstRingHeader* /*header*/,
                                  const std::byte* /*cpuData*/, std::uint64_t /*gpuDataAddr*/,
                                  std::uint32_t /*capacity*/, std::uint64_t /*metalBufferHandle*/,
                                  std::shared_ptr<void> /*memoryOwner*/,
                                  std::shared_ptr<void> /*metalBufferOwner*/) noexcept {}
  virtual bool prepareOffloadedBufferDataRanges(
      std::span<const core::BufferRangeUploadSpec> /*ranges*/, const std::uint8_t* /*ringData*/,
      std::size_t /*ringCapacity*/,
      std::vector<direct_wire::DirectBufferUploadCopy>& /*outOffloadCopies*/,
      std::uint64_t& /*outOffloadBytes*/,
      std::vector<direct_wire::DirectBufferUploadOverride>* /*outOverrides*/ = nullptr,
      std::uint64_t /*replayToken*/ = 0u) {
    return false;
  }
  virtual resources::ReplayTokenGuard beginReplayToken() noexcept { return {}; }
  virtual bool enableDirectDynamicBufferRing(core::BufferHandle /*handle*/,
                                             std::uint32_t /*requestedSlabs*/,
                                             resources::DirectRingMapper& /*mapper*/) {
    return false;
  }
  // R-BACK-44.x — Managed buffer mutation offload. Defaulted to "not
  // available" so every stub/test backend keeps the synchronous upload path:
  // `bufferHasVersionedBacking` returning false makes the shared admission
  // predicate reject, which is the same answer the mode-off rollback gives.
  virtual bool bufferHasVersionedBacking(core::BufferHandle) { return false; }
  virtual bool acquireDirectManagedUmaLock(
      core::BufferHandle /*handle*/, std::uint64_t /*offset*/, std::uint64_t /*size*/,
      bool /*readOnly*/, resources::DirectManagedUmaLockResult& /*out*/, bool /*forceBusy*/ = false,
      std::span<const std::shared_ptr<const resources::ManagedPendingPatchPayload>>
      /*extraPendingPayloads*/ = {}) {
    return false;
  }
  virtual bool patchManagedBufferRangeGpu(core::BufferHandle /*handle*/, std::uint64_t /*offset*/,
                                          std::span<const std::uint8_t> /*patchBytes*/) {
    return false;
  }
  virtual bool readActiveBufferContents(core::BufferHandle /*handle*/,
                                        std::span<std::uint8_t> /*dst*/) {
    return false;
  }
  virtual void addTextureDirtyBox(core::TextureHandle /*handle*/, std::uint32_t /*slice*/,
                                  std::uint32_t /*level*/, bool /*hasBox*/, std::uint32_t /*left*/,
                                  std::uint32_t /*top*/, std::uint32_t /*front*/,
                                  std::uint32_t /*right*/, std::uint32_t /*bottom*/,
                                  std::uint32_t /*back*/) {}
  virtual bool takeTextureDirtySnapshot(
      core::TextureHandle /*handle*/,
      direct_wire::DirectUpdateTextureDirtySnapshot& /*out*/) noexcept {
    return false;
  }
  virtual bool patchManagedBufferRangesGpu(core::BufferHandle /*handle*/,
                                           std::span<const resources::ManagedPatchSlice> /*slices*/,
                                           std::span<const std::uint8_t> /*patchBytes*/,
                                           bool /*waitIfFull*/ = true,
                                           bool* /*outQueueFull*/ = nullptr) {
    return false;
  }
  virtual bool patchManagedBufferPayloadGpu(
      core::BufferHandle /*handle*/,
      std::shared_ptr<const resources::ManagedPendingPatchPayload> /*payload*/,
      bool /*waitIfFull*/ = true, bool* /*outQueueFull*/ = nullptr) {
    return false;
  }
  virtual bool applyManagedBufferPatchCpu(core::BufferHandle /*handle*/,
                                          std::span<const resources::ManagedPatchSlice> /*slices*/,
                                          std::span<const std::uint8_t> /*patchBytes*/) {
    return false;
  }
  virtual bool shouldThrottleAllocations() const noexcept { return false; }
  virtual void kickThrottleFlush() noexcept {}
  virtual void uploadTextureLevel(core::TextureHandle, std::uint32_t /*level*/,
                                  std::uint32_t /*width*/, std::uint32_t /*height*/,
                                  std::uint32_t /*depth*/, std::uint32_t /*pitch*/,
                                  std::uint32_t /*slicePitch*/,
                                  std::span<const std::uint8_t> /*bytes*/) {}
  virtual void uploadSurface(core::SurfaceHandle, std::uint32_t /*rowPitch*/,
                             std::span<const std::uint8_t> /*bytes*/) {}
  virtual bool supportsManagedTextureMirrorRelease() const noexcept { return false; }
  virtual bool readbackManagedTextureLevel(core::TextureHandle, std::uint32_t /*level*/,
                                           std::uint32_t /*width*/, std::uint32_t /*height*/,
                                           std::uint32_t /*depth*/, std::uint32_t /*pitch*/,
                                           std::uint32_t /*slicePitch*/,
                                           std::span<std::uint8_t> /*dst*/) {
    return false;
  }
  virtual core::HResult generateTextureMipSublevels(core::TextureHandle) { return core::D3D_OK; }

  virtual core::ChunkBufferBindingCaptureResult captureChunkBufferBindings(
      std::span<const core::ChunkHandleEntry> entries,
      std::vector<core::ChunkBufferBindingSnapshot>& snapshots,
      std::uint64_t /*replayToken*/ = 0u) {
    (void)entries;
    snapshots.clear();
    return core::ChunkBufferBindingCaptureResult::Unsupported;
  }
  virtual void submitClear(const core::ClearDesc&) {}
  virtual void submitSurfaceCopy(const core::SurfaceCopyDesc&) {}
  virtual void submitStretchRect(const core::StretchRectDesc&) {}
  virtual void submitReadback(const core::ReadbackDesc&) {}
  virtual void submitColorFill(const core::ColorFillDesc&) {}
  virtual void submitDepthResolve(const core::DepthResolveDesc&) {}
  virtual void present(const core::SwapDesc&) {}
  // Commit-replay offload present-ordinal boundary. `ordinal` counts
  // present-bearing commits 1,2,3... from the caller's own tracking (not a
  // queue seqId); paced through CommandQueue::waitPresentOrdinalBoundary
  // using this device's maxFrameLatency, the committing swapchain's
  // backBufferCount, and whether the present is synchronized, the same way
  // the inline seqId-based boundary's presentBoundaryLatency() resolves the
  // optional back-buffer cap and Immediate low-latency default
  // (R-BACK-2.51, R-BACK-6.10). src/d3d9's
  // offload path calls this once per present-bearing commit
  // (dxmt9c_device_commit_chunk). See core::SwapDesc::pacedByPresentOrdinal
  // for the separate per-present flag that controls whether
  // submitPresent()'s own inline boundary is skipped for the specific
  // present this ordinal wait paces.
  virtual void waitPresentOrdinalBoundary(std::uint64_t, std::uint32_t, bool) {}
  virtual void flush() {}
  virtual bool waitForTextureGpuIdle(core::TextureHandle) { return true; }
  virtual bool waitForSurfaceGpuIdle(core::SurfaceHandle, core::TextureHandle) { return true; }
  virtual bool usesAsyncQueryFences() const noexcept { return false; }
  // GPU occlusion is an opt-in provider. The default keeps stub/test devices
  // on the existing query implementation and owns no queue scope.
  virtual bool usesMetalOcclusion() const noexcept { return false; }
  virtual bool setOcclusionScope(query::OcclusionScopeRef) noexcept { return false; }
  virtual query::EndReceipt publishQueryEnd() noexcept { return {}; }
  virtual query::Poll pollQueryFence(const query::EndReceipt&, bool) noexcept {
    return query::Poll::Invalid;
  }
  virtual query::Progress queryProgress() noexcept { return {}; }
  virtual wsi::QuiescenceDisposition beginWsiQuiescence() noexcept {
    return wsi::QuiescenceDisposition::QueueStopped;
  }
  virtual wsi::QuiescenceDisposition beginFinalWsiQuiescence() noexcept {
    return wsi::QuiescenceDisposition::QueueStopped;
  }
  virtual void endWsiQuiescence() noexcept {}
  virtual core::HResult waitForVBlank(const core::SwapDesc&) { return core::HResult{0}; }
  virtual bool readbackSurface(const core::ReadbackDesc&, core::ReadbackPixels&) { return false; }

  virtual AttachmentContentOwner attachmentContentOwner() const noexcept {
    return AttachmentContentOwner::CpuShadow;
  }
  // Readback ability is not attachment content authority. Recording devices
  // may own backend commands while providing no physical pixels at all.
  virtual bool supportsGpuReadback() const { return false; }
};

struct DEVICE_DESC {
  metal_base::MtlDeviceRef device;  // Metal device chosen by the caller (typically the first
                                    // device returned by MTLCopyAllDevices()).
  core::BackendLimits limits{};
};

direct_wire::DirectEncodeDefaults directEncodeDefaultsFromDevice(const core::Device& dev);

std::unique_ptr<Device> CreateDXMT9Device(const DEVICE_DESC& desc);
std::unique_ptr<Device> CreateDefaultDXMT9Device(core::BackendLimits limits = {});

}  // namespace dxmt9
