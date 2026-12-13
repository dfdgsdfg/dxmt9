#pragma once

// Env-gated debug knobs shared by encoder and shader translation units.

#include "dxmt9/core.hpp"

#include <cstdint>

namespace dxmt9::debug {

using u64 = std::uint64_t;

// Force blend-disable + writeMask=0xf to make all draws visible, for
// rendering-bisect work. Env: DXMT9_DEBUG_FORCE_VISIBLE.
bool forceVisibleDraw();

// Force translated vertex shaders to output a fullscreen triangle. This
// separates vertex fetch/uniform issues from render-pass/pixel issues.
// Env: DXMT9_DEBUG_FORCE_FULLSCREEN_VERTEX.
bool forceFullscreenVertexShader();

// Force translated fragment shaders to return magenta. This separates
// pixel shader/texture sampling issues from pipeline/raster/present issues.
// Env: DXMT9_DEBUG_FORCE_FRAGMENT_COLOR.
bool forceFragmentShaderColor();

// Flip translated vertex shader clip-space Y for D3D/Metal coordinate bisect.
// Env: DXMT9_DEBUG_FLIP_VERTEX_Y.
bool flipTranslatedVertexY();

// Force translated pixel shaders to flip texture sample V for regression
// bisects. Normal D3D texture coordinates are not globally flipped.
// Env: DXMT9_DEBUG_FORCE_PIXEL_V_FLIP.
bool forcePixelVFlip();

// Disable alpha-test programmatic emulation. Env: DXMT9_DISABLE_ALPHA_TEST.
bool disableAlphaTest();

// Disable fog programmatic emulation. Env: DXMT9_DISABLE_FOG.
bool disableFog();

// Force fragment texture samples to white. Env: DXMT9_FORCE_TEXTURE_WHITE.
bool forceTextureWhite();

// Force only fragment samples sourced from a typed depth texture to white.
// Env: DXMT9_FORCE_SAMPLED_DEPTH_WHITE.
bool forceSampledDepthWhite();

// Returns true if `handle` matches DXMT9_TRACE_TEXTURE_HANDLE.
bool shouldTraceTexture(core::Handle handle);

}  // namespace dxmt9::debug
