#pragma once

// Metal shader-source helpers shared across pipeline builders. Lifted out of
// backend_metal.mm's anonymous namespace so PipelineCache + Presenter + any
// other consumer can call them without pulling in the full backend TU.

#include "shader/abi/dxmt9_shader_vsout_layout.hpp"

#include <array>
#include <cstdint>
#include <string>

namespace dxmt9::core {
struct ColorRGBA;  // forward — defined in core.hpp
}

#include "dxmt9/core_constants.hpp"

namespace dxmt9::shaders {

using u64 = std::uint64_t;

// FNV-1a hash of a shader source string, used for variant keying.
u64 makeHash(const std::string& source);

// Generic fullscreen-triangle vertex shader (no attributes). Used by
// clear/fill pipelines that render a solid color across the target.
std::string makeGenericVertexSource(u64 variantHash);

// Generic solid-color fragment shader. Color is baked into the source.
std::string makeGenericFragmentSource(const core::ColorRGBA& color, u64 variantHash);

// Uniform-color fullscreen clear/fill fragment shader reading constant float4& fillColor [[buffer(0)]].
std::string makeFillFragmentSource(u64 variantHash);

// Fragment shader used by clipped depth/stencil clears. When writeDepth is true,
// the depth value is read from constant float& clearDepth [[buffer(0)]].
std::string makeDepthStencilClearFragmentSource(bool writeDepth, u64 variantHash);

// Unified in-pass clear fragment shader emitting color outputs for every set
// bit in colorWriteMask (0..3) and optional depth output [[depth(any)]].
// Uniform layout at [[buffer(0)]]: struct InPassClearParams { float4 color; float depth; float3 pad; };
std::string makeInPassClearFragmentSource(std::uint8_t colorWriteMask, bool writeDepth,
                                          u64 variantHash);

// Textured fullscreen-triangle vertex shader — generates UVs for a present
// or stretch blit.
std::string makeTexturedVertexSource(u64 variantHash);

// Textured sampling fragment shader. forceOpaqueAlpha=true clamps alpha to
// 1.0 (used for X8R8G8B8 / X8B8G8R8 present paths).
std::string makeTexturedFragmentSource(u64 variantHash, bool forceOpaqueAlpha = false);

// Swizzled StretchRect fragment shader honoring D3D9 channel remaps
// (0=Zero, 1=One, 2=Red, 3=Green, 4=Blue, 5=Alpha — matching TextureSwizzle).
std::string makeStretchFragmentSource(u64 variantHash, std::array<std::uint8_t, 4> swizzle);

// Limited-range BT.601 YUV->RGB StretchRect decoding fragment shader.
//   YV12: tex0=Y(R8Unorm), tex1=V(R8Unorm), tex2=U(R8Unorm)
//   NV12: tex0=Y(R8Unorm), tex1=UV(RG8Unorm)
//   YUY2: tex0=[Y0,U,Y1,V](RGBA8Unorm, half width)
//   UYVY: tex0=[U,Y0,V,Y1](RGBA8Unorm, half width)
std::string makeYuvStretchFragmentSource(u64 variantHash, core::Format yuvFormat, bool linear);

// Gamma-ramp-apply fragment shader. Same VS as makeTexturedVertexSource —
// shares the fullscreen-triangle UV emitter. The FS samples the source
// texture and quantizes each channel to a 0..255 index into a 256-entry
// ushort LUT bound at buffer(0). forceOpaqueAlpha=true clamps alpha to
// 1.0 to match the existing X8R8G8B8 / X8B8G8R8 present path. The 1.5 KB
// LUT payload rides as setFragmentBytes (well under Metal's 4 KB inline
// limit) so no MTLBuffer allocation is needed per frame.
std::string makeGammaApplyFragmentSource(u64 variantHash, bool forceOpaqueAlpha = false);

// HDR / EDR extended-linear-sRGB present fragment shader (target: RGBA16Float).
//   sourceIsFloat: true for linear scRGB/FP16 backbuffers (passes >1.0 EDR highlights
//                  through unchanged, clamping NaN/negative values safely).
//                  false for SDR UNORM backbuffers (applies optional gamma LUT,
//                  sRGB->linear transfer, and paper-white scaling).
//   buffer(0): constant HdrPresentUniforms { float paperWhiteScale; float pad[3]; }
//   buffer(1): optional GammaUniforms (when applyGamma == true)
std::string makeHdrPresentFragmentSource(u64 variantHash, bool forceOpaqueAlpha, bool sourceIsFloat,
                                         bool applyGamma);

// Shared MSL prelude used by the draw / FFP shader generators: defines
// the per-category uniform structs (VsConsts, PsConsts, FfpVsConsts,
// FfpPsConsts, DrawVolatile), VSOut, and a library of helper inline
// functions (dxmt9_load_*, dxmt9_apply_texture_*, dxmt9_select_*, etc).
// When withClipDistances is true, VSOut gets one clipDistance0
// [[clip_distance]] scalar. Enabled D3D9 clip planes are min-folded into that
// single Apple-supported slot.
std::string makeShaderPrelude(const ShaderPreludeOptions& options);
std::string makeShaderPrelude(bool withClipDistances);

}  // namespace dxmt9::shaders
