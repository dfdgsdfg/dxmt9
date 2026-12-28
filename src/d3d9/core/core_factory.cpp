#include "core_private.hpp"
#include "dxmt9/assert.hpp"
#include "dxmt9/core.hpp"
#include "metal/runtime/dxmt9_device.hpp"
#include "config/config.hpp"
#include "config/runtime_config.hpp"

#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace dxmt9::core {

ResolvedAdapterIdentity resolveAdapterIdentity(const util::RuntimeConfig& cfg) {
  ResolvedAdapterIdentity out{};
  out.vendorId = 0x10deu;
  out.deviceId = 0x06c0u;
  out.description = "NVIDIA GeForce GTX 480";
  out.driver = "nvd3dum.dll";

  if (cfg.hideNvidiaGpu) {
    out.vendorId = 0x1002u;
    out.deviceId = 0x67dfu;
    out.description = "AMD Radeon RX 480";
    out.driver = "aticfx32.dll";
  }

  if (cfg.hasCustomVendorId) {
    out.vendorId = cfg.customVendorId;
  }
  if (cfg.hasCustomDeviceId) {
    out.deviceId = cfg.customDeviceId;
  }
  if (cfg.customDeviceDesc[0] != '\0') {
    out.description = cfg.customDeviceDesc;
  }
  if (cfg.customDriver[0] != '\0') {
    out.driver = cfg.customDriver;
  }

  if (cfg.hideAmdGpu && !cfg.hasCustomVendorId && out.vendorId == 0x1002u) {
    out.vendorId = 0x10deu;
    out.deviceId = cfg.hasCustomDeviceId ? cfg.customDeviceId : 0x06c0u;
    if (cfg.customDeviceDesc[0] == '\0') out.description = "NVIDIA GeForce GTX 480";
    if (cfg.customDriver[0] == '\0') out.driver = "nvd3dum.dll";
  }
  if (cfg.hideIntelGpu && !cfg.hasCustomVendorId && out.vendorId == 0x8086u) {
    out.vendorId = 0x1002u;
    out.deviceId = cfg.hasCustomDeviceId ? cfg.customDeviceId : 0x67dfu;
    if (cfg.customDeviceDesc[0] == '\0') out.description = "AMD Radeon RX 480";
    if (cfg.customDriver[0] == '\0') out.driver = "aticfx32.dll";
  }
  return out;
}

Factory::Factory(std::shared_ptr<dxmt9::Device> device)
    : device_(std::move(device)), limits_(device_ ? device_->limits() : BackendLimits{}) {
  const auto identity = resolveAdapterIdentity(util::runtimeConfig());
  AdapterInfo adapter;
  adapter.ordinal = 0;
  adapter.name = identity.description;
  adapter.registryId = (device_ && device_->registryId() != 0u) ? device_->registryId() : 1u;
  adapter.displayId = 1;
  adapter.displayMode = {1920, 1080, 60, Format::A8R8G8B8};
  adapters_.push_back(std::move(adapter));
  adapterCaps_.push_back(makeDefaultCaps(limits_));
}

const AdapterInfo* Factory::tryAdapter(size_t index) const noexcept {
  return index < adapters_.size() ? &adapters_[index] : nullptr;
}

const DeviceCaps* Factory::tryCaps(size_t index) const noexcept {
  return index < adapterCaps_.size() ? &adapterCaps_[index] : nullptr;
}

const AdapterInfo& Factory::adapter(size_t index) const noexcept {
  DXMT9_ASSERT(index < adapters_.size());
  return adapters_[index < adapters_.size() ? index : 0u];
}

const DeviceCaps& Factory::caps(size_t index) const noexcept {
  DXMT9_ASSERT(index < adapterCaps_.size());
  return adapterCaps_[index < adapterCaps_.size() ? index : 0u];
}

namespace {

// FNV-1a 64-bit hash. Deterministic, byte-stable, no dependency on
// time / RNG / hardware state. Used to derive D3DADAPTER_IDENTIFIER9
// ::DeviceIdentifier from (vendorId, deviceId, description) per the
// gap.md §C.9 fix (R-CAPS-DEVICE-IDENTIFIER). Two consecutive calls
// produce byte-equal output; two distinct adapters produce different
// output with FNV-quality collision resistance (sufficient for an
// installation fingerprint — these are not security tokens).
constexpr u64 kFnvOffsetBasis = 14695981039346656037ull;
constexpr u64 kFnvPrime = 1099511628211ull;

u64 fnv1a64(u64 seed, const void* data, std::size_t bytes) {
  const auto* p = static_cast<const u8*>(data);
  for (std::size_t i = 0; i < bytes; ++i) {
    seed ^= static_cast<u64>(p[i]);
    seed *= kFnvPrime;
  }
  return seed;
}

// Pack two FNV-1a 64-bit digests into the 16-byte GUID layout. The
// two hash inputs are kept disjoint (different seeds + length tag) so
// the high and low halves of the GUID do not collide for adapters
// that differ only in description length.
std::array<u8, 16> makeAdapterDeviceIdentifier(u32 vendorId, u32 deviceId,
                                               const std::string& description) {
  u64 lo = kFnvOffsetBasis;
  lo = fnv1a64(lo, &vendorId, sizeof(vendorId));
  lo = fnv1a64(lo, &deviceId, sizeof(deviceId));
  lo = fnv1a64(lo, description.data(), description.size());

  // Independent digest seeded with a different basis + length tag so
  // the upper 8 bytes are not a trivial transform of the lower 8.
  constexpr u64 kSecondaryBasis = 0x9e3779b97f4a7c15ull;
  const u64 descLen = static_cast<u64>(description.size());
  u64 hi = kSecondaryBasis;
  hi = fnv1a64(hi, &descLen, sizeof(descLen));
  hi = fnv1a64(hi, &deviceId, sizeof(deviceId));
  hi = fnv1a64(hi, &vendorId, sizeof(vendorId));
  hi = fnv1a64(hi, description.data(), description.size());

  std::array<u8, 16> bytes{};
  for (std::size_t i = 0; i < 8; ++i) {
    bytes[i] = static_cast<u8>((lo >> (i * 8)) & 0xffu);
    bytes[i + 8] = static_cast<u8>((hi >> (i * 8)) & 0xffu);
  }
  return bytes;
}

}  // namespace

AdapterIdentifier Factory::getAdapterIdentifier(size_t index) const {
  const auto* info = tryAdapter(index);
  if (!info) {
    return {};
  }
  const auto identity = resolveAdapterIdentity(util::runtimeConfig());
  AdapterIdentifier identifier;
  identifier.description = identity.description;
  identifier.deviceName = "\\\\.\\DISPLAY1";
  identifier.driver = identity.driver;
  identifier.driverVersion = info->registryId;
  identifier.vendorId = identity.vendorId;
  identifier.deviceId = identity.deviceId;
  identifier.subSysId = 0;
  identifier.revision = 0;
  identifier.monitor = info->displayId;
  // gap.md §C.9: derive a byte-stable per-adapter GUID so apps that
  // use D3DADAPTER_IDENTIFIER9::DeviceIdentifier as an installation
  // fingerprint do not see the all-zero GUID and refuse to launch.
  identifier.deviceIdentifier =
      makeAdapterDeviceIdentifier(identifier.vendorId, identifier.deviceId, identifier.description);
  // Apple Silicon GPUs are not WHQL-certified; D3D9 spec permits 0.
  identifier.whqlLevel = 0;
  return identifier;
}

std::vector<DisplayMode> Factory::enumAdapterModes(size_t index, Format format) const {
  if (index >= adapters_.size()) {
    return {};
  }
  auto modes = makeAdapterModes(format, limits_);
  DisplayMode desktopFallback = adapters_[index].displayMode;
  desktopFallback.format = format;
  return filterModesByAspectRatio(modes, util::runtimeConfig().forceAspectRatio, desktopFallback);
}

DisplayMode Factory::getAdapterDisplayMode(size_t index) const {
  const auto* info = tryAdapter(index);
  return info ? info->displayMode : DisplayMode{};
}

u32 Factory::getAdapterMonitor(size_t index) const {
  const auto* info = tryAdapter(index);
  return info ? info->displayId : 0u;
}

HRESULT Factory::checkDeviceType(size_t adapterIndex, DeviceType deviceType, Format adapterFormat,
                                 Format backBufferFormat, bool windowed) const {
  if (adapterIndex >= adapters_.size()) {
    return D3DERR_INVALIDCALL;
  }
  if (deviceType != DeviceType::Hal) {
    return D3DERR_NOTAVAILABLE;
  }
  if (!isDisplayModeFormat(adapterFormat) || !isDisplayModeFormat(backBufferFormat)) {
    return D3DERR_NOTAVAILABLE;
  }
  if (!windowed && adapterFormat != backBufferFormat &&
      !(adapterFormat == Format::X8R8G8B8 && backBufferFormat == Format::A8R8G8B8)) {
    return D3DERR_NOTAVAILABLE;
  }
  if (!formatSupportsUsage(adapterFormat, UsageRenderTarget, limits_) ||
      !formatSupportsUsage(backBufferFormat, UsageRenderTarget, limits_)) {
    return D3DERR_NOTAVAILABLE;
  }
  return D3D_OK;
}

HRESULT Factory::checkDeviceFormat(size_t adapterIndex, Format format, u32 usage) const {
  if (adapterIndex >= adapters_.size()) {
    return D3DERR_INVALIDCALL;
  }
  // Align with NVIDIA D3D9 hardware / D9VK (`m_dfSupport = !isNvidia`):
  // NVIDIA GPUs expose D24X8/D24S8/D16 hardware shadow PCF instead of ATI's
  // DF16/DF24 pseudo-formats. Non-NVIDIA adapters (e.g. AMD via
  // DXMT9_ADAPTER_VENDOR_ID=0x1002) continue to expose DF16/DF24.
  if ((format == Format::DF16 || format == Format::DF24) &&
      (!util::runtimeConfig().supportDFFormats ||
       resolveAdapterIdentity(util::runtimeConfig()).vendorId == 0x10deu)) {
    return D3DERR_NOTAVAILABLE;
  }
  if (format == Format::X4R4G4B4 && !util::runtimeConfig().supportX4R4G4B4) {
    return D3DERR_NOTAVAILABLE;
  }
  if ((usage & UsageAutoGenMipmap) != 0u) {
    if (formatSupportsUsage(format, usage, limits_)) {
      return D3D_OK;
    }
    if (!isYuvFormat(format) && format != Format::NullRt &&
        formatSupportsUsage(format, usage & ~UsageAutoGenMipmap, limits_)) {
      return D3DOK_NOAUTOGEN;
    }
    return D3DERR_NOTAVAILABLE;
  }
  return formatSupportsUsage(format, usage, limits_) ? D3D_OK : D3DERR_NOTAVAILABLE;
}

HRESULT Factory::checkDeviceMultiSampleType(size_t adapterIndex, Format format,
                                            MultiSampleType type) const {
  if (adapterIndex >= adapters_.size()) {
    return D3DERR_INVALIDCALL;
  }

  if (type == MultiSampleType::None) {
    return D3D_OK;
  }

  const auto supportsCount = [this](u32 count) {
    switch (count) {
      case 2:
        return limits_.supportsSampleCount2;
      case 4:
        return limits_.supportsSampleCount4;
      case 8:
        return limits_.supportsSampleCount8;
      default:
        return false;
    }
  };

  const u32 count = dxmt9::core::sampleCount(type);
  if (!supportsCount(count)) {
    return D3DERR_NOTAVAILABLE;
  }
  // A31: ATI DF16/DF24 pseudo-formats are single-sample depth textures only.
  if (format == Format::DF16 || format == Format::DF24) {
    return D3DERR_NOTAVAILABLE;
  }
  if (!formatSupportsUsage(format, UsageRenderTarget, limits_) &&
      !formatSupportsUsage(format, UsageDepthStencil, limits_)) {
    return D3DERR_NOTAVAILABLE;
  }
  return D3D_OK;
}

std::shared_ptr<Device> Factory::createDevice(size_t adapterIndex, const PresentParameters& params,
                                              u32 behaviorFlags) {
  HRESULT hr = D3D_OK;
  return createDeviceWithStatus(adapterIndex, params, nullptr, behaviorFlags, false, hr);
}

std::shared_ptr<Device> Factory::createDeviceEx(size_t adapterIndex,
                                                const PresentParameters& params,
                                                const DisplayModeEx* fullscreenMode,
                                                u32 behaviorFlags) {
  HRESULT hr = D3D_OK;
  return createDeviceWithStatus(adapterIndex, params, fullscreenMode, behaviorFlags, true, hr);
}

std::shared_ptr<Device> Factory::createDeviceWithStatus(size_t adapterIndex,
                                                        const PresentParameters& params,
                                                        const DisplayModeEx* fullscreenMode,
                                                        u32 behaviorFlags, bool extendedDevice,
                                                        HRESULT& outHr) {
  if (const auto hr = validatePresentParameters(params, extendedDevice); hr != D3D_OK) {
    outHr = hr;
    return {};
  }
  if (extendedDevice) {
    if (const auto hr = validateFullscreenModeRelation(params, fullscreenMode); hr != D3D_OK) {
      outHr = hr;
      return {};
    }
  }
  const auto effectiveParams =
      extendedDevice ? applyFullscreenMode(params, fullscreenMode) : params;
  return createDeviceValidated(adapterIndex, effectiveParams, behaviorFlags, extendedDevice,
                               &outHr);
}

std::shared_ptr<Device> Factory::createDeviceValidated(size_t adapterIndex,
                                                       const PresentParameters& params,
                                                       u32 behaviorFlags, bool extendedDevice,
                                                       HRESULT* outHr) {
  auto fail = [&](HRESULT hr) -> std::shared_ptr<Device> {
    if (outHr) *outHr = hr;
    return {};
  };
  if (adapterIndex >= adapters_.size()) {
    return fail(D3DERR_INVALIDCALL);
  }
  const auto& adapterInfo = adapters_[adapterIndex];
  const auto normalized = normalizePresentParameters(adapterInfo, params);
  const auto fullscreenAdapterFormat =
      normalized.windowed ? adapterInfo.displayMode.format : normalized.backBufferFormat;
  if (const HRESULT typeHr = checkDeviceType(adapterIndex, DeviceType::Hal, fullscreenAdapterFormat,
                                             normalized.backBufferFormat, normalized.windowed);
      typeHr != D3D_OK) {
    return fail(typeHr);
  }
  // Wine mode membership belongs to PE. The provider only knows renderable extents.
  if (!supportsFullscreenTarget(normalized, limits_)) return fail(D3DERR_INVALIDCALL);
  auto device = std::shared_ptr<Device>(
      new Device(adapterInfo, limits_, normalized, behaviorFlags, device_, extendedDevice));
  device->initializeDefaultSwapChain();
  if (device_) {
    std::weak_ptr<Device> weak = device;
    device_->setDeviceLostObserver([weak](bool lost) {
      if (auto locked = weak.lock()) {
        locked->setDeviceLost(lost);
      }
    });
    device_->setPresentationStatusObserver([weak](bool occluded) {
      if (auto locked = weak.lock()) {
        locked->setPresentOccluded(occluded);
      }
    });
    device_->setMaxFrameLatency(device->maximumFrameLatency());
  }
  if (outHr) *outHr = D3D_OK;
  return device;
}

}  // namespace dxmt9::core
