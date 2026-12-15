#pragma once

#include "dxmt9/core.hpp"
#include "config/runtime_config.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace dxmt9::core {

struct ResolvedAdapterIdentity {
  u32 vendorId = 0x10deu;
  u32 deviceId = 0x0041u;
  std::string description;
  std::string driver;
};

ResolvedAdapterIdentity resolveAdapterIdentity(const util::RuntimeConfig& cfg);
void applyShaderModelCap(DeviceCaps& caps, std::uint8_t shaderModel) noexcept;
std::vector<DisplayMode> filterModesByAspectRatio(const std::vector<DisplayMode>& modes,
                                                  std::string_view ratioSpec,
                                                  const DisplayMode& desktopFallback);

bool isDisplayModeFormat(Format format);
std::vector<DisplayMode> makeAdapterModes(Format format, const BackendLimits& limits);
PresentParameters normalizePresentParameters(const AdapterInfo& adapter, PresentParameters params);
bool supportsFullscreenTarget(const PresentParameters& params, const BackendLimits& limits);
HResult validatePresentParameters(const PresentParameters& params, bool extended);
HResult validateFullscreenModeRelation(const PresentParameters& params,
                                       const DisplayModeEx* fullscreenMode);
PresentParameters applyFullscreenMode(PresentParameters params,
                                      const DisplayModeEx* fullscreenMode);
SwapDesc makeSwapDesc(const PresentParameters& params);

}  // namespace dxmt9::core
