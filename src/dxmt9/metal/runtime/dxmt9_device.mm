#import <Metal/Metal.h>

#include "metal/runtime/dxmt9_device.hpp"
#include "metal_base/dxmt9_metal_direct.hpp"
#include "metal_base/dxmt9_objc_handle.hpp"
#include "pipeline/archive/dxmt9_archive_prewarm.hpp"
#include "metal/hal/dxmt9_blit_encoders.hpp"
#include "perf/dxmt9_flight_recorder.hpp"
#include "tracing/dxmt9_trace_control.hpp"
#include "tracing/dxmt9_trace_triggers.hpp"
#include "perf/dxmt9_perf_counters.hpp"
#include "metal/abi/dxmt9_query_policy.hpp"
#include "perf/dxmt9_upload_arena_lock_diag.hpp"
#include "tracing/dxmt9_trace.hpp"
#include "dxmt9_version.generated.h"
#include "config/config.hpp"
#include "config/runtime_config.hpp"
#include "log/log.hpp"

#include <algorithm>
#include <cstdlib>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>

namespace dxmt9 {

direct_wire::DirectEncodeDefaults directEncodeDefaultsFromDevice(const core::Device& dev) {
  direct_wire::DirectEncodeDefaults defaults;
  if (auto chain = dev.swapChain(0)) {
    if (auto bb = chain->backBuffer()) defaults.renderTarget0 = bb->handle();
    if (auto ds = chain->depthStencilSurface()) defaults.depthStencil = ds->handle();
  }
  const auto& pp = dev.presentParameters();
  const auto w = std::max(1u, pp.backBufferWidth);
  const auto h = std::max(1u, pp.backBufferHeight);
  defaults.viewport = {0, 0, w, h, 0.0f, 1.0f};
  defaults.scissorRect = {0, 0, static_cast<int32_t>(w), static_cast<int32_t>(h)};
  defaults.zEnable = pp.enableAutoDepthStencil;
  defaults.discardDepthStencilOnPresent =
      pp.enableAutoDepthStencil && ((pp.flags & core::kPresentFlagDiscardDepthStencil) != 0u) &&
      !core::isLockableDepthFormat(pp.autoDepthStencilFormat);
  defaults.discardBackbufferOnPresent =
      pp.discardSwapEffect && ((pp.flags & core::kPresentFlagLockableBackBuffer) == 0u);
  return defaults;
}

namespace {

core::BackendLimits finalizeLimits(core::BackendLimits base, metal_base::MtlDeviceRef device) {
  id<MTLDevice> mtlDev = metal_direct::mtlDevice(device);
  if (mtlDev) {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
    base.supportsDepth24Stencil8 = [mtlDev isDepth24Stencil8PixelFormatSupported] != NO;
#pragma clang diagnostic pop
  }
  return base;
}

bool shouldInitializeTextureWithZero(const core::TextureDesc& desc) {
  return desc.pool == core::Pool::Default && (desc.usage & core::UsageRenderTarget) != 0u &&
         (desc.usage & core::UsageDepthStencil) == 0u;
}

// M6 — sampled once at device init and logged so triage on a bug report
// can immediately see which Metal counter / family features the running
// device exposes. Cheap: ~10 selector dispatches at process start.
DeviceCapabilities probeCapabilities(metal_base::MtlDeviceRef device) {
  DeviceCapabilities caps{};
  id<MTLDevice> mtlDev = metal_direct::mtlDevice(device);
  if (!mtlDev) {
    return caps;
  }
  caps.supportsApple7 = [mtlDev supportsFamily:MTLGPUFamilyApple7] != NO;
  caps.supportsApple8 = [mtlDev supportsFamily:MTLGPUFamilyApple8] != NO;
  caps.supportsApple9 = [mtlDev supportsFamily:MTLGPUFamilyApple9] != NO;
  const bool hasCounterSampling = [mtlDev respondsToSelector:@selector(supportsCounterSampling:)];
  auto supportsCounter = [&](MTLCounterSamplingPoint pt) -> bool {
    return hasCounterSampling && ([mtlDev supportsCounterSampling:pt] != NO);
  };
  caps.counterSamplingAtStageBoundary = supportsCounter(MTLCounterSamplingPointAtStageBoundary);
  caps.counterSamplingAtDrawBoundary = supportsCounter(MTLCounterSamplingPointAtDrawBoundary);
  caps.counterSamplingAtBlitBoundary = supportsCounter(MTLCounterSamplingPointAtBlitBoundary);
  caps.counterSamplingAtDispatchBoundary =
      supportsCounter(MTLCounterSamplingPointAtDispatchBoundary);
  caps.counterSamplingAtTileDispatchBoundary =
      supportsCounter(MTLCounterSamplingPointAtTileDispatchBoundary);
  return caps;
}

void logCapabilities(const DeviceCapabilities& caps) {
  dxmt9::util::logf(
      dxmt9::util::LogLevel::Info, "dxmt9-device",
      "capabilities: family={apple7=%d apple8=%d apple9=%d} "
      "counter_sampling={stage=%d draw=%d blit=%d "
      "dispatch=%d tile=%d}",
      caps.supportsApple7 ? 1 : 0, caps.supportsApple8 ? 1 : 0, caps.supportsApple9 ? 1 : 0,
      caps.counterSamplingAtStageBoundary ? 1 : 0, caps.counterSamplingAtDrawBoundary ? 1 : 0,
      caps.counterSamplingAtBlitBoundary ? 1 : 0, caps.counterSamplingAtDispatchBoundary ? 1 : 0,
      caps.counterSamplingAtTileDispatchBoundary ? 1 : 0);
}

std::uint32_t normalizeMaxFrameLatency(std::uint32_t latency) {
  return latency == 0 ? core::kDefaultFrameLatency : std::min(latency, core::kMaxFrameLatency);
}

std::uint32_t effectiveMaxFrameLatency(std::uint32_t latency) {
  const std::uint32_t cfgLatency = util::runtimeConfig().maxFrameLatency;
  if (cfgLatency != 0u) {
    return normalizeMaxFrameLatency(cfgLatency);
  }
  return normalizeMaxFrameLatency(latency);
}

class DeviceImpl final : public Device {
public:
  explicit DeviceImpl(const DEVICE_DESC& desc)
      : metalDevice_(desc.device),
        limits_(finalizeLimits(desc.limits, metalDevice_)),
        capabilities_(probeCapabilities(metalDevice_)),
        metalOcclusionEnabled_(query::metalOcclusionEnabled()),
        queue_(metalDevice_, limits_) {
    (void)tracing::attach_metal_device(static_cast<uintptr_t>(metalDevice_.handle));
  }

  // queue_ destructs first (last-declared) — joins worker threads,
  // then queue-owned pool/cache/archive destruct in member-reverse
  // order (archive persists to disk last).
  ~DeviceImpl() override = default;

  metal_base::MtlDeviceRef metalDevice() override { return metalDevice_; }
  CommandQueue& queue() override { return queue_; }
  direct_wire::DirectEncodeQueue* directEncodeQueue() noexcept override {
    return &queue_.directEncodeQueue();
  }
  bool drainDirectEncodeQueue() override { return queue_.drainDirectEncodeQueue(); }
  bool recoverDirectEncodeQueueFromFailStop(void (*beforeWorkerRestart)(void*) noexcept,
                                            void* ctx) override {
    return queue_.recoverDirectEncodeQueueFromFailStop(beforeWorkerRestart, ctx);
  }
  void retainDeviceLivedOwner(std::shared_ptr<void> owner) override {
    queue_.retainDeviceLivedOwner(std::move(owner));
  }
  void waitGpuIdleForTeardown() noexcept override { queue_.waitGpuIdleForTeardown(); }
  void registerDirectAdapters(direct_wire::DirectDrawResourceAdapter draw,
                              direct_wire::DirectQueryIssueAdapter query,
                              direct_wire::DirectPresentDescAdapter present) override {
    queue_.registerDirectAdapters(draw, query, present);
  }
  void unregisterDirectAdapters() noexcept override { queue_.unregisterDirectAdapters(); }
  void resetDirectEncodeState(const direct_wire::DirectEncodeDefaults& defaults) override {
    queue_.resetDirectEncodeState(defaults);
  }
  const core::BackendLimits& limits() const override { return limits_; }
  std::uint64_t registryId() const noexcept override {
    id<MTLDevice> dev = metal_direct::mtlDevice(metalDevice_);
    return dev ? static_cast<std::uint64_t>([dev registryID]) : 1u;
  }
  const DeviceCapabilities& capabilities() const override { return capabilities_; }
  metal_base::MtlArchiveHandle* shaderArchive() override {
    return &queue_.shaderArchive().reference();
  }
  const std::string* shaderArchivePath() override { return &queue_.shaderArchive().path(); }
  resources::Pool* pool() override { return &queue_.pool(); }
  void setMaxFrameLatency(std::uint32_t latency) override {
    maxFrameLatency_ = effectiveMaxFrameLatency(latency);
  }
  std::uint32_t maxFrameLatency() const override { return maxFrameLatency_; }

  core::BufferHandle createBuffer(const core::BufferDesc& desc) override {
    return queue_.pool().createBuffer(metalDevice_, desc);
  }
  core::TextureHandle createTexture(const core::TextureDesc& desc) override {
    const core::TextureHandle handle = queue_.pool().createTexture(metalDevice_, limits_, desc);
    if (handle && shouldInitializeTextureWithZero(desc)) {
      queue_.initializeTextureZero(handle);
    }
    return handle;
  }
  core::SurfaceHandle createSurface(const core::SurfaceDesc& desc) override {
    return queue_.pool().createSurface(metalDevice_, limits_, desc);
  }
  core::SurfaceHandle createSurfaceForTexture(core::TextureHandle handle, std::uint32_t level,
                                              const core::SurfaceDesc& desc) override {
    return queue_.pool().createSurfaceForTexture(handle, level, desc);
  }
  bool exportSharedBuffer(core::BufferHandle handle, SharedBufferBacking& out) override {
    return queue_.pool().exportSharedBuffer(handle, out);
  }
  core::BufferHandle importSharedBuffer(const core::BufferDesc& desc,
                                        const SharedBufferBacking& backing) override {
    return queue_.pool().importSharedBuffer(desc, backing);
  }
  bool exportSharedTexture(core::TextureHandle handle, SharedTextureBacking& out) override {
    return queue_.pool().exportSharedTexture(handle, out);
  }
  core::TextureHandle importSharedTexture(const core::TextureDesc& desc,
                                          const SharedTextureBacking& backing) override {
    return queue_.pool().importSharedTexture(desc, backing);
  }
  std::uint32_t exportSharedTextureIoSurfaceId(core::TextureHandle handle) override {
    return queue_.pool().exportSharedTextureIoSurfaceId(handle);
  }
  core::TextureHandle importSharedTextureFromIoSurfaceId(const core::TextureDesc& desc,
                                                         std::uint32_t ioSurfaceId) override {
    return queue_.pool().importSharedTextureFromIoSurfaceId(metalDevice(), limits_, desc,
                                                            ioSurfaceId);
  }
  core::TextureHandle createSharedMachTexture(const core::TextureDesc& desc,
                                              char outPortName[56]) override {
    return queue_.pool().createSharedMachTexture(metalDevice(), limits_, desc, outPortName);
  }
  core::TextureHandle importSharedMachTexture(const core::TextureDesc& desc,
                                              const char* portName) override {
    return queue_.pool().importSharedMachTexture(metalDevice(), limits_, desc, portName);
  }
  bool exportSharedSurface(core::SurfaceHandle handle, SharedSurfaceBacking& out) override {
    return queue_.pool().exportSharedSurface(handle, out);
  }
  core::SurfaceHandle importSharedSurface(const core::SurfaceDesc& desc,
                                          const SharedSurfaceBacking& backing) override {
    return queue_.pool().importSharedSurface(desc, backing);
  }
  void destroyBuffer(core::BufferHandle handle) override {
    queue_.pool().markBufferDestroyAndGc(handle.value, queue_.completedSeqIdAcquire());
  }
  void destroyTexture(core::TextureHandle handle) override {
    queue_.pool().markTextureDestroyAndGc(handle.value, queue_.completedSeqIdAcquire());
  }
  void destroySurface(core::SurfaceHandle handle) override {
    queue_.pool().markSurfaceDestroyAndGc(handle.value, queue_.completedSeqIdAcquire());
  }
  void uploadBufferData(core::BufferHandle handle, std::span<const std::uint8_t> bytes) override {
    // Buffer mutation is serialized by the buffer HandleArena's unique lock;
    // the GPU completion watermark is published atomically on CommandQueue.
    queue_.pool().uploadBufferData(metalDevice_, handle.value, bytes.data(), bytes.size(),
                                   queue_.completedSeqIdAcquire());
  }
  void uploadBufferDataRange(core::BufferHandle handle, std::span<const std::uint8_t> fullBytes,
                             std::uint64_t offset, std::uint64_t byteCount) override {
    if (offset > fullBytes.size() ||
        byteCount > fullBytes.size() - static_cast<std::size_t>(offset)) {
      return;
    }
    // Range uploads mutate only the buffer record under its arena lock;
    // Pool does not read the device or completion watermark for this path.
    // Keep the call synchronous so the caller's source span remains valid.
    const auto* rangeBytes = byteCount == 0u ? nullptr : fullBytes.data() + offset;
    queue_.pool().uploadBufferDataRange(metalDevice_, handle.value, offset, rangeBytes,
                                        static_cast<std::size_t>(byteCount),
                                        /*completedSeqId=*/0u);
  }
  void uploadBufferDataSlice(core::BufferHandle handle, std::uint64_t offset,
                             std::span<const std::uint8_t> rangeBytes) override {
    queue_.pool().uploadBufferDataRange(metalDevice_, handle.value, offset,
                                        rangeBytes.empty() ? nullptr : rangeBytes.data(),
                                        rangeBytes.size(),
                                        /*completedSeqId=*/0u);
  }
  bool wrapSharedMemoryAsMetalBuffer(void* pageAlignedPtr, std::size_t byteLength,
                                     WrappedSharedRingBuffer& out) override {
    out = {};
    if (!metalDevice_ || !pageAlignedPtr || byteLength == 0u) {
      return false;
    }
    id<MTLDevice> mtlDev = metal_direct::mtlDevice(metalDevice_);
    if (!mtlDev) {
      return false;
    }
    id<MTLBuffer> buf = [mtlDev newBufferWithBytesNoCopy:pageAlignedPtr
                                                  length:static_cast<NSUInteger>(byteLength)
                                                 options:(MTLResourceStorageModeShared |
                                                          MTLResourceHazardTrackingModeUntracked)
                                             deallocator:nil];
    if (!buf) {
      return false;
    }
    const std::uint64_t gpuAddr = static_cast<std::uint64_t>([buf gpuAddress]);
    auto refPtr = std::make_shared<metal_base::MtlBufferHandle>(
        metal_direct::adoptNewRetained<metal_base::MtlBufferHandle>(buf));
    const obj_handle_t rawHandle = refPtr->handle;
    ResidencySetTracker* resSet = &queue_.residencySet();
    resSet->addAllocation(rawHandle);
    out.cpuPtr = pageAlignedPtr;
    out.metalHandle = static_cast<std::uint64_t>(rawHandle);
    out.gpuAddress = gpuAddr;
    out.bufferOwner =
        std::shared_ptr<void>(refPtr.get(), [resSet, rawHandle, refPtr](void*) noexcept {
          if (resSet && rawHandle) {
            resSet->removeAllocation(rawHandle);
          }
        });
    return true;
  }
  bool allocateSharedMetalRingBuffer(std::size_t byteLength,
                                     WrappedSharedRingBuffer& out) override {
    out = {};
    if (!metalDevice_ || byteLength == 0u) {
      return false;
    }
    id<MTLDevice> mtlDev = metal_direct::mtlDevice(metalDevice_);
    if (!mtlDev) {
      return false;
    }
    auto buf = metal_direct::adoptObjC([mtlDev
        newBufferWithLength:static_cast<NSUInteger>(byteLength)
                    options:(MTLResourceStorageModeShared |
                             MTLResourceHazardTrackingModeUntracked)]);
    if (!buf) {
      return false;
    }
    void* contents = [buf.get() contents];
    if (!contents) {
      return false;
    }
    [buf.get() setLabel:@"dxmt9_shared_upload_ring_uma"];
    const std::uint64_t gpuAddr = static_cast<std::uint64_t>([buf.get() gpuAddress]);
    auto refPtr = std::make_shared<metal_base::MtlBufferHandle>(
        metal_direct::adoptNewRetained<metal_base::MtlBufferHandle>(buf.release()));
    const obj_handle_t rawHandle = refPtr->handle;
    ResidencySetTracker* resSet = &queue_.residencySet();
    resSet->addAllocation(rawHandle);
    out.cpuPtr = contents;
    out.metalHandle = static_cast<std::uint64_t>(rawHandle);
    out.gpuAddress = gpuAddr;
    out.bufferOwner =
        std::shared_ptr<void>(refPtr.get(), [resSet, rawHandle, refPtr](void*) noexcept {
          if (resSet && rawHandle) {
            resSet->removeAllocation(rawHandle);
          }
        });
    return true;
  }
  void setSharedConstRing(D9CSharedConstRingHeader* header, const std::byte* cpuData,
                          std::uint64_t gpuDataAddr, std::uint32_t capacity,
                          std::uint64_t metalBufferHandle, std::shared_ptr<void> memoryOwner,
                          std::shared_ptr<void> metalBufferOwner) noexcept override {
    queue_.setSharedConstRing(CommandQueue::SharedConstRingBinding{
        .header = header,
        .cpuData = cpuData,
        .gpuDataAddr = gpuDataAddr,
        .metalBufferHandle = metalBufferHandle,
        .capacity = capacity,
        .memoryOwner = std::move(memoryOwner),
        .metalBufferOwner = std::move(metalBufferOwner),
    });
  }
  bool prepareOffloadedBufferDataRanges(
      std::span<const core::BufferRangeUploadSpec> ranges, const std::uint8_t* ringData,
      std::size_t ringCapacity, std::vector<direct_wire::DirectBufferUploadCopy>& outOffloadCopies,
      std::uint64_t& outOffloadBytes,
      std::vector<direct_wire::DirectBufferUploadOverride>* outOverrides = nullptr,
      std::uint64_t replayToken = 0u) override {
    bool hasDiscard = false;
    for (const auto& r : ranges) {
      if ((r.flags & 1u) != 0u) {
        hasDiscard = true;
        break;
      }
    }
    const uint64_t completedSeqId = hasDiscard ? queue_.completedSeqIdAcquire() : 0u;
    return queue_.pool().prepareOffloadedBufferDataRanges(
        metalDevice_, ranges, ringData, ringCapacity, completedSeqId, outOffloadCopies,
        outOffloadBytes, outOverrides, replayToken);
  }
  resources::ReplayTokenGuard beginReplayToken() noexcept override {
    return queue_.pool().beginReplayToken();
  }
  bool enableDirectDynamicBufferRing(core::BufferHandle handle, std::uint32_t requestedSlabs,
                                     resources::DirectRingMapper& mapper) override {
    return queue_.pool().enableDirectDynamicBufferRing(metalDevice_, handle.value, requestedSlabs,
                                                       mapper);
  }
  bool bufferHasVersionedBacking(core::BufferHandle handle) override {
    return queue_.pool().bufferHasVersionedBacking(handle.value);
  }
  bool acquireDirectManagedUmaLock(
      core::BufferHandle handle, std::uint64_t offset, std::uint64_t size, bool readOnly,
      resources::DirectManagedUmaLockResult& out, bool forceBusy = false,
      std::span<const std::shared_ptr<const resources::ManagedPendingPatchPayload>>
          extraPendingPayloads = {}) override {
    if (queue_.pool().acquireDirectManagedUmaLock(metalDevice_, handle.value, offset, size,
                                                  readOnly, queue_.completedSeqIdAcquire(), out,
                                                  forceBusy, extraPendingPayloads)) {
      return true;
    }
    if (out.needsPendingPatchDrain && !forceBusy) {
      if (!queue_.drainDirectEncodeQueue()) {
        out = {};
        return false;
      }
      return queue_.pool().acquireDirectManagedUmaLock(
          metalDevice_, handle.value, offset, size, readOnly, queue_.completedSeqIdAcquire(), out,
          /*forceBusy=*/false, extraPendingPayloads);
    }
    return false;
  }
  bool patchManagedBufferRangeGpu(core::BufferHandle handle, std::uint64_t offset,
                                  std::span<const std::uint8_t> patchBytes) override {
    return queue_.patchManagedBufferRangeGpu(handle, offset, patchBytes);
  }
  bool readActiveBufferContents(core::BufferHandle handle, std::span<std::uint8_t> dst) override {
    return queue_.pool().readActiveBufferContents(handle.value, dst);
  }
  void addTextureDirtyBox(core::TextureHandle handle, std::uint32_t slice, std::uint32_t level,
                          bool hasBox, std::uint32_t left, std::uint32_t top, std::uint32_t front,
                          std::uint32_t right, std::uint32_t bottom, std::uint32_t back) override {
    queue_.pool().addTextureDirtyBox(handle, slice, level, hasBox, left, top, front, right, bottom,
                                     back);
  }
  bool takeTextureDirtySnapshot(
      core::TextureHandle handle,
      direct_wire::DirectUpdateTextureDirtySnapshot& out) noexcept override {
    resources::TextureDirtySnapshot snap{};
    if (!queue_.pool().takeTextureDirtySnapshot(handle, snap)) return false;
    try {
      out.allDirty = snap.allDirty;
      out.slices = snap.slices;
      out.levels = snap.levels;
      out.subresources.clear();
      out.subresources.resize(snap.subresources.size());
      for (std::size_t i = 0u; i < snap.subresources.size(); ++i) {
        auto& dstBoxes = out.subresources[i].boxes;
        dstBoxes.reserve(snap.subresources[i].boxes.size());
        for (const auto& b : snap.subresources[i].boxes) {
          dstBoxes.push_back({b.left, b.top, b.front, b.right, b.bottom, b.back, b.dirty});
        }
      }
      return true;
    } catch (...) {
      return false;
    }
  }
  bool patchManagedBufferRangesGpu(core::BufferHandle handle,
                                   std::span<const resources::ManagedPatchSlice> slices,
                                   std::span<const std::uint8_t> patchBytes, bool waitIfFull = true,
                                   bool* outQueueFull = nullptr) override {
    return queue_.patchManagedBufferRangesGpu(handle, slices, patchBytes, waitIfFull, outQueueFull);
  }
  bool patchManagedBufferPayloadGpu(
      core::BufferHandle handle,
      std::shared_ptr<const resources::ManagedPendingPatchPayload> payload, bool waitIfFull = true,
      bool* outQueueFull = nullptr) override {
    return queue_.patchManagedBufferPayloadGpu(handle, std::move(payload), waitIfFull,
                                               outQueueFull);
  }
  bool applyManagedBufferPatchCpu(core::BufferHandle handle,
                                  std::span<const resources::ManagedPatchSlice> slices,
                                  std::span<const std::uint8_t> patchBytes) override {
    return queue_.applyManagedBufferPatchCpu(handle, slices, patchBytes);
  }
  bool shouldThrottleAllocations() const noexcept override {
    return queue_.pool().shouldThrottleAllocations();
  }
  void kickThrottleFlush() noexcept override { queue_.kickThrottleFlush(); }
  void* mapBuffer(core::BufferHandle handle, std::uint32_t flags) override {
    return queue_.mapBuffer(handle, flags);
  }
  void uploadTextureLevel(core::TextureHandle handle, std::uint32_t level, std::uint32_t width,
                          std::uint32_t height, std::uint32_t depth, std::uint32_t pitch,
                          std::uint32_t slicePitch, std::span<const std::uint8_t> bytes) override {
    queue_.uploadTextureLevel(handle, level, width, height, depth, pitch, slicePitch, bytes);
  }
  void uploadSurface(core::SurfaceHandle handle, std::uint32_t rowPitch,
                     std::span<const std::uint8_t> bytes) override {
    queue_.uploadSurface(handle, rowPitch, bytes);
  }
  bool supportsManagedTextureMirrorRelease() const noexcept override {
    return queue_.supportsManagedTextureMirrorRelease();
  }
  bool readbackManagedTextureLevel(core::TextureHandle handle, std::uint32_t level,
                                   std::uint32_t width, std::uint32_t height, std::uint32_t depth,
                                   std::uint32_t pitch, std::uint32_t slicePitch,
                                   std::span<std::uint8_t> dst) override {
    return queue_.readbackManagedTextureLevel(handle, level, width, height, depth, pitch,
                                              slicePitch, dst);
  }
  core::HResult generateTextureMipSublevels(core::TextureHandle handle) override {
    return queue_.generateTextureMipSublevels(handle);
  }

  core::ChunkBufferBindingCaptureResult captureChunkBufferBindings(
      std::span<const core::ChunkHandleEntry> entries,
      std::vector<core::ChunkBufferBindingSnapshot>& snapshots,
      std::uint64_t replayToken = 0u) override {
    return queue_.pool().captureChunkBufferBindings(entries, snapshots, replayToken);
  }
  void waitPresentOrdinalBoundary(std::uint64_t ordinal, std::uint32_t backBufferCount,
                                  bool displaySyncEnabled) override {
    queue_.waitPresentOrdinalBoundary(ordinal, maxFrameLatency_, backBufferCount,
                                      displaySyncEnabled);
  }
  void flush() override { queue_.submitFlush(); }
  bool waitForTextureGpuIdle(core::TextureHandle handle) override {
    auto& dq = queue_.directEncodeQueue();
    const auto progress = dq.progress();
    if (progress.stopped || progress.failStop) {
      return false;
    }
    if (progress.encodedOrdinal < progress.lastAdmittedOrdinal && !dq.waitDrained()) {
      return false;
    }
    const auto waitSeq = queue_.pool().textureLastUsedSeqId(handle);
    return waitForResourceSeqIdle(waitSeq);
  }
  bool waitForSurfaceGpuIdle(core::SurfaceHandle surface, core::TextureHandle ownerTex) override {
    auto& dq = queue_.directEncodeQueue();
    const auto progress = dq.progress();
    if (progress.stopped || progress.failStop) {
      return false;
    }
    if (progress.encodedOrdinal < progress.lastAdmittedOrdinal && !dq.waitDrained()) {
      return false;
    }
    auto waitSeq = surface ? queue_.pool().surfaceLastUsedSeqId(surface) : 0u;
    if (ownerTex) {
      waitSeq = std::max(waitSeq, queue_.pool().textureLastUsedSeqId(ownerTex));
    }
    return waitForResourceSeqIdle(waitSeq);
  }
  bool usesAsyncQueryFences() const noexcept override { return query::asynchronousFencesEnabled(); }
  bool usesMetalOcclusion() const noexcept override { return metalOcclusionEnabled_; }
  query::EndReceipt publishQueryEnd() noexcept override { return queue_.publishQueryEnd(); }
  query::Poll pollQueryFence(const query::EndReceipt& fence, bool flush) noexcept override {
    return queue_.pollQueryFence(fence, flush);
  }
  query::Progress queryProgress() noexcept override { return queue_.queryProgress(); }
  wsi::QuiescenceDisposition beginWsiQuiescence() noexcept override {
    return queue_.beginWsiQuiescence();
  }
  wsi::QuiescenceDisposition beginFinalWsiQuiescence() noexcept override {
    return queue_.beginFinalWsiQuiescence();
  }
  void endWsiQuiescence() noexcept override { queue_.endWsiQuiescence(); }
  core::HResult waitForVBlank(const core::SwapDesc&) override { return queue_.waitForVBlank(); }
  bool readbackSurface(const core::ReadbackDesc& desc, core::ReadbackPixels& pixels) override {
    return queue_.readbackSurface(desc, pixels);
  }
  bool supportsGpuReadback() const override { return true; }
  AttachmentContentOwner attachmentContentOwner() const noexcept override {
    return AttachmentContentOwner::BackendCommands;
  }

  bool ready() const noexcept { return queue_.started(); }

private:
  bool waitForResourceSeqIdle(std::uint64_t waitSeq) {
    if (waitSeq == 0 || queue_.completedSeqIdAcquire() >= waitSeq) {
      return !queue_.directEncodeQueue().isStoppedOrFailStopped();
    }
    return queue_.waitDirectEncodeSeq(waitSeq);
  }
  // Pool / pipeline cache / shader archive / allocators all live INSIDE
  // CommandQueue (matches upstream dxmt). DeviceImpl forwards the
  // virtual accessors above to queue_'s queue-owned members.
  metal_base::MtlDeviceHandle metalDevice_;
  core::BackendLimits limits_{};
  DeviceCapabilities capabilities_{};
  std::uint32_t maxFrameLatency_ = core::kDefaultFrameLatency;
  bool metalOcclusionEnabled_ = false;
  CommandQueue queue_;
};

}  // namespace

std::unique_ptr<Device> CreateDXMT9Device(const DEVICE_DESC& desc) {
  auto device = std::make_unique<DeviceImpl>(desc);
  if (!device->ready()) {
    return nullptr;
  }
  // M6: log version and already-probed capability snapshot once at init so
  // bug reports include version + device family + counter-sampling support
  // without requiring the reporter to enable trace logging.
  dxmt9::util::logf(dxmt9::util::LogLevel::Info, "dxmt9", "dxmt9 version=%s", DXMT9_VERSION_STR);
  logCapabilities(device->capabilities());
  flight::init(util::runtimeConfig().exeBasename, DXMT9_VERSION_STR);
  static std::once_flag triggerHooksOnce;
  std::call_once(triggerHooksOnce, [] {
    tracing::register_flight_dump_hook([](const char* detail) noexcept {
      return flight::dump(flight::DumpReason::Manual, detail);
    });
    tracing::register_trigger_metrics_hook(
        [](bool active) noexcept { perf::setTriggerMetricsEnabled(active); });
  });
  tracing::initialize_triggers_and_control(util::runtimeConfig().exeBasename, DXMT9_VERSION_STR);
  flight::record(flight::EventKind::DeviceInit,
                 static_cast<std::uint64_t>(device->maxFrameLatency()),
                 static_cast<std::uint64_t>(archive_prewarm::resolveMode()), 0u);

  // R-BACK-3.8 — surface the resolved archive path and prewarm mode in
  // present diagnostics so support reports can confirm prewarm hit the
  // expected file. The path comes from the queue's already-constructed
  // shader archive (it was resolved through archive_prewarm::resolveArchivePath
  // during CommandQueue's ctor). Empty path means archive disabled at
  // either the env-flag layer or the cache-root layer.
  if (auto* path = device->shaderArchivePath()) {
    const auto mode = archive_prewarm::resolveMode();
    dxmt9::util::logf(dxmt9::util::LogLevel::Info, "dxmt9-archive",
                      "prewarm mode=%s archive=\"%s\"", archive_prewarm::modeName(mode),
                      path->c_str());
  }
  return device;
}

std::unique_ptr<Device> CreateDefaultDXMT9Device(core::BackendLimits limits) {
  auto metalDevice = metal_base::copyDefaultMetalDevice();
  if (!metalDevice) {
    return nullptr;
  }
  DEVICE_DESC desc{};
  desc.device = metal_base::MtlDeviceRef{metalDevice};
  desc.limits = limits;
  return CreateDXMT9Device(desc);
}

}  // namespace dxmt9
