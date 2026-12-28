#include "d3d9_pe_process_vertices_internal.hpp"
#include "pe/abi/d3d9_pe_volatile_section.hpp"

#include <cmath>

DXMT9_PE_NON_VOLATILE_SECTION_BEGIN

namespace dxmt9::d3d9::pe::process_vertices {

float dot3(const float a[3], const float b[3]) {
  return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

bool normalize3(float v[3]) {
  const float lenSq = dot3(v, v);
  if (lenSq <= 0.0f) return false;
  const float invLen = 1.0f / std::sqrt(lenSq);
  v[0] *= invLen;
  v[1] *= invLen;
  v[2] *= invLen;
  return true;
}

static void addColorProduct(float out[4], const D9CColorRGBA& a, const D9CColorRGBA& b,
                            float scale) {
  out[0] += a.r * b.r * scale;
  out[1] += a.g * b.g * scale;
  out[2] += a.b * b.b * scale;
}

static void transformVec3ByMat3x3(const float v[3], const D9CMatrix& m, float out[3]) {
  out[0] = v[0] * m.m[0] + v[1] * m.m[4] + v[2] * m.m[8];
  out[1] = v[0] * m.m[1] + v[1] * m.m[5] + v[2] * m.m[9];
  out[2] = v[0] * m.m[2] + v[1] * m.m[6] + v[2] * m.m[10];
}

static void transformPos3ByMat4x4(const float p[3], const D9CMatrix& m, float out[3]) {
  out[0] = p[0] * m.m[0] + p[1] * m.m[4] + p[2] * m.m[8] + m.m[12];
  out[1] = p[0] * m.m[1] + p[1] * m.m[5] + p[2] * m.m[9] + m.m[13];
  out[2] = p[0] * m.m[2] + p[1] * m.m[6] + p[2] * m.m[10] + m.m[14];
}

ProcessFixedFunctionLightingColors processFixedFunctionLightingColors(
    const float worldPosition[3], const float worldNormalIn[3], const D9CMatrix& viewMatrix,
    const D9CMaterial& material, DWORD ambient, const D9CLight lights[8], DWORD lightEnableMask,
    bool specularEnabled, bool normalizeNormals, bool localViewer) {
  float position[3]{};
  transformPos3ByMat4x4(worldPosition, viewMatrix, position);
  float normal[3]{};
  transformVec3ByMat3x3(worldNormalIn, viewMatrix, normal);
  if (normalizeNormals) {
    normalize3(normal);
  }

  float eyeDir[3]{0.0f, 0.0f, -1.0f};
  if (localViewer) {
    eyeDir[0] = -position[0];
    eyeDir[1] = -position[1];
    eyeDir[2] = -position[2];
    if (!normalize3(eyeDir)) {
      eyeDir[0] = 0.0f;
      eyeDir[1] = 0.0f;
      eyeDir[2] = -1.0f;
    }
  }

  float ambientColor[4]{};
  unpackD3DColor(ambient, ambientColor);
  float lit[4]{
      material.emissive.r + material.ambient.r * ambientColor[0],
      material.emissive.g + material.ambient.g * ambientColor[1],
      material.emissive.b + material.ambient.b * ambientColor[2],
      material.diffuse.a,
  };
  float specular[4]{0.0f, 0.0f, 0.0f, 0.0f};

  for (UINT i = 0; i < 8u; ++i) {
    if ((lightEnableMask & (1u << i)) == 0) continue;
    const D9CLight& light = lights[i];

    float toLight[3]{};
    float attenuation = 1.0f;
    bool directional = false;
    if (light.type == D3DLIGHT_DIRECTIONAL) {
      directional = true;
      float camDir[3]{};
      transformVec3ByMat3x3(light.direction, viewMatrix, camDir);
      toLight[0] = -camDir[0];
      toLight[1] = -camDir[1];
      toLight[2] = -camDir[2];
      if (!normalize3(toLight)) continue;
    } else if (light.type == D3DLIGHT_POINT || light.type == D3DLIGHT_SPOT) {
      float camLightPos[3]{};
      transformPos3ByMat4x4(light.position, viewMatrix, camLightPos);
      toLight[0] = camLightPos[0] - position[0];
      toLight[1] = camLightPos[1] - position[1];
      toLight[2] = camLightPos[2] - position[2];
      const float distanceSq = dot3(toLight, toLight);
      if (distanceSq <= 0.0f) continue;
      const float distance = std::sqrt(distanceSq);
      if (light.range > 0.0f && distance > light.range) continue;
      const float denom =
          light.attenuation0 + light.attenuation1 * distance + light.attenuation2 * distanceSq;
      if (denom > 0.0f) attenuation = clamp01(1.0f / denom);
      toLight[0] /= distance;
      toLight[1] /= distance;
      toLight[2] /= distance;
      if (light.type == D3DLIGHT_SPOT) {
        float camSpotDir[3]{};
        transformVec3ByMat3x3(light.direction, viewMatrix, camSpotDir);
        float spotDirection[3]{
            -camSpotDir[0],
            -camSpotDir[1],
            -camSpotDir[2],
        };
        if (!normalize3(spotDirection)) continue;
        const float rho = dot3(spotDirection, toLight);
        const float cosInner = std::cos(0.5f * light.theta);
        const float cosOuter = std::cos(0.5f * light.phi);
        float spotFactor = 0.0f;
        if (rho >= cosInner) {
          spotFactor = 1.0f;
        } else if (rho > cosOuter) {
          const float denom = std::max(cosInner - cosOuter, 1.0e-6f);
          const float cone = clamp01((rho - cosOuter) / denom);
          spotFactor = std::pow(cone, std::max(light.falloff, 0.0f));
        }
        attenuation *= spotFactor;
      }
    } else {
      continue;
    }
    addColorProduct(lit, material.ambient, light.ambient, directional ? 1.0f : attenuation);
    const float ndotl = std::max(0.0f, dot3(normal, toLight));
    const float diffuse = ndotl * attenuation;
    addColorProduct(lit, material.diffuse, light.diffuse, diffuse);
    if (specularEnabled && ndotl > 0.0f) {
      float halfVec[3]{toLight[0] + eyeDir[0], toLight[1] + eyeDir[1], toLight[2] + eyeDir[2]};
      if (normalize3(halfVec)) {
        const float shininess = std::max(material.power, 1.0f);
        const float factor =
            std::pow(std::max(0.0f, dot3(normal, halfVec)), shininess) * attenuation;
        addColorProduct(specular, material.specular, light.specular, factor);
      }
    }
  }
  return {packD3DColor(lit), packD3DColor(specular)};
}

D9CMatrix transformOrIdentity(const PeHotStateShadow& state, D3DTRANSFORMSTATETYPE transformState) {
  D9CMatrix matrix = identityTransformMatrix();
  (void)state.transformShadowTyped().get(
      transformStateKey(static_cast<std::uint32_t>(transformState)), matrix);
  return matrix;
}

D9CMatrix multiplyTransformMatrix(const D9CMatrix& left, const D9CMatrix& right) {
  D9CMatrix result{};
  for (UINT row = 0; row < 4; ++row) {
    for (UINT col = 0; col < 4; ++col) {
      float sum = 0.0f;
      for (UINT k = 0; k < 4; ++k) {
        sum += left.m[row * 4 + k] * right.m[k * 4 + col];
      }
      result.m[row * 4 + col] = sum;
    }
  }
  return result;
}

D9CMatrix worldViewProjectionTransform(const PeHotStateShadow& state) {
  const D9CMatrix world = transformOrIdentity(state, D3DTS_WORLD);
  const D9CMatrix view = transformOrIdentity(state, D3DTS_VIEW);
  const D9CMatrix projection = transformOrIdentity(state, D3DTS_PROJECTION);
  return multiplyTransformMatrix(multiplyTransformMatrix(world, view), projection);
}

}  // namespace dxmt9::d3d9::pe::process_vertices

DXMT9_PE_NON_VOLATILE_SECTION_END
