// src/d3d8/d3d8_factory.cpp — IDirect3D8 wrapper backed by IDirect3D9.

#include "d3d8_internal.hpp"
#include "pe/d3d9_pe_volatile_section.hpp"

#include <array>
#include <cstring>
#include <new>

namespace dxmt9::d3d8 {

namespace d3d9 = ::d3d9;

namespace {

constexpr std::array<d3d9::D3DFORMAT, 2> kAdapterFormats = {
    d3d9::D3DFMT_X8R8G8B8,
    d3d9::D3DFMT_R5G6B5,
};

}  // namespace

D3D8Factory::D3D8Factory(d3d9::IDirect3D9* inner) : d3d9_(inner) {}

D3D8Factory::~D3D8Factory() {
  if (d3d9_) {
    d3d9_->Release();
    d3d9_ = nullptr;
  }
}

HRESULT STDMETHODCALLTYPE D3D8Factory::QueryInterface(REFIID riid, void** ppv) noexcept {
  if (!ppv) return E_POINTER;
  if (IsEqualGUID(riid, kIidIUnknown) || IsEqualGUID(riid, kIidIDirect3D8)) {
    *ppv = static_cast<IDirect3D8*>(this);
    AddRef();
    return S_OK;
  }
  *ppv = nullptr;
  return E_NOINTERFACE;
}

ULONG STDMETHODCALLTYPE D3D8Factory::AddRef() noexcept {
  return refCount_.fetch_add(1u, std::memory_order_relaxed) + 1u;
}

ULONG STDMETHODCALLTYPE D3D8Factory::Release() noexcept {
  const ULONG next = refCount_.fetch_sub(1u, std::memory_order_acq_rel) - 1u;
  if (next == 0u) {
    delete this;
  }
  return next;
}

DXMT9_PE_EFFECT_PURE_BEGIN

HRESULT STDMETHODCALLTYPE D3D8Factory::RegisterSoftwareDevice(void*) noexcept {
  return D3DERR_INVALIDCALL;
}

UINT STDMETHODCALLTYPE D3D8Factory::GetAdapterCount() noexcept {
  return d3d9_->GetAdapterCount();
}

DXMT9_PE_EFFECT_PURE_END

HRESULT STDMETHODCALLTYPE D3D8Factory::GetAdapterIdentifier(UINT adapter, DWORD flags,
                                                            D3DADAPTER_IDENTIFIER8* pId) noexcept {
  if (!pId) return D3DERR_INVALIDCALL;
  d3d9::D3DADAPTER_IDENTIFIER9 id9{};
  const DWORD flags9 = translateWhqlFlags(static_cast<std::uint32_t>(flags));
  const HRESULT hr = d3d9_->GetAdapterIdentifier(adapter, flags9, &id9);
  if (FAILED(hr)) return hr;

  std::memset(pId, 0, sizeof(*pId));
  std::memcpy(pId->Driver, id9.Driver, sizeof(pId->Driver));
  std::memcpy(pId->Description, id9.Description, sizeof(pId->Description));
  pId->DriverVersion = id9.DriverVersion;
  pId->VendorId = id9.VendorId;
  pId->DeviceId = id9.DeviceId;
  pId->SubSysId = id9.SubSysId;
  pId->Revision = id9.Revision;
  pId->DeviceIdentifier = id9.DeviceIdentifier;
  pId->WHQLLevel = ((flags & D3DENUM_NO_WHQL_LEVEL) != 0u) ? 0u : id9.WHQLLevel;
  return hr;
}

const std::vector<D3DDISPLAYMODE>& D3D8Factory::getAdapterModes(UINT adapter) const {
  static const std::vector<D3DDISPLAYMODE> kEmpty{};
  std::lock_guard<std::mutex> lock(modesMutex_);
  const UINT count = d3d9_->GetAdapterCount();
  if (adapter >= count) return kEmpty;
  if (adapterModes_.size() < count) {
    adapterModes_.resize(count);
  }
  std::vector<D3DDISPLAYMODE>& modes = adapterModes_[adapter];
  if (modes.empty()) {
    for (const d3d9::D3DFORMAT fmt : kAdapterFormats) {
      const UINT modeCount = d3d9_->GetAdapterModeCount(adapter, fmt);
      for (UINT idx = 0u; idx < modeCount; ++idx) {
        d3d9::D3DDISPLAYMODE mode9{};
        if (SUCCEEDED(d3d9_->EnumAdapterModes(adapter, fmt, idx, &mode9))) {
          D3DDISPLAYMODE mode8{};
          mode8.Width = mode9.Width;
          mode8.Height = mode9.Height;
          mode8.RefreshRate = mode9.RefreshRate;
          mode8.Format = toD3d8Format(mode9.Format);
          modes.push_back(mode8);
        }
      }
    }
  }
  return modes;
}

UINT STDMETHODCALLTYPE D3D8Factory::GetAdapterModeCount(UINT adapter) noexcept {
  return static_cast<UINT>(getAdapterModes(adapter).size());
}

HRESULT STDMETHODCALLTYPE D3D8Factory::EnumAdapterModes(UINT adapter, UINT mode,
                                                        D3DDISPLAYMODE* pMode) noexcept {
  if (!pMode) return D3DERR_INVALIDCALL;
  const std::vector<D3DDISPLAYMODE>& modes = getAdapterModes(adapter);
  if (mode >= modes.size()) {
    return D3DERR_INVALIDCALL;
  }
  *pMode = modes[mode];
  return D3D_OK;
}

DXMT9_PE_EFFECT_PURE_BEGIN

HRESULT STDMETHODCALLTYPE D3D8Factory::GetAdapterDisplayMode(UINT adapter, D3DDISPLAYMODE* pMode) noexcept {
  if (!pMode) return D3DERR_INVALIDCALL;
  d3d9::D3DDISPLAYMODE mode9{};
  const HRESULT hr = d3d9_->GetAdapterDisplayMode(adapter, &mode9);
  if (FAILED(hr)) return hr;
  pMode->Width = mode9.Width;
  pMode->Height = mode9.Height;
  pMode->RefreshRate = mode9.RefreshRate;
  pMode->Format = toD3d8Format(mode9.Format);
  return hr;
}

HRESULT STDMETHODCALLTYPE D3D8Factory::CheckDeviceType(UINT adapter, D3DDEVTYPE devType,
                                                       D3DFORMAT dispFmt, D3DFORMAT bbFmt,
                                                       WINBOOL windowed) noexcept {
  return d3d9_->CheckDeviceType(adapter, toD3d9DevType(devType), toD3d9Format(dispFmt),
                                toD3d9Format(bbFmt), windowed);
}

HRESULT STDMETHODCALLTYPE D3D8Factory::CheckDeviceFormat(UINT adapter, D3DDEVTYPE devType,
                                                         D3DFORMAT adapterFmt, DWORD usage,
                                                         D3DRESOURCETYPE rtype,
                                                         D3DFORMAT checkFmt) noexcept {
  return d3d9_->CheckDeviceFormat(adapter, toD3d9DevType(devType), toD3d9Format(adapterFmt), usage,
                                  toD3d9ResType(rtype), toD3d9Format(checkFmt));
}

HRESULT STDMETHODCALLTYPE D3D8Factory::CheckDeviceMultiSampleType(UINT adapter, D3DDEVTYPE devType,
                                                                  D3DFORMAT surfFmt,
                                                                  WINBOOL windowed,
                                                                  D3DMULTISAMPLE_TYPE msType) noexcept {
  return d3d9_->CheckDeviceMultiSampleType(adapter, toD3d9DevType(devType), toD3d9Format(surfFmt),
                                             windowed, toD3d9MsType(msType), nullptr);
}

HRESULT STDMETHODCALLTYPE D3D8Factory::CheckDepthStencilMatch(UINT adapter, D3DDEVTYPE devType,
                                                              D3DFORMAT adapterFmt,
                                                              D3DFORMAT rtFmt, D3DFORMAT dsFmt) noexcept {
  return d3d9_->CheckDepthStencilMatch(adapter, toD3d9DevType(devType), toD3d9Format(adapterFmt),
                                       toD3d9Format(rtFmt), toD3d9Format(dsFmt));
}

HRESULT STDMETHODCALLTYPE D3D8Factory::GetDeviceCaps(UINT adapter, D3DDEVTYPE devType,
                                                     D3DCAPS8* pCaps) noexcept {
  if (!pCaps) return D3DERR_INVALIDCALL;
  d3d9::D3DCAPS9 caps9{};
  const HRESULT hr = d3d9_->GetDeviceCaps(adapter, toD3d9DevType(devType), &caps9);
  if (FAILED(hr)) return hr;
  toD3d8Caps(caps9, *pCaps);
  return hr;
}

HMONITOR STDMETHODCALLTYPE D3D8Factory::GetAdapterMonitor(UINT adapter) noexcept {
  return d3d9_->GetAdapterMonitor(adapter);
}

DXMT9_PE_EFFECT_PURE_END

HRESULT STDMETHODCALLTYPE D3D8Factory::CreateDevice(UINT adapter, D3DDEVTYPE devType,
                                                    HWND hFocusWnd, DWORD behaviorFlags,
                                                    D3DPRESENT_PARAMETERS* pPP,
                                                    IDirect3DDevice8** ppDev) noexcept {
  if (!pPP || !ppDev) return D3DERR_INVALIDCALL;
  *ppDev = nullptr;

  d3d9::D3DPRESENT_PARAMETERS pp9{};
  toD3d9PresentParams(*pPP, pp9);

  d3d9::IDirect3DDevice9* dev9 = nullptr;
  const HRESULT hr =
      d3d9_->CreateDevice(adapter, toD3d9DevType(devType), hFocusWnd, behaviorFlags, &pp9, &dev9);
  if (FAILED(hr) || !dev9) return FAILED(hr) ? hr : E_FAIL;

  writeBackPresentParams8(pp9, *pPP);

  auto* dev8 = new (std::nothrow) D3D8Device(this, dev9, behaviorFlags);
  if (!dev8) {
    dev9->Release();
    return E_OUTOFMEMORY;
  }
  *ppDev = dev8;
  return D3D_OK;
}

}  // namespace dxmt9::d3d8
