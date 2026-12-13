#include "core_private.hpp"
#include "dxmt9/assert.hpp"
#include "dxmt9/core.hpp"
#include "metal/dxmt9_device.hpp"
#include "config/config.hpp"

#include <algorithm>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace dxmt9::core {

namespace {

std::optional<u32> parseEnvU32Auto(const char* name) {
  return dxmt9::util::getenvU32Auto(name);
}

std::string getenvString(const char* name) {
  return dxmt9::util::getenvString(name);
}

}  // namespace

Factory::Factory(std::shared_ptr<dxmt9::Device> device)
    : device_(std::move(device)), limits_(device_ ? device_->limits() : BackendLimits{}) {
  AdapterInfo adapter;
  adapter.ordinal = 0;
  adapter.name = getenvString("DXMT9_ADAPTER_NAME");
  if (adapter.name.empty()) {
    adapter.name = "NVIDIA GeForce 6800";
  }
  adapter.registryId = 1;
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
  AdapterIdentifier identifier;
  identifier.description = info->name;
  identifier.deviceName = "\\\\.\\DISPLAY1";
  identifier.driver = getenvString("DXMT9_ADAPTER_DRIVER");
  if (identifier.driver.empty()) {
    identifier.driver = "nvd3dum.dll";
  }
  identifier.driverVersion = info->registryId;
  identifier.vendorId = parseEnvU32Auto("DXMT9_ADAPTER_VENDOR_ID").value_or(0x10deu);
  identifier.deviceId = parseEnvU32Auto("DXMT9_ADAPTER_DEVICE_ID").value_or(0x0041u);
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
  return makeAdapterModes(format, limits_);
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
  if (windowed) {
    if (!isDisplayModeFormat(adapterFormat) || !isDisplayModeFormat(backBufferFormat)) {
      return D3DERR_NOTAVAILABLE;
    }
  } else {
    if (!isDisplayModeFormat(adapterFormat) || !isDisplayModeFormat(backBufferFormat)) {
      return D3DERR_NOTAVAILABLE;
    }
    if (adapterFormat != backBufferFormat) {
      return D3DERR_NOTAVAILABLE;
    }
    if (enumAdapterModes(adapterIndex, backBufferFormat).empty()) {
      return D3DERR_NOTAVAILABLE;
    }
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
      parseEnvU32Auto("DXMT9_ADAPTER_VENDOR_ID").value_or(0x10deu) == 0x10deu) {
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
  if (!formatSupportsUsage(format, UsageRenderTarget, limits_) &&
      !formatSupportsUsage(format, UsageDepthStencil, limits_)) {
    return D3DERR_NOTAVAILABLE;
  }
  return D3D_OK;
}

std::shared_ptr<Device> Factory::createDevice(size_t adapterIndex, const PresentParameters& params,
                                              u32 behaviorFlags) {
  if (validatePresentParameters(params, false) != D3D_OK) {
    return {};
  }
  return createDeviceValidated(adapterIndex, params, behaviorFlags, false);
}

std::shared_ptr<Device> Factory::createDeviceEx(size_t adapterIndex,
                                                const PresentParameters& params,
                                                const DisplayModeEx* fullscreenMode,
                                                u32 behaviorFlags) {
  if (const auto hr = validatePresentParameters(params, true); hr != D3D_OK) {
    return {};
  }
  if (const auto hr = validateFullscreenModeRelation(params, fullscreenMode); hr != D3D_OK) {
    return {};
  }
  return createDeviceValidated(adapterIndex, applyFullscreenMode(params, fullscreenMode),
                               behaviorFlags, true);
}

std::shared_ptr<Device> Factory::createDeviceValidated(size_t adapterIndex,
                                                       const PresentParameters& params,
                                                       u32 behaviorFlags, bool extendedDevice) {
  if (adapterIndex >= adapters_.size()) {
    return {};
  }
  const auto& adapterInfo = adapters_[adapterIndex];
  const auto normalized = normalizePresentParameters(adapterInfo, params);
  const auto fullscreenAdapterFormat =
      normalized.windowed ? adapterInfo.displayMode.format : normalized.backBufferFormat;
  if (checkDeviceType(adapterIndex, DeviceType::Hal, fullscreenAdapterFormat,
                      normalized.backBufferFormat, normalized.windowed) != D3D_OK) {
    return {};
  }
  if (!normalized.windowed) {
    const auto modes = enumAdapterModes(adapterIndex, normalized.backBufferFormat);
    const auto match = std::find_if(modes.begin(), modes.end(), [&](const DisplayMode& mode) {
      return mode.width == normalized.backBufferWidth && mode.height == normalized.backBufferHeight;
    });
    if (match == modes.end()) {
      return {};
    }
  }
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
  return device;
}

}  // namespace dxmt9::core
