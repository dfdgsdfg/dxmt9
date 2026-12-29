// src/d3d8/d3d8_entry.cpp — 32-bit x86 PE d3d8.dll entry points (Option A-1).
//
// Lazily binds to in-process d3d9.dll via LoadLibraryW + GetProcAddress
// (never inside DllMain) and shares dxmt9's single D3D9 runtime without any
// winemetal bridge or Metal dependency.

#include "d3d8_internal.hpp"

#include <new>

namespace {

using PfnDirect3DCreate9 = ::d3d9::IDirect3D9*(WINAPI*)(UINT sdkVersion);

PfnDirect3DCreate9 acquireDirect3DCreate9() noexcept {
  static PfnDirect3DCreate9 cached = []() noexcept -> PfnDirect3DCreate9 {
    HMODULE mod = LoadLibraryW(L"d3d9.dll");
    if (!mod) return nullptr;
    return reinterpret_cast<PfnDirect3DCreate9>(
        reinterpret_cast<void*>(GetProcAddress(mod, "Direct3DCreate9")));
  }();
  return cached;
}

}  // namespace

extern "C" BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID) {
  if (reason == DLL_PROCESS_ATTACH) {
    DisableThreadLibraryCalls(instance);
  }
  return TRUE;
}

extern "C" IDirect3D8* WINAPI Direct3DCreate8(UINT sdkVersion) {
  if (!dxmt9::d3d8::validateSdkVersion(static_cast<std::uint32_t>(sdkVersion))) {
    return nullptr;
  }
  const PfnDirect3DCreate9 create9 = acquireDirect3DCreate9();
  if (!create9) {
    return nullptr;
  }
  auto* d3d9Obj = create9(dxmt9::d3d8::kD3d9SdkVersion);
  if (!d3d9Obj) {
    return nullptr;
  }
  auto* factory = new (std::nothrow) dxmt9::d3d8::D3D8Factory(d3d9Obj);
  if (!factory) {
    d3d9Obj->Release();
    return nullptr;
  }
  return factory;
}

extern "C" HRESULT WINAPI ValidatePixelShader(const DWORD* pPixelShader, const D3DCAPS8*, BOOL,
                                              char** ppErrors) {
  if (ppErrors) {
    *ppErrors = nullptr;
  }
  return pPixelShader ? D3D_OK : E_FAIL;
}

extern "C" HRESULT WINAPI ValidateVertexShader(const DWORD* pVertexShader, const DWORD*,
                                               const D3DCAPS8*, BOOL, char** ppErrors) {
  if (ppErrors) {
    *ppErrors = nullptr;
  }
  return pVertexShader ? D3D_OK : E_FAIL;
}

extern "C" void WINAPI DebugSetMute(void) {}

extern "C" void* WINAPI D3D8GetSWInfo(void) {
  return nullptr;
}
