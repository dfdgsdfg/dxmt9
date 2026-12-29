/* src/d3d9/pe/d3d9_pe_exports.cpp — frontend-owned PE export shims.
 *
 * Object creation belongs to the D3D9 frontend layer. The win32 bridge stays
 * focused on PE/unix bootstrap and unixlib transport. */

#include "pe/device/d3d9_pe_exports.hpp"

#include "pe/abi/d3d9_pe.hpp"
#include "config/runtime_config.hpp"
#include "dxmt9/device_c.h"
#include "dxmt9_version.generated.h"
#include "log/log.hpp"
#include "wire/d3d9_sdk_version.hpp"

#include <atomic>
#include <cstdarg>
#include <cstring>
#include <mutex>

namespace {

std::atomic<int> d3dperfEventLevel{0};

void dxmt9PeDebugLog(const char* fmt, ...) {
  va_list args;
  va_start(args, fmt);
  dxmt9::util::vlogf(dxmt9::util::LogLevel::Debug, "dxmt9-pe", fmt, args);
  va_end(args);
}

void applyDpiAwarenessIfEnabled(const dxmt9::util::RuntimeConfig& cfg) noexcept {
  if (!cfg.dpiAware) {
    return;
  }
  HMODULE user32 = GetModuleHandleW(L"user32.dll");
  if (!user32) {
    user32 = LoadLibraryW(L"user32.dll");
  }
  if (!user32) {
    return;
  }
  using SetDpiAwarenessContextFn = BOOL(WINAPI*)(HANDLE);
  using SetDpiAwareFn = BOOL(WINAPI*)(void);
  if (auto fn = reinterpret_cast<SetDpiAwarenessContextFn>(
          reinterpret_cast<void*>(GetProcAddress(user32, "SetProcessDpiAwarenessContext")))) {
    // DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2 == (HANDLE)-4
    if (fn(reinterpret_cast<HANDLE>(static_cast<intptr_t>(-4)))) {
      return;
    }
  }
  if (auto fn = reinterpret_cast<SetDpiAwareFn>(
          reinterpret_cast<void*>(GetProcAddress(user32, "SetProcessDPIAware")))) {
    (void)fn();
  }
}

void initPeRuntimeOnce() noexcept {
  static std::once_flag once;
  std::call_once(once, []() noexcept {
    const auto& cfg = dxmt9::util::runtimeConfig();
    dxmt9::util::logf(
        dxmt9::util::LogLevel::Info, "dxmt9-pe", "dxmt9 version=%s exe=\"%s\" profile=%s detect=%s",
        DXMT9_VERSION_STR, cfg.exeBasename,
        cfg.detectedAppProfileName[0] != '\0' ? cfg.detectedAppProfileName
                                              : dxmt9::util::appProfileName(cfg.detectedAppProfile),
        dxmt9::util::appDetectSourceName(cfg.appDetectSource));
    applyDpiAwarenessIfEnabled(cfg);
    D9CRuntimeConfig wire{};
    wire.structSize = sizeof(D9CRuntimeConfig);
    wire.presentInterval = cfg.presentInterval;
    wire.maxFrameRate = cfg.maxFrameRate;
    wire.maxFrameLatency = cfg.maxFrameLatency;
    wire.customVendorId = cfg.customVendorId;
    wire.customDeviceId = cfg.customDeviceId;
    wire.maxAvailableMemoryMiB = cfg.maxAvailableMemoryMiB;
    wire.frameLimiterMode = cfg.frameLimiterMode;
    wire.hudDetail = cfg.hudDetail;
    wire.shaderModel = cfg.shaderModel;
    wire.handleAltTab = cfg.handleAltTab ? 1u : 0u;
    wire.hud = cfg.hud ? 1u : 0u;
    wire.hasCustomVendorId = cfg.hasCustomVendorId ? 1u : 0u;
    wire.hasCustomDeviceId = cfg.hasCustomDeviceId ? 1u : 0u;
    wire.hideNvidiaGpu = cfg.hideNvidiaGpu ? 1u : 0u;
    wire.hideAmdGpu = cfg.hideAmdGpu ? 1u : 0u;
    wire.hideIntelGpu = cfg.hideIntelGpu ? 1u : 0u;
    wire.dpiAware = cfg.dpiAware ? 1u : 0u;
    wire.deferSurfaceCreation = cfg.deferSurfaceCreation ? 1u : 0u;
    wire.clearShaderCache = cfg.clearShaderCache ? 1u : 0u;
    wire.borderless = cfg.borderless ? 1u : 0u;
    wire.retinaMode = cfg.retinaMode ? 1u : 0u;
    wire.supportDFFormats = cfg.supportDFFormats ? 1u : 0u;
    wire.samplerAnisotropy = cfg.samplerAnisotropy;
    wire.samplerLodBias = cfg.samplerLodBias;
    wire.metalFxSpatialFactor = cfg.metalFxSpatialFactor;
    wire.hdrPaperWhiteNits = cfg.hdrPaperWhiteNits;
    wire.hdrMaxNits = cfg.hdrMaxNits;
    wire.presentClockHz = cfg.presentClockHz;
    wire.clampNegativeLodBias = cfg.clampNegativeLodBias ? 1u : 0u;
    wire.metalFxSpatial = cfg.metalFxSpatial ? 1u : 0u;
    wire.hdr = cfg.hdr ? 1u : 0u;
    wire.asyncPresent = cfg.asyncPresent ? 1u : 0u;
    wire.lowLatencyPacer = cfg.lowLatencyPacer;
    wire.ignoreLockBounds = cfg.ignoreLockBounds ? 1u : 0u;
    wire.drawTimeUpload = cfg.drawTimeUpload ? 1u : 0u;
    wire.aliasSameSizeDepth = cfg.aliasSameSizeDepth ? 1u : 0u;
    wire.queryEventImmediate = cfg.queryEventImmediate ? 1u : 0u;
    wire.queryFlushImmediate = cfg.queryFlushImmediate ? 1u : 0u;
    wire.detectedAppProfile = cfg.detectedAppProfile;
    wire.appDetectSource = cfg.appDetectSource;
    wire.maxDisplayResolutions = cfg.maxDisplayResolutions;
    wire.textureMemoryMiB = cfg.textureMemoryMiB;
    wire.floatEmulation = cfg.floatEmulation;
    wire.lenientClear = cfg.lenientClear ? 1u : 0u;
    wire.countLosableResources = cfg.countLosableResources ? 1u : 0u;
    wire.deviceLossOnFocusLoss = cfg.deviceLossOnFocusLoss ? 1u : 0u;
    wire.allowDiscard = cfg.allowDiscard ? 1u : 0u;
    wire.allowDirectBufferMapping = cfg.allowDirectBufferMapping ? 1u : 0u;
    wire.modeCountCompatibility = cfg.modeCountCompatibility ? 1u : 0u;
    wire.memoryTrackTest = cfg.memoryTrackTest ? 1u : 0u;
    wire.disableA8RT = cfg.disableA8RT ? 1u : 0u;
    wire.supportX4R4G4B4 = cfg.supportX4R4G4B4 ? 1u : 0u;
    wire.cachedWriteOnlyBuffers = cfg.cachedWriteOnlyBuffers ? 1u : 0u;
    wire.forceSamplerTypeSpecConstants = cfg.forceSamplerTypeSpecConstants ? 1u : 0u;
    wire.extraFrontbuffer = cfg.extraFrontbuffer ? 1u : 0u;
    wire.asyncPresentDisplaySync = cfg.asyncPresentDisplaySync ? 1u : 0u;
    std::memcpy(wire.detectedAppProfileName, cfg.detectedAppProfileName,
                sizeof(wire.detectedAppProfileName));
    std::memcpy(wire.customDeviceDesc, cfg.customDeviceDesc, sizeof(wire.customDeviceDesc));
    std::memcpy(wire.customDriver, cfg.customDriver, sizeof(wire.customDriver));
    std::memcpy(wire.forceAspectRatio, cfg.forceAspectRatio, sizeof(wire.forceAspectRatio));
    std::memcpy(wire.exeBasename, cfg.exeBasename, sizeof(wire.exeBasename));
    wire.exeFileSize = cfg.exeFileSize;
    (void)dxmt9c_set_runtime_config(&wire);
  });
}

}  // namespace

extern "C" IDirect3D9* WINAPI dxmt9_pe_create9(UINT sdkVersion) {
  if (!dxmt9::core::isSupportedD3d9SdkVersion(sdkVersion)) {
    dxmt9PeDebugLog("create9: unsupported sdkVersion=0x%08x", static_cast<unsigned>(sdkVersion));
    return nullptr;
  }

  initPeRuntimeOnce();

  D9CFactory* factory = dxmt9c_factory_create();
  if (!factory) {
    dxmt9PeDebugLog("create9: factory create failed");
    return nullptr;
  }

  dxmt9PeDebugLog("create9: factory=%p", factory);
  auto* result = CreateFactoryImpl(factory);
  dxmt9PeDebugLog("create9: result=%p", result);
  return result;
}

extern "C" HRESULT WINAPI dxmt9_pe_create9_ex(UINT sdkVersion, IDirect3D9Ex** ppD3D) {
  if (!ppD3D) {
    return E_POINTER;
  }
  *ppD3D = nullptr;
  if (!dxmt9::core::isSupportedD3d9SdkVersion(sdkVersion)) {
    dxmt9PeDebugLog("create9_ex: unsupported sdkVersion=0x%08x", static_cast<unsigned>(sdkVersion));
    return D3DERR_INVALIDCALL;
  }

  initPeRuntimeOnce();

  D9CFactory* factory = dxmt9c_factory_create();
  if (!factory) {
    dxmt9PeDebugLog("create9_ex: factory create failed");
    return E_OUTOFMEMORY;
  }

  dxmt9PeDebugLog("create9_ex: factory=%p", factory);
  *ppD3D = CreateFactoryExImpl(factory);
  dxmt9PeDebugLog("create9_ex: result=%p", *ppD3D);
  return *ppD3D ? S_OK : E_OUTOFMEMORY;
}

extern "C" IDirect3D9* WINAPI dxmt9_pe_create9_on12(UINT sdkVersion, void* d3d9On12Args,
                                                    UINT d3d9On12ArgsCount) {
  (void)d3d9On12Args;
  (void)d3d9On12ArgsCount;

  IDirect3D9Ex* d3d9 = nullptr;
  const HRESULT hr = dxmt9_pe_create9_ex(sdkVersion, &d3d9);
  if (FAILED(hr)) {
    dxmt9PeDebugLog("create9_on12: create9_ex failed hr=0x%08x", static_cast<unsigned>(hr));
    return nullptr;
  }

  return static_cast<IDirect3D9*>(d3d9);
}

extern "C" HRESULT WINAPI dxmt9_pe_create9_on12_ex(UINT sdkVersion, void* d3d9On12Args,
                                                   UINT d3d9On12ArgsCount, IDirect3D9Ex** ppD3D) {
  (void)d3d9On12Args;
  (void)d3d9On12ArgsCount;
  return dxmt9_pe_create9_ex(sdkVersion, ppD3D);
}

extern "C" void WINAPI dxmt9_pe_psgp_error(void*, UINT, UINT) {}

extern "C" void WINAPI dxmt9_pe_psgp_sample_texture(void*, UINT, float (*const)[4], UINT,
                                                    float (*const)[4]) {}

extern "C" int WINAPI dxmt9_pe_perf_begin_event(D3DCOLOR, const WCHAR*) {
  return d3dperfEventLevel.fetch_add(1, std::memory_order_relaxed);
}

extern "C" int WINAPI dxmt9_pe_perf_end_event(void) {
  return d3dperfEventLevel.fetch_sub(1, std::memory_order_relaxed) - 1;
}

extern "C" DWORD WINAPI dxmt9_pe_perf_get_status(void) {
  return 0;
}

extern "C" BOOL WINAPI dxmt9_pe_perf_query_repeat_frame(void) {
  return FALSE;
}

extern "C" void WINAPI dxmt9_pe_perf_set_marker(D3DCOLOR, const WCHAR*) {}

extern "C" void WINAPI dxmt9_pe_perf_set_options(DWORD) {}

extern "C" void WINAPI dxmt9_pe_perf_set_region(D3DCOLOR, const WCHAR*) {}

extern "C" int WINAPI dxmt9_pe_debug_set_level(void) {
  return 0;
}

extern "C" void WINAPI dxmt9_pe_debug_set_mute(void) {}

extern "C" int WINAPI dxmt9_pe_enable_maximized_windowed_mode_shim(UINT) {
  return 0;
}
