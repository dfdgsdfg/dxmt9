#pragma once

// Opt-in internal tear-off COM interface exposed by dxmt9's D3D9DeviceImpl for
// in-process d3d8.dll to fuse 1-to-2 D3D8->D3D9 calls under a single
// PeRecorderGuard with zero change to sizeof(D3D9DeviceImpl) or DLL exports.
//
// Pointer parameters use void* so both d3d8.dll (namespace ::d3d9) and d3d9.dll
// (global IDirect3D*9) can include this header without namespace conflicts.
//
// @formal-binding: domain=d3d8 lean=Dxmt9D3d8.StateTranslateSemantics

#include <unknwn.h>

namespace dxmt9::d3d9::pe {

inline constexpr GUID kIidDxmt9InternalD3D9Device = {
    0x6D4A9C12u, 0x8F2Eu, 0x4B71u, {0xA3u, 0x19u, 0x5Eu, 0xC4u, 0x72u, 0x0Bu, 0xD8u, 0x91u}};

struct IDxmt9InternalD3D9Device : public IUnknown {
  virtual HRESULT STDMETHODCALLTYPE SetFvfAndClearVertexShader(DWORD fvf) noexcept = 0;
  virtual HRESULT STDMETHODCALLTYPE SetVertexDeclAndShader(void* pVD, void* pVS) noexcept = 0;
  virtual HRESULT STDMETHODCALLTYPE SetRenderTarget0AndDepthStencil(void* pRT, BOOL setRt,
                                                                    void* pDS) noexcept = 0;
};

}  // namespace dxmt9::d3d9::pe
