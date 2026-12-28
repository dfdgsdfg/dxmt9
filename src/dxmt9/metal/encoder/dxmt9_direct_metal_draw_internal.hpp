#pragma once

// Pure C++ helpers shared across dxmt9_direct_metal_{draw,rings,prefetch,constants}.{cpp,mm}.

#include "metal/state/dxmt9_direct_encode_state.hpp"
#include "resources/pool/dxmt9_resource_pool.hpp"
#include "shader/abi/dxmt9_draw_state.hpp"
#include "shader/msl/dxmt9_ffp_shaders.hpp"

#include <array>
#include <cstddef>
#include <cstdint>

namespace dxmt9::direct_wire::draw_detail {

using Rows = std::array<std::array<float, 4>, 4>;

std::uint64_t mix(std::uint64_t seed, std::uint64_t value) noexcept;
core::FfpVertexKey vertexKey(const DirectEncodeState& s);
core::FfpPixelKey pixelKey(const DirectEncodeState& s, resources::Pool& pool,
                           resources::TextureHandleCache& texCache, bool isPointPrimitive = true);
core::FfpPixelKey pixelKeyFromShapes(
    const DirectEncodeState& s,
    const std::array<std::uint8_t, core::kMaxTextures>& boundTexShapes,
    bool isPointPrimitive = true) noexcept;

core::Matrix4x4 matrix(const D9CMatrix& m);
core::Matrix4x4 product(const core::Matrix4x4& a, const core::Matrix4x4& b);
bool inverse(const core::Matrix4x4& m, core::Matrix4x4& out);
Rows rows(const core::Matrix4x4& m, bool transpose = false);
std::array<float, 4> color(const D9CColorRGBA& c);
std::array<float, 4> argb(std::uint32_t v);

state::ProgVsFixupConsts progVsFixupConstants(const DirectEncodeState& s);
state::FfpVsConsts ffpVertexConstants(const DirectEncodeState& s);
state::FfpPsConsts ffpPixelConstants(const DirectEncodeState& s, bool preTransformed = false);

bool masksIntersect(const std::array<std::uint64_t, 4>& a,
                    const std::array<std::uint64_t, 4>& b) noexcept;
bool maskNonZero(const std::array<std::uint64_t, 4>& a) noexcept;
void clearFloatMaskPrefix(std::array<std::uint64_t, 4>& mask, std::size_t count) noexcept;
void setFloatMaskPrefix(std::array<std::uint64_t, 4>& mask, std::size_t count) noexcept;
std::uint64_t vertexCount(std::uint32_t type, std::uint32_t primitives) noexcept;

}  // namespace dxmt9::direct_wire::draw_detail
