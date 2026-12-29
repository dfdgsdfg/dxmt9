// @formal-binding: domain=pipeline lean=Dxmt9State.PsoMemo tla=formal/tla/pipeline/FfpPsoMemoCache.tla
#include "metal/encoder/dxmt9_direct_metal_draw_internal.hpp"
#include "perf/dxmt9_debug_trace.hpp"
#include "shader/generated/dxmt9_shader_semantics_tables.generated.hpp"
#include "util_overloaded.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>

namespace dxmt9::direct_wire::draw_detail {

using namespace core;

u64 mix(u64 seed, u64 value) noexcept {
  return (seed ^ value) * 1099511628211ull;
}

// Match the canonical FFP key's field-wise FNV projection, including fields
// which are not read by the currently selected source variant.
FfpVertexKey vertexKey(const DirectEncodeState& s) {
  const auto& r = s.renderStates;
  FfpVertexKey k;
  k.lightingEnabled = r[RS_LIGHTING] != 0;
  k.specularEnabled = r[RS_SPECULAR_ENABLE] != 0;
  k.normalizeNormals = r[RS_NORMALIZE_NORMALS] != 0;
  k.localViewer = r[RS_LOCAL_VIEWER] != 0;
  k.colorVertexEnabled = r[141] != 0;
  for (unsigned i = 0; i < kMaxLights; ++i) {
    k.lightEnabled[i] = s.lights[i].enabled;
    k.lightType[i] = s.lights[i].light.type;
  }
  const u32 materialSources[]{RS_EMISSIVE_MATERIAL_SOURCE, RS_AMBIENT_MATERIAL_SOURCE,
                              RS_DIFFUSE_MATERIAL_SOURCE, RS_SPECULAR_MATERIAL_SOURCE};
  for (unsigned i = 0; i < 4; ++i)
    k.colorMaterialMode[i] = static_cast<u32>(
        shaders::generated::resolveMaterialSource(k.colorVertexEnabled, r[materialSources[i]]));
  k.fogMode =
      static_cast<FogMode>(r[RS_FOG_TABLE_MODE] ? r[RS_FOG_TABLE_MODE] : r[RS_FOG_FROM_VERTEX]);
  k.fogFromVertex = r[RS_FOG_FROM_VERTEX] != 0;
  k.rangeFog = r[RS_RANGE_FOG] != 0;
  for (unsigned i = 0; i < kMaxTextureStages; ++i) {
    k.texCoordGen[i] = s.textureStageStates[i][TSS_TEXCOORD_INDEX];
    k.texTransformFlags[i] = s.textureStageStates[i][TSS_TEXTURE_TRANSFORM_FLAGS];
  }
  k.vertexBlend = r[RS_VERTEX_BLEND];
  k.indexedVertexBlend = r[RS_INDEXED_VERTEX_BLEND_ENABLE] != 0;
  k.clipPlaneMask = r[RS_CLIP_PLANE_ENABLE];
  k.pointSpriteEnable = r[RS_POINT_SPRITE_ENABLE] != 0;
  k.pointScaleEnable = r[RS_POINT_SCALE_ENABLE] != 0;
  u64 h = 1469598103934665603ull;
  for (bool b : {k.lightingEnabled, k.specularEnabled, k.normalizeNormals, k.localViewer,
                 k.colorVertexEnabled})
    h = mix(h, b);
  for (auto v : k.lightEnabled)
    h = mix(h, v);
  for (auto v : k.lightType)
    h = mix(h, v);
  for (auto v : k.colorMaterialMode)
    h = mix(h, v);
  h = mix(h, static_cast<u32>(k.fogMode));
  h = mix(h, k.fogFromVertex);
  h = mix(h, k.rangeFog);
  for (auto v : k.texCoordGen)
    h = mix(h, v);
  for (auto v : k.texTransformFlags)
    h = mix(h, v);
  h = mix(h, k.vertexBlend);
  h = mix(h, k.indexedVertexBlend);
  h = mix(h, k.clipPlaneMask);
  h = mix(h, k.pointSpriteEnable);
  k.hash = mix(h, k.pointScaleEnable);
  return k;
}
FfpPixelKey pixelKeyFromShapes(const DirectEncodeState& s,
                               const std::array<std::uint8_t, core::kMaxTextures>& boundTexShapes,
                               bool isPointPrimitive) noexcept {
  FfpPixelKey k;
  u64 h = 1469598103934665603ull;
  for (unsigned i = 0; i < kMaxTextureStages; ++i) {
    const auto& t = s.textureStageStates[i];
    auto& v = k.stages[i];
    v.colorOp = t[TSS_COLOR_OP];
    v.colorArg1 = t[TSS_COLOR_ARG1];
    v.colorArg2 = t[TSS_COLOR_ARG2];
    v.colorArg0 = t[TSS_COLOR_ARG0];
    v.alphaOp = t[TSS_ALPHA_OP];
    v.alphaArg1 = t[TSS_ALPHA_ARG1];
    v.alphaArg2 = t[TSS_ALPHA_ARG2];
    v.alphaArg0 = t[TSS_ALPHA_ARG0];
    v.resultArg = t[TSS_RESULT_ARG];
    const std::uint8_t shape = boundTexShapes[i];
    if ((shape & 1u) != 0u) {
      v.texType = static_cast<u32>((shape >> 1) & 0x7u);
    }
    v.texCoordIndex = t[TSS_TEXCOORD_INDEX];
    v.texTransformFlags = t[TSS_TEXTURE_TRANSFORM_FLAGS];
    for (auto n :
         {v.colorOp, v.colorArg1, v.colorArg2, v.colorArg0, v.alphaOp, v.alphaArg1, v.alphaArg2,
          v.alphaArg0, v.resultArg, v.texType, v.texCoordIndex, v.texTransformFlags})
      h = mix(h, n);
  }
  const auto& r = s.renderStates;
  k.fogMode =
      static_cast<FogMode>(r[RS_FOG_TABLE_MODE] ? r[RS_FOG_TABLE_MODE] : r[RS_FOG_FROM_VERTEX]);
  k.alphaTestEnable = r[RS_ALPHA_TEST_ENABLE] != 0;
  k.alphaTestFunc = r[RS_ALPHA_FUNC];
  k.pointSpriteEnable =
      shaders::generated::pointSpriteActive(isPointPrimitive, r[RS_POINT_SPRITE_ENABLE] != 0u);
  k.specularEnabled = r[RS_SPECULAR_ENABLE] != 0u;
  k.flatShading = r[RS_SHADE_MODE] == static_cast<u32>(ShadeMode::Flat);
  k.programmableVertexShader = static_cast<bool>(s.vertexShader);
  h = mix(h, static_cast<u32>(k.fogMode));
  h = mix(h, k.alphaTestEnable);
  h = mix(h, k.alphaTestFunc);
  h = mix(h, k.pointSpriteEnable);
  h = mix(h, k.specularEnabled);
  h = mix(h, k.flatShading);
  k.hash = mix(h, k.programmableVertexShader);
  return k;
}

FfpPixelKey pixelKey(const DirectEncodeState& s, resources::Pool& pool,
                     resources::TextureHandleCache& texCache, bool isPointPrimitive) {
  std::array<std::uint8_t, kMaxTextures> shapes{};
  for (unsigned i = 0; i < kMaxTextureStages; ++i) {
    if (const auto* texture = pool.findTexture(s.textures[i].value, texCache)) {
      shapes[i] =
          static_cast<std::uint8_t>(1u | ((static_cast<u32>(texture->desc.type) & 0x7u) << 1u));
    }
  }
  return pixelKeyFromShapes(s, shapes, isPointPrimitive);
}

Matrix4x4 matrix(const D9CMatrix& m) {
  Matrix4x4 out;
  std::copy_n(m.m, 16, out.m.begin());
  return out;
}
Matrix4x4 product(const Matrix4x4& a, const Matrix4x4& b) {
  Matrix4x4 out;
  for (unsigned r = 0; r < 4; ++r)
    for (unsigned c = 0; c < 4; ++c)
      for (unsigned i = 0; i < 4; ++i)
        out.m[r * 4 + c] += a.m[r * 4 + i] * b.m[i * 4 + c];
  return out;
}
bool inverse(const Matrix4x4& m, Matrix4x4& out) {
  double a[4][8]{};
  for (unsigned r = 0; r < 4; ++r)
    for (unsigned c = 0; c < 4; ++c) {
      a[r][c] = m.m[r * 4 + c];
      a[r][c + 4] = r == c;
    }
  for (unsigned c = 0; c < 4; ++c) {
    unsigned p = c;
    for (unsigned r = c + 1; r < 4; ++r)
      if (std::abs(a[r][c]) > std::abs(a[p][c])) p = r;
    if (std::abs(a[p][c]) < 1.0e-20) return false;
    for (unsigned i = 0; i < 8; ++i)
      std::swap(a[p][i], a[c][i]);
    const double scale = 1.0 / a[c][c];
    for (auto& v : a[c])
      v *= scale;
    for (unsigned r = 0; r < 4; ++r) {
      if (r == c) continue;
      const double f = a[r][c];
      if (f == 0) continue;
      for (unsigned i = 0; i < 8; ++i)
        a[r][i] -= f * a[c][i];
    }
  }
  for (unsigned r = 0; r < 4; ++r)
    for (unsigned c = 0; c < 4; ++c)
      out.m[r * 4 + c] = static_cast<float>(a[r][c + 4]);
  return true;
}
Rows rows(const Matrix4x4& m, bool transpose) {
  Rows out;
  for (unsigned r = 0; r < 4; ++r)
    for (unsigned c = 0; c < 4; ++c)
      out[r][c] = m.m[transpose ? c * 4 + r : r * 4 + c];
  return out;
}
std::array<float, 4> color(const D9CColorRGBA& c) {
  return {c.r, c.g, c.b, c.a};
}
std::array<float, 4> argb(u32 v) {
  return {float((v >> 16) & 255) / 255, float((v >> 8) & 255) / 255, float(v & 255) / 255,
          float(v >> 24) / 255};
}

state::ProgVsFixupConsts progVsFixupConstants(const DirectEncodeState& s) {
  state::ProgVsFixupConsts out{};
  out.clipPlaneMask = s.renderStates[RS_CLIPPING] ? s.renderStates[RS_CLIP_PLANE_ENABLE] : 0;
  for (unsigned i = 0; i < kMaxClipPlanes; ++i) {
    if ((out.clipPlaneMask & (1u << i)) != 0u) {
      out.clipPlanes[i] = s.clipPlanes[i];
    }
  }
  out.halfPixelFixup =
      s.viewport.width && s.viewport.height
          ? std::array<float, 2>{1.0f / s.viewport.width, -1.0f / s.viewport.height}
          : std::array<float, 2>{};
  auto f = [&](u32 key) { return std::bit_cast<float>(s.renderStates[key]); };
  const u32 rawPointSize = s.renderStates[RS_POINTSIZE];
  out.pointSize = isPointSizeSpecialToken(rawPointSize) ? 1.0f : std::bit_cast<float>(rawPointSize);
  out.pointSizeMin = f(RS_POINTSIZE_MIN);
  out.pointSizeMax = f(RS_POINTSIZE_MAX);
  return out;
}
state::FfpVsConsts ffpVertexConstants(const DirectEncodeState& s) {
  state::FfpVsConsts out;
  const u32 clipMask = s.renderStates[RS_CLIPPING] ? s.renderStates[RS_CLIP_PLANE_ENABLE] : 0u;
  if (!s.vertexShader) {
    const auto view = matrix(s.transforms[DirectEncodeState::kTransformView]);
    const auto projection = matrix(s.transforms[DirectEncodeState::kTransformProjection]);
    const u32 vertexBlend = s.renderStates[RS_VERTEX_BLEND];
    const bool indexedBlend = s.renderStates[RS_INDEXED_VERTEX_BLEND_ENABLE] != 0u;
    const u32 blendCount = shaders::generated::blendMatrixUploadCount(vertexBlend, indexedBlend);
    const bool lighting = s.renderStates[RS_LIGHTING] != 0u;
    bool needsNormalMatrix = lighting;
    if (!needsNormalMatrix) {
      for (unsigned i = 0; i < kMaxTextureStages; ++i) {
        const u32 gen = s.textureStageStates[i][TSS_TEXCOORD_INDEX] & 0xffff0000u;
        if (gen == 0x00010000u || gen == 0x00030000u || gen == 0x00040000u) {
          needsNormalMatrix = true;
          break;
        }
      }
    }
    for (unsigned i = 0; i < blendCount; ++i) {
      const auto wv = matrix(s.transforms[DirectEncodeState::kTransformWorldBase + i]);
      const auto worldView = product(wv, view);
      out.ffpBlendWorldView[i] = rows(worldView);
      out.ffpBlendWorldViewProj[i] = rows(product(worldView, projection));
      if (needsNormalMatrix) {
        Matrix4x4 inv;
        if (inverse(worldView, inv))
          out.ffpBlendNormalMatrix[i] = rows(inv, true);
        else {
          out.ffpBlendNormalMatrix[i] = {};
          for (unsigned j = 0; j < 4; ++j)
            out.ffpBlendNormalMatrix[i][j][j] = 1;
        }
      } else {
        for (unsigned j = 0; j < 4; ++j)
          out.ffpBlendNormalMatrix[i][j][j] = 1;
      }
    }
    out.ffpWorldView = out.ffpBlendWorldView[0];
    out.ffpWorldViewProj = out.ffpBlendWorldViewProj[0];
    out.ffpNormalMatrix = out.ffpBlendNormalMatrix[0];
    if (lighting) {
      out.materialEmissive = color(s.material.emissive);
      out.materialAmbient = color(s.material.ambient);
      out.materialDiffuse = color(s.material.diffuse);
      out.materialSpecular = color(s.material.specular);
      out.materialPower = {s.material.power, 0, 0, 0};
      out.globalAmbient = argb(s.renderStates[RS_AMBIENT]);
      for (unsigned i = 0; i < kMaxLights; ++i) {
        if (!s.lights[i].enabled) continue;
        const auto& l = s.lights[i].light;
        out.lightDiffuse[i] = color(l.diffuse);
        out.lightAmbient[i] = color(l.ambient);
        out.lightSpecular[i] = color(l.specular);
        float lenSq = 0.0f;
        for (unsigned c = 0; c < 3; ++c) {
          float dir = 0.0f, pos = view.m[12 + c];
          for (unsigned r = 0; r < 3; ++r) {
            dir += l.direction[r] * view.m[r * 4 + c];
            pos += l.position[r] * view.m[r * 4 + c];
          }
          out.lightDirection[i][c] = dir;
          lenSq += dir * dir;
          out.lightPosition[i][c] = pos;
        }
        const float len = std::sqrt(lenSq);
        if (len > 1.0e-8f) {
          const float invLen = 1.0f / len;
          for (unsigned c = 0; c < 3; ++c)
            out.lightDirection[i][c] *= invLen;
        }
        out.lightPosition[i][3] = l.range;
        out.lightAttenuation[i] = {l.attenuation0, l.attenuation1, l.attenuation2, l.falloff};
        out.lightSpotCone[i] = {std::cos(l.theta * 0.5f), std::cos(l.phi * 0.5f), 0, 0};
      }
    }
    for (unsigned i = 0; i < kMaxTextureStages; ++i) {
      if (s.textureStageStates[i][TSS_TEXTURE_TRANSFORM_FLAGS] != 0u) {
        out.ffpTextureTransforms[i] =
            rows(matrix(s.transforms[DirectEncodeState::kTransformTextureBase + i]));
      }
    }
  }
  out.clipPlaneMask = clipMask;
  if (clipMask != 0u) {
    Matrix4x4 inv;
    const bool transformPlanes =
        !s.vertexShader &&
        inverse(product(matrix(s.transforms[DirectEncodeState::kTransformView]),
                        matrix(s.transforms[DirectEncodeState::kTransformProjection])),
                inv);
    for (unsigned i = 0; i < kMaxClipPlanes; ++i) {
      if (!(clipMask & (1u << i))) continue;
      out.clipPlanes[i] = s.clipPlanes[i];
      if (transformPlanes)
        for (unsigned r = 0; r < 4; ++r) {
          out.clipPlanes[i][r] = 0;
          for (unsigned c = 0; c < 4; ++c)
            out.clipPlanes[i][r] += inv.m[r * 4 + c] * s.clipPlanes[i][c];
        }
    }
  }
  out.halfPixelFixup =
      s.viewport.width && s.viewport.height
          ? std::array<float, 2>{1.0f / s.viewport.width, -1.0f / s.viewport.height}
          : std::array<float, 2>{};
  out.viewportOrigin = {float(s.viewport.x), float(s.viewport.y)};
  out.viewportSize = {float(std::max(1u, s.viewport.width)),
                      float(std::max(1u, s.viewport.height))};
  auto f = [&](u32 key) { return std::bit_cast<float>(s.renderStates[key]); };
  out.fogStart = f(RS_FOG_START);
  out.fogEnd = f(RS_FOG_END);
  out.fogDensity = f(RS_FOG_DENSITY);
  out.fogMode = s.renderStates[RS_FOG_FROM_VERTEX];
  out.rangeFog = s.renderStates[RS_RANGE_FOG] != 0;
  const u32 rawPointSize = s.renderStates[RS_POINTSIZE];
  out.pointSize = isPointSizeSpecialToken(rawPointSize) ? 1.0f : std::bit_cast<float>(rawPointSize);
  out.pointSizeMin = f(RS_POINTSIZE_MIN);
  out.pointSizeMax = f(RS_POINTSIZE_MAX);
  out.pointScaleA = f(RS_POINTSCALE_A);
  out.pointScaleB = f(RS_POINTSCALE_B);
  out.pointScaleC = f(RS_POINTSCALE_C);
  out.tweenFactor = f(RS_TWEEN_FACTOR);
  return out;
}

namespace {

bool isProjectionOrthogonalOrUnset(const D9CMatrix& proj) noexcept {
  // Standard D3D9 orthogonal projection has last column (0, 0, 0, 1).
  // Also treat an all-zero uninitialized matrix (used by unit tests
  // constructing default DirectEncodeState{}) as orthogonal / Z-fog.
  const bool isOrtho =
      (proj.m[3] == 0.0f && proj.m[7] == 0.0f && proj.m[11] == 0.0f && proj.m[15] == 1.0f);
  const bool isZero =
      (proj.m[3] == 0.0f && proj.m[7] == 0.0f && proj.m[11] == 0.0f && proj.m[15] == 0.0f);
  return isOrtho || isZero;
}

}  // namespace

state::FfpPsConsts ffpPixelConstants(const DirectEncodeState& s, bool preTransformed) {
  state::FfpPsConsts out;
  out.textureFactor = argb(s.renderStates[RS_TEXTURE_FACTOR]);
  out.alphaTestEnable = !debug::disableAlphaTest() && (s.renderStates[RS_ALPHA_TEST_ENABLE] != 0u);
  out.alphaTestFunc = s.renderStates[RS_ALPHA_FUNC];
  const bool fogEnable = s.renderStates[RS_FOG_ENABLE] != 0u;
  const u32 fogTableMode = s.renderStates[RS_FOG_TABLE_MODE];
  const u32 fogVertexMode = s.renderStates[RS_FOG_FROM_VERTEX];
  const bool projOrthoOrUnset =
      isProjectionOrthogonalOrUnset(s.transforms[DirectEncodeState::kTransformProjection]);
  const auto fogSel =
      shaders::generated::resolveFfpFogSelection(fogEnable, fogTableMode, fogVertexMode);
  std::visit(
      util::Overloaded{
          [&](shaders::generated::FfpFogDisabled) {
            out.fogMode = static_cast<u32>(FogMode::None);
          },
          [&](shaders::generated::FfpTableFog f) { out.fogMode = static_cast<u32>(f.mode); },
          [&](shaders::generated::FfpVertexFog f) { out.fogMode = static_cast<u32>(f.mode); },
      },
      fogSel);
  out.fogSource = shaders::generated::resolveFfpFogSourceWithProj(
      fogEnable, fogTableMode, fogVertexMode, preTransformed, projOrthoOrUnset);
  out.fogColor = argb(s.renderStates[RS_FOG_COLOR]);
  out.alphaRef = static_cast<float>(s.renderStates[RS_ALPHA_REF]) / 255.0f;
  out.fogStart = std::bit_cast<float>(s.renderStates[RS_FOG_START]);
  out.fogEnd = std::bit_cast<float>(s.renderStates[RS_FOG_END]);
  out.fogDensity = std::bit_cast<float>(s.renderStates[RS_FOG_DENSITY]);
  for (u32 stage = 0; stage < core::kMaxTextureStages; ++stage) {
    const auto& tss = s.textureStageStates[stage];
    out.stageConstants[stage] = argb(tss[core::TSS_CONSTANT]);
    out.bumpEnvMat[stage] = {
        std::bit_cast<float>(tss[core::TSS_BUMPENVMAT00]),
        std::bit_cast<float>(tss[core::TSS_BUMPENVMAT01]),
        std::bit_cast<float>(tss[core::TSS_BUMPENVMAT10]),
        std::bit_cast<float>(tss[core::TSS_BUMPENVMAT11]),
    };
    out.bumpEnvLum[stage] = {
        std::bit_cast<float>(tss[core::TSS_BUMPENVLSCALE]),
        std::bit_cast<float>(tss[core::TSS_BUMPENVLOFFSET]),
    };
  }
  return out;
}

bool masksIntersect(const std::array<std::uint64_t, 4>& a,
                    const std::array<std::uint64_t, 4>& b) noexcept {
  return ((a[0] & b[0]) | (a[1] & b[1]) | (a[2] & b[2]) | (a[3] & b[3])) != 0ull;
}

bool maskNonZero(const std::array<std::uint64_t, 4>& a) noexcept {
  return (a[0] | a[1] | a[2] | a[3]) != 0ull;
}

void clearFloatMaskPrefix(std::array<std::uint64_t, 4>& mask, std::size_t count) noexcept {
  for (std::size_t w = 0; w < 4u && count > 0u; ++w) {
    const std::size_t bits = std::min<std::size_t>(count, 64u);
    if (bits == 64u) {
      mask[w] = 0ull;
    } else {
      mask[w] &= ~((1ull << bits) - 1ull);
    }
    count -= bits;
  }
}

void setFloatMaskPrefix(std::array<std::uint64_t, 4>& mask, std::size_t count) noexcept {
  for (std::size_t w = 0; w < 4u && count > 0u; ++w) {
    const std::size_t bits = std::min<std::size_t>(count, 64u);
    if (bits == 64u) {
      mask[w] = ~0ull;
    } else {
      mask[w] |= ((1ull << bits) - 1ull);
    }
    count -= bits;
  }
}

u64 vertexCount(u32 type, u32 primitives) noexcept {
  switch (type) {
    case 1:
      return primitives;
    case 2:
      return u64(primitives) * 2;
    case 3:
      return u64(primitives) + 1;
    case 4:
      return u64(primitives) * 3;
    case 5:
    case 6:
      return u64(primitives) + 2;
    default:
      return 0;
  }
}

}  // namespace dxmt9::direct_wire::draw_detail
