#pragma once

// Dual D3D8 + namespace-isolated D3D9 header wrapper for 32-bit x86 PE builds.

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d8.h>

#undef DIRECT3D_VERSION
#undef D3D_SDK_VERSION
#undef D3DCS_ALL
#undef D3DFVF_POSITION_MASK
#undef D3DFVF_RESERVED2
#undef D3DSP_REGNUM_MASK

#ifndef D3DRECT_DEFINED
#define D3DRECT_DEFINED
#endif
#ifndef D3DMATRIX_DEFINED
#define D3DMATRIX_DEFINED
#endif

#pragma push_macro("__CRT_UUID_DECL")
#ifdef __CRT_UUID_DECL
#undef __CRT_UUID_DECL
#endif

namespace d3d9 {
#include <d3d9.h>
}  // namespace d3d9

#pragma pop_macro("__CRT_UUID_DECL")

#include "d3d8_translate.hpp"

#include <cstring>

namespace dxmt9::d3d8 {

inline constexpr UINT kD3d9SdkVersion = 32u;

// Explicit interface GUIDs avoid relying on dxguid / initguid link ordering.
inline constexpr GUID kIidIUnknown = {
    0x00000000u, 0x0000u, 0x0000u, {0xC0u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x46u}};

inline constexpr GUID kIidIDirect3D8 = {
    0x1DD9E8DAu, 0x1C77u, 0x4D40u, {0xB0u, 0xCFu, 0x98u, 0xFEu, 0xFDu, 0xFFu, 0x95u, 0x12u}};
inline constexpr GUID kIidIDirect3DDevice8 = {
    0x7385E5DFu, 0x8FE8u, 0x41D5u, {0x86u, 0xB6u, 0xD7u, 0xB4u, 0x85u, 0x47u, 0xB6u, 0xCFu}};
inline constexpr GUID kIidIDirect3DResource8 = {
    0x1B36BB7Bu, 0x09B7u, 0x410Au, {0xB4u, 0x45u, 0x7Du, 0x14u, 0x30u, 0xD7u, 0xB3u, 0x3Fu}};
inline constexpr GUID kIidIDirect3DVertexBuffer8 = {
    0x8AEEEAC7u, 0x05F9u, 0x44D4u, {0xB5u, 0x91u, 0x00u, 0x0Bu, 0x0Du, 0xF1u, 0xCBu, 0x95u}};
inline constexpr GUID kIidIDirect3DVolume8 = {
    0xBD7349F5u, 0x14F1u, 0x42E4u, {0x9Cu, 0x79u, 0x97u, 0x23u, 0x80u, 0xDBu, 0x40u, 0xC0u}};
inline constexpr GUID kIidIDirect3DSwapChain8 = {
    0x928C088Bu, 0x76B9u, 0x4C6Bu, {0xA5u, 0x36u, 0xA5u, 0x90u, 0x85u, 0x38u, 0x76u, 0xCDu}};
inline constexpr GUID kIidIDirect3DSurface8 = {
    0xB96EEBCAu, 0xB326u, 0x4EA5u, {0x88u, 0x2Fu, 0x2Fu, 0xF5u, 0xBAu, 0xE0u, 0x21u, 0xDDu}};
inline constexpr GUID kIidIDirect3DIndexBuffer8 = {
    0x0E689C9Au, 0x053Du, 0x44A0u, {0x9Du, 0x92u, 0xDBu, 0x0Eu, 0x3Du, 0x75u, 0x0Fu, 0x86u}};
inline constexpr GUID kIidIDirect3DBaseTexture8 = {
    0xB4211CFAu, 0x51B9u, 0x4A9Fu, {0xABu, 0x78u, 0xDBu, 0x99u, 0xB2u, 0xBBu, 0x67u, 0x8Eu}};
inline constexpr GUID kIidIDirect3DTexture8 = {
    0xE4CDD575u, 0x2866u, 0x4F01u, {0xB1u, 0x2Eu, 0x7Eu, 0xECu, 0xE1u, 0xECu, 0x93u, 0x58u}};
inline constexpr GUID kIidIDirect3DCubeTexture8 = {
    0x3EE5B968u, 0x2ACAu, 0x4C34u, {0x8Bu, 0xB5u, 0x7Eu, 0x0Cu, 0x3Du, 0x19u, 0xB7u, 0x50u}};
inline constexpr GUID kIidIDirect3DVolumeTexture8 = {
    0x4B8AAAFAu, 0x140Fu, 0x42BAu, {0x91u, 0x31u, 0x59u, 0x7Eu, 0xAFu, 0xAAu, 0x2Eu, 0xADu}};

inline constexpr GUID kIidIDirect3DTexture9 = {
    0x85C31227u, 0x3DE5u, 0x4F00u, {0x9Bu, 0x3Au, 0xF1u, 0x1Au, 0xC3u, 0x8Cu, 0x18u, 0xB5u}};
inline constexpr GUID kIidIDirect3DCubeTexture9 = {
    0xFFF32F81u, 0xD953u, 0x473Au, {0x92u, 0x23u, 0x93u, 0xD6u, 0x52u, 0xABu, 0xA9u, 0x3Fu}};
inline constexpr GUID kIidIDirect3DVolumeTexture9 = {
    0x2518526Cu, 0xE789u, 0x4111u, {0xA7u, 0xB9u, 0x47u, 0xEFu, 0x32u, 0x8Du, 0x13u, 0xE6u}};
inline constexpr GUID kIidIDirect3DSurface9 = {
    0x0CFBAF3Au, 0x9FF6u, 0x429Au, {0x99u, 0xB3u, 0xA2u, 0x79u, 0x6Au, 0xF8u, 0xB8u, 0x9Bu}};

// Private-data key storing the canonical non-owning D3D8 wrapper pointer on inner D3D9 objects.
inline constexpr GUID kD3d8WrapperGuid = {
    0xD3D809AAu, 0x4E1Bu, 0x49C4u, {0x92u, 0x71u, 0xA3u, 0x4Bu, 0x79u, 0x0Eu, 0x08u, 0x9Cu}};

// Layout compatibility assertions for direct pointer forwarding / copies.
static_assert(sizeof(D3DDISPLAYMODE) == sizeof(d3d9::D3DDISPLAYMODE));
static_assert(sizeof(D3DDEVICE_CREATION_PARAMETERS) ==
              sizeof(d3d9::D3DDEVICE_CREATION_PARAMETERS));
static_assert(sizeof(D3DRASTER_STATUS) == sizeof(d3d9::D3DRASTER_STATUS));
static_assert(sizeof(D3DGAMMARAMP) == sizeof(d3d9::D3DGAMMARAMP));
static_assert(sizeof(D3DBOX) == sizeof(d3d9::D3DBOX));
static_assert(sizeof(D3DLOCKED_RECT) == sizeof(d3d9::D3DLOCKED_RECT));
static_assert(sizeof(D3DLOCKED_BOX) == sizeof(d3d9::D3DLOCKED_BOX));
static_assert(sizeof(D3DVIEWPORT8) == sizeof(d3d9::D3DVIEWPORT9));
static_assert(sizeof(D3DMATERIAL8) == sizeof(d3d9::D3DMATERIAL9));
static_assert(sizeof(D3DLIGHT8) == sizeof(d3d9::D3DLIGHT9));
static_assert(sizeof(D3DCLIPSTATUS8) == sizeof(d3d9::D3DCLIPSTATUS9));
static_assert(sizeof(D3DVERTEXBUFFER_DESC) == sizeof(d3d9::D3DVERTEXBUFFER_DESC));
static_assert(sizeof(D3DINDEXBUFFER_DESC) == sizeof(d3d9::D3DINDEXBUFFER_DESC));

[[nodiscard]] inline d3d9::D3DFORMAT toD3d9Format(D3DFORMAT fmt) noexcept {
  return static_cast<d3d9::D3DFORMAT>(fmt);
}

[[nodiscard]] inline D3DFORMAT toD3d8Format(d3d9::D3DFORMAT fmt) noexcept {
  return static_cast<D3DFORMAT>(fmt);
}

[[nodiscard]] inline d3d9::D3DPOOL toD3d9Pool(D3DPOOL pool) noexcept {
  return static_cast<d3d9::D3DPOOL>(pool);
}

[[nodiscard]] inline D3DPOOL toD3d8Pool(d3d9::D3DPOOL pool) noexcept {
  return static_cast<D3DPOOL>(pool);
}

[[nodiscard]] inline PoolKind toPoolKind(D3DPOOL pool) noexcept {
  switch (pool) {
    case D3DPOOL_DEFAULT:
      return PoolKind::Default;
    case D3DPOOL_MANAGED:
      return PoolKind::Managed;
    case D3DPOOL_SYSTEMMEM:
    default:
      return PoolKind::SystemMem;
  }
}

[[nodiscard]] inline d3d9::D3DRESOURCETYPE toD3d9ResType(D3DRESOURCETYPE type) noexcept {
  return static_cast<d3d9::D3DRESOURCETYPE>(type);
}

[[nodiscard]] inline D3DRESOURCETYPE toD3d8ResType(d3d9::D3DRESOURCETYPE type) noexcept {
  return static_cast<D3DRESOURCETYPE>(type);
}

[[nodiscard]] inline d3d9::D3DDEVTYPE toD3d9DevType(D3DDEVTYPE type) noexcept {
  return static_cast<d3d9::D3DDEVTYPE>(type);
}

[[nodiscard]] inline d3d9::D3DMULTISAMPLE_TYPE toD3d9MsType(D3DMULTISAMPLE_TYPE ms) noexcept {
  return static_cast<d3d9::D3DMULTISAMPLE_TYPE>(ms);
}

[[nodiscard]] inline D3DMULTISAMPLE_TYPE toD3d8MsType(d3d9::D3DMULTISAMPLE_TYPE ms) noexcept {
  return static_cast<D3DMULTISAMPLE_TYPE>(ms);
}

[[nodiscard]] inline d3d9::D3DSWAPEFFECT toD3d9SwapEffect(D3DSWAPEFFECT se) noexcept {
  return static_cast<d3d9::D3DSWAPEFFECT>(se);
}

[[nodiscard]] inline D3DSWAPEFFECT toD3d8SwapEffect(d3d9::D3DSWAPEFFECT se) noexcept {
  return static_cast<D3DSWAPEFFECT>(se);
}

inline void toD3d9PresentParams(const D3DPRESENT_PARAMETERS& in,
                                d3d9::D3DPRESENT_PARAMETERS& out) noexcept {
  std::memset(&out, 0, sizeof(out));
  const PresentParams9Summary mapped = translatePresentParams8To9(PresentParams8Summary{
      .swapEffect = static_cast<std::uint32_t>(in.SwapEffect),
      .windowed = in.Windowed != FALSE,
      .flags = static_cast<std::uint32_t>(in.Flags),
      .fullscreenInterval = static_cast<std::uint32_t>(in.FullScreen_PresentationInterval),
  });
  out.BackBufferWidth = in.BackBufferWidth;
  out.BackBufferHeight = in.BackBufferHeight;
  out.BackBufferFormat = toD3d9Format(in.BackBufferFormat);
  out.BackBufferCount = in.BackBufferCount;
  out.MultiSampleType = toD3d9MsType(in.MultiSampleType);
  out.MultiSampleQuality = mapped.multiSampleQuality;
  out.SwapEffect = static_cast<d3d9::D3DSWAPEFFECT>(mapped.swapEffect);
  out.hDeviceWindow = in.hDeviceWindow;
  out.Windowed = in.Windowed;
  out.EnableAutoDepthStencil = in.EnableAutoDepthStencil;
  out.AutoDepthStencilFormat = toD3d9Format(in.AutoDepthStencilFormat);
  out.Flags = mapped.flags;
  out.FullScreen_RefreshRateInHz = in.FullScreen_RefreshRateInHz;
  out.PresentationInterval = mapped.presentationInterval;
}

inline void writeBackPresentParams8(const d3d9::D3DPRESENT_PARAMETERS& from9,
                                    D3DPRESENT_PARAMETERS& out8) noexcept {
  out8.BackBufferWidth = from9.BackBufferWidth;
  out8.BackBufferHeight = from9.BackBufferHeight;
  out8.BackBufferFormat = toD3d8Format(from9.BackBufferFormat);
  out8.BackBufferCount = from9.BackBufferCount;
  out8.MultiSampleType = toD3d8MsType(from9.MultiSampleType);
  out8.Windowed = from9.Windowed;
  out8.EnableAutoDepthStencil = from9.EnableAutoDepthStencil;
  out8.AutoDepthStencilFormat = toD3d8Format(from9.AutoDepthStencilFormat);
  out8.Flags = from9.Flags;
  out8.FullScreen_RefreshRateInHz = from9.FullScreen_RefreshRateInHz;
}

inline void toD3d8SurfaceDesc(const d3d9::D3DSURFACE_DESC& in, D3DSURFACE_DESC& out) noexcept {
  out.Format = toD3d8Format(in.Format);
  out.Type = toD3d8ResType(in.Type);
  out.Usage = in.Usage;
  out.Pool = toD3d8Pool(in.Pool);
  out.Size = computeSurfaceByteSize(static_cast<std::uint32_t>(in.Format), in.Width, in.Height);
  out.MultiSampleType = toD3d8MsType(in.MultiSampleType);
  out.Width = in.Width;
  out.Height = in.Height;
}

inline void toD3d8VolumeDesc(const d3d9::D3DVOLUME_DESC& in, D3DVOLUME_DESC& out) noexcept {
  out.Format = toD3d8Format(in.Format);
  out.Type = toD3d8ResType(in.Type);
  out.Usage = in.Usage;
  out.Pool = toD3d8Pool(in.Pool);
  out.Size =
      computeSurfaceByteSize(static_cast<std::uint32_t>(in.Format), in.Width, in.Height, in.Depth);
  out.Width = in.Width;
  out.Height = in.Height;
  out.Depth = in.Depth;
}

inline void toD3d8Caps(const d3d9::D3DCAPS9& in, D3DCAPS8& out) noexcept {
  std::memset(&out, 0, sizeof(out));
  const Caps8Summary clamped = clampCaps9To8(Caps9Summary{
      .caps2 = static_cast<std::uint32_t>(in.Caps2),
      .vsVersion = static_cast<std::uint32_t>(in.VertexShaderVersion),
      .psVersion = static_cast<std::uint32_t>(in.PixelShaderVersion),
      .maxVsConst = static_cast<std::uint32_t>(in.MaxVertexShaderConst),
  });
  out.DeviceType = static_cast<D3DDEVTYPE>(in.DeviceType);
  out.AdapterOrdinal = in.AdapterOrdinal;
  out.Caps = in.Caps;
  out.Caps2 = clamped.caps2;
  out.Caps3 = in.Caps3;
  out.PresentationIntervals = in.PresentationIntervals;
  out.CursorCaps = in.CursorCaps;
  out.DevCaps = in.DevCaps;
  out.PrimitiveMiscCaps = in.PrimitiveMiscCaps;
  out.RasterCaps = in.RasterCaps;
  out.ZCmpCaps = in.ZCmpCaps;
  out.SrcBlendCaps = in.SrcBlendCaps;
  out.DestBlendCaps = in.DestBlendCaps;
  out.AlphaCmpCaps = in.AlphaCmpCaps;
  out.ShadeCaps = in.ShadeCaps;
  out.TextureCaps = in.TextureCaps;
  out.TextureFilterCaps = in.TextureFilterCaps;
  out.CubeTextureFilterCaps = in.CubeTextureFilterCaps;
  out.VolumeTextureFilterCaps = in.VolumeTextureFilterCaps;
  out.TextureAddressCaps = in.TextureAddressCaps;
  out.VolumeTextureAddressCaps = in.VolumeTextureAddressCaps;
  out.LineCaps = in.LineCaps;
  out.MaxTextureWidth = in.MaxTextureWidth;
  out.MaxTextureHeight = in.MaxTextureHeight;
  out.MaxVolumeExtent = in.MaxVolumeExtent;
  out.MaxTextureRepeat = in.MaxTextureRepeat;
  out.MaxTextureAspectRatio = in.MaxTextureAspectRatio;
  out.MaxAnisotropy = in.MaxAnisotropy;
  out.MaxVertexW = in.MaxVertexW;
  out.GuardBandLeft = in.GuardBandLeft;
  out.GuardBandTop = in.GuardBandTop;
  out.GuardBandRight = in.GuardBandRight;
  out.GuardBandBottom = in.GuardBandBottom;
  out.ExtentsAdjust = in.ExtentsAdjust;
  out.StencilCaps = in.StencilCaps;
  out.FVFCaps = in.FVFCaps;
  out.TextureOpCaps = in.TextureOpCaps;
  out.MaxTextureBlendStages = in.MaxTextureBlendStages;
  out.MaxSimultaneousTextures = in.MaxSimultaneousTextures;
  out.VertexProcessingCaps = in.VertexProcessingCaps;
  out.MaxActiveLights = in.MaxActiveLights;
  out.MaxUserClipPlanes = in.MaxUserClipPlanes;
  out.MaxVertexBlendMatrices = in.MaxVertexBlendMatrices;
  out.MaxVertexBlendMatrixIndex = in.MaxVertexBlendMatrixIndex;
  out.MaxPointSize = in.MaxPointSize;
  out.MaxPrimitiveCount = in.MaxPrimitiveCount;
  out.MaxVertexIndex = in.MaxVertexIndex;
  out.MaxStreams = in.MaxStreams;
  out.MaxStreamStride = in.MaxStreamStride;
  out.VertexShaderVersion = clamped.vsVersion;
  out.MaxVertexShaderConst = clamped.maxVsConst;
  out.PixelShaderVersion = clamped.psVersion;
  out.MaxPixelShaderValue = in.PixelShader1xMaxValue;
}

}  // namespace dxmt9::d3d8
