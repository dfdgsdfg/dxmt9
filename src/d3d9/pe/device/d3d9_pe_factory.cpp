/* src/d3d9/pe/d3d9_pe_factory.cpp — PE-side IDirect3D9 / IDirect3D9Ex COM wrapper.
 * Wine display state stays on PE. The provider owns backend capabilities. */

#include <atomic>
#include <cstdarg>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <new>
#include <optional>
#include <span>
#include <unordered_map>
#include <vector>
#include "pe/abi/d3d9_pe.hpp"
#include "pe/device/d3d9_pe_display_modes.hpp"
#include "pe/abi/d3d9_pe_hresult.hpp"
#include "pe/resources/d3d9_pe_wsi.hpp"
#include "config/runtime_config.hpp"
#include "wire/generated/d3d9_format_layout_tables.generated.hpp"
#include "wire/d3d9_format_pairs.hpp"
#include "wire/generated/d3d9_present_params_tables.generated.hpp"
#include "log/log.hpp"

/* ── helpers ─────────────────────────────────────────────────────────────── */

static constexpr uint32_t kD9CDeviceTypeHal = 0u;
static constexpr UINT kPeMaxTextureExtent = 16384u;

static void resolveWindowedPresentDefaults(D9CPresentParams& cpp, HWND effectiveHwnd,
                                           IDirect3D9* factory, UINT adapter) noexcept {
  if (cpp.windowed == 0u) return;
  if (cpp.backBufferWidth == 0u || cpp.backBufferHeight == 0u) {
    RECT r{};
    const bool haveRect = effectiveHwnd && GetClientRect(effectiveHwnd, &r) != FALSE;
    const uint32_t clientW =
        (haveRect && r.right > r.left) ? static_cast<uint32_t>(r.right - r.left) : 8u;
    const uint32_t clientH =
        (haveRect && r.bottom > r.top) ? static_cast<uint32_t>(r.bottom - r.top) : 8u;
    if (cpp.backBufferWidth == 0u) cpp.backBufferWidth = clientW;
    if (cpp.backBufferHeight == 0u) cpp.backBufferHeight = clientH;
  }
  if (cpp.backBufferFormat == static_cast<uint32_t>(D3DFMT_UNKNOWN)) {
    D3DFORMAT resolved = D3DFMT_X8R8G8B8;
    if (factory) {
      D3DDISPLAYMODE dm{};
      if (SUCCEEDED(factory->GetAdapterDisplayMode(adapter, &dm)) && dm.Format != D3DFMT_UNKNOWN) {
        resolved = dm.Format;
      }
    }
    cpp.backBufferFormat = static_cast<uint32_t>(resolved);
  }
}

static HRESULT adoptInitialWsiBinding(D9CDevice* device, D3D9PeWsiBinding& binding) noexcept {
  if (!device || !dxmt9::wsi::validAdoptionCandidate(binding)) {
    dxmt9PeReleaseWsiBindingAfterQuiescence(binding);
    return D3DERR_NOTAVAILABLE;
  }
  D9CSwapChain* swapChain = dxmt9c_device_get_swap_chain(device, 0u);
  if (!swapChain) {
    dxmt9PeReleaseWsiBindingAfterQuiescence(binding);
    return D3DERR_NOTAVAILABLE;
  }
  const HRESULT hr = dxmt9PeAdoptWsiBinding(swapChain, binding);
  dxmt9c_swapchain_release(swapChain);
  if (FAILED(hr)) {
    dxmt9PeReleaseWsiBindingAfterQuiescence(binding);
    return D3DERR_NOTAVAILABLE;
  }
  return D3D_OK;
}

static bool hasValidVertexProcessingFlags(DWORD behaviorFlags) {
  const DWORD vertexProcessing =
      behaviorFlags & (D3DCREATE_HARDWARE_VERTEXPROCESSING | D3DCREATE_MIXED_VERTEXPROCESSING |
                       D3DCREATE_SOFTWARE_VERTEXPROCESSING);
  return vertexProcessing == D3DCREATE_HARDWARE_VERTEXPROCESSING ||
         vertexProcessing == D3DCREATE_MIXED_VERTEXPROCESSING ||
         vertexProcessing == D3DCREATE_SOFTWARE_VERTEXPROCESSING;
}

static bool isSupportedFullscreenDisplayFormat(D3DFORMAT fmt) {
  return fmt == D3DFMT_X8R8G8B8 || fmt == D3DFMT_R5G6B5;
}

static bool isValidCheckDeviceAdapterFormat(D3DFORMAT fmt) {
  return fmt == D3DFMT_X8R8G8B8 || fmt == D3DFMT_R5G6B5 || fmt == D3DFMT_X1R5G5B5 ||
         fmt == D3DFMT_A2R10G10B10;
}

static bool isKnownMultiSampleType(D3DMULTISAMPLE_TYPE type) {
  return type >= D3DMULTISAMPLE_NONE && type <= D3DMULTISAMPLE_16_SAMPLES;
}

[[nodiscard]] static HRESULT validatePresentParametersD3D(const D3DPRESENT_PARAMETERS& pp,
                                                          bool extended) {
  const auto res = dxmt9::d3d9::generated::validatePresentParameters(
      static_cast<std::uint32_t>(pp.SwapEffect), pp.BackBufferCount, pp.PresentationInterval,
      static_cast<std::uint32_t>(pp.MultiSampleType), pp.MultiSampleQuality, extended);
  return res == dxmt9::d3d9::generated::PresentValidationResult::Ok ? D3D_OK : D3DERR_INVALIDCALL;
}

static D3DDEVTYPE fromCDeviceType(uint32_t type) {
  switch (type) {
    case 0:
      return D3DDEVTYPE_HAL;
    case 1:
      return D3DDEVTYPE_REF;
    case 2:
      return D3DDEVTYPE_NULLREF;
    default:
      return (D3DDEVTYPE)type;
  }
}

static void dxmt9FactoryDebugLog(const char* fmt, ...) noexcept {
  va_list args;
  va_start(args, fmt);
  try {
    dxmt9::util::vlogf(dxmt9::util::LogLevel::Debug, "dxmt9-factory", fmt, args);
  } catch (...) {
    // Logging is best-effort; allocation failure must not escape a COM
    // factory method or constructor/destructor.
  }
  va_end(args);
}

/* D9CPresentParams ← D3DPRESENT_PARAMETERS */
static D9CPresentParams toCpp(const D3DPRESENT_PARAMETERS& pp) {
  D9CPresentParams c{};
  c.backBufferWidth = pp.BackBufferWidth;
  c.backBufferHeight = pp.BackBufferHeight;
  c.backBufferFormat = (uint32_t)pp.BackBufferFormat;
  c.backBufferCount = dxmt9::d3d9::generated::effectiveBackBufferCountWithExtraFrontbuffer(
      static_cast<std::uint32_t>(pp.SwapEffect), pp.BackBufferCount,
      dxmt9::util::runtimeConfig().extraFrontbuffer);
  c.multiSampleType = (uint32_t)pp.MultiSampleType;
  c.multiSampleQuality = pp.MultiSampleQuality;
  c.swapEffect = (uint32_t)pp.SwapEffect;
  c.deviceWindow = (uint64_t)(uintptr_t)pp.hDeviceWindow;
  c.windowed = pp.Windowed ? 1u : 0u;
  c.enableAutoDepthStencil = pp.EnableAutoDepthStencil ? 1u : 0u;
  c.autoDepthStencilFormat = (uint32_t)pp.AutoDepthStencilFormat;
  c.flags = pp.Flags;
  c.fullScreenRefreshRateHz = pp.FullScreen_RefreshRateInHz;
  c.presentationInterval = pp.PresentationInterval;
  return c;
}

/* D9CDisplayModeEx ← D3DDISPLAYMODEEX */
static D9CDisplayModeEx toCdme(const D3DDISPLAYMODEEX& m) {
  D9CDisplayModeEx c{};
  c.width = m.Width;
  c.height = m.Height;
  c.refreshRate = m.RefreshRate;
  c.format = (uint32_t)m.Format;
  c.scanLineOrdering = (uint32_t)m.ScanLineOrdering;
  return c;
}

namespace {
using dxmt9::d3d9::pe::DisplayLimits;
using dxmt9::d3d9::pe::DisplayModes;
using dxmt9::d3d9::pe::DisplayRow;

static_assert(D3DSCANLINEORDERING_UNKNOWN == 0 && D3DSCANLINEORDERING_PROGRESSIVE == 1 &&
              D3DSCANLINEORDERING_INTERLACED == 2);
static_assert(D3DFMT_X8R8G8B8 == dxmt9::core::detail::kD3DFMT_X8R8G8B8 &&
              D3DFMT_R5G6B5 == dxmt9::core::detail::kD3DFMT_R5G6B5);

D3DDISPLAYMODEEX toDisplayModeEx(const DisplayRow& row) noexcept {
  return {sizeof(D3DDISPLAYMODEEX),
          row.width,
          row.height,
          row.refresh,
          static_cast<D3DFORMAT>(row.format),
          static_cast<D3DSCANLINEORDERING>(row.scan)};
}

D3DDISPLAYMODE toDisplayMode(const DisplayRow& row) noexcept {
  return {row.width, row.height, row.refresh, static_cast<D3DFORMAT>(row.format)};
}

struct WineDisplay {
  HMONITOR monitor = nullptr;
  WCHAR name[CCHDEVICENAME]{};
  DisplayLimits limits;
  DisplayModes modes;

  std::optional<DisplayRow> normalize(const DEVMODEW& dm) const noexcept {
    constexpr DWORD required = DM_PELSWIDTH | DM_PELSHEIGHT | DM_BITSPERPEL;
    if ((dm.dmFields & required) != required) return std::nullopt;
    return limits.normalize(dm.dmPelsWidth, dm.dmPelsHeight, dm.dmBitsPerPel,
                            (dm.dmFields & DM_DISPLAYFREQUENCY) ? dm.dmDisplayFrequency : 0,
                            (dm.dmFields & DM_DISPLAYFLAGS) && (dm.dmDisplayFlags & DM_INTERLACED));
  }

  std::optional<DisplayRow> current(D3DDISPLAYROTATION* rotation = nullptr) const noexcept {
    DEVMODEW dm{};
    dm.dmSize = sizeof(dm);
    if (!monitor || !EnumDisplaySettingsExW(name, ENUM_CURRENT_SETTINGS, &dm, 0))
      return std::nullopt;
    const auto row = normalize(dm);
    if (row && rotation) {
      *rotation = D3DDISPLAYROTATION_IDENTITY;
      if (dm.dmFields & DM_DISPLAYORIENTATION) {
        switch (dm.dmDisplayOrientation) {
          case DMDO_90:
            *rotation = D3DDISPLAYROTATION_90;
            break;
          case DMDO_180:
            *rotation = D3DDISPLAYROTATION_180;
            break;
          case DMDO_270:
            *rotation = D3DDISPLAYROTATION_270;
            break;
        }
      }
    }
    return row;
  }

  void discoverPrimary(D9CFactory* factory, const D9CCaps& caps) {
    MONITORINFOEXW info{};
    info.cbSize = sizeof(info);
    const auto primary = MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY);
    if (!primary || !GetMonitorInfoW(primary, &info) || !info.szDevice[0]) return;
    monitor = primary;
    std::memcpy(name, info.szDevice, sizeof(name));
    const auto renderable = [factory](D3DFORMAT format) {
      return SUCCEEDED(hr32(dxmt9c_factory_check_device_format2(
          factory, D3DADAPTER_DEFAULT, format, D3DUSAGE_RENDERTARGET, D3DRTYPE_SURFACE)));
    };
    limits = {caps.maxTextureWidth, caps.maxTextureHeight, renderable(D3DFMT_X8R8G8B8),
              renderable(D3DFMT_R5G6B5)};
    std::vector<DisplayRow> rows;
    {
      // User32 refreshes its enumeration cache at index zero. Don't interleave factories.
      static std::mutex scanMutex;
      std::lock_guard lock(scanMutex);
      for (DWORD index = 0;; ++index) {
        if (index == ENUM_REGISTRY_SETTINGS) break;
        DEVMODEW dm{};
        dm.dmSize = sizeof(dm);
        if (!EnumDisplaySettingsExW(name, index, &dm, 0)) break;
        if (auto row = normalize(dm)) rows.push_back(*row);
      }
    }
    const auto& rtCfg = dxmt9::util::runtimeConfig();
    const auto ratio = dxmt9::util::parseAspectRatio(rtCfg.forceAspectRatio);
    const std::uint32_t modeCap = dxmt9::util::generated::effectiveModeCapWithCompat(
        rtCfg.maxDisplayResolutions, rtCfg.modeCountCompatibility);
    modes = DisplayModes(rows, current(), ratio, modeCap);
    dxmt9FactoryDebugLog("Wine display modes: X8R8G8B8=%zu R5G6B5=%zu",
                         modes.view(D3DFMT_X8R8G8B8, false).size(),
                         modes.view(D3DFMT_R5G6B5, false).size());
  }

  std::span<const DisplayRow> filtered(const D3DDISPLAYMODEFILTER* filter) const noexcept {
    if (!filter) return modes.view(D3DFMT_UNKNOWN, true);
    if (filter->Size != sizeof(*filter)) return {};
    return modes.view(filter->Format, true, filter->ScanLineOrdering);
  }
};
}  // namespace

static bool isValidCheckDeviceResourceType(D3DRESOURCETYPE rtype) {
  switch (rtype) {
    case D3DRTYPE_SURFACE:
    case D3DRTYPE_TEXTURE:
    case D3DRTYPE_CUBETEXTURE:
    case D3DRTYPE_VOLUME:
    case D3DRTYPE_VOLUMETEXTURE:
    case D3DRTYPE_VERTEXBUFFER:
    case D3DRTYPE_INDEXBUFFER:
      return true;
    default:
      return false;
  }
}

/* D3DCAPS9 ← D9CCaps */
static void fillD3DCaps9(const D9CCaps& src, D3DCAPS9* out) {
  ZeroMemory(out, sizeof(*out));
  out->DeviceType = fromCDeviceType(src.deviceType);
  out->AdapterOrdinal = src.adapterOrdinal;
  out->Caps = src.caps;
  out->Caps2 = src.caps2;
  out->Caps3 = src.caps3;
  out->PresentationIntervals = src.presentationIntervals;
  out->CursorCaps = src.cursorCaps;
  out->DevCaps = src.devCaps;
  out->PrimitiveMiscCaps = src.primitiveMiscCaps;
  out->RasterCaps = src.rasterCaps;
  out->ZCmpCaps = src.zCmpCaps;
  out->SrcBlendCaps = src.srcBlendCaps;
  out->DestBlendCaps = src.destBlendCaps;
  // gap.md §C.7: source from the dedicated alphaCmpCaps slot (was
  // previously sourced from alphaBlendCaps, which is not a real
  // D3D9 capability field — D3DCAPS9 has no AlphaBlendCaps member
  // at all).
  out->AlphaCmpCaps = src.alphaCmpCaps;
  out->ShadeCaps = src.shadeCaps;
  out->TextureCaps = src.textureCaps;
  out->TextureFilterCaps = src.textureFilterCaps;
  out->CubeTextureFilterCaps = src.cubetextureFilterCaps;
  out->VolumeTextureFilterCaps = src.volumeTextureFilterCaps;
  out->TextureAddressCaps = src.textureAddressCaps;
  out->VolumeTextureAddressCaps = src.volumeTextureAddressCaps;
  out->LineCaps = src.lineCaps;
  out->MaxTextureWidth = src.maxTextureWidth;
  out->MaxTextureHeight = src.maxTextureHeight;
  out->MaxVolumeExtent = src.maxVolumeExtent;
  out->MaxTextureRepeat = src.maxTextureRepeat;
  out->MaxTextureAspectRatio = src.maxTextureAspectRatio;
  out->MaxAnisotropy = src.maxAnisotropy;
  out->MaxVertexW = src.maxVertexW;
  out->GuardBandLeft = src.guardBandLeft;
  out->GuardBandTop = src.guardBandTop;
  out->GuardBandRight = src.guardBandRight;
  out->GuardBandBottom = src.guardBandBottom;
  out->ExtentsAdjust = src.extentsAdjust;
  out->StencilCaps = src.stencilCaps;
  out->FVFCaps = src.fvfCaps;
  out->TextureOpCaps = src.textureBlendCaps;
  out->MaxTextureBlendStages = src.maxTextureBlendStages;
  out->MaxSimultaneousTextures = src.maxSimultaneousTextures;
  out->VertexProcessingCaps = src.vertexProcessingCaps;
  out->MaxActiveLights = src.maxActiveLights;
  out->MaxUserClipPlanes = src.maxUserClipPlanes;
  out->MaxVertexBlendMatrices = src.maxVertexBlendMatrices;
  out->MaxVertexBlendMatrixIndex = src.maxVertexBlendMatrixIndex;
  out->MaxPointSize = src.maxPointSize;
  out->MaxPrimitiveCount = src.maxPrimitiveCount;
  out->MaxVertexIndex = src.maxVertexIndex;
  out->MaxStreams = src.maxStreams;
  out->MaxStreamStride = src.maxStreamStride;
  out->VertexShaderVersion = src.vertexShaderVersion;
  out->MaxVertexShaderConst = src.maxVertexShaderConst;
  out->PixelShaderVersion = src.pixelShaderVersion;
  out->PixelShader1xMaxValue = src.pixelShader1xMaxValue;
  out->DevCaps2 = src.devCaps2;
  out->MaxNpatchTessellationLevel = src.maxNpatchTessellationLevel;
  out->Reserved5 = src.reserved5;
  out->MasterAdapterOrdinal = src.masterAdapterOrdinal;
  out->AdapterOrdinalInGroup = src.adapterOrdinalInGroup;
  out->NumberOfAdaptersInGroup = src.numberOfAdaptersInGroup;
  out->DeclTypes = src.declTypes;
  out->NumSimultaneousRTs = src.numSimultaneousRTs;
  out->StretchRectFilterCaps = src.stretchRectFilterCaps;
  out->VS20Caps.Caps = src.vs20Caps;
  out->VS20Caps.DynamicFlowControlDepth = (INT)src.vs20DynamicFlowControlDepth;
  out->VS20Caps.NumTemps = (INT)src.vs20NumTemps;
  out->VS20Caps.StaticFlowControlDepth = (INT)src.vs20StaticFlowControlDepth;
  out->PS20Caps.Caps = src.ps20Caps;
  out->PS20Caps.DynamicFlowControlDepth = (INT)src.ps20DynamicFlowControlDepth;
  out->PS20Caps.NumTemps = (INT)src.ps20NumTemps;
  out->PS20Caps.StaticFlowControlDepth = (INT)src.ps20StaticFlowControlDepth;
  out->PS20Caps.NumInstructionSlots = (INT)src.ps20NumInstructionSlots;
  out->VertexTextureFilterCaps = src.vertexTextureFilterCaps;
  out->MaxVShaderInstructionsExecuted = src.maxVShaderInstructionsExecuted;
  out->MaxPShaderInstructionsExecuted = src.maxPShaderInstructionsExecuted;
  out->MaxVertexShader30InstructionSlots = src.maxVertexShader30InstructionSlots;
  out->MaxPixelShader30InstructionSlots = src.maxPixelShader30InstructionSlots;
}

/* ── D3D9FactoryImpl ─────────────────────────────────────────────────────── */

class D3D9FactoryImpl final : public IDirect3D9Ex {
  std::atomic<ULONG> refs_{1};
  D9CFactory* f_;
  bool extended_ = false;
  // The unix adapter list is filled exactly once, in Factory::Factory
  // (core_factory.cpp), and nothing mutates it afterwards — dxmt9 exposes a
  // single spoofed adapter and has no hotplug/display-config listener. The
  // count is therefore immutable for this wrapper's lifetime, so resolve it
  // once instead of re-crossing the bridge on every adapter bounds check.
  // GT2 measured 191.9 of these crossings per present, all from the twelve
  // `adapter >= adapterCount()` guards below plus the public getter.
  UINT adapterCountCache_ = 0;

  struct QuadKey {
    uint32_t a, b, c, d;
    bool operator==(const QuadKey&) const noexcept = default;
  };
  struct TupleKeyHash {
    template <typename K>
    std::size_t operator()(const K& k) const noexcept {
      std::uint64_t h = 14695981039346656037ull;
      const auto* p = reinterpret_cast<const std::byte*>(&k);
      for (std::size_t i = 0; i < sizeof(K); ++i) {
        h ^= static_cast<std::uint8_t>(p[i]);
        h *= 1099511628211ull;
      }
      return static_cast<std::size_t>(h ^ (h >> 33));
    }
  };
  std::mutex cacheMutex_;
  bool adapterCapsValid_ = false;
  D9CCaps adapterCapsCache_{};
  bool adapterIdValid_ = false;
  D9CAdapterIdentifier adapterIdCache_{};
  std::vector<WineDisplay> displays_;
  bool adapterLuidValid_ = false;
  LUID adapterLuidCache_{};
  std::unordered_map<QuadKey, HRESULT, TupleKeyHash> checkDeviceFormatCache_;
  std::unordered_map<QuadKey, HRESULT, TupleKeyHash> checkDeviceTypeCache_;
  std::unordered_map<QuadKey, HRESULT, TupleKeyHash> checkDeviceMsCache_;

public:
  explicit D3D9FactoryImpl(D9CFactory* f, bool extended) : f_(f), extended_(extended) {
    dxmt9FactoryDebugLog("ctor this=%p factory=%p extended=%u", this, f_, extended_ ? 1u : 0u);
    adapterCountCache_ = dxmt9c_factory_adapter_count(f_);
    displays_.resize(adapterCountCache_);
    // The provider exposes a single GPU. Never assign the primary monitor to an
    // additional ordinal without an explicit Wine display association.
    if (adapterCountCache_ && SUCCEEDED(hr32(dxmt9c_factory_get_caps(f_, 0, &adapterCapsCache_)))) {
      adapterCapsValid_ = true;
      displays_[0].discoverPrimary(f_, adapterCapsCache_);
    }
  }

private:
  UINT adapterCount() const noexcept { return adapterCountCache_; }

public:
  ~D3D9FactoryImpl() {
    dxmt9FactoryDebugLog("dtor this=%p factory=%p", this, f_);
    dxmt9c_factory_release(f_);
  }

  /* ── IUnknown ── */

  ULONG STDMETHODCALLTYPE AddRef() noexcept override {
    return refs_.fetch_add(1u, std::memory_order_relaxed) + 1u;
  }
  ULONG STDMETHODCALLTYPE Release() noexcept override {
    const ULONG r = refs_.fetch_sub(1u, std::memory_order_acq_rel) - 1u;
    if (!r) delete this;
    return r;
  }
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) noexcept override {
    if (!ppv) return E_POINTER;
    if (IsEqualGUID(riid, IID_IUnknown) || IsEqualGUID(riid, IID_IDirect3D9)) {
      *ppv = static_cast<IDirect3D9*>(this);
      AddRef();
      return S_OK;
    }
    if (IsEqualGUID(riid, IID_IDirect3D9Ex)) {
      if (!extended_) {
        *ppv = nullptr;
        return E_NOINTERFACE;
      }
      *ppv = static_cast<IDirect3D9Ex*>(this);
      AddRef();
      return S_OK;
    }
    *ppv = nullptr;
    return E_NOINTERFACE;
  }

  /* ── IDirect3D9 ── */

  HRESULT STDMETHODCALLTYPE RegisterSoftwareDevice(void*) noexcept override {
    return D3DERR_INVALIDCALL;
  }

  UINT STDMETHODCALLTYPE GetAdapterCount() noexcept override {
    dxmt9FactoryDebugLog("GetAdapterCount");
    return adapterCount();
  }

  HRESULT STDMETHODCALLTYPE GetAdapterIdentifier(UINT adapter, DWORD /*flags*/,
                                                 D3DADAPTER_IDENTIFIER9* pId) noexcept override {
    if (!pId || adapter >= adapterCount()) return D3DERR_INVALIDCALL;
    dxmt9FactoryDebugLog("GetAdapterIdentifier adapter=%u", adapter);
    D9CAdapterIdentifier ci{};
    HRESULT hr = S_OK;
    {
      std::lock_guard<std::mutex> lock(cacheMutex_);
      if (adapter == 0u && adapterCountCache_ > 0u && adapterIdValid_) {
        ci = adapterIdCache_;
      } else {
        hr = hr32(dxmt9c_factory_get_adapter_identifier(f_, adapter, &ci));
        if (SUCCEEDED(hr) && adapter == 0u) {
          adapterIdCache_ = ci;
          adapterIdValid_ = true;
        }
      }
    }
    if (FAILED(hr)) return hr;
    memcpy(pId->Driver, ci.driver, sizeof(pId->Driver));
    memcpy(pId->Description, ci.description, sizeof(pId->Description));
    std::memset(pId->DeviceName, 0, sizeof(pId->DeviceName));
    WideCharToMultiByte(CP_ACP, 0, displays_[adapter].name, -1, pId->DeviceName,
                        sizeof(pId->DeviceName), nullptr, nullptr);
    pId->DriverVersion.QuadPart = (LONGLONG)ci.driverVersion;
    pId->VendorId = ci.vendorId;
    pId->DeviceId = ci.deviceId;
    pId->SubSysId = ci.subSysId;
    pId->Revision = ci.revision;
    memcpy(&pId->DeviceIdentifier, ci.deviceIdentifier, sizeof(pId->DeviceIdentifier));
    pId->WHQLLevel = ci.whqlLevel;
    dxmt9FactoryDebugLog(
        "GetAdapterIdentifier -> driver=%s desc=%s device=%s vendor=0x%04x deviceId=0x%04x "
        "subsys=0x%08x rev=%u driverVersion=0x%llx",
        pId->Driver, pId->Description, pId->DeviceName, (unsigned)pId->VendorId,
        (unsigned)pId->DeviceId, (unsigned)pId->SubSysId, (unsigned)pId->Revision,
        static_cast<unsigned long long>(pId->DriverVersion.QuadPart));
    return S_OK;
  }

  UINT STDMETHODCALLTYPE GetAdapterModeCount(UINT adapter, D3DFORMAT fmt) noexcept override {
    if (adapter >= adapterCount()) return 0;
    return static_cast<UINT>(displays_[adapter].modes.view(fmt, false).size());
  }

  HRESULT STDMETHODCALLTYPE EnumAdapterModes(UINT adapter, D3DFORMAT fmt, UINT mode,
                                             D3DDISPLAYMODE* out) noexcept override {
    if (!out || adapter >= adapterCount()) return D3DERR_INVALIDCALL;
    const auto rows = displays_[adapter].modes.view(fmt, false);
    if (mode >= rows.size()) return D3DERR_INVALIDCALL;
    *out = toDisplayMode(rows[mode]);
    return D3D_OK;
  }

  HRESULT STDMETHODCALLTYPE GetAdapterDisplayMode(UINT adapter,
                                                  D3DDISPLAYMODE* out) noexcept override {
    if (!out || adapter >= adapterCount()) return D3DERR_INVALIDCALL;
    const auto row = displays_[adapter].current();
    if (!row) return D3DERR_NOTAVAILABLE;
    *out = toDisplayMode(*row);
    return D3D_OK;
  }

  bool supportsFullscreen(UINT adapter, const D3DPRESENT_PARAMETERS& pp,
                          const D3DDISPLAYMODEEX* mode) const noexcept {
    if (pp.Windowed) return true;
    if (adapter >= adapterCount()) return false;
    const auto format =
        pp.BackBufferFormat == D3DFMT_A8R8G8B8 ? D3DFMT_X8R8G8B8 : pp.BackBufferFormat;
    if (mode && mode->Format != format) return false;
    const UINT refresh = pp.FullScreen_RefreshRateInHz;
    if (mode && refresh && mode->RefreshRate && mode->RefreshRate != refresh) return false;
    return displays_[adapter].modes.supports(
        pp.BackBufferWidth, pp.BackBufferHeight, format,
        mode && mode->RefreshRate ? mode->RefreshRate : refresh,
        mode ? mode->ScanLineOrdering : D3DSCANLINEORDERING_UNKNOWN);
  }

  HRESULT STDMETHODCALLTYPE CheckDeviceType(UINT adapter, D3DDEVTYPE deviceType,
                                            D3DFORMAT adapterFmt, D3DFORMAT backFmt,
                                            BOOL windowed) noexcept override {
    dxmt9FactoryDebugLog(
        "CheckDeviceType adapter=%u devType=%u adapterFmt=%u backFmt=%u windowed=%u", adapter,
        (unsigned)deviceType, (unsigned)adapterFmt, (unsigned)backFmt, windowed ? 1u : 0u);
    const auto pairCheck = dxmt9::d3d9::generated::checkDeviceTypePair(
        adapter, adapterCount(), static_cast<std::uint32_t>(deviceType),
        static_cast<std::uint32_t>(adapterFmt), static_cast<std::uint32_t>(backFmt),
        windowed != FALSE);
    if (pairCheck == dxmt9::d3d9::generated::FactoryCheckOutcome::InvalidCall) {
      dxmt9FactoryDebugLog("CheckDeviceType -> invalid adapter=%u devType=%u", adapter,
                           (unsigned)deviceType);
      return D3DERR_INVALIDCALL;
    }
    if (pairCheck == dxmt9::d3d9::generated::FactoryCheckOutcome::NotAvailable) {
      dxmt9FactoryDebugLog("CheckDeviceType -> unavailable devType=%u adapterFmt=%u backFmt=%u",
                           (unsigned)deviceType, (unsigned)adapterFmt, (unsigned)backFmt);
      return D3DERR_NOTAVAILABLE;
    }
    if (!windowed && (!isSupportedFullscreenDisplayFormat(adapterFmt) ||
                      displays_[adapter].modes.view(adapterFmt, false).empty())) {
      dxmt9FactoryDebugLog("CheckDeviceType -> unsupported fullscreen display fmt=%u",
                           (unsigned)adapterFmt);
      return D3DERR_NOTAVAILABLE;
    }
    const QuadKey key{adapter, static_cast<uint32_t>(adapterFmt), static_cast<uint32_t>(backFmt),
                      windowed ? 1u : 0u};
    HRESULT hr = S_OK;
    {
      std::lock_guard<std::mutex> lock(cacheMutex_);
      if (const auto it = checkDeviceTypeCache_.find(key); it != checkDeviceTypeCache_.end()) {
        hr = it->second;
      } else {
        hr = hr32(dxmt9c_factory_check_device_type(f_, adapter, kD9CDeviceTypeHal,
                                                   (uint32_t)adapterFmt, (uint32_t)backFmt,
                                                   windowed ? 1u : 0u));
        checkDeviceTypeCache_.emplace(key, hr);
      }
    }
    dxmt9FactoryDebugLog("CheckDeviceType -> hr=0x%08x", (unsigned)hr);
    return hr;
  }

  HRESULT STDMETHODCALLTYPE CheckDeviceFormat(UINT adapter, D3DDEVTYPE deviceType,
                                              D3DFORMAT adapterFmt, DWORD usage,
                                              D3DRESOURCETYPE rtype,
                                              D3DFORMAT fmt) noexcept override {
    dxmt9FactoryDebugLog(
        "CheckDeviceFormat adapter=%u devType=%u adapterFmt=%u rtype=%u fmt=%u usage=0x%x", adapter,
        (unsigned)deviceType, (unsigned)adapterFmt, (unsigned)rtype, (unsigned)fmt,
        (unsigned)usage);
    if (const auto gate = dxmt9::d3d9::generated::validateFactoryAdapterAndDevType(
            adapter, adapterCount(), static_cast<std::uint32_t>(deviceType));
        gate != dxmt9::d3d9::generated::FactoryCheckOutcome::Ok) {
      dxmt9FactoryDebugLog("CheckDeviceFormat -> rejected adapter=%u devType=%u", adapter,
                           (unsigned)deviceType);
      return gate == dxmt9::d3d9::generated::FactoryCheckOutcome::NotAvailable ? D3DERR_NOTAVAILABLE
                                                                               : D3DERR_INVALIDCALL;
    }
    if (adapterFmt == D3DFMT_UNKNOWN) {
      dxmt9FactoryDebugLog("CheckDeviceFormat -> unknown adapterFmt");
      return D3DERR_INVALIDCALL;
    }
    if (!isValidCheckDeviceAdapterFormat(adapterFmt)) {
      dxmt9FactoryDebugLog("CheckDeviceFormat -> unsupported adapterFmt=%u", (unsigned)adapterFmt);
      return D3DERR_NOTAVAILABLE;
    }
    if (!isValidCheckDeviceResourceType(rtype)) {
      dxmt9FactoryDebugLog("CheckDeviceFormat -> invalid rtype=%u", (unsigned)rtype);
      return D3DERR_INVALIDCALL;
    }
    /* Wine `dlls/d3d9/tests/device.c::test_check_device_format` (~line
         * 12634): VERTEXBUFFER / INDEXBUFFER return D3DERR_INVALIDCALL
         * regardless of usage flags. Wine itself marks these todo_wine, but
         * the expected Windows behaviour is the INVALIDCALL we set here. */
    if (rtype == D3DRTYPE_VERTEXBUFFER || rtype == D3DRTYPE_INDEXBUFFER) {
      dxmt9FactoryDebugLog("CheckDeviceFormat -> VB/IB rtype rejected rtype=%u", (unsigned)rtype);
      return D3DERR_INVALIDCALL;
    }
    // AUTOGEN is a 2D/cube texture capability. Wine rejects the
    // DYNAMIC+AUTOGEN combination and volume/surface resource queries;
    // volume texture creation is rejected by the matching PE creation
    // validator as well.
    if ((usage & D3DUSAGE_AUTOGENMIPMAP) != 0u) {
      if (!dxmt9::d3d9::generated::isAutogenQueryAllowed((usage & D3DUSAGE_DYNAMIC) != 0u,
                                                         static_cast<std::uint32_t>(rtype))) {
        dxmt9FactoryDebugLog(
            "CheckDeviceFormat -> unsupported AUTOGEN usage/rtype usage=0x%x rtype=%u",
            (unsigned)usage, (unsigned)rtype);
        return D3DERR_NOTAVAILABLE;
      }
    }
    /* Hardware shadow depth textures (D24S8/D24X8/D16/D24FS8) are supported
     * via Metal depth2d<float>::sample_compare (MTLCompareFunctionLessEqual).
     * D32 and unsupported/lockable-only depth formats report NOTAVAILABLE for
     * D3DRTYPE_TEXTURE + D3DUSAGE_DEPTHSTENCIL, matching Windows D3D9 GPUs / DXVK. */
    if (dxmt9::d3d9::generated::isYuvFourcc(static_cast<std::uint32_t>(fmt)) &&
        (rtype != D3DRTYPE_SURFACE || usage != 0u)) {
      dxmt9FactoryDebugLog("CheckDeviceFormat -> YUV only supported for D3DRTYPE_SURFACE usage=0");
      return D3DERR_NOTAVAILABLE;
    }
    if (rtype == D3DRTYPE_TEXTURE && (usage & D3DUSAGE_DEPTHSTENCIL) &&
        !dxmt9::d3d9::generated::isDepthAsTextureAllowed(static_cast<std::uint32_t>(fmt))) {
      dxmt9FactoryDebugLog("CheckDeviceFormat -> depth-as-texture NOTAVAILABLE fmt=%u",
                           (unsigned)fmt);
      return D3DERR_NOTAVAILABLE;
    }
    // A30: depth-stencil formats are invalid for volume and cube textures.
    if ((rtype == D3DRTYPE_VOLUMETEXTURE || rtype == D3DRTYPE_CUBETEXTURE) &&
        dxmt9::d3d9::generated::isDepthStencilD3dFormat(static_cast<std::uint32_t>(fmt))) {
      dxmt9FactoryDebugLog("CheckDeviceFormat -> depth volume/cube NOTAVAILABLE fmt=%u rtype=%u",
                           (unsigned)fmt, (unsigned)rtype);
      return D3DERR_NOTAVAILABLE;
    }
    HRESULT hr = S_OK;
    {
      const QuadKey key{adapter, static_cast<uint32_t>(fmt), usage, static_cast<uint32_t>(rtype)};
      std::lock_guard<std::mutex> lock(cacheMutex_);
      if (const auto it = checkDeviceFormatCache_.find(key); it != checkDeviceFormatCache_.end()) {
        hr = it->second;
      } else {
        hr = hr32(dxmt9c_factory_check_device_format2(f_, adapter, (uint32_t)fmt, usage,
                                                      (uint32_t)rtype));
        checkDeviceFormatCache_.emplace(key, hr);
      }
    }
    /* A successful AUTOGENMIPMAP query is real support: the public
         * texture exposes level 0 while the unix provider allocates and
         * generates the complete hidden Metal mip pyramid. Unsupported
         * format/usage combinations retain the provider's NOTAVAILABLE. */
    dxmt9FactoryDebugLog("CheckDeviceFormat -> hr=0x%08x", (unsigned)hr);
    return hr;
  }

  HRESULT STDMETHODCALLTYPE CheckDeviceMultiSampleType(UINT adapter, D3DDEVTYPE deviceType,
                                                       D3DFORMAT fmt, BOOL windowed,
                                                       D3DMULTISAMPLE_TYPE msType,
                                                       DWORD* pQuality) noexcept override {
    dxmt9FactoryDebugLog(
        "CheckDeviceMultiSampleType adapter=%u devType=%u fmt=%u windowed=%u msType=%u", adapter,
        (unsigned)deviceType, (unsigned)fmt, windowed ? 1u : 0u, (unsigned)msType);
    if (const auto gate = dxmt9::d3d9::generated::validateFactoryAdapterAndDevType(
            adapter, adapterCount(), static_cast<std::uint32_t>(deviceType));
        gate != dxmt9::d3d9::generated::FactoryCheckOutcome::Ok) {
      if (gate == dxmt9::d3d9::generated::FactoryCheckOutcome::NotAvailable && pQuality) {
        *pQuality = 0u;
      }
      dxmt9FactoryDebugLog("CheckDeviceMultiSampleType -> rejected adapter=%u devType=%u", adapter,
                           (unsigned)deviceType);
      return gate == dxmt9::d3d9::generated::FactoryCheckOutcome::NotAvailable ? D3DERR_NOTAVAILABLE
                                                                               : D3DERR_INVALIDCALL;
    }
    if (fmt == D3DFMT_UNKNOWN || !isKnownMultiSampleType(msType)) {
      dxmt9FactoryDebugLog("CheckDeviceMultiSampleType -> invalid fmt/msType fmt=%u msType=%u",
                           (unsigned)fmt, (unsigned)msType);
      return D3DERR_INVALIDCALL;
    }
    /* Wine `dlls/d3d9/tests/device.c::test_check_device_type` /
         * test_invalid_multisample: D3DMULTISAMPLE_NONE on a valid
         * (non-UNKNOWN) format always reports exactly one quality level
         * and succeeds, independent of any hardware MSAA support. Pin
         * the contract here so the oracle's quality_levels==1
         * expectation does not depend on the C-backend resolving NONE. */
    if (msType == D3DMULTISAMPLE_NONE) {
      if (pQuality) *pQuality = 1u;
      dxmt9FactoryDebugLog("CheckDeviceMultiSampleType -> NONE quality=1");
      return D3D_OK;
    }
    HRESULT hr = S_OK;
    {
      const QuadKey key{adapter, static_cast<uint32_t>(fmt), static_cast<uint32_t>(msType),
                        windowed ? 1u : 0u};
      std::lock_guard<std::mutex> lock(cacheMutex_);
      if (const auto it = checkDeviceMsCache_.find(key); it != checkDeviceMsCache_.end()) {
        hr = it->second;
      } else {
        hr = hr32(dxmt9c_factory_check_device_multisample(f_, adapter, (uint32_t)fmt,
                                                          (uint32_t)msType, windowed ? 1u : 0u));
        checkDeviceMsCache_.emplace(key, hr);
      }
    }
    if (pQuality) *pQuality = SUCCEEDED(hr) ? 1u : 0u;
    dxmt9FactoryDebugLog("CheckDeviceMultiSampleType -> hr=0x%08x quality=%u", (unsigned)hr,
                         pQuality ? (unsigned)*pQuality : 0u);
    return hr;
  }

  HRESULT STDMETHODCALLTYPE CheckDepthStencilMatch(UINT adapter, D3DDEVTYPE deviceType,
                                                   D3DFORMAT adapterFmt, D3DFORMAT rtFmt,
                                                   D3DFORMAT dsFmt) noexcept override {
    // F-CAPS-1.1 / F-CAPS-1.3: uniform (adapter, deviceType) gate + reflected DS pair table.
    const auto outcome = dxmt9::d3d9::generated::checkDepthStencilMatch(
        adapter, adapterCount(), static_cast<std::uint32_t>(deviceType),
        static_cast<std::uint32_t>(rtFmt), static_cast<std::uint32_t>(dsFmt));
    const HRESULT hr = outcome == dxmt9::d3d9::generated::FactoryCheckOutcome::Ok
                           ? S_OK
                           : (outcome == dxmt9::d3d9::generated::FactoryCheckOutcome::InvalidCall
                                  ? D3DERR_INVALIDCALL
                                  : D3DERR_NOTAVAILABLE);
    dxmt9FactoryDebugLog("CheckDepthStencilMatch adapterFmt=%u rtFmt=%u dsFmt=%u -> hr=0x%08x",
                         (unsigned)adapterFmt, (unsigned)rtFmt, (unsigned)dsFmt, (unsigned)hr);
    return hr;
  }

  HRESULT STDMETHODCALLTYPE CheckDeviceFormatConversion(UINT adapter, D3DDEVTYPE deviceType,
                                                        D3DFORMAT srcFmt,
                                                        D3DFORMAT dstFmt) noexcept override {
    // F-CAPS-1.1 / F-CAPS-1.3: uniform (adapter, deviceType) gate + reflected conversion table.
    const auto outcome = dxmt9::d3d9::generated::checkFormatConversion(
        adapter, adapterCount(), static_cast<std::uint32_t>(deviceType),
        static_cast<std::uint32_t>(srcFmt), static_cast<std::uint32_t>(dstFmt));
    const HRESULT hr = outcome == dxmt9::d3d9::generated::FactoryCheckOutcome::Ok
                           ? D3D_OK
                           : (outcome == dxmt9::d3d9::generated::FactoryCheckOutcome::InvalidCall
                                  ? D3DERR_INVALIDCALL
                                  : D3DERR_NOTAVAILABLE);
    dxmt9FactoryDebugLog("CheckDeviceFormatConversion src=%u dst=%u -> hr=0x%08x", (unsigned)srcFmt,
                         (unsigned)dstFmt, (unsigned)hr);
    return hr;
  }

  HRESULT STDMETHODCALLTYPE GetDeviceCaps(UINT adapter, D3DDEVTYPE deviceType,
                                          D3DCAPS9* pCaps) noexcept override {
    if (!pCaps) return D3DERR_INVALIDCALL;
    dxmt9FactoryDebugLog("GetDeviceCaps adapter=%u devType=%u", adapter, (unsigned)deviceType);
    const auto gate = dxmt9::d3d9::generated::validateFactoryAdapterAndDevType(
        adapter, adapterCount(), static_cast<std::uint32_t>(deviceType));
    if (gate == dxmt9::d3d9::generated::FactoryCheckOutcome::InvalidCall) {
      dxmt9FactoryDebugLog("GetDeviceCaps -> invalid adapter=%u devType=%u", adapter,
                           (unsigned)deviceType);
      return D3DERR_INVALIDCALL;
    }
    if (gate == dxmt9::d3d9::generated::FactoryCheckOutcome::NotAvailable) {
      dxmt9FactoryDebugLog("GetDeviceCaps -> unsupported devType=%u", (unsigned)deviceType);
      return D3DERR_NOTAVAILABLE;
    }
    D9CCaps cc{};
    HRESULT hr = S_OK;
    {
      std::lock_guard<std::mutex> lock(cacheMutex_);
      if (adapter == 0u && adapterCountCache_ > 0u && adapterCapsValid_) {
        cc = adapterCapsCache_;
      } else {
        hr = hr32(dxmt9c_factory_get_caps(f_, adapter, &cc));
        if (SUCCEEDED(hr) && adapter == 0u) {
          adapterCapsCache_ = cc;
          adapterCapsValid_ = true;
        }
      }
    }
    if (SUCCEEDED(hr)) {
      fillD3DCaps9(cc, pCaps);
      pCaps->DeviceType = deviceType;
      dxmt9FactoryDebugLog(
          "GetDeviceCaps -> vs=0x%08x ps=0x%08x maxTex=%ux%u maxRT=%u maxLights=%u maxStreams=%u "
          "maxAniso=%u intervals=0x%x devCaps=0x%x rasterCaps=0x%x texCaps=0x%x textureOpCaps=0x%x",
          (unsigned)pCaps->VertexShaderVersion, (unsigned)pCaps->PixelShaderVersion,
          (unsigned)pCaps->MaxTextureWidth, (unsigned)pCaps->MaxTextureHeight,
          (unsigned)pCaps->NumSimultaneousRTs, (unsigned)pCaps->MaxActiveLights,
          (unsigned)pCaps->MaxStreams, (unsigned)pCaps->MaxAnisotropy,
          (unsigned)pCaps->PresentationIntervals, (unsigned)pCaps->DevCaps,
          (unsigned)pCaps->RasterCaps, (unsigned)pCaps->TextureCaps,
          (unsigned)pCaps->TextureOpCaps);
    }
    return hr;
  }

  HMONITOR STDMETHODCALLTYPE GetAdapterMonitor(UINT adapter) noexcept override {
    return adapter < adapterCount() ? displays_[adapter].monitor : nullptr;
  }

  HRESULT STDMETHODCALLTYPE CreateDevice(UINT adapter, D3DDEVTYPE deviceType, HWND hwnd,
                                         DWORD behaviorFlags, D3DPRESENT_PARAMETERS* pPP,
                                         IDirect3DDevice9** ppDevice) noexcept override {
    if (ppDevice) *ppDevice = nullptr;
    if (!pPP || !ppDevice) return D3DERR_INVALIDCALL;
    dxmt9FactoryDebugLog(
        "CreateDevice adapter=%u devType=%u hwnd=%p behavior=0x%x windowed=%u size=%ux%u fmt=%u",
        adapter, (unsigned)deviceType, hwnd, (unsigned)behaviorFlags, pPP->Windowed ? 1u : 0u,
        (unsigned)pPP->BackBufferWidth, (unsigned)pPP->BackBufferHeight,
        (unsigned)pPP->BackBufferFormat);
    if (const auto gate = dxmt9::d3d9::generated::validateFactoryAdapterAndDevType(
            adapter, adapterCount(), static_cast<std::uint32_t>(deviceType));
        gate != dxmt9::d3d9::generated::FactoryCheckOutcome::Ok) {
      if (gate == dxmt9::d3d9::generated::FactoryCheckOutcome::InvalidCall) {
        dxmt9FactoryDebugLog("CreateDevice -> invalid adapter=%u devType=%u", adapter,
                             (unsigned)deviceType);
        return D3DERR_INVALIDCALL;
      }
      if (!hasValidVertexProcessingFlags(behaviorFlags)) return D3DERR_INVALIDCALL;
      dxmt9FactoryDebugLog("CreateDevice -> unsupported devType=%u", (unsigned)deviceType);
      return D3DERR_NOTAVAILABLE;
    }
    if (!hasValidVertexProcessingFlags(behaviorFlags)) return D3DERR_INVALIDCALL;
    if (const HRESULT validateHr = validatePresentParametersD3D(*pPP, false); FAILED(validateHr)) {
      dxmt9FactoryDebugLog("CreateDevice -> invalid present parameters hr=0x%08x",
                           (unsigned)validateHr);
      return validateHr;
    }
    if (!supportsFullscreen(adapter, *pPP, nullptr)) return D3DERR_INVALIDCALL;
    D9CPresentParams cpp = toCpp(*pPP);
    HWND effectiveHwnd = pPP->hDeviceWindow ? pPP->hDeviceWindow : hwnd;
    if (!cpp.deviceWindow) {
      cpp.deviceWindow = (uint64_t)(uintptr_t)hwnd;
    }
    resolveWindowedPresentDefaults(cpp, effectiveHwnd, this, adapter);
    if (cpp.backBufferWidth == 0u || cpp.backBufferHeight == 0u ||
        cpp.backBufferWidth > kPeMaxTextureExtent || cpp.backBufferHeight > kPeMaxTextureExtent) {
      return D3DERR_INVALIDCALL;
    }
    const bool deferWsi = dxmt9::util::runtimeConfig().deferSurfaceCreation;
    D3D9PeWsiBinding wsiBinding{};
    wsiBinding.hwnd = cpp.deviceWindow;
    if (!deferWsi) {
      wsiBinding = dxmt9PeAcquireWsiBinding(
          reinterpret_cast<HWND>(static_cast<uintptr_t>(cpp.deviceWindow)));
      if (!dxmt9::wsi::validAdoptionCandidate(wsiBinding)) {
        return D3DERR_NOTAVAILABLE;
      }
    }
    D9CDevice* dev = nullptr;
    const HRESULT hr = hr32(dxmt9c_factory_create_device2(f_, adapter, &cpp, behaviorFlags, nullptr,
                                                          extended_ ? 1u : 0u, &dev));
    if (FAILED(hr)) {
      if (!deferWsi) {
        dxmt9PeReleaseWsiBindingAfterQuiescence(wsiBinding);
      }
      dxmt9FactoryDebugLog("CreateDevice -> failed hr=0x%08x", (unsigned)hr);
      return hr;
    }
    if (!dev) {
      if (!deferWsi) {
        dxmt9PeReleaseWsiBindingAfterQuiescence(wsiBinding);
      }
      dxmt9FactoryDebugLog("CreateDevice -> succeeded without device");
      return D3DERR_INVALIDCALL;
    }
    if (!deferWsi && FAILED(adoptInitialWsiBinding(dev, wsiBinding))) {
      dxmt9c_device_release(dev);
      return D3DERR_NOTAVAILABLE;
    }
    HRESULT createFailure = D3DERR_NOTAVAILABLE;
    *ppDevice =
        CreateDeviceImpl(dev, this, adapter, deviceType, behaviorFlags, hwnd, extended_, pPP->Flags,
                         std::move(wsiBinding), &createFailure, deferWsi, pPP->Windowed != FALSE);
    if (!*ppDevice) {
      dxmt9FactoryDebugLog("CreateDevice -> command chunk negotiation failed");
      return createFailure;
    }
    D9CPresentParams actualPp = cpp;
    if (D9CSwapChain* chain = dxmt9c_device_get_swap_chain(dev, 0u)) {
      D9CPresentParams queried{};
      if (SUCCEEDED(hr32(dxmt9c_swapchain_get_present_params(chain, &queried)))) {
        actualPp = queried;
        pPP->BackBufferWidth = actualPp.backBufferWidth;
        pPP->BackBufferHeight = actualPp.backBufferHeight;
        pPP->BackBufferFormat = static_cast<D3DFORMAT>(actualPp.backBufferFormat);
        pPP->BackBufferCount = actualPp.backBufferCount;
      }
      dxmt9c_swapchain_release(chain);
    }
    if (!pPP->Windowed) {
      dxmt9PeApplyFullscreenWindowState(dev, effectiveHwnd, GetAdapterMonitor(adapter),
                                        actualPp.backBufferWidth, actualPp.backBufferHeight,
                                        behaviorFlags);
    } else {
      dxmt9PeApplyBorderlessWindowStyle(effectiveHwnd);
    }
    dxmt9FactoryDebugLog("CreateDevice -> device=%p", *ppDevice);
    return S_OK;
  }

  /* ── IDirect3D9Ex ── */

  UINT STDMETHODCALLTYPE
  GetAdapterModeCountEx(UINT adapter, const D3DDISPLAYMODEFILTER* pFilter) noexcept override {
    if (adapter >= adapterCount()) return 0;
    return static_cast<UINT>(displays_[adapter].filtered(pFilter).size());
  }

  HRESULT STDMETHODCALLTYPE EnumAdapterModesEx(UINT adapter, const D3DDISPLAYMODEFILTER* filter,
                                               UINT mode, D3DDISPLAYMODEEX* out) noexcept override {
    if (!out || out->Size != sizeof(*out) || adapter >= adapterCount()) return D3DERR_INVALIDCALL;
    const auto rows = displays_[adapter].filtered(filter);
    if (mode >= rows.size()) return D3DERR_INVALIDCALL;
    *out = toDisplayModeEx(rows[mode]);
    return D3D_OK;
  }

  HRESULT STDMETHODCALLTYPE GetAdapterDisplayModeEx(
      UINT adapter, D3DDISPLAYMODEEX* out, D3DDISPLAYROTATION* rotation) noexcept override {
    if (!out || out->Size != sizeof(*out) || adapter >= adapterCount()) return D3DERR_INVALIDCALL;
    const auto row = displays_[adapter].current(rotation);
    if (!row) return D3DERR_NOTAVAILABLE;
    *out = toDisplayModeEx(*row);
    return D3D_OK;
  }

  HRESULT STDMETHODCALLTYPE CreateDeviceEx(UINT adapter, D3DDEVTYPE deviceType, HWND hwnd,
                                           DWORD behaviorFlags, D3DPRESENT_PARAMETERS* pPP,
                                           D3DDISPLAYMODEEX* pFsMode,
                                           IDirect3DDevice9Ex** ppDevice) noexcept override {
    if (ppDevice) *ppDevice = nullptr;
    if (!pPP || !ppDevice) return D3DERR_INVALIDCALL;
    dxmt9FactoryDebugLog(
        "CreateDeviceEx adapter=%u devType=%u hwnd=%p behavior=0x%x windowed=%u size=%ux%u fmt=%u "
        "fsMode=%d",
        adapter, (unsigned)deviceType, hwnd, (unsigned)behaviorFlags, pPP->Windowed ? 1u : 0u,
        (unsigned)pPP->BackBufferWidth, (unsigned)pPP->BackBufferHeight,
        (unsigned)pPP->BackBufferFormat, pFsMode ? 1 : 0);
    if (const auto gate = dxmt9::d3d9::generated::validateFactoryAdapterAndDevType(
            adapter, adapterCount(), static_cast<std::uint32_t>(deviceType));
        gate != dxmt9::d3d9::generated::FactoryCheckOutcome::Ok) {
      if (gate == dxmt9::d3d9::generated::FactoryCheckOutcome::InvalidCall) {
        dxmt9FactoryDebugLog("CreateDeviceEx -> invalid adapter=%u devType=%u", adapter,
                             (unsigned)deviceType);
        return D3DERR_INVALIDCALL;
      }
      if (!hasValidVertexProcessingFlags(behaviorFlags)) return D3DERR_INVALIDCALL;
      dxmt9FactoryDebugLog("CreateDeviceEx -> unsupported devType=%u", (unsigned)deviceType);
      return D3DERR_NOTAVAILABLE;
    }
    if (!hasValidVertexProcessingFlags(behaviorFlags)) return D3DERR_INVALIDCALL;
    if (const HRESULT validateHr = validatePresentParametersD3D(*pPP, true); FAILED(validateHr)) {
      dxmt9FactoryDebugLog("CreateDeviceEx -> invalid present parameters hr=0x%08x",
                           (unsigned)validateHr);
      return validateHr;
    }
    if (!dxmt9::d3d9::generated::validateResetExMode(
            pPP->Windowed != FALSE, pFsMode != nullptr, pFsMode ? pFsMode->Size : 0u,
            sizeof(D3DDISPLAYMODEEX), pFsMode ? pFsMode->Width : 0u, pFsMode ? pFsMode->Height : 0u,
            pPP->BackBufferWidth, pPP->BackBufferHeight)) {
      dxmt9FactoryDebugLog("CreateDeviceEx -> invalid fullscreen mode parameters");
      return D3DERR_INVALIDCALL;
    }
    if (!supportsFullscreen(adapter, *pPP, pFsMode)) return D3DERR_INVALIDCALL;
    D9CPresentParams cpp = toCpp(*pPP);
    HWND effectiveHwnd = pPP->hDeviceWindow ? pPP->hDeviceWindow : hwnd;
    if (!cpp.deviceWindow) {
      cpp.deviceWindow = (uint64_t)(uintptr_t)hwnd;
    }
    resolveWindowedPresentDefaults(cpp, effectiveHwnd, this, adapter);
    if (cpp.backBufferWidth == 0u || cpp.backBufferHeight == 0u ||
        cpp.backBufferWidth > kPeMaxTextureExtent || cpp.backBufferHeight > kPeMaxTextureExtent) {
      return D3DERR_INVALIDCALL;
    }
    const bool deferWsi = dxmt9::util::runtimeConfig().deferSurfaceCreation;
    D3D9PeWsiBinding wsiBinding{};
    wsiBinding.hwnd = cpp.deviceWindow;
    if (!deferWsi) {
      wsiBinding = dxmt9PeAcquireWsiBinding(
          reinterpret_cast<HWND>(static_cast<uintptr_t>(cpp.deviceWindow)));
      if (!dxmt9::wsi::validAdoptionCandidate(wsiBinding)) {
        return D3DERR_NOTAVAILABLE;
      }
    }
    D9CDisplayModeEx cdme{};
    if (pFsMode) cdme = toCdme(*pFsMode);
    D9CDevice* dev = nullptr;
    const HRESULT hr = hr32(dxmt9c_factory_create_device2(f_, adapter, &cpp, behaviorFlags,
                                                          pFsMode ? &cdme : nullptr, 1u, &dev));
    if (FAILED(hr)) {
      if (!deferWsi) {
        dxmt9PeReleaseWsiBindingAfterQuiescence(wsiBinding);
      }
      dxmt9FactoryDebugLog("CreateDeviceEx -> failed hr=0x%08x", (unsigned)hr);
      return hr;
    }
    if (!dev) {
      if (!deferWsi) {
        dxmt9PeReleaseWsiBindingAfterQuiescence(wsiBinding);
      }
      dxmt9FactoryDebugLog("CreateDeviceEx -> succeeded without device");
      return D3DERR_INVALIDCALL;
    }
    if (!deferWsi && FAILED(adoptInitialWsiBinding(dev, wsiBinding))) {
      dxmt9c_device_release(dev);
      return D3DERR_NOTAVAILABLE;
    }
    HRESULT createFailure = D3DERR_NOTAVAILABLE;
    *ppDevice =
        CreateDeviceImpl(dev, this, adapter, deviceType, behaviorFlags, hwnd, extended_, pPP->Flags,
                         std::move(wsiBinding), &createFailure, deferWsi, pPP->Windowed != FALSE);
    if (!*ppDevice) {
      dxmt9FactoryDebugLog("CreateDeviceEx -> command chunk negotiation failed");
      return createFailure;
    }
    D9CPresentParams actualPp = cpp;
    if (D9CSwapChain* chain = dxmt9c_device_get_swap_chain(dev, 0u)) {
      D9CPresentParams queried{};
      if (SUCCEEDED(hr32(dxmt9c_swapchain_get_present_params(chain, &queried)))) {
        actualPp = queried;
        pPP->BackBufferWidth = actualPp.backBufferWidth;
        pPP->BackBufferHeight = actualPp.backBufferHeight;
        pPP->BackBufferFormat = static_cast<D3DFORMAT>(actualPp.backBufferFormat);
        pPP->BackBufferCount = actualPp.backBufferCount;
      }
      dxmt9c_swapchain_release(chain);
    }
    if (!pPP->Windowed) {
      dxmt9PeApplyFullscreenWindowState(dev, effectiveHwnd, GetAdapterMonitor(adapter),
                                        actualPp.backBufferWidth, actualPp.backBufferHeight,
                                        behaviorFlags);
    } else {
      dxmt9PeApplyBorderlessWindowStyle(effectiveHwnd);
    }
    dxmt9FactoryDebugLog("CreateDeviceEx -> device=%p", *ppDevice);
    return S_OK;
  }

  HRESULT STDMETHODCALLTYPE GetAdapterLUID(UINT adapter, LUID* pLuid) noexcept override {
    if (!pLuid) return D3DERR_INVALIDCALL;
    dxmt9FactoryDebugLog("GetAdapterLUID adapter=%u", adapter);
    /* Wine oracle test_ex_get_adapter_luid_policy: an out-of-range
         * adapter ordinal returns D3DERR_INVALIDCALL (and must not write
         * through pLuid). Guard before the C-backend call so the result
         * does not depend on dxmt9c_factory_get_adapter_luid's own
         * bounds handling. */
    if (adapter >= adapterCount()) {
      dxmt9FactoryDebugLog("GetAdapterLUID -> invalid adapter=%u", adapter);
      return D3DERR_INVALIDCALL;
    }
    if (adapter == 0u) {
      std::lock_guard<std::mutex> lock(cacheMutex_);
      if (adapterLuidValid_) {
        *pLuid = adapterLuidCache_;
        return S_OK;
      }
      uint32_t lo = 0;
      int32_t hi = 0;
      HRESULT hr = hr32(dxmt9c_factory_get_adapter_luid(f_, adapter, &lo, &hi));
      if (SUCCEEDED(hr)) {
        adapterLuidCache_.LowPart = lo;
        adapterLuidCache_.HighPart = hi;
        adapterLuidValid_ = true;
        *pLuid = adapterLuidCache_;
      }
      return hr;
    }
    uint32_t lo;
    int32_t hi;
    HRESULT hr = hr32(dxmt9c_factory_get_adapter_luid(f_, adapter, &lo, &hi));
    if (SUCCEEDED(hr)) {
      pLuid->LowPart = lo;
      pLuid->HighPart = hi;
    }
    return hr;
  }
};

bool dxmt9PeSupportsFullscreen(IDirect3D9Ex* factory, UINT adapter, const D3DPRESENT_PARAMETERS& pp,
                               const D3DDISPLAYMODEEX* mode) noexcept {
  // The device retains its creating D3D9FactoryImpl, including the immutable snapshot.
  return static_cast<D3D9FactoryImpl*>(factory)->supportsFullscreen(adapter, pp, mode);
}

/* ── factory constructors (called from entry.cpp) ────────────────────────── */

IDirect3D9* CreateFactoryImpl(D9CFactory* f) noexcept {
  D3D9FactoryImpl* impl = nullptr;
  try {
    impl = new (std::nothrow) D3D9FactoryImpl(f, false);
  } catch (...) {
    if (f) dxmt9c_factory_release(f);
    return nullptr;
  }
  if (!impl) {
    if (f) dxmt9c_factory_release(f);
    return nullptr;
  }
  dxmt9FactoryDebugLog("CreateFactoryImpl impl=%p", impl);
  return impl;
}
IDirect3D9Ex* CreateFactoryExImpl(D9CFactory* f) noexcept {
  D3D9FactoryImpl* impl = nullptr;
  try {
    impl = new (std::nothrow) D3D9FactoryImpl(f, true);
  } catch (...) {
    if (f) dxmt9c_factory_release(f);
    return nullptr;
  }
  if (!impl) {
    if (f) dxmt9c_factory_release(f);
    return nullptr;
  }
  dxmt9FactoryDebugLog("CreateFactoryExImpl impl=%p", impl);
  return impl;
}

/* ── fillD3DCaps9 exported for device.cpp ────────────────────────────────── */
void FillD3DCaps9(const D9CCaps& src, D3DCAPS9* out) {
  fillD3DCaps9(src, out);
}
