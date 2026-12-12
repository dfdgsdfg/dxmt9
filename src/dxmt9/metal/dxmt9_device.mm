#import <Metal/Metal.h>

#include "dxmt9_device.hpp"
#include "dxmt9_metal_direct.hpp"
#include "dxmt9_metal_handle.hpp"
#include "../pipeline/dxmt9_archive_prewarm.hpp"
#include "dxmt9_blit_encoders.hpp"
#include "../perf/dxmt9_perf_counters.hpp"
#include "dxmt9_query_policy.hpp"
#include "../perf/dxmt9_upload_arena_lock_diag.hpp"
#include "util/config/config.hpp"
#include "util/log/log.hpp"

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

WMTMetalVersion selectMetalVersion(WMT::Device device) {
  // Conservative default without an OS-version probe: Apple GPUs get
  // Metal 3.2, everything else caps at 3.1 (matching dxmt's fallback for
  // non-Apple-family devices where 3.2 features aren't available).
  id<MTLDevice> mtlDev = metal_direct::mtlDevice(device);
  if (mtlDev && [mtlDev supportsFamily:MTLGPUFamilyApple7]) {
    return WMTMetal320;
  }
  return WMTMetal310;
}

core::BackendLimits finalizeLimits(core::BackendLimits base, WMT::Device device) {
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
DeviceCapabilities probeCapabilities(WMT::Device device) {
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

std::optional<std::uint32_t> envU32(const char* name) {
  const char* value = std::getenv(name);
  if (!value || value[0] == '\0') {
    return std::nullopt;
  }
  char* end = nullptr;
  const unsigned long parsed = std::strtoul(value, &end, 10);
  if (end == value) {
    return std::nullopt;
  }
  if (parsed > std::numeric_limits<std::uint32_t>::max()) {
    return std::numeric_limits<std::uint32_t>::max();
  }
  return static_cast<std::uint32_t>(parsed);
}

std::uint32_t normalizeMaxFrameLatency(std::uint32_t latency) {
  return latency == 0 ? core::kDefaultFrameLatency : std::min(latency, core::kMaxFrameLatency);
}

std::uint32_t effectiveMaxFrameLatency(std::uint32_t latency) {
  static const std::optional<std::uint32_t> override = [] {
    const auto value = envU32("DXMT9_MAX_FRAME_LATENCY");
    if (!value) {
      return std::optional<std::uint32_t>{};
    }
    return std::optional<std::uint32_t>{normalizeMaxFrameLatency(*value)};
  }();
  return override.value_or(normalizeMaxFrameLatency(latency));
}

class DeviceImpl final : public Device {
public:
  explicit DeviceImpl(const DEVICE_DESC& desc)
      : wmt_device_(desc.device),
        metalVersion_(selectMetalVersion(wmt_device_)),
        limits_(finalizeLimits(desc.limits, wmt_device_)),
        capabilities_(probeCapabilities(wmt_device_)),
        metalOcclusionEnabled_(query::metalOcclusionEnabled()),
        queue_(wmt_device_, limits_) {}

  // queue_ destructs first (last-declared) — joins worker threads,
  // then queue-owned pool/cache/archive destruct in member-reverse
  // order (archive persists to disk last).
  ~DeviceImpl() override = default;

  WMT::Device wmtDevice() override { return wmt_device_; }
  WMTMetalVersion metalVersion() const override { return metalVersion_; }
  CommandQueue& queue() override { return queue_; }
  direct_wire::ExecutionLane executionLane() const noexcept override {
    return direct_wire::ExecutionLane::DirectWireEncode;
  }
  direct_wire::DirectEncodeQueue* directEncodeQueue() noexcept override {
    return &queue_.directEncodeQueue();
  }
  bool drainDirectEncodeQueue() override { return queue_.drainDirectEncodeQueue(); }
  void registerDirectAdapters(direct_wire::DirectDrawResourceAdapter draw,
                              direct_wire::DirectQueryIssueAdapter query,
                              direct_wire::DirectPresentDescAdapter present) override {
    direct_wire::registerDirectDrawResourceAdapter(queue_, draw);
    direct_wire::registerDirectQueryIssueAdapter(queue_, query);
    direct_wire::registerDirectPresentDescAdapter(queue_, present);
  }
  void unregisterDirectAdapters() noexcept override {
    direct_wire::unregisterDirectDrawResourceAdapter(queue_);
    direct_wire::unregisterDirectQueryIssueAdapter(queue_);
    direct_wire::unregisterDirectPresentDescAdapter(queue_);
  }
  void resetDirectEncodeState(const direct_wire::DirectEncodeDefaults& defaults) override {
    queue_.resetDirectEncodeState(defaults);
  }
  const core::BackendLimits& limits() const override { return limits_; }
  const DeviceCapabilities& capabilities() const override { return capabilities_; }
  // backend() stays nullptr in production. Tests observe through
  // StubDxmt9Device + MockBackendDevice.
  std::shared_ptr<core::BackendDevice> backend() override { return nullptr; }
  WMT::Reference<WMT::BinaryArchive>* shaderArchive() override {
    return &queue_.shaderArchive().reference();
  }
  const std::string* shaderArchivePath() override { return &queue_.shaderArchive().path(); }
  resources::Pool* pool() override { return &queue_.pool(); }
  pipeline::Cache* pipelineCache() override { return &queue_.pipelineCache(); }

  void setDeviceLostObserver(core::BackendDevice::DeviceLostObserver observer) override {
    deviceLostObserver_ = std::move(observer);
  }
  void setPresentationStatusObserver(
      core::BackendDevice::PresentationStatusObserver observer) override {
    presentationStatusObserver_ = std::move(observer);
  }
  void notifyDeviceLost(bool lost) override {
    if (deviceLostObserver_) deviceLostObserver_(lost);
  }
  void notifyPresentationStatus(bool occluded) override {
    if (presentationStatusObserver_) presentationStatusObserver_(occluded);
  }
  void setMaxFrameLatency(std::uint32_t latency) override {
    maxFrameLatency_ = effectiveMaxFrameLatency(latency);
  }
  std::uint32_t maxFrameLatency() const override { return maxFrameLatency_; }

  core::BufferHandle createBuffer(const core::BufferDesc& desc) override {
    std::lock_guard lock(queue_.mutex_);
    return queue_.pool().createBuffer(wmt_device_, desc);
  }
  core::TextureHandle createTexture(const core::TextureDesc& desc) override {
    core::TextureHandle handle{};
    {
      std::lock_guard lock(queue_.mutex_);
      handle = queue_.pool().createTexture(wmt_device_, limits_, desc);
    }
    if (handle && shouldInitializeTextureWithZero(desc)) {
      queue_.initializeTextureZero(handle);
    }
    return handle;
  }
  core::SurfaceHandle createSurface(const core::SurfaceDesc& desc) override {
    std::lock_guard lock(queue_.mutex_);
    return queue_.pool().createSurface(wmt_device_, limits_, desc);
  }
  core::SurfaceHandle createSurfaceForTexture(core::TextureHandle handle, std::uint32_t level,
                                              const core::SurfaceDesc& desc) override {
    std::lock_guard lock(queue_.mutex_);
    return queue_.pool().createSurfaceForTexture(handle, level, desc);
  }
  bool exportSharedBuffer(core::BufferHandle handle, SharedBufferBacking& out) override {
    std::lock_guard lock(queue_.mutex_);
    return queue_.pool().exportSharedBuffer(handle, out);
  }
  core::BufferHandle importSharedBuffer(const core::BufferDesc& desc,
                                        const SharedBufferBacking& backing) override {
    std::lock_guard lock(queue_.mutex_);
    return queue_.pool().importSharedBuffer(desc, backing);
  }
  bool exportSharedTexture(core::TextureHandle handle, SharedTextureBacking& out) override {
    std::lock_guard lock(queue_.mutex_);
    return queue_.pool().exportSharedTexture(handle, out);
  }
  core::TextureHandle importSharedTexture(const core::TextureDesc& desc,
                                          const SharedTextureBacking& backing) override {
    std::lock_guard lock(queue_.mutex_);
    return queue_.pool().importSharedTexture(desc, backing);
  }
  bool exportSharedSurface(core::SurfaceHandle handle, SharedSurfaceBacking& out) override {
    std::lock_guard lock(queue_.mutex_);
    return queue_.pool().exportSharedSurface(handle, out);
  }
  core::SurfaceHandle importSharedSurface(const core::SurfaceDesc& desc,
                                          const SharedSurfaceBacking& backing) override {
    std::lock_guard lock(queue_.mutex_);
    return queue_.pool().importSharedSurface(desc, backing);
  }
  void destroyBuffer(core::BufferHandle handle) override {
    std::lock_guard lock(queue_.mutex_);
    queue_.pool().markBufferDestroyAndGc(handle.value, queue_.completedSeqId_);
  }
  void destroyTexture(core::TextureHandle handle) override {
    std::lock_guard lock(queue_.mutex_);
    queue_.pool().markTextureDestroyAndGc(handle.value, queue_.completedSeqId_);
  }
  void destroySurface(core::SurfaceHandle handle) override {
    std::lock_guard lock(queue_.mutex_);
    queue_.pool().markSurfaceDestroyAndGc(handle.value, queue_.completedSeqId_);
  }
  void unmapBuffer(core::BufferHandle) override {}
  void uploadBufferData(core::BufferHandle handle, std::span<const std::uint8_t> bytes) override {
    if (!uploadArenaLockSplitEnabled()) {
      std::lock_guard lock(queue_.mutex_);
      queue_.pool().uploadBufferData(wmt_device_, handle.value, bytes.data(), bytes.size(),
                                     queue_.completedSeqId_);
      return;
    }
    UploadQueueLockScope lock(queue_.mutex_, UploadLockSite::QueueMutex,
                              UploadLockOperation::UploadData, UploadLockMode::Exclusive);
    queue_.pool().uploadBufferData(wmt_device_, handle.value, bytes.data(), bytes.size(),
                                   queue_.completedSeqId_);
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
    queue_.pool().uploadBufferDataRange(wmt_device_, handle.value, offset, rangeBytes,
                                        static_cast<std::size_t>(byteCount),
                                        /*completedSeqId=*/0u);
  }
  void uploadBufferDataSlice(core::BufferHandle handle, std::uint64_t offset,
                             std::span<const std::uint8_t> rangeBytes) override {
    queue_.pool().uploadBufferDataRange(wmt_device_, handle.value, offset,
                                        rangeBytes.empty() ? nullptr : rangeBytes.data(),
                                        rangeBytes.size(),
                                        /*completedSeqId=*/0u);
  }
  bool uploadBufferDataRanges(std::span<const core::BufferRangeUploadSpec> ranges,
                              std::span<const std::uint8_t> data) override {
    bool hasDiscard = false;
    for (const auto& r : ranges) {
      if ((r.flags & 1u) != 0u) {
        hasDiscard = true;
        break;
      }
    }
    const uint64_t completedSeqId = hasDiscard ? queue_.completedSeqIdAcquire() : 0u;
    return queue_.pool().uploadBufferDataRanges(
        wmt_device_, ranges, data.empty() ? nullptr : data.data(), data.size(), completedSeqId);
  }
  bool wrapSharedMemoryAsMetalBuffer(void* pageAlignedPtr, std::size_t byteLength,
                                     WrappedSharedRingBuffer& out) override {
    out = {};
    if (!wmt_device_ || !pageAlignedPtr || byteLength == 0u) {
      return false;
    }
    id<MTLDevice> mtlDev = metal_direct::mtlDevice(wmt_device_);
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
    auto refPtr = std::make_shared<WMT::Reference<WMT::Buffer>>(
        metal_direct::adoptNewRetained<WMT::Buffer>(buf));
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
    if (!wmt_device_ || byteLength == 0u) {
      return false;
    }
    id<MTLDevice> mtlDev = metal_direct::mtlDevice(wmt_device_);
    if (!mtlDev) {
      return false;
    }
    id<MTLBuffer> buf = [mtlDev newBufferWithLength:static_cast<NSUInteger>(byteLength)
                                            options:(MTLResourceStorageModeShared |
                                                     MTLResourceHazardTrackingModeUntracked)];
    if (!buf) {
      return false;
    }
    void* contents = [buf contents];
    if (!contents) {
      [buf release];
      return false;
    }
    [buf setLabel:@"dxmt9_shared_upload_ring_uma"];
    const std::uint64_t gpuAddr = static_cast<std::uint64_t>([buf gpuAddress]);
    auto refPtr = std::make_shared<WMT::Reference<WMT::Buffer>>(
        metal_direct::adoptNewRetained<WMT::Buffer>(buf));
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
  bool prepareOffloadedBufferDataRanges(
      std::span<const core::BufferRangeUploadSpec> ranges, const std::uint8_t* ringData,
      std::size_t ringCapacity, std::vector<direct_wire::DirectBufferUploadCopy>& outOffloadCopies,
      std::uint64_t& outOffloadBytes,
      std::vector<direct_wire::DirectBufferUploadOverride>* outOverrides = nullptr) override {
    bool hasDiscard = false;
    for (const auto& r : ranges) {
      if ((r.flags & 1u) != 0u) {
        hasDiscard = true;
        break;
      }
    }
    const uint64_t completedSeqId = hasDiscard ? queue_.completedSeqIdAcquire() : 0u;
    return queue_.pool().prepareOffloadedBufferDataRanges(
        wmt_device_, ranges, ringData, ringCapacity, completedSeqId, outOffloadCopies,
        outOffloadBytes, outOverrides);
  }
  bool enableDirectDynamicBufferRing(core::BufferHandle handle, std::uint32_t requestedSlabs,
                                     std::array<void*, 4>& outContents, std::uint32_t& outSlabCount,
                                     std::uint32_t& outSlabSize,
                                     std::uint32_t& outActiveSlab) override {
    return queue_.pool().enableDirectDynamicBufferRing(wmt_device_, handle.value, requestedSlabs,
                                                       outContents, outSlabCount, outSlabSize,
                                                       outActiveSlab);
  }
  bool bufferHasVersionedBacking(core::BufferHandle handle) override {
    return queue_.pool().bufferHasVersionedBacking(handle.value);
  }
  resources::ManagedBufferMutationLease rotateManagedBufferForMutation(
      core::BufferHandle handle) override {
    // Same lock shape as uploadBufferData: the queue mutex is taken only to
    // read `completedSeqId_`; the record mutation itself is serialized by the
    // buffer arena's unique lock.
    std::lock_guard lock(queue_.mutex_);
    return queue_.pool().rotateManagedBufferForMutation(wmt_device_, handle.value,
                                                        queue_.completedSeqId_);
  }
  resources::ManagedBufferMutationApplyResult applyManagedBufferMutation(
      core::BufferHandle handle, const resources::ManagedBufferMutationLease& lease,
      std::uint64_t offset, std::span<const std::uint8_t> bytes) override {
    // Deliberately WITHOUT the queue mutex: the apply reads and writes only
    // arena-protected record state (`shadow`, the leased ring entry's
    // `contents`) and needs no GPU watermark, and it runs on the replay
    // offload worker, which already holds the queue mutex for large stretches
    // of replay draw submission. The record cannot be reclaimed underneath it
    // because the task holds a `core::Buffer` retention (R-BACK-44.2a), which
    // is what keeps `destroyBuffer`/`destroyPending` unreachable.
    return queue_.pool().applyManagedBufferMutation(handle.value, lease, offset, bytes.data(),
                                                    bytes.size());
  }
  void* mapBuffer(core::BufferHandle handle, std::uint32_t flags) override {
    return queue_.mapBuffer(handle, flags);
  }
  void uploadTextureLevel(core::TextureHandle handle, std::uint32_t level, std::uint32_t width,
                          std::uint32_t height, std::uint32_t depth, std::uint32_t pitch,
                          std::uint32_t slicePitch, std::span<const std::uint8_t> bytes) override {
    queue_.uploadTextureLevel(handle, level, width, height, depth, pitch, slicePitch, bytes);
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
      std::vector<core::ChunkBufferBindingSnapshot>& snapshots) override {
    return queue_.pool().captureChunkBufferBindings(entries, snapshots);
  }
  bool dynamicBufferRenameEnabled() const noexcept override {
    return resources::dynamicBufferRenameEnabled();
  }
  void waitPresentOrdinalBoundary(std::uint64_t ordinal, std::uint32_t backBufferCount,
                                  bool displaySyncEnabled) override {
    queue_.waitPresentOrdinalBoundary(ordinal, maxFrameLatency_, backBufferCount,
                                      displaySyncEnabled);
  }
  void abortPresentOrdinalWaits() override { queue_.abortPresentOrdinalWaits(); }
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
  bool captureCanonicalD24X8Depth(core::SurfaceHandle source,
                                  core::CanonicalD24X8Depth& depth) override {
    return encoders::captureCanonicalD24X8Depth(queue_, queue_.pool(), wmt_device_, limits_, source,
                                                depth);
  }
  bool seedCanonicalD24X8Depth(core::SurfaceHandle destination,
                               const core::CanonicalD24X8Depth& depth) override {
    return encoders::seedCanonicalD24X8Depth(queue_, queue_.pool(), wmt_device_, limits_,
                                             destination, depth);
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
  WMT::Reference<WMT::Device> wmt_device_;
  WMTMetalVersion metalVersion_ = WMTMetalVersionMax;
  core::BackendLimits limits_{};
  DeviceCapabilities capabilities_{};
  core::BackendDevice::DeviceLostObserver deviceLostObserver_{};
  core::BackendDevice::PresentationStatusObserver presentationStatusObserver_{};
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
  // M6: log the already-probed capability snapshot once at init so bug
  // reports include device family + counter-sampling support without
  // requiring the reporter to enable trace logging.
  logCapabilities(device->capabilities());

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

}  // namespace dxmt9
