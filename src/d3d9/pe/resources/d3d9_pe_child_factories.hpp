#pragma once

#include "pe/resources/d3d9_pe_child_context.hpp"
#include "pe/abi/d3d9_pe_shader_const_meta.hpp"
#include "pe/resources/d3d9_pe_wsi.hpp"

IDirect3DSurface9* CreatePeSurface(D9CSurface*, IDirect3DDevice9*, IUnknown*,
                                   D3D9PeSurfaceTextureContext* = nullptr, bool = true,
                                   void* = nullptr, int32_t = 0, const D9CSurfaceDesc* = nullptr,
                                   const D9CWireObjectIdentity* = nullptr) noexcept;
IDirect3DTexture9* CreatePeTexture(D9CTexture*, IDirect3DDevice9*,
                                   D3D9PeSurfaceTextureContext* = nullptr, void* = nullptr,
                                   int32_t = 0, const D9CSurfaceDesc* = nullptr, DWORD = 0u,
                                   const D9CWireObjectIdentity* = nullptr, std::uint64_t = 0u,
                                   std::uint32_t = 0u,
                                   void (*)(void*, std::uint32_t) noexcept = nullptr,
                                   void* = nullptr) noexcept;
IDirect3DVolumeTexture9* CreatePeVolumeTexture(D9CTexture*, IDirect3DDevice9*,
                                               D3D9PeSurfaceTextureContext* = nullptr,
                                               const D9CSurfaceDesc* = nullptr, DWORD = 0u,
                                               const D9CWireObjectIdentity* = nullptr) noexcept;
IDirect3DCubeTexture9* CreatePeCubeTexture(D9CTexture*, IDirect3DDevice9*,
                                           D3D9PeSurfaceTextureContext* = nullptr,
                                           const D9CSurfaceDesc* = nullptr, DWORD = 0u,
                                           const D9CWireObjectIdentity* = nullptr) noexcept;
IDirect3DVertexBuffer9* CreatePeVertexBuffer(D9CBuffer*, IDirect3DDevice9*,
                                             D3D9PeBufferContext* = nullptr,
                                             const D9CBufferDesc* = nullptr,
                                             const D9CWireObjectIdentity* = nullptr) noexcept;
IDirect3DIndexBuffer9* CreatePeIndexBuffer(D9CBuffer*, IDirect3DDevice9*,
                                           D3D9PeBufferContext* = nullptr,
                                           const D9CBufferDesc* = nullptr,
                                           const D9CWireObjectIdentity* = nullptr) noexcept;
IDirect3DVertexShader9* CreatePeVertexShader(
    D9CShader*, IDirect3DDevice9*, std::uint64_t, D3D9PeShaderDeclarationContext* = nullptr,
    dxmt9::d3d9::pe::PeShaderConstMeta = dxmt9::d3d9::pe::PeShaderConstMeta::conservative(true),
    const D9CWireObjectIdentity* = nullptr) noexcept;
IDirect3DPixelShader9* CreatePePixelShader(
    D9CShader*, IDirect3DDevice9*, std::uint64_t, D3D9PeShaderDeclarationContext* = nullptr,
    dxmt9::d3d9::pe::PeShaderConstMeta = dxmt9::d3d9::pe::PeShaderConstMeta::conservative(false),
    const D9CWireObjectIdentity* = nullptr) noexcept;
dxmt9::d3d9::pe::PeShaderConstMeta D3D9PeGetVertexShaderConstMeta(IDirect3DVertexShader9*) noexcept;
dxmt9::d3d9::pe::PeShaderConstMeta D3D9PeGetPixelShaderConstMeta(IDirect3DPixelShader9*) noexcept;
IDirect3DVertexDeclaration9* CreatePeVertexDecl(D9CVertexDecl*, IDirect3DDevice9*,
                                                D3D9PeShaderDeclarationContext* = nullptr,
                                                const D9CWireObjectIdentity* = nullptr) noexcept;
IDirect3DQuery9* CreatePeQuery(
    D9CQuery*, IDirect3DDevice9*, D3D9PeQueryContext* = nullptr,
    D3DQUERYTYPE knownType = static_cast<D3DQUERYTYPE>(0), std::uint32_t knownDataSize = 0u,
    const D9CWireObjectIdentity* = nullptr,
    std::uint32_t seededSharedSlot = D9C_SHARED_QUERY_INVALID_SLOT) noexcept;
IDirect3DStateBlock9* CreatePeStateBlock(
    IDirect3DDevice9*, D3D9PeStateBlockContext* = nullptr,
    StateBlockCaptureDisposition = StateBlockCaptureDisposition::All) noexcept;

// AUTOGEN is an object-local D3D9 semantic state. The device asks for the
// generation-qualified raw texture only when a currently bound sampler is
// dirty, then settles it clean after the ordered bridge operation succeeds.
bool D3D9PeAnyAutogenTextureCreated() noexcept;
bool D3D9PeGetDirtyAutogenTexture(IDirect3DBaseTexture9*, D9CTexture** out) noexcept;
void D3D9PeSetAutogenTextureClean(IDirect3DBaseTexture9*) noexcept;
void D3D9PeMarkSurfaceAutogenDirty(IDirect3DSurface9*) noexcept;
bool D3D9PeSurfaceHasAutogenTexture(IDirect3DSurface9*) noexcept;
void D3D9PeMarkTextureExternallyWritten(IDirect3DBaseTexture9*) noexcept;
void D3D9PeMarkSurfaceExternallyWritten(IDirect3DSurface9*) noexcept;
bool D3D9PeIsSurfaceLocked(IDirect3DSurface9*) noexcept;
IDirect3DSwapChain9Ex* CreatePeSwapChain(D9CSwapChain*, IDirect3DDevice9*,
                                         D3D9PePresentationContext* = nullptr, bool = false,
                                         DWORD = 0, D3D9PeWsiBinding = {}, bool = false) noexcept;
void D3D9PeResetSwapChainWrapper(IDirect3DSwapChain9* object, DWORD newFlags) noexcept;

// Internal canonical allocation credits. Only locally constructed wrappers
// in the device/swap-chain caches may use these; they are not COM AddRef.
struct D3D9PeSwapChainCacheCredit {
  static void acquire(IDirect3DSwapChain9*) noexcept;
  static void release(IDirect3DSwapChain9*) noexcept;
};
struct D3D9PeBackBufferCacheCredit {
  static void acquire(IDirect3DSurface9*) noexcept;
  static void release(IDirect3DSurface9*) noexcept;
};

// Internal private-allocation reference operations for device-bound slots and
// implicit caches (DualComLifetime: never perturb public COM refcounts or
// device holds, eliminating Device <-> Child cycles and borrowed-pointer UAF).
void D3D9PeAcquirePrivateTexture(IDirect3DBaseTexture9*) noexcept;
void D3D9PeReleasePrivateTexture(IDirect3DBaseTexture9*) noexcept;
void D3D9PeAcquirePrivateSurface(IDirect3DSurface9*) noexcept;
void D3D9PeReleasePrivateSurface(IDirect3DSurface9*) noexcept;
void D3D9PeAcquirePrivateVertexBuffer(IDirect3DVertexBuffer9*) noexcept;
void D3D9PeReleasePrivateVertexBuffer(IDirect3DVertexBuffer9*) noexcept;
void D3D9PeAcquirePrivateIndexBuffer(IDirect3DIndexBuffer9*) noexcept;
void D3D9PeReleasePrivateIndexBuffer(IDirect3DIndexBuffer9*) noexcept;
void D3D9PeAcquirePrivateVertexShader(IDirect3DVertexShader9*) noexcept;
void D3D9PeReleasePrivateVertexShader(IDirect3DVertexShader9*) noexcept;
void D3D9PeAcquirePrivatePixelShader(IDirect3DPixelShader9*) noexcept;
void D3D9PeReleasePrivatePixelShader(IDirect3DPixelShader9*) noexcept;
void D3D9PeAcquirePrivateVertexDecl(IDirect3DVertexDeclaration9*) noexcept;
void D3D9PeReleasePrivateVertexDecl(IDirect3DVertexDeclaration9*) noexcept;

inline void d3d9PeAcquirePrivateRef(IDirect3DBaseTexture9* obj) noexcept {
  D3D9PeAcquirePrivateTexture(obj);
}
inline void d3d9PeReleasePrivateRef(IDirect3DBaseTexture9* obj) noexcept {
  D3D9PeReleasePrivateTexture(obj);
}
inline void d3d9PeAcquirePrivateRef(IDirect3DSurface9* obj) noexcept {
  D3D9PeAcquirePrivateSurface(obj);
}
inline void d3d9PeReleasePrivateRef(IDirect3DSurface9* obj) noexcept {
  D3D9PeReleasePrivateSurface(obj);
}
inline void d3d9PeAcquirePrivateRef(IDirect3DVertexBuffer9* obj) noexcept {
  D3D9PeAcquirePrivateVertexBuffer(obj);
}
inline void d3d9PeReleasePrivateRef(IDirect3DVertexBuffer9* obj) noexcept {
  D3D9PeReleasePrivateVertexBuffer(obj);
}
inline void d3d9PeAcquirePrivateRef(IDirect3DIndexBuffer9* obj) noexcept {
  D3D9PeAcquirePrivateIndexBuffer(obj);
}
inline void d3d9PeReleasePrivateRef(IDirect3DIndexBuffer9* obj) noexcept {
  D3D9PeReleasePrivateIndexBuffer(obj);
}
inline void d3d9PeAcquirePrivateRef(IDirect3DVertexShader9* obj) noexcept {
  D3D9PeAcquirePrivateVertexShader(obj);
}
inline void d3d9PeReleasePrivateRef(IDirect3DVertexShader9* obj) noexcept {
  D3D9PeReleasePrivateVertexShader(obj);
}
inline void d3d9PeAcquirePrivateRef(IDirect3DPixelShader9* obj) noexcept {
  D3D9PeAcquirePrivatePixelShader(obj);
}
inline void d3d9PeReleasePrivateRef(IDirect3DPixelShader9* obj) noexcept {
  D3D9PeReleasePrivatePixelShader(obj);
}
inline void d3d9PeAcquirePrivateRef(IDirect3DVertexDeclaration9* obj) noexcept {
  D3D9PeAcquirePrivateVertexDecl(obj);
}
inline void d3d9PeReleasePrivateRef(IDirect3DVertexDeclaration9* obj) noexcept {
  D3D9PeReleasePrivateVertexDecl(obj);
}
