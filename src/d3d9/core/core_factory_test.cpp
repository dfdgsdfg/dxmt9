#include "core_private.hpp"
#include "dxmt9/core.hpp"
#include "metal/dxmt9_device.hpp"

#include <memory>
#include <utility>

namespace dxmt9::core {

// Test-only Factory/Stub helpers evicted from winemetal_dxmt9.so into
// dxmt9_frontend_core_test_lib so production Unix builds carry zero mock or
// null backend wrappers.

namespace {

struct NullBackendDevice final : BackendDevice {
  BufferHandle createBuffer(const BufferDesc&) override { return Handle{++next_}; }
  TextureHandle createTexture(const TextureDesc&) override { return Handle{++next_}; }
  void destroyBuffer(BufferHandle) override {}
  void destroyTexture(TextureHandle) override {}
  void submitClear(const ClearDesc&) override {}
  void present(const SwapDesc&) override {}

private:
  u64 next_ = 1000;
};

class StubDxmt9Device final : public dxmt9::Device {
public:
  StubDxmt9Device(BackendLimits limits, std::shared_ptr<BackendDevice> backend)
      : limits_(limits),
        queue_(WMT::Device{NULL_OBJECT_HANDLE}, limits_),
        backend_(std::move(backend)) {}
  WMT::Device wmtDevice() override { return WMT::Device{NULL_OBJECT_HANDLE}; }
  dxmt9::CommandQueue& queue() override { return queue_; }
  dxmt9::direct_wire::DirectEncodeQueue* directEncodeQueue() noexcept override {
    return &queue_.directEncodeQueue();
  }
  const BackendLimits& limits() const override { return limits_; }

  void setDeviceLostObserver(BackendDevice::DeviceLostObserver observer) override {
    if (backend_) backend_->setDeviceLostObserver(std::move(observer));
  }
  void setPresentationStatusObserver(BackendDevice::PresentationStatusObserver observer) override {
    if (backend_) backend_->setPresentationStatusObserver(std::move(observer));
  }
  void setMaxFrameLatency(std::uint32_t latency) override {
    if (backend_) backend_->setMaxFrameLatency(latency);
  }

  BufferHandle createBuffer(const BufferDesc& desc) override {
    return backend_ ? backend_->createBuffer(desc) : BufferHandle{};
  }
  TextureHandle createTexture(const TextureDesc& desc) override {
    return backend_ ? backend_->createTexture(desc) : TextureHandle{};
  }
  SurfaceHandle createSurface(const SurfaceDesc& desc) override {
    return backend_ ? backend_->createSurface(desc) : SurfaceHandle{};
  }
  SurfaceHandle createSurfaceForTexture(TextureHandle handle, std::uint32_t level,
                                        const SurfaceDesc& desc) override {
    return backend_ ? backend_->createSurfaceForTexture(handle, level, desc) : SurfaceHandle{};
  }
  void destroyBuffer(BufferHandle handle) override {
    if (backend_) backend_->destroyBuffer(handle);
  }
  void destroyTexture(TextureHandle handle) override {
    if (backend_) backend_->destroyTexture(handle);
  }
  void destroySurface(SurfaceHandle handle) override {
    if (backend_) backend_->destroySurface(handle);
  }
  void* mapBuffer(BufferHandle handle, std::uint32_t flags) override {
    return backend_ ? backend_->mapBuffer(handle, flags) : nullptr;
  }
  void unmapBuffer(BufferHandle handle) override {
    if (backend_) backend_->unmapBuffer(handle);
  }
  void uploadBufferData(BufferHandle handle, std::span<const std::uint8_t> bytes) override {
    if (backend_) backend_->uploadBufferData(handle, bytes);
  }
  void uploadBufferDataRange(BufferHandle handle, std::span<const std::uint8_t> fullBytes,
                             std::uint64_t offset, std::uint64_t byteCount) override {
    if (backend_) backend_->uploadBufferDataRange(handle, fullBytes, offset, byteCount);
  }
  void uploadBufferDataSlice(BufferHandle handle, std::uint64_t offset,
                             std::span<const std::uint8_t> rangeBytes) override {
    if (backend_) backend_->uploadBufferDataSlice(handle, offset, rangeBytes);
  }
  bool uploadBufferDataRanges(std::span<const BufferRangeUploadSpec> ranges,
                              std::span<const std::uint8_t> data) override {
    if (backend_) return backend_->uploadBufferDataRanges(ranges, data);
    return true;
  }
  void uploadTextureLevel(TextureHandle handle, std::uint32_t level, std::uint32_t w,
                          std::uint32_t h, std::uint32_t depth, std::uint32_t pitch,
                          std::uint32_t slicePitch, std::span<const std::uint8_t> bytes) override {
    if (backend_)
      backend_->uploadTextureLevel(handle, level, w, h, depth, pitch, slicePitch, bytes);
  }
  bool supportsManagedTextureMirrorRelease() const noexcept override {
    return backend_ && backend_->supportsManagedTextureMirrorRelease();
  }
  bool readbackManagedTextureLevel(TextureHandle handle, std::uint32_t level, std::uint32_t w,
                                   std::uint32_t h, std::uint32_t depth, std::uint32_t pitch,
                                   std::uint32_t slicePitch, std::span<std::uint8_t> dst) override {
    return backend_ && backend_->readbackManagedTextureLevel(handle, level, w, h, depth, pitch,
                                                             slicePitch, dst);
  }
  void submitClear(const ClearDesc& desc) override {
    if (backend_) backend_->submitClear(desc);
  }
  void submitSurfaceCopy(const SurfaceCopyDesc& desc) override {
    if (backend_) backend_->submitSurfaceCopy(desc);
  }
  void submitStretchRect(const StretchRectDesc& desc) override {
    if (backend_) backend_->submitStretchRect(desc);
  }
  void submitReadback(const ReadbackDesc& desc) override {
    if (backend_) backend_->submitReadback(desc);
  }
  void submitColorFill(const ColorFillDesc& desc) override {
    if (backend_) backend_->submitColorFill(desc);
  }
  void submitDepthResolve(const DepthResolveDesc& desc) override {
    if (backend_) backend_->submitDepthResolve(desc);
  }
  HResult generateTextureMipSublevels(TextureHandle handle) override {
    if (backend_) backend_->submitGenerateMipmaps(GenerateMipmapsDesc{.texture = handle});
    return D3D_OK;
  }
  void present(const SwapDesc& desc) override {
    if (backend_) backend_->present(desc);
  }
  void flush() override {
    if (backend_) backend_->flush();
  }
  HResult waitForVBlank(const SwapDesc& desc) override {
    return backend_ ? backend_->waitForVBlank(desc) : HResult{0};
  }
  bool readbackSurface(const ReadbackDesc& desc, ReadbackPixels& pixels) override {
    return backend_ && backend_->readbackSurface(desc, pixels);
  }

private:
  BackendLimits limits_{};
  dxmt9::CommandQueue queue_;
  std::shared_ptr<BackendDevice> backend_;
};

std::shared_ptr<dxmt9::Device> bootstrapDeviceForTests(BackendLimits limits) {
  auto wmtDevice = WMT::CopyDefaultDevice();
  if (wmtDevice) {
    dxmt9::DEVICE_DESC desc{};
    desc.device = WMT::Device{wmtDevice};
    desc.limits = limits;
    if (auto upper = dxmt9::CreateDXMT9Device(desc)) {
      return std::shared_ptr<dxmt9::Device>(std::move(upper));
    }
  }
  return std::make_shared<StubDxmt9Device>(limits, std::make_shared<NullBackendDevice>());
}

}  // namespace

std::shared_ptr<dxmt9::Device> makeStubDxmt9Device(BackendLimits limits,
                                                   std::shared_ptr<BackendDevice> backend) {
  if (!backend) {
    backend = std::make_shared<NullBackendDevice>();
  }
  return std::make_shared<StubDxmt9Device>(limits, std::move(backend));
}

Factory::Factory(BackendLimits limits, std::shared_ptr<BackendDevice> backend)
    : Factory(makeStubDxmt9Device(
          limits, backend ? std::move(backend) : std::make_shared<NullBackendDevice>())) {}

Factory::Factory(BackendLimits limits) : Factory(bootstrapDeviceForTests(limits)) {}

}  // namespace dxmt9::core
