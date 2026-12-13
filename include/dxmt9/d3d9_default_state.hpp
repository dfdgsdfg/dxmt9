#pragma once

// Pure dependency-free D3D9 initial-state default tables shared between the PE
// frontend and the Unix core layer. Keeps PE GetRenderState /
// GetTextureStageState / GetSamplerState / GetTransform 100% local with zero
// PE->Unix bridge calls.

#include <bit>
#include <cstdint>

namespace dxmt9::d3d9 {

inline constexpr std::uint32_t defaultRenderStateValue(std::uint32_t key,
                                                       bool enableAutoDepthStencil,
                                                       float maxPointSize = 64.0f) noexcept {
  switch (key) {
    case 7u:  // D3DRS_ZENABLE
      return enableAutoDepthStencil ? 1u : 0u;
    case 8u:      // D3DRS_FILLMODE
      return 3u;  // D3DFILL_SOLID
    case 9u:      // D3DRS_SHADEMODE
      return 2u;  // D3DSHADE_GOURAUD
    case 14u:     // D3DRS_ZWRITEENABLE
    case 16u:     // D3DRS_LASTPIXEL
    case 136u:    // D3DRS_CLIPPING
    case 137u:    // D3DRS_LIGHTING
    case 141u:    // D3DRS_COLORVERTEX
    case 142u:    // D3DRS_LOCALVIEWER
    case 145u:    // D3DRS_DIFFUSEMATERIALSOURCE
    case 161u:    // D3DRS_MULTISAMPLEANTIALIAS
    case 171u:    // D3DRS_BLENDOP (D3DBLENDOP_ADD = 1)
    case 173u:    // D3DRS_NORMALDEGREE (D3DDEGREE_LINEAR = 1)
    case 209u:    // D3DRS_BLENDOPALPHA (D3DBLENDOP_ADD = 1)
      return 1u;
    case 19u:   // D3DRS_SRCBLEND (D3DBLEND_ONE = 2)
    case 146u:  // D3DRS_SPECULARMATERIALSOURCE
    case 207u:  // D3DRS_SRCBLENDALPHA (D3DBLEND_ONE = 2)
      return 2u;
    case 20u:   // D3DRS_DESTBLEND (D3DBLEND_ZERO = 1)
    case 208u:  // D3DRS_DESTBLENDALPHA (D3DBLEND_ZERO = 1)
    case 53u:   // D3DRS_STENCILFAIL (D3DSTENCILOP_KEEP = 1)
    case 54u:   // D3DRS_STENCILZFAIL (D3DSTENCILOP_KEEP = 1)
    case 55u:   // D3DRS_STENCILPASS (D3DSTENCILOP_KEEP = 1)
    case 186u:  // D3DRS_CCW_STENCILFAIL (D3DSTENCILOP_KEEP = 1)
    case 187u:  // D3DRS_CCW_STENCILZFAIL (D3DSTENCILOP_KEEP = 1)
    case 188u:  // D3DRS_CCW_STENCILPASS (D3DSTENCILOP_KEEP = 1)
      return 1u;
    case 22u:   // D3DRS_CULLMODE (D3DCULL_CCW = 3)
    case 172u:  // D3DRS_POSITIONDEGREE (D3DDEGREE_CUBIC = 3)
      return 3u;
    case 23u:  // D3DRS_ZFUNC (D3DCMP_LESSEQUAL = 4)
      return 4u;
    case 25u:   // D3DRS_ALPHAFUNC (D3DCMP_ALWAYS = 8)
    case 56u:   // D3DRS_STENCILFUNC (D3DCMP_ALWAYS = 8)
    case 189u:  // D3DRS_CCW_STENCILFUNC (D3DCMP_ALWAYS = 8)
      return 8u;
    case 37u:   // D3DRS_FOGEND
    case 38u:   // D3DRS_FOGDENSITY
    case 154u:  // D3DRS_POINTSIZE
    case 155u:  // D3DRS_POINTSIZE_MIN
    case 158u:  // D3DRS_POINTSCALE_A
    case 178u:  // D3DRS_MINTESSELLATIONLEVEL
    case 179u:  // D3DRS_MAXTESSELLATIONLEVEL
    case 182u:  // D3DRS_ADAPTIVETESS_Z
      return std::bit_cast<std::uint32_t>(1.0f);
    case 166u:  // D3DRS_POINTSIZE_MAX
      return std::bit_cast<std::uint32_t>(maxPointSize);
    case 58u:   // D3DRS_STENCILMASK
    case 59u:   // D3DRS_STENCILWRITEMASK
    case 60u:   // D3DRS_TEXTUREFACTOR
    case 162u:  // D3DRS_MULTISAMPLEMASK
    case 193u:  // D3DRS_BLENDFACTOR
      return 0xffffffffu;
    case 168u:  // D3DRS_COLORWRITEENABLE
    case 190u:  // D3DRS_COLORWRITEENABLE1
    case 191u:  // D3DRS_COLORWRITEENABLE2
    case 192u:  // D3DRS_COLORWRITEENABLE3
      return 0xfu;
    default:
      return 0u;
  }
}

inline constexpr std::uint32_t defaultTextureStageStateValue(std::uint32_t stage,
                                                             std::uint32_t key) noexcept {
  if (stage >= 8u) {
    return 0u;
  }
  switch (key) {
    case 1u:  // D3DTSS_COLOROP (stage 0 = MODULATE=4, others = DISABLE=1)
      return stage == 0u ? 4u : 1u;
    case 2u:  // D3DTSS_COLORARG1 (D3DTA_TEXTURE = 2)
    case 5u:  // D3DTSS_ALPHAARG1 (D3DTA_TEXTURE = 2)
      return 2u;
    case 3u:   // D3DTSS_COLORARG2 (D3DTA_CURRENT = 1)
    case 6u:   // D3DTSS_ALPHAARG2 (D3DTA_CURRENT = 1)
    case 26u:  // D3DTSS_COLORARG0 (D3DTA_CURRENT = 1)
    case 27u:  // D3DTSS_ALPHAARG0 (D3DTA_CURRENT = 1)
    case 28u:  // D3DTSS_RESULTARG (D3DTA_CURRENT = 1)
      return 1u;
    case 4u:  // D3DTSS_ALPHAOP (stage 0 = SELECTARG1=2, others = DISABLE=1)
      return stage == 0u ? 2u : 1u;
    case 11u:  // D3DTSS_TEXCOORDINDEX
      return stage;
    default:
      return 0u;
  }
}

inline constexpr std::uint32_t defaultSamplerStateValue(std::uint32_t sampler,
                                                        std::uint32_t key) noexcept {
  if (sampler >= 20u) {
    return 0u;
  }
  switch (key) {
    case 1u:   // D3DSAMP_ADDRESSU (D3DTADDRESS_WRAP = 1)
    case 2u:   // D3DSAMP_ADDRESSV
    case 3u:   // D3DSAMP_ADDRESSW
    case 5u:   // D3DSAMP_MAGFILTER (D3DTEXF_POINT = 1)
    case 6u:   // D3DSAMP_MINFILTER (D3DTEXF_POINT = 1)
    case 10u:  // D3DSAMP_MAXANISOTROPY
      return 1u;
    default:
      return 0u;
  }
}

}  // namespace dxmt9::d3d9
