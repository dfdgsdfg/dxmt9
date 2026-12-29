#include "dxmt9/core_low4gb_backing.hpp"
#include "tracing/dxmt9_trace_bindings.hpp"
#include "provider/ingress/device_c_provider.hpp"
#include "provider/ingress/device_c_direct_wire_ingress.hpp"

#include "metal/runtime/dxmt9_device.hpp"
#include "perf/dxmt9_perf_counters.hpp"
#include "config/runtime_config.hpp"
#include "log/log.hpp"
#include "util_string.hpp"

#include <cstring>
#if defined(__APPLE__)
#include <sys/sysctl.h>
#endif
#include <mutex>
#include <new>

using namespace dxmt9::d3d9::devicec;

namespace {

void registerLow4GBTextureBackingOpsOnce() noexcept {
  static std::once_flag once;
  std::call_once(once, []() noexcept {
    dxmt9::core::setLow4GBBackingOps(dxmt9::core::Low4GBBackingOps{
        .acquire = [](std::size_t bytes, dxmt9::core::Low4GBBackingBlock& out) noexcept -> bool {
          const auto alloc = allocateLow4GB(bytes);
          if (!alloc || !pointerRangeFits32Bit(alloc.ptr, bytes) || alloc.size < bytes) {
            if (alloc) freeLow4GB(alloc);
            return false;
          }
          out.ptr = alloc.ptr;
          out.capacity = alloc.size;
          out.opaque0 = (alloc.viaNt ? 1ull : 0ull) | (alloc.viaHeap ? 2ull : 0ull);
          out.opaque1 = 0u;
          return true;
        },
        .release =
            [](dxmt9::core::Low4GBBackingBlock& block) noexcept {
              if (!block.ptr || block.capacity == 0u) return;
              Low4GBAllocation alloc{};
              alloc.ptr = block.ptr;
              alloc.size = block.capacity;
              alloc.viaNt = (block.opaque0 & 1ull) != 0ull;
              alloc.viaHeap = (block.opaque0 & 2ull) != 0ull;
              freeLow4GB(alloc);
              block = {};
            },
    });
  });
}

constexpr uint32_t kD3DFmtA8P8 = 40u;
constexpr uint32_t kD3DFmtP8 = 41u;
constexpr uint32_t kD3DUsageRenderTarget = 0x00000001u;
constexpr uint32_t kD3DUsageDepthStencil = 0x00000002u;
constexpr uint32_t kD3DUsageAutoGenMipmap = 0x00000400u;
constexpr uint32_t kD3DResourceTypeTexture = 3u;
constexpr uint32_t kD3DResourceTypeVolumeTexture = 4u;
constexpr uint32_t kD3DResourceTypeCubeTexture = 5u;

uint32_t usageFromResourceType(uint32_t resourceType) {
  using namespace dxmt9::core;
  switch (resourceType) {
    case 1:  // D3DRTYPE_SURFACE
    case 2:  // D3DRTYPE_VOLUME
    case 3:  // D3DRTYPE_TEXTURE
    case 4:  // D3DRTYPE_VOLUMETEXTURE
    case 5:  // D3DRTYPE_CUBETEXTURE
      return UsageTexture;
    case 6:  // D3DRTYPE_VERTEXBUFFER
      return UsageVertexBuffer;
    case 7:  // D3DRTYPE_INDEXBUFFER
      return UsageIndexBuffer;
    default:
      return 0;
  }
}

bool supportedPalettizedTextureQuery(uint32_t d3dFmt, uint32_t usage, uint32_t resourceType) {
  if ((d3dFmt != kD3DFmtP8 && d3dFmt != kD3DFmtA8P8) ||
      (resourceType != kD3DResourceTypeTexture && resourceType != kD3DResourceTypeVolumeTexture &&
       resourceType != kD3DResourceTypeCubeTexture)) {
    return false;
  }
  return (usage & (kD3DUsageRenderTarget | kD3DUsageDepthStencil | kD3DUsageAutoGenMipmap)) == 0;
}

}  // namespace

extern "C" int32_t dxmt9c_set_runtime_config(const D9CRuntimeConfig* config) {
  if (!config || config->structSize != sizeof(D9CRuntimeConfig)) {
    return -1;
  }
  dxmt9::util::RuntimeConfig resolved{};
  resolved.structSize = sizeof(dxmt9::util::RuntimeConfig);
  resolved.presentInterval = config->presentInterval;
  resolved.maxFrameRate = config->maxFrameRate;
  resolved.frameLimiterMode = config->frameLimiterMode;
  resolved.maxFrameLatency = config->maxFrameLatency;
  resolved.handleAltTab = config->handleAltTab != 0u;
  resolved.hud = config->hud != 0u;
  resolved.hudDetail = config->hudDetail;
  resolved.customVendorId = config->customVendorId;
  resolved.customDeviceId = config->customDeviceId;
  resolved.hasCustomVendorId = config->hasCustomVendorId != 0u;
  resolved.hasCustomDeviceId = config->hasCustomDeviceId != 0u;
  resolved.hideNvidiaGpu = config->hideNvidiaGpu != 0u;
  resolved.hideAmdGpu = config->hideAmdGpu != 0u;
  resolved.hideIntelGpu = config->hideIntelGpu != 0u;
  resolved.maxAvailableMemoryMiB = config->maxAvailableMemoryMiB;
  resolved.shaderModel = config->shaderModel;
  resolved.dpiAware = config->dpiAware != 0u;
  resolved.deferSurfaceCreation = config->deferSurfaceCreation != 0u;
  resolved.clearShaderCache = config->clearShaderCache != 0u;
  resolved.borderless = config->borderless != 0u;
  resolved.retinaMode = config->retinaMode != 0u;
  resolved.supportDFFormats = config->supportDFFormats != 0u;
  resolved.samplerAnisotropy = config->samplerAnisotropy;
  resolved.samplerLodBias = config->samplerLodBias;
  resolved.metalFxSpatialFactor =
      config->metalFxSpatialFactor > 0.0f ? config->metalFxSpatialFactor : 2.0f;
  resolved.hdrPaperWhiteNits =
      config->hdrPaperWhiteNits > 0.0f ? config->hdrPaperWhiteNits : 200.0f;
  resolved.hdrMaxNits = config->hdrMaxNits > 0.0f ? config->hdrMaxNits : 1000.0f;
  resolved.presentClockHz = config->presentClockHz >= 0.0f ? config->presentClockHz : 0.0f;
  resolved.clampNegativeLodBias = config->clampNegativeLodBias != 0u;
  resolved.metalFxSpatial = config->metalFxSpatial != 0u;
  resolved.hdr = config->hdr != 0u;
  resolved.asyncPresent = config->asyncPresent != 0u;
  resolved.lowLatencyPacer =
      config->lowLatencyPacer <= static_cast<uint8_t>(dxmt9::util::LowLatencyPacerMode::Ema)
          ? config->lowLatencyPacer
          : static_cast<uint8_t>(dxmt9::util::LowLatencyPacerMode::Off);
  resolved.ignoreLockBounds = config->ignoreLockBounds != 0u;
  resolved.drawTimeUpload = config->drawTimeUpload != 0u;
  resolved.aliasSameSizeDepth = config->aliasSameSizeDepth != 0u;
  resolved.queryEventImmediate = config->queryEventImmediate != 0u;
  resolved.queryFlushImmediate = config->queryFlushImmediate != 0u;
  resolved.detectedAppProfile = config->detectedAppProfile;
  resolved.appDetectSource = config->appDetectSource;
  resolved.maxDisplayResolutions = config->maxDisplayResolutions;
  resolved.textureMemoryMiB = config->textureMemoryMiB;
  resolved.floatEmulation =
      config->floatEmulation <= static_cast<uint8_t>(dxmt9::util::FloatEmulationMode::Off)
          ? config->floatEmulation
          : static_cast<uint8_t>(dxmt9::util::FloatEmulationMode::Auto);
  resolved.lenientClear = config->lenientClear != 0u;
  resolved.countLosableResources = config->countLosableResources != 0u;
  resolved.deviceLossOnFocusLoss = config->deviceLossOnFocusLoss != 0u;
  resolved.allowDiscard = config->allowDiscard != 0u;
  resolved.allowDirectBufferMapping = config->allowDirectBufferMapping != 0u;
  resolved.modeCountCompatibility = config->modeCountCompatibility != 0u;
  resolved.memoryTrackTest = config->memoryTrackTest != 0u;
  resolved.disableA8RT = config->disableA8RT != 0u;
  resolved.supportX4R4G4B4 = config->supportX4R4G4B4 != 0u;
  resolved.cachedWriteOnlyBuffers = config->cachedWriteOnlyBuffers != 0u;
  resolved.forceSamplerTypeSpecConstants = config->forceSamplerTypeSpecConstants != 0u;
  resolved.extraFrontbuffer = config->extraFrontbuffer != 0u;
  resolved.asyncPresentDisplaySync = config->asyncPresentDisplaySync != 0u;
  std::memcpy(resolved.detectedAppProfileName, config->detectedAppProfileName,
              sizeof(resolved.detectedAppProfileName) - 1u);
  std::memcpy(resolved.customDeviceDesc, config->customDeviceDesc,
              sizeof(resolved.customDeviceDesc) - 1u);
  std::memcpy(resolved.customDriver, config->customDriver, sizeof(resolved.customDriver) - 1u);
  std::memcpy(resolved.forceAspectRatio, config->forceAspectRatio,
              sizeof(resolved.forceAspectRatio) - 1u);
  std::memcpy(resolved.exeBasename, config->exeBasename, sizeof(resolved.exeBasename) - 1u);
  resolved.exeFileSize = config->exeFileSize;
  dxmt9::util::setProcessRuntimeConfig(resolved);
  return 0;
}

extern "C" D9CFactory* dxmt9c_factory_create(void) {
  dxmt9DebugLog("factory_create begin");

  // Top-down creation: ask dxmt9 to open the default Metal device and wrap it
  // in dxmt9::Device, then hand ownership to the COM factory. Matches dxmt's
  // D3D11CoreCreateDevice / CreateDXMTDevice flow (dxmt/src/d3d11/d3d11.cpp).
  auto device = dxmt9::CreateDefaultDXMT9Device();
  if (!device) {
    dxmt9DebugLog("factory_create: no Metal device or CreateDefaultDXMT9Device failed");
    return nullptr;
  }

  auto factory = std::make_shared<dxmt9::core::Factory>(std::move(device));
  dxmt9DebugLog("factory_create ok factory=%p", static_cast<void*>(factory.get()));
  return new D9CFactory(std::move(factory));
}

extern "C" uint32_t dxmt9c_factory_release(D9CFactory* f) {
  if (!f) {
    return 0;
  }
  const uint32_t refs = f->refs.fetch_sub(1) - 1;
  if (refs == 0) {
    delete f;
  }
  return refs;
}

extern "C" uint32_t dxmt9c_factory_adapter_count(D9CFactory* f) {
  return static_cast<uint32_t>(f->fac().adapterCount());
}

extern "C" int32_t dxmt9c_factory_get_adapter_identifier(D9CFactory* f, uint32_t adapter,
                                                         D9CAdapterIdentifier* out) {
  if (!out) {
    return dxmt9::core::D3DERR_INVALIDCALL;
  }
  if (adapter >= f->fac().adapterCount()) {
    return dxmt9::core::D3DERR_INVALIDCALL;
  }
  auto id = f->fac().getAdapterIdentifier(adapter);
  std::memset(out, 0, sizeof(*out));
  dxmt9::util::str::strlcpy(out->driver, id.driver.c_str(), sizeof(out->driver));
  dxmt9::util::str::strlcpy(out->description, id.description.c_str(), sizeof(out->description));
  dxmt9::util::str::strlcpy(out->deviceName, id.deviceName.c_str(), sizeof(out->deviceName));
  out->driverVersion = id.driverVersion;
  out->vendorId = id.vendorId;
  out->deviceId = id.deviceId;
  out->subSysId = id.subSysId;
  out->revision = id.revision;
  // gap.md §C.9: byte-stable per-adapter GUID + WHQL level. Both
  // come from core::Factory::getAdapterIdentifier() so the value is
  // deterministic across consecutive calls on the same machine.
  static_assert(sizeof(out->deviceIdentifier) == 16,
                "D9CAdapterIdentifier::deviceIdentifier must be 16 bytes");
  std::memcpy(out->deviceIdentifier, id.deviceIdentifier.data(), sizeof(out->deviceIdentifier));
  out->whqlLevel = id.whqlLevel;
  return dxmt9::core::D3D_OK;
}

extern "C" uint32_t dxmt9c_factory_get_adapter_mode_count(D9CFactory* f, uint32_t adapter,
                                                          uint32_t d3dFmt) {
  if (adapter >= f->fac().adapterCount()) {
    return 0;
  }
  auto modes = f->fac().enumAdapterModes(adapter, fmtFromD3D(d3dFmt));
  return static_cast<uint32_t>(modes.size());
}

extern "C" int32_t dxmt9c_factory_enum_adapter_modes(D9CFactory* f, uint32_t adapter,
                                                     uint32_t d3dFmt, uint32_t modeIdx,
                                                     uint32_t* outW, uint32_t* outH,
                                                     uint32_t* outRefresh, uint32_t* outFmt) {
  if (adapter >= f->fac().adapterCount()) {
    return dxmt9::core::D3DERR_INVALIDCALL;
  }
  auto modes = f->fac().enumAdapterModes(adapter, fmtFromD3D(d3dFmt));
  if (modeIdx >= modes.size()) {
    return dxmt9::core::D3DERR_INVALIDCALL;
  }
  auto& mode = modes[modeIdx];
  if (outW) {
    *outW = mode.width;
  }
  if (outH) {
    *outH = mode.height;
  }
  if (outRefresh) {
    *outRefresh = mode.refreshRate;
  }
  if (outFmt) {
    *outFmt = fmtToD3D(mode.format);
  }
  return dxmt9::core::D3D_OK;
}

extern "C" int32_t dxmt9c_factory_get_adapter_display_mode(D9CFactory* f, uint32_t adapter,
                                                           uint32_t* outW, uint32_t* outH,
                                                           uint32_t* outRefresh, uint32_t* outFmt) {
  if (adapter >= f->fac().adapterCount()) {
    return dxmt9::core::D3DERR_INVALIDCALL;
  }
  const auto mode = f->fac().getAdapterDisplayMode(adapter);
  if (outW) {
    *outW = mode.width;
  }
  if (outH) {
    *outH = mode.height;
  }
  if (outRefresh) {
    *outRefresh = mode.refreshRate;
  }
  if (outFmt) {
    *outFmt = fmtToD3D(mode.format);
  }
  return dxmt9::core::D3D_OK;
}

extern "C" uint64_t dxmt9c_factory_get_adapter_monitor(D9CFactory* f, uint32_t adapter) {
  if (adapter >= f->fac().adapterCount()) {
    return 0;
  }
  return static_cast<uint64_t>(f->fac().getAdapterMonitor(adapter));
}

extern "C" int32_t dxmt9c_factory_check_device_type(D9CFactory* f, uint32_t adapter,
                                                    uint32_t devType, uint32_t adapterFmt,
                                                    uint32_t backFmt, uint32_t windowed) {
  return f->fac().checkDeviceType(adapter, static_cast<dxmt9::core::DeviceType>(devType),
                                  fmtFromD3D(adapterFmt), fmtFromD3D(backFmt), windowed != 0);
}

extern "C" int32_t dxmt9c_factory_check_device_format2(D9CFactory* f, uint32_t adapter,
                                                       uint32_t d3dFmt, uint32_t usage,
                                                       uint32_t resourceType) {
  if (d3dFmt == 0x34544547u /*'GET4'*/) return dxmt9::core::D3DERR_NOTAVAILABLE;
  // Reject D3DFMT_D32 (71) as a D3DUSAGE_DEPTHSTENCIL texture so PE and unix
  // layers stay in lockstep with Windows D3D9 GPUs / DXVK; surface usage stays enabled.
  if (resourceType == 3u /*D3DRTYPE_TEXTURE*/ && (usage & 0x00000002u /*D3DUSAGE_DEPTHSTENCIL*/) &&
      d3dFmt == 71u /*D3DFMT_D32*/) {
    return dxmt9::core::D3DERR_NOTAVAILABLE;
  }
  if (supportedPalettizedTextureQuery(d3dFmt, usage, resourceType)) {
    return dxmt9::core::D3D_OK;
  }
  return f->fac().checkDeviceFormat(
      adapter, fmtFromD3D(d3dFmt),
      checkDeviceFormatUsageFromD3D(usage) | usageFromResourceType(resourceType));
}

extern "C" int32_t dxmt9c_factory_check_device_multisample(D9CFactory* f, uint32_t adapter,
                                                           uint32_t d3dFmt, uint32_t msType,
                                                           uint32_t windowed) {
  if (!isSupportedD3DMultisample(msType)) {
    (void)windowed;
    return dxmt9::core::D3DERR_NOTAVAILABLE;
  }
  return f->fac().checkDeviceMultiSampleType(adapter, fmtFromD3D(d3dFmt), msTypeFromD3D(msType));
}

extern "C" int32_t dxmt9c_factory_get_caps(D9CFactory* f, uint32_t adapter, D9CCaps* out) {
  if (!out) {
    return dxmt9::core::D3DERR_INVALIDCALL;
  }
  if (adapter >= f->fac().adapterCount()) {
    return dxmt9::core::D3DERR_INVALIDCALL;
  }
  fillCCaps(f->fac().caps(adapter), out);
  out->adapterOrdinal = adapter;
  dxmt9DebugLog(
      "factory_get_caps adapter=%u vs=0x%x ps=0x%x maxTex=%ux%u maxRT=%u maxLights=%u "
      "maxStreams=%u maxAniso=%u intervals=0x%x devCaps=0x%x rasterCaps=0x%x texCaps=0x%x "
      "textureOpCaps=0x%x",
      adapter, out->vertexShaderVersion, out->pixelShaderVersion, out->maxTextureWidth,
      out->maxTextureHeight, out->numSimultaneousRTs, out->maxActiveLights, out->maxStreams,
      out->maxAnisotropy, out->presentationIntervals, out->devCaps, out->rasterCaps,
      out->textureCaps, out->textureBlendCaps);
  return dxmt9::core::D3D_OK;
}

extern "C" int32_t dxmt9c_factory_get_adapter_luid(D9CFactory* f, uint32_t adapter,
                                                   uint32_t* lowPart, int32_t* highPart) {
  const auto* info = f && f->factory ? f->fac().tryAdapter(adapter) : nullptr;
  if (!info) {
    return dxmt9::core::D3DERR_INVALIDCALL;
  }
  const dxmt9::core::u64 raw =
      info->registryId != 0 ? info->registryId : static_cast<dxmt9::core::u64>(info->ordinal + 1);
  // Match DXMT's DXGIAdapter::GetDesc LUID byte order (__builtin_bswap64(registryID))
  // so D3D9Ex GetAdapterLUID matches D3D11/DXGI for shared-texture interop.
  const uint64_t swapped = __builtin_bswap64(raw);
  if (lowPart) {
    *lowPart = static_cast<uint32_t>(swapped & 0xffffffffu);
  }
  if (highPart) {
    *highPart = static_cast<int32_t>(swapped >> 32);
  }
  return dxmt9::core::D3D_OK;
}

extern "C" int32_t dxmt9c_factory_create_device2(D9CFactory* f, uint32_t adapter,
                                                 const D9CPresentParams* pp, uint32_t behaviorFlags,
                                                 const D9CDisplayModeEx* fullscreen,
                                                 uint32_t isExtended, D9CDevice** outDevice) {
  if (outDevice) {
    *outDevice = nullptr;
  }
  if (!f || !f->factory || !pp || !outDevice) {
    return dxmt9::core::D3DERR_INVALIDCALL;
  }
  dxmt9DebugLog(
      "factory_create_device begin adapter=%u windowed=%u size=%ux%u fmt=%u hwnd=%llu "
      "behavior=0x%x fullscreen=%d",
      adapter, pp->windowed, pp->backBufferWidth, pp->backBufferHeight, pp->backBufferFormat,
      static_cast<unsigned long long>(pp->deviceWindow), behaviorFlags, fullscreen ? 1 : 0);
  const bool tracingConfigured = dxmt9::tracing::initialize_from_environment();
  registerLow4GBTextureBackingOpsOnce();
  auto params = ppFromC(*pp);
  std::shared_ptr<dxmt9::core::Device> dev;
  dxmt9::core::HRESULT createHr = dxmt9::core::D3DERR_INVALIDCALL;

  if (fullscreen) {
    auto dmex = dmExFromC(*fullscreen);
    dev = f->fac().createDeviceWithStatus(adapter, params, &dmex, behaviorFlags, isExtended != 0u,
                                          createHr);
  } else {
    dev = f->fac().createDeviceWithStatus(adapter, params, nullptr, behaviorFlags, isExtended != 0u,
                                          createHr);
  }
  if (!dev) {
    dxmt9DebugLog("factory_create_device failed hr=0x%08x", static_cast<unsigned>(createHr));
    return createHr != dxmt9::core::D3D_OK ? createHr : dxmt9::core::D3DERR_INVALIDCALL;
  }
  dxmt9DebugLog("factory_create_device ok device=%p", static_cast<void*>(dev.get()));
  dxmt9::d3d9::promoteRenderThreadQosOnce();
  *outDevice = new D9CDevice(std::move(dev));
  auto* d = *outDevice;
  const bool wow64Client = requiresWow64PointerShadow();
  d->wow64Client = wow64Client;
  auto upper = d->dev().upperDevice();
  if (upper && upper->directEncodeQueue()) {
    d->directWireEnabled = true;
    upper->directEncodeQueue()->setFailStopNotifier(
        [](void* ctx) noexcept {
          if (ctx) {
            static_cast<D9CDevice*>(ctx)->wakeUploadWaitersOnFailStop();
          }
        },
        d);
    using namespace dxmt9;
    {
      const std::size_t progressBytes = std::max<std::size_t>(sizeof(D9CSharedQueueProgress), 128u);
      auto low = allocateLow4GB(progressBytes);
      if (low.ptr && pointerRangeFits32Bit(low.ptr, progressBytes)) {
        std::memset(low.ptr, 0, sizeof(D9CSharedQueueProgress));
        d->sharedQueueProgress = static_cast<D9CSharedQueueProgress*>(low.ptr);
        d->sharedQueueProgressOwner =
            std::shared_ptr<void>(low.ptr, [low](void*) noexcept { freeLow4GB(low); });
      } else {
        if (low) {
          freeLow4GB(low);
        }
        if constexpr (sizeof(void*) == 8u) {
          if (!wow64Client) {
            auto* fallback = new (std::align_val_t{64}, std::nothrow) D9CSharedQueueProgress{};
            if (fallback) {
              d->sharedQueueProgress = fallback;
              d->sharedQueueProgressOwner = std::shared_ptr<void>(
                  fallback, [](void* p) noexcept { ::operator delete(p, std::align_val_t{64}); });
            }
          }
        }
      }
      if (d->sharedQueueProgress) {
        {
          const std::size_t tableBytes =
              sizeof(D9CSharedQuerySlot) * D9CSharedQueryTableStorage::kSlotCount;
          auto tableLow = allocateLow4GB(tableBytes);
          D9CSharedQuerySlot* rawSlots = nullptr;
          std::shared_ptr<void> tableMemOwner;
          if (tableLow.ptr && pointerRangeFits32Bit(tableLow.ptr, tableBytes)) {
            std::memset(tableLow.ptr, 0, tableBytes);
            rawSlots = static_cast<D9CSharedQuerySlot*>(tableLow.ptr);
            tableMemOwner = std::shared_ptr<void>(
                tableLow.ptr, [tableLow](void*) noexcept { freeLow4GB(tableLow); });
          } else {
            if (tableLow) {
              freeLow4GB(tableLow);
            }
            if constexpr (sizeof(void*) == 8u) {
              if (!wow64Client) {
                void* fallbackMem = ::operator new(tableBytes, std::align_val_t{64}, std::nothrow);
                if (fallbackMem) {
                  std::memset(fallbackMem, 0, tableBytes);
                  rawSlots = static_cast<D9CSharedQuerySlot*>(fallbackMem);
                  tableMemOwner = std::shared_ptr<void>(fallbackMem, [](void* p) noexcept {
                    ::operator delete(p, std::align_val_t{64});
                  });
                }
              }
            }
          }
          if (rawSlots && tableMemOwner) {
            auto storage = std::make_shared<D9CSharedQueryTableStorage>();
            storage->slots = rawSlots;
            storage->memoryOwner = std::move(tableMemOwner);
            {
              std::lock_guard lock(d->sharedQueryTableMutex);
              d->sharedQueryFreeSlots.reserve(D9CSharedQueryTableStorage::kSlotCount);
              for (std::uint32_t i = D9CSharedQueryTableStorage::kSlotCount; i > 0u; --i) {
                d->sharedQueryFreeSlots.push_back(i - 1u);
              }
            }
            d->sharedQueryTable = std::move(storage);
            d->sharedQueueProgress->sharedQueryTableAddr =
                static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(rawSlots));
            d->sharedQueueProgress->sharedQueryTableCount = D9CSharedQueryTableStorage::kSlotCount;
            d->sharedQueueProgress->sharedFlags |= D9C_SHARED_PROGRESS_FLAG_QUERY_TABLE;
          }
        }
        {
          constexpr std::size_t kPageAlign = 16384u;
          const std::size_t rawRingBytes =
              sizeof(D9CSharedUploadRingHeader) + D9CSharedUploadRingStorage::kDefaultCapacity;
          const std::size_t ringBytes = (rawRingBytes + kPageAlign - 1u) & ~(kPageAlign - 1u);
          D9CSharedUploadRingHeader* rawHdr = nullptr;
          std::shared_ptr<void> ringMemOwner;
          dxmt9::Device::WrappedSharedRingBuffer umaRing{};
          bool umaRingReady = false;
          // Prefer a genuine GPU-visible StorageModeShared MTLBuffer aliased into
          // the low-4GB VA range via mach_vm_remap. Unlike newBufferWithBytesNoCopy,
          // genuine Metal pages do not trigger Rosetta 2 write traps on x86 stores,
          // enabling true zero-copy UMA ring reads on both ARM64 and WoW64/Rosetta.
          // Always try allocateLow4GB BEFORE falling back to a >4GB address so 32-bit
          // WoW64 PE clients never reject sharedUploadRingAddr (>0xffffffff).
          const bool hasMetalRing =
              upper->allocateSharedMetalRingBuffer(ringBytes, umaRing) && umaRing.cpuPtr;
          if (hasMetalRing) {
            if (pointerRangeFits32Bit(umaRing.cpuPtr, ringBytes)) {
              std::memset(umaRing.cpuPtr, 0, sizeof(D9CSharedUploadRingHeader));
              rawHdr = static_cast<D9CSharedUploadRingHeader*>(umaRing.cpuPtr);
              ringMemOwner = umaRing.bufferOwner;
              umaRingReady = true;
            } else if (auto lowAlias = remapMemoryToLow4GB(umaRing.cpuPtr, ringBytes);
                       lowAlias && pointerRangeFits32Bit(lowAlias.ptr, ringBytes)) {
              std::memset(lowAlias.ptr, 0, sizeof(D9CSharedUploadRingHeader));
              rawHdr = static_cast<D9CSharedUploadRingHeader*>(lowAlias.ptr);
              auto backingOwner = umaRing.bufferOwner;
              ringMemOwner = std::shared_ptr<void>(
                  lowAlias.ptr, [backingOwner = std::move(backingOwner), lowAlias](void*) noexcept {
                    unmapLow4GBRemap(lowAlias);
                  });
              umaRingReady = true;
              dxmt9::util::logf(dxmt9::util::LogLevel::Info, "dxmt9-uma-ring",
                                "zero-copy UMA ring active ptr=%p cap=%u viaNt=%u gpuAddr=0x%llx",
                                lowAlias.ptr, D9CSharedUploadRingStorage::kDefaultCapacity,
                                static_cast<unsigned>(lowAlias.viaNt),
                                static_cast<unsigned long long>(umaRing.gpuAddress));
            }
          }
          if (!umaRingReady) {
            auto ringLow = allocateLow4GB(ringBytes);
            if (ringLow.ptr && pointerRangeFits32Bit(ringLow.ptr, ringBytes)) {
              umaRing = {};
              std::memset(ringLow.ptr, 0, sizeof(D9CSharedUploadRingHeader));
              rawHdr = static_cast<D9CSharedUploadRingHeader*>(ringLow.ptr);
              ringMemOwner = std::shared_ptr<void>(
                  ringLow.ptr, [ringLow](void*) noexcept { freeLow4GB(ringLow); });
            } else {
              if (ringLow) {
                freeLow4GB(ringLow);
              }
              if (!wow64Client && hasMetalRing) {
                // Native 64-bit host (e.g. macOS with __PAGEZERO occupying 0..4GB):
                // use the 64-bit GPU-visible StorageModeShared MTLBuffer directly.
                std::memset(umaRing.cpuPtr, 0, sizeof(D9CSharedUploadRingHeader));
                rawHdr = static_cast<D9CSharedUploadRingHeader*>(umaRing.cpuPtr);
                ringMemOwner = umaRing.bufferOwner;
                umaRingReady = true;
              } else {
                umaRing = {};
#if !defined(_WIN32)
                if constexpr (sizeof(void*) == 8u) {
                  if (!wow64Client) {
                    void* fallbackMem = nullptr;
                    if (::posix_memalign(&fallbackMem, kPageAlign, ringBytes) == 0 && fallbackMem) {
                      std::memset(fallbackMem, 0, sizeof(D9CSharedUploadRingHeader));
                      rawHdr = static_cast<D9CSharedUploadRingHeader*>(fallbackMem);
                      ringMemOwner = std::shared_ptr<void>(fallbackMem,
                                                           [](void* p) noexcept { std::free(p); });
                    }
                  }
                }
#endif
              }
            }
          }
          if (rawHdr && ringMemOwner) {
            rawHdr->capacity = D9CSharedUploadRingStorage::kDefaultCapacity;
            rawHdr->consumerCursor = 0u;
            rawHdr->producerCursor = 0u;
            rawHdr->failStop = 0u;
            auto ringStorage = std::make_shared<D9CSharedUploadRingStorage>();
            ringStorage->header = rawHdr;
            ringStorage->data = reinterpret_cast<std::uint8_t*>(rawHdr + 1);
            ringStorage->capacity = D9CSharedUploadRingStorage::kDefaultCapacity;
            ringStorage->dataBaseOffset =
                static_cast<std::uint32_t>(sizeof(D9CSharedUploadRingHeader));
            ringStorage->memoryOwner = std::move(ringMemOwner);
            if (umaRingReady) {
              ringStorage->metalBufferHandle = umaRing.metalHandle;
              ringStorage->metalGpuAddress = umaRing.gpuAddress;
              ringStorage->metalBufferOwner = std::move(umaRing.bufferOwner);
            } else {
              if (hasMetalRing) {
                dxmt9::util::logf(dxmt9::util::LogLevel::Warn, "dxmt9-uma-ring",
                                  "low-4GB remap failed for Metal UMA ring (bytes=%zu); falling "
                                  "back to non-UMA shared upload ring",
                                  ringBytes);
              }
              auto isRunningUnderRosetta = []() noexcept -> bool {
#if defined(__APPLE__)
                int translated = 0;
                std::size_t size = sizeof(translated);
                return ::sysctlbyname("sysctl.proc_translated", &translated, &size, nullptr, 0) ==
                           0 &&
                       translated != 0;
#else
                return false;
#endif
              };
              if (!isRunningUnderRosetta()) {
                dxmt9::Device::WrappedSharedRingBuffer wrapped{};
                if (upper->wrapSharedMemoryAsMetalBuffer(rawHdr, ringBytes, wrapped)) {
                  ringStorage->metalBufferHandle = wrapped.metalHandle;
                  ringStorage->metalGpuAddress = wrapped.gpuAddress;
                  ringStorage->metalBufferOwner = std::move(wrapped.bufferOwner);
                }
              }
            }
            dxmt9::perf::noteUmaRingActive(ringStorage->metalBufferHandle != 0u);
            upper->retainDeviceLivedOwner(ringStorage);
            d->sharedUploadRing = std::move(ringStorage);
            d->sharedQueueProgress->sharedUploadRingAddr =
                static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(rawHdr));
            d->sharedQueueProgress->sharedUploadRingCapacity =
                D9CSharedUploadRingStorage::kDefaultCapacity;
            d->sharedQueueProgress->sharedFlags |= D9C_SHARED_PROGRESS_FLAG_UPLOAD_RING;
          }
        }
        {
          static_assert(sizeof(D9CSharedConstRingHeader) == 256u);
          constexpr std::size_t kConstPageAlign = 16384u;
          const std::size_t rawConstBytes =
              sizeof(D9CSharedConstRingHeader) + D9CSharedConstRingStorage::kDefaultCapacity;
          const std::size_t constRingBytes =
              (rawConstBytes + kConstPageAlign - 1u) & ~(kConstPageAlign - 1u);
          dxmt9::Device::WrappedSharedRingBuffer constUmaRing{};
          D9CSharedConstRingHeader* rawConstHdr = nullptr;
          std::shared_ptr<void> constMemOwner;
          bool constUmaReady = false;
          if (upper->allocateSharedMetalRingBuffer(constRingBytes, constUmaRing) &&
              constUmaRing.cpuPtr && constUmaRing.gpuAddress != 0u) {
            if (pointerRangeFits32Bit(constUmaRing.cpuPtr, constRingBytes)) {
              std::memset(constUmaRing.cpuPtr, 0, sizeof(D9CSharedConstRingHeader));
              rawConstHdr = static_cast<D9CSharedConstRingHeader*>(constUmaRing.cpuPtr);
              constMemOwner = constUmaRing.bufferOwner;
              constUmaReady = true;
            } else if (auto lowAlias = remapMemoryToLow4GB(constUmaRing.cpuPtr, constRingBytes);
                       lowAlias && pointerRangeFits32Bit(lowAlias.ptr, constRingBytes)) {
              std::memset(lowAlias.ptr, 0, sizeof(D9CSharedConstRingHeader));
              rawConstHdr = static_cast<D9CSharedConstRingHeader*>(lowAlias.ptr);
              auto backingOwner = constUmaRing.bufferOwner;
              constMemOwner = std::shared_ptr<void>(
                  lowAlias.ptr, [backingOwner = std::move(backingOwner), lowAlias](void*) noexcept {
                    unmapLow4GBRemap(lowAlias);
                  });
              constUmaReady = true;
            } else if constexpr (sizeof(void*) == 8u) {
              if (!wow64Client) {
                // Native 64-bit host (e.g. macOS tests): bind the 64-bit
                // StorageModeShared buffer directly. 32-bit WoW64 skips this
                // fallback so no unreachable >4GB const ring is retained.
                std::memset(constUmaRing.cpuPtr, 0, sizeof(D9CSharedConstRingHeader));
                rawConstHdr = static_cast<D9CSharedConstRingHeader*>(constUmaRing.cpuPtr);
                constMemOwner = constUmaRing.bufferOwner;
                constUmaReady = true;
              }
            }
          }
          if (constUmaReady && rawConstHdr && constMemOwner) {
            const std::uint64_t gpuDataAddr =
                constUmaRing.gpuAddress + sizeof(D9CSharedConstRingHeader);
            rawConstHdr->capacity = D9CSharedConstRingStorage::kDefaultCapacity;
            rawConstHdr->failStop = 0u;
            rawConstHdr->gpuAddress = gpuDataAddr;
            rawConstHdr->producerCursor = 0u;
            rawConstHdr->gpuCompletedCursor = 0u;
            auto constStorage = std::make_shared<D9CSharedConstRingStorage>();
            constStorage->header = rawConstHdr;
            constStorage->data = reinterpret_cast<std::uint8_t*>(rawConstHdr + 1);
            constStorage->capacity = D9CSharedConstRingStorage::kDefaultCapacity;
            constStorage->memoryOwner = constMemOwner;
            constStorage->metalBufferHandle = constUmaRing.metalHandle;
            constStorage->metalGpuAddress = constUmaRing.gpuAddress;
            constStorage->metalBufferOwner = constUmaRing.bufferOwner;
            upper->setSharedConstRing(
                rawConstHdr, reinterpret_cast<const std::byte*>(constStorage->data), gpuDataAddr,
                constStorage->capacity, constStorage->metalBufferHandle, constStorage->memoryOwner,
                constStorage->metalBufferOwner);
            d->sharedConstRing = std::move(constStorage);
            d->sharedQueueProgress->sharedConstRingAddr =
                static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(rawConstHdr));
            d->sharedQueueProgress->sharedConstRingCapacity =
                D9CSharedConstRingStorage::kDefaultCapacity;
            d->sharedQueueProgress->sharedFlags |= D9C_SHARED_PROGRESS_FLAG_CONST_RING;
            dxmt9::util::logf(dxmt9::util::LogLevel::Info, "dxmt9-uma-const-ring",
                              "zero-copy UMA const ring active ptr=%p cap=%u gpuData=0x%llx",
                              static_cast<void*>(rawConstHdr),
                              D9CSharedConstRingStorage::kDefaultCapacity,
                              static_cast<unsigned long long>(gpuDataAddr));
          }
        }
        {
          const std::size_t cmdArenaBytes =
              static_cast<std::size_t>(D9C_SHARED_COMMAND_RING_SLOTS) *
              static_cast<std::size_t>(D9C_SHARED_COMMAND_RING_SLOT_SIZE);
          const std::size_t cmdRingBytes = sizeof(D9CSharedCommandRingHeader) + cmdArenaBytes;
          auto cmdLow = allocateLow4GB(cmdRingBytes);
          D9CSharedCommandRingHeader* rawCmdHdr = nullptr;
          std::shared_ptr<void> cmdMemOwner;
          if (cmdLow.ptr && pointerRangeFits32Bit(cmdLow.ptr, cmdRingBytes)) {
            std::memset(cmdLow.ptr, 0, sizeof(D9CSharedCommandRingHeader));
            rawCmdHdr = static_cast<D9CSharedCommandRingHeader*>(cmdLow.ptr);
            cmdMemOwner =
                std::shared_ptr<void>(cmdLow.ptr, [cmdLow](void*) noexcept { freeLow4GB(cmdLow); });
          } else {
            if (cmdLow) {
              freeLow4GB(cmdLow);
            }
#if !defined(_WIN32)
            if constexpr (sizeof(void*) == 8u) {
              if (!wow64Client) {
                void* alignedPtr = nullptr;
                if (::posix_memalign(&alignedPtr, 16384u, cmdRingBytes) == 0 && alignedPtr) {
                  std::memset(alignedPtr, 0, sizeof(D9CSharedCommandRingHeader));
                  rawCmdHdr = static_cast<D9CSharedCommandRingHeader*>(alignedPtr);
                  cmdMemOwner =
                      std::shared_ptr<void>(alignedPtr, [](void* p) noexcept { std::free(p); });
                }
              }
            }
#endif
          }
          if (rawCmdHdr && cmdMemOwner) {
            rawCmdHdr->slotCount = D9C_SHARED_COMMAND_RING_SLOTS;
            rawCmdHdr->slotCapacity = D9C_SHARED_COMMAND_RING_SLOT_SIZE;
            rawCmdHdr->failStop = 0u;
            rawCmdHdr->consumerSleeping = 0u;
            rawCmdHdr->producerSeq = 0u;
            rawCmdHdr->consumerSeq = 0u;
            rawCmdHdr->doorbellRings = 0u;
            rawCmdHdr->requestedFlushProducerSeq = 0u;
            rawCmdHdr->completedPresentOrdinal = 0u;
            rawCmdHdr->completedProducerSeq = 0u;
            auto cmdStorage = std::make_shared<D9CSharedCommandRingStorage>();
            cmdStorage->header = rawCmdHdr;
            cmdStorage->data = reinterpret_cast<std::uint8_t*>(rawCmdHdr + 1);
            cmdStorage->slotCount = D9C_SHARED_COMMAND_RING_SLOTS;
            cmdStorage->slotCapacity = D9C_SHARED_COMMAND_RING_SLOT_SIZE;
            cmdStorage->memoryOwner = std::move(cmdMemOwner);
            upper->retainDeviceLivedOwner(cmdStorage);
            d->sharedCommandRing = std::move(cmdStorage);
            d->sharedQueueProgress->sharedCommandRingAddr =
                static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(rawCmdHdr));
            d->sharedQueueProgress->sharedCommandRingSlotCount = D9C_SHARED_COMMAND_RING_SLOTS;
            d->sharedQueueProgress->sharedCommandRingSlotCapacity =
                D9C_SHARED_COMMAND_RING_SLOT_SIZE;
            d->sharedQueueProgress->sharedFlags |= D9C_SHARED_PROGRESS_FLAG_COMMAND_RING;
            upper->directEncodeQueue()->setSharedCommandIngestCallback(
                &dxmt9::d3d9::ingestSharedCommandRingFromWorker, d, rawCmdHdr);
          }
        }
        upper->directEncodeQueue()->setSharedProgress(d->sharedQueueProgress,
                                                      d->sharedQueueProgressOwner);
      }
    }
    direct_wire::DirectDrawResourceAdapter draw;
    draw.userdata = d;
    draw.resolveVertexShader = [](void* ctx, core::Handle h, core::ShaderRef& out) noexcept {
      if (!h) {
        out = {};
        return true;
      }
      auto* owner = static_cast<D9CDevice*>(ctx);
      auto* shader = owner->directShaders.findLockFree(h.value);
      if (!shader) return false;
      out = shader->ref;
      return true;
    };
    draw.resolvePixelShader = draw.resolveVertexShader;
    draw.resolveVertexDecl = [](void* ctx, core::Handle h, core::VertexDeclSnapshot& out) noexcept {
      if (!h) {
        out = {};
        return true;
      }
      auto* owner = static_cast<D9CDevice*>(ctx);
      auto* decl = owner->directVertexDecls.findLockFree(h.value);
      if (!decl) return false;
      const auto& elements = decl->elements;
      if (elements.size() > core::kMaxVertexElements) return false;
      out.elements.assign(elements);
      return true;
    };
    draw.resolveIndexType = [](void* ctx, core::Handle h, core::IndexType& out) noexcept {
      auto* owner = static_cast<D9CDevice*>(ctx);
      return owner->directIndexTypes.findLockFree(h.value, out);
    };
    draw.resolveTextureLod = [](void* ctx, core::Handle h, std::uint32_t& out) noexcept {
      auto* owner = static_cast<D9CDevice*>(ctx);
      return owner->directTextureLods.findLockFree(h.value, out);
    };
    draw.metadataEpoch = [](void* ctx) noexcept {
      auto* owner = static_cast<const D9CDevice*>(ctx);
      return owner->directMetadataEpoch.load(std::memory_order_acquire);
    };
    d->cachedDirectEncodeQueue = upper->directEncodeQueue();
    direct_wire::DirectQueryIssueAdapter query;
    query.userdata = d;
    query.isOcclusionQuery = [](void* ctx, std::uint64_t identity) noexcept -> bool {
      auto* owner = static_cast<D9CDevice*>(ctx);
      auto* q = owner->directQueries.findLockFree(identity);
      return q && q->obj && q->obj->type() == core::QueryType::Occlusion;
    };
    query.issue = [](void* ctx, std::uint64_t identity, std::uint32_t flags,
                     std::uint64_t seq) noexcept {
      direct_wire::DirectQueryIssueOutcome out;
      auto* owner = static_cast<D9CDevice*>(ctx);
      D9CQuery* q = owner->directQueries.findLockFree(identity);
      if (!q) return out;
      // Ingress retains every referenced wrapper through tail completion.
      if (!q->obj || !q->pollState) return out;
      try {
        std::lock_guard lock(q->pollState->mutex);
        const bool isBegin = (flags & 2u) != 0u;
        out.ok = owner->dev().issueDirectWireQuery(q->obj, isBegin, seq, out.occlusionScopeChanged,
                                                   out.activeOcclusionScope) >= 0;
        q->pollState->snapshot = owner->dev().captureQueryPollSnapshot(q->obj);
        q->pollState->snapshot.failed |= !out.ok;
        if (q->sharedSlotIndex != D9C_SHARED_QUERY_INVALID_SLOT && owner->sharedQueryTable &&
            q->sharedSlotIndex < D9CSharedQueryTableStorage::kSlotCount) {
          auto& table = *owner->sharedQueryTable;
          auto* slot = &table.slots[q->sharedSlotIndex];
          auto* spin = &table.locks[q->sharedSlotIndex];
          const std::uint32_t devEpoch =
              owner->cachedDirectEncodeQueue
                  ? owner->cachedDirectEncodeQueue->sharedProgressEpochFast()
                  : static_cast<std::uint32_t>(q->pollState->snapshot.issueDeviceEpoch);
          if (q->obj->type() == core::QueryType::Occlusion) {
            if (isBegin) {
              while (spin->test_and_set(std::memory_order_acquire)) {
              }
              const auto tok = __atomic_load_n(&slot->activeToken, __ATOMIC_RELAXED) + 2u;
              __atomic_store_n(&slot->activeToken, tok, __ATOMIC_RELEASE);
              __atomic_store_n(&slot->readyGen, 0u, __ATOMIC_RELEASE);
              spin->clear(std::memory_order_release);
              if (out.ok && q->pollState->snapshot.occlusionResult) {
                q->pollState->snapshot.occlusionResult->bindSharedSlot(slot, spin,
                                                                       owner->sharedQueryTable, tok,
                                                                       /*addBeginSentinel=*/true);
                q->sharedBeginBound = true;
              } else {
                q->sharedBeginBound = false;
              }
            } else {
              const std::uint64_t endGen = ++q->unixEndGen;
              const auto occ = q->pollState->snapshot.occlusionResult;
              if (q->sharedBeginBound && occ && occ->sharedSlot.slot == slot) {
                q->sharedBeginBound = false;
                occ->markSharedSlotEnd(endGen, seq, devEpoch, !out.ok,
                                       /*hadBeginSentinel=*/true);
              } else {
                q->sharedBeginBound = false;
                while (spin->test_and_set(std::memory_order_acquire)) {
                }
                const auto tok = __atomic_load_n(&slot->activeToken, __ATOMIC_RELAXED) + 2u;
                __atomic_store_n(&slot->activeToken, tok, __ATOMIC_RELEASE);
                __atomic_store_n(&slot->endSeqId, seq, __ATOMIC_RELAXED);
                __atomic_store_n(&slot->resultValue, 0u, __ATOMIC_RELAXED);
                __atomic_store_n(&slot->epoch, devEpoch, __ATOMIC_RELAXED);
                __atomic_store_n(&slot->failed, out.ok ? 0u : 1u, __ATOMIC_RELAXED);
                __atomic_store_n(&slot->readyGen, endGen, __ATOMIC_RELEASE);
                spin->clear(std::memory_order_release);
              }
            }
          } else if (q->obj->type() == core::QueryType::Timestamp && !isBegin) {
            const std::uint64_t endGen = ++q->unixEndGen;
            auto tsRes = q->acquireTimestampResult();
            q->obj->setTimestampResult(tsRes);
            while (spin->test_and_set(std::memory_order_acquire)) {
            }
            const auto tok = __atomic_load_n(&slot->activeToken, __ATOMIC_RELAXED) + 2u;
            __atomic_store_n(&slot->activeToken, tok, __ATOMIC_RELEASE);
            spin->clear(std::memory_order_release);
            tsRes->bindSharedSlot(slot, spin, owner->sharedQueryTable, tok, endGen, seq, devEpoch);
            if (!out.ok) {
              tsRes->publish(0u, false);
            } else {
              out.timestampResult = std::move(tsRes);
            }
          } else if (q->obj->type() == core::QueryType::Event && !isBegin) {
            const std::uint64_t endGen = ++q->unixEndGen;
            while (spin->test_and_set(std::memory_order_acquire)) {
            }
            const auto tok = __atomic_load_n(&slot->activeToken, __ATOMIC_RELAXED) + 2u;
            __atomic_store_n(&slot->activeToken, tok, __ATOMIC_RELEASE);
            __atomic_store_n(&slot->endSeqId, seq, __ATOMIC_RELAXED);
            __atomic_store_n(&slot->resultValue, 1u, __ATOMIC_RELAXED);
            __atomic_store_n(&slot->epoch, devEpoch, __ATOMIC_RELAXED);
            __atomic_store_n(&slot->failed, out.ok ? 0u : 1u, __ATOMIC_RELAXED);
            __atomic_store_n(&slot->readyGen, endGen, __ATOMIC_RELEASE);
            spin->clear(std::memory_order_release);
          }
        } else if (q->obj->type() == core::QueryType::Timestamp && !isBegin && out.ok) {
          auto tsRes = q->acquireTimestampResult();
          q->obj->setTimestampResult(tsRes);
          out.timestampResult = std::move(tsRes);
        }
        const auto encoded = q->pollState->encodedIssueCount.load(std::memory_order_relaxed);
        const auto admitted = q->pollState->admittedIssueCount.load(std::memory_order_acquire);
        if (encoded < admitted) {
          q->pollState->encodedIssueCount.store(encoded + 1u, std::memory_order_release);
        }
      } catch (...) {
        out.ok = false;
      }
      return out;
    };
    direct_wire::DirectPresentDescAdapter present;
    present.userdata = d;
    present.buildSwapDesc = [](void* ctx, const D9CCommandChunkWirePresent& wire,
                               core::Handle source, std::uint64_t, std::uint64_t,
                               core::SwapDesc& out) noexcept {
      auto* owner = static_cast<D9CDevice*>(ctx);
      try {
        out = owner->dev().snapshotSwapDescForSource(source);
        if (wire.hwnd) out.window = {wire.hwnd};
        if (auto runtime = owner->dev().upperDevice())
          out.maxFrameLatency = runtime->maxFrameLatency();
        return true;
      } catch (...) {
        return false;
      }
    };
    upper->registerDirectAdapters(draw, query, present);
    upper->resetDirectEncodeState(directEncodeDefaultsFromDevice(d->dev()));
  }
  if (tracingConfigured) {
    if (auto upper = (*outDevice)->dev().upperDevice())
      (void)dxmt9::tracing::attach_metal_device(upper->metalDevice().handle);
    dxmt9::tracing::register_owner(*outDevice);
  }
  return dxmt9::core::D3D_OK;
}
