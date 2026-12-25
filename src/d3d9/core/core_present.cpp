#include "core_private.hpp"
#include "dxmt9/core.hpp"
#include "config/config.hpp"
#include "wire/generated/d3d9_present_params_tables.generated.hpp"

#include <algorithm>
#include <array>

namespace dxmt9::core {

PresentParameters normalizePresentParameters(const AdapterInfo& adapter, PresentParameters params) {
  if (dxmt9::util::getenvFlag("DXMT9_FORCE_WINDOWED")) {
    params.windowed = true;
  }
  params.backBufferCount = dxmt9::d3d9::generated::normalizeBackBufferCount(params.backBufferCount);
  if (params.backBufferFormat == Format::Unknown) {
    params.backBufferFormat = adapter.displayMode.format;
  }
  if (!params.windowed) {
    if (params.backBufferWidth == 0) {
      params.backBufferWidth = adapter.displayMode.width;
    }
    if (params.backBufferHeight == 0) {
      params.backBufferHeight = adapter.displayMode.height;
    }
  } else {
    params.backBufferWidth = std::max(1u, params.backBufferWidth);
    params.backBufferHeight = std::max(1u, params.backBufferHeight);
  }
  return params;
}

bool supportsFullscreenTarget(const PresentParameters& params, const BackendLimits& limits) {
  return params.windowed ||
         (params.backBufferWidth && params.backBufferWidth <= limits.maxTextureSize &&
          params.backBufferHeight && params.backBufferHeight <= limits.maxTextureSize &&
          isDisplayModeFormat(params.backBufferFormat) &&
          formatSupportsUsage(params.backBufferFormat, UsageRenderTarget, limits));
}

bool isValidPresentationInterval(PresentInterval interval) {
  switch (interval) {
    case PresentInterval::Immediate:
    case PresentInterval::Default:
    case PresentInterval::Two:
      return true;
  }
  return false;
}

HResult validatePresentParameters(const PresentParameters& params, bool extended) {
  if (!isValidPresentationInterval(params.presentationInterval)) {
    return D3DERR_INVALIDCALL;
  }
  const std::uint32_t d3dMultiSampleType = params.multiSampleType == MultiSampleType::None
                                               ? 0u
                                               : static_cast<std::uint32_t>(params.multiSampleType);
  const auto res = dxmt9::d3d9::generated::validatePresentParameters(
      params.swapEffect, params.backBufferCount, params.presentationIntervalRaw, d3dMultiSampleType,
      params.multiSampleQuality, extended);
  return res == dxmt9::d3d9::generated::PresentValidationResult::Ok ? D3D_OK : D3DERR_INVALIDCALL;
}

HResult validateFullscreenModeRelation(const PresentParameters& params,
                                       const DisplayModeEx* fullscreenMode) {
  const bool valid = dxmt9::d3d9::generated::validateResetExMode(
      params.windowed, fullscreenMode != nullptr, 0u, 0u,
      fullscreenMode ? fullscreenMode->width : 0u, fullscreenMode ? fullscreenMode->height : 0u,
      params.backBufferWidth, params.backBufferHeight);
  return valid ? D3D_OK : D3DERR_INVALIDCALL;
}

PresentParameters applyFullscreenMode(PresentParameters params,
                                      const DisplayModeEx* fullscreenMode) {
  if (!fullscreenMode) {
    return params;
  }
  params.windowed = false;
  if (fullscreenMode->width != 0) {
    params.backBufferWidth = fullscreenMode->width;
  }
  if (fullscreenMode->height != 0) {
    params.backBufferHeight = fullscreenMode->height;
  }
  if (params.backBufferFormat == Format::Unknown && fullscreenMode->format != Format::Unknown) {
    params.backBufferFormat = fullscreenMode->format;
  }
  if (fullscreenMode->refreshRate) params.fullScreenRefreshRateInHz = fullscreenMode->refreshRate;
  return params;
}

SwapDesc makeSwapDesc(const PresentParameters& params) {
  SwapDesc desc;
  desc.window = params.deviceWindow;
  desc.width = params.backBufferWidth;
  desc.height = params.backBufferHeight;
  desc.format = params.backBufferFormat;
  desc.interval = params.presentationInterval;
  desc.windowed = params.windowed;
  desc.backBufferCount = std::max(1u, params.backBufferCount);
  desc.displaySyncEnabled = params.presentationInterval != PresentInterval::Immediate;
  desc.multiSampleType = params.multiSampleType;
  return desc;
}

}  // namespace dxmt9::core
