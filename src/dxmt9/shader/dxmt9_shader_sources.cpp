#include "dxmt9_shader_sources.hpp"

#include "dxmt9/core.hpp"
#include "config/config.hpp"
#include "log/log.hpp"

#include <cstdlib>
#include <cstring>
#include <iomanip>
#include <limits>
#include <locale>
#include <sstream>
#include <utility>

namespace dxmt9::shaders {

bool vsoutTrimEnabled() {
  return util::getenvFlagDefault("DXMT9_TRIM_UNUSED_VARYINGS", true);
}

VSOutLayout minimalVSOutLayout() {
  VSOutLayout layout{};
  layout.texcoordMask = 0x1u;
  layout.color = false;
  layout.secondaryColor = false;
  layout.fogFactor = false;
  layout.pointSize = false;
  return layout;
}

VSOutLayout positionOnlyVSOutLayout() {
  VSOutLayout layout{};
  layout.texcoordMask = 0u;
  layout.color = false;
  layout.secondaryColor = false;
  layout.fogFactor = false;
  layout.pointSize = false;
  return layout;
}

std::uint64_t vsoutLayoutKey(const VSOutLayout& layout) {
  std::uint64_t key = static_cast<std::uint64_t>(layout.texcoordMask & 0xffu);
  if (layout.color) key |= 1ull << 8;
  if (layout.secondaryColor) key |= 1ull << 9;
  if (layout.fogFactor) key |= 1ull << 10;
  if (layout.pointSize) key |= 1ull << 11;
  // Encode per-texcoord trimmed component widths (1..3; 0 means full 4-component
  // default so fullVSOutLayout() keeps its canonical 0xfffu key).
  for (std::size_t i = 0u; i < 8u; ++i) {
    if ((layout.texcoordMask & (1u << i)) == 0u) continue;
    const std::uint8_t w = vsoutTexcoordWidth(layout, i);
    if (w < 4u) {
      key |= static_cast<std::uint64_t>(w & 0x3u) << (12u + 2u * i);
    }
  }
  key |= static_cast<std::uint64_t>((layout.texcoordMask >> 8u) & 0xffu) << 28u;
  for (std::size_t i = 8u; i < kMaxVsOutTexcoords; ++i) {
    if ((layout.texcoordMask & (1u << i)) == 0u) continue;
    const std::uint8_t w = vsoutTexcoordWidth(layout, i);
    if (w < 4u) {
      key |= static_cast<std::uint64_t>(w & 0x3u) << (36u + 2u * (i - 8u));
    }
  }
  if (layout.extraVaryingCount > 0u) {
    const std::size_t count =
        std::min<std::size_t>(layout.extraVaryingCount, kMaxVsOutExtraVaryings);
    std::uint64_t h = 14695981039346656037ull;
    auto mix = [&](std::uint64_t v) {
      h ^= v;
      h *= 1099511628211ull;
    };
    mix(key);
    mix(count);
    for (std::size_t i = 0u; i < count; ++i) {
      mix((static_cast<std::uint64_t>(layout.extraVaryings[i].usage) << 8u) |
          static_cast<std::uint64_t>(layout.extraVaryings[i].usageIndex));
    }
    // Bit 63 distinguishes extra-varying layouts from canonical 52-bit keys.
    return h | (1ull << 63u);
  }
  return key;
}

bool vsoutEmitTexcoord(const VSOutLayout& layout, std::size_t index) {
  return index < kMaxVsOutTexcoords && ((layout.texcoordMask & (1u << index)) != 0u);
}

std::uint8_t vsoutTexcoordWidth(const VSOutLayout& layout, std::size_t index) {
  if (index >= layout.texcoordWidth.size()) return 4u;
  const std::uint8_t w = layout.texcoordWidth[index];
  return (w >= 1u && w <= 4u) ? w : 4u;
}

const char* vsoutTexcoordMslType(std::uint8_t width) {
  switch (width) {
    case 1u:
      return "float";
    case 2u:
      return "float2";
    case 3u:
      return "float3";
    default:
      return "float4";
  }
}

const char* vsoutTexcoordSwizzle(std::uint8_t width) {
  switch (width) {
    case 1u:
      return ".x";
    case 2u:
      return ".xy";
    case 3u:
      return ".xyz";
    default:
      return "";
  }
}

std::string vsoutWidenTexcoordExpr(const std::string& fieldExpr, std::uint8_t width) {
  switch (width) {
    case 1u:
      return "float4(" + fieldExpr + ", 0.0f, 0.0f, 1.0f)";
    case 2u:
      return "float4(" + fieldExpr + ", 0.0f, 1.0f)";
    case 3u:
      return "float4(" + fieldExpr + ", 1.0f)";
    default:
      return fieldExpr;
  }
}

bool vsoutEmitColor(const VSOutLayout& layout) {
  return layout.color;
}

bool vsoutEmitSecondaryColor(const VSOutLayout& layout) {
  return layout.secondaryColor;
}

bool vsoutEmitFogFactor(const VSOutLayout& layout) {
  return layout.fogFactor;
}

bool vsoutEmitPointSize(const VSOutLayout& layout) {
  return layout.pointSize;
}

std::string colorInterpolationAttribute(bool flat, bool centroid) {
  if (flat) return " [[flat]]";
  return centroid ? " [[centroid_perspective]]" : "";
}

std::string centroidAttribute(bool enabled) {
  return enabled ? " [[centroid_perspective]]" : "";
}

u64 makeHash(const std::string& source) {
  return core::hashString(source);
}

std::string makeGenericVertexSource(u64 variantHash) {
  std::ostringstream out;
  out << "#include <metal_stdlib>\nusing namespace metal;\n";
  out << "struct VSOut { float4 position [[position, invariant]]; };\n";
  out << "vertex VSOut dxmt9_vs(uint vid [[vertex_id]]) {\n";
  out << "  VSOut out;\n";
  out << "  float2 p[3] = { float2(-1.0, -1.0), float2(3.0, -1.0), float2(-1.0, 3.0) };\n";
  out << "  out.position = float4(p[vid % 3], 0.0, 1.0);\n";
  out << "  return out;\n";
  out << "}\n";
  out << "// variant " << variantHash << "\n";
  return out.str();
}

std::string makeGenericFragmentSource(const core::ColorRGBA& color, u64 variantHash) {
  std::ostringstream out;
  // Integer-looking values such as alpha=1 still need floating-point MSL
  // literals (1f is invalid). Preserve the input float rather than rounding
  // source-embedded clear colors to ostream's default six significant digits.
  out.imbue(std::locale::classic());
  out << std::setprecision(std::numeric_limits<float>::max_digits10) << std::showpoint;
  out << "#include <metal_stdlib>\nusing namespace metal;\n";
  out << "struct VSOut { float4 position [[position, invariant]]; };\n";
  out << "fragment float4 dxmt9_fs(VSOut in [[stage_in]]) {\n";
  out << "  (void)in;\n";
  out << "  return float4(" << color.r << "f, " << color.g << "f, " << color.b << "f, " << color.a
      << "f);\n";
  out << "}\n";
  out << "// variant " << variantHash << "\n";
  return out.str();
}

std::string makeFillFragmentSource(u64 variantHash) {
  std::ostringstream out;
  out << "#include <metal_stdlib>\nusing namespace metal;\n";
  out << "struct VSOut { float4 position [[position, invariant]]; };\n";
  out << "fragment float4 dxmt9_fs(VSOut in [[stage_in]],\n";
  out << "                         constant float4& fillColor [[buffer(0)]]) {\n";
  out << "  (void)in;\n";
  out << "  return fillColor;\n";
  out << "}\n";
  out << "// variant " << variantHash << "\n";
  return out.str();
}

std::string makeDepthStencilClearFragmentSource(bool writeDepth, u64 variantHash) {
  std::ostringstream out;
  out << "#include <metal_stdlib>\nusing namespace metal;\n";
  out << "struct VSOut { float4 position [[position, invariant]]; };\n";
  if (writeDepth) {
    out << "struct FSOut { float depth [[depth(any)]]; };\n";
    out << "fragment FSOut dxmt9_fs(VSOut in [[stage_in]],\n";
    out << "                        constant float& clearDepth [[buffer(0)]]) {\n";
    out << "  (void)in;\n";
    out << "  FSOut out;\n";
    out << "  out.depth = clearDepth;\n";
    out << "  return out;\n";
    out << "}\n";
  } else {
    out << "fragment void dxmt9_fs(VSOut in [[stage_in]]) { (void)in; }\n";
  }
  out << "// variant " << variantHash << "\n";
  return out.str();
}

std::string makeInPassClearFragmentSource(std::uint8_t colorWriteMask, bool writeDepth,
                                          u64 variantHash) {
  const std::uint8_t cm = static_cast<std::uint8_t>(colorWriteMask & 0xfu);
  std::ostringstream out;
  out << "#include <metal_stdlib>\nusing namespace metal;\n";
  out << "struct VSOut { float4 position [[position, invariant]]; };\n";
  if (cm == 0u && !writeDepth) {
    out << "fragment void dxmt9_fs(VSOut in [[stage_in]]) { (void)in; }\n";
    out << "// variant " << variantHash << "\n";
    return out.str();
  }
  out << "struct InPassClearParams { float4 color; float depth; float3 pad; };\n";
  out << "struct FSOut {\n";
  for (std::uint32_t i = 0u; i < 4u; ++i) {
    if ((cm & (1u << i)) != 0u) {
      out << "  float4 c" << i << " [[color(" << i << ")]];\n";
    }
  }
  if (writeDepth) {
    out << "  float depth [[depth(any)]];\n";
  }
  out << "};\n";
  out << "fragment FSOut dxmt9_fs(VSOut in [[stage_in]],\n";
  out << "                        constant InPassClearParams& params [[buffer(0)]]) {\n";
  out << "  (void)in;\n";
  out << "  FSOut out;\n";
  for (std::uint32_t i = 0u; i < 4u; ++i) {
    if ((cm & (1u << i)) != 0u) {
      out << "  out.c" << i << " = params.color;\n";
    }
  }
  if (writeDepth) {
    out << "  out.depth = params.depth;\n";
  }
  out << "  return out;\n";
  out << "}\n";
  out << "// variant " << variantHash << "\n";
  return out.str();
}

std::string makeTexturedVertexSource(u64 variantHash) {
  std::ostringstream out;
  out << "#include <metal_stdlib>\nusing namespace metal;\n";
  out << "struct VSOut { float4 position [[position, invariant]]; float2 uv; };\n";
  out << "vertex VSOut dxmt9_vs(uint vid [[vertex_id]]) {\n";
  out << "  VSOut out;\n";
  out << "  float2 p[3] = { float2(-1.0, -1.0), float2(3.0, -1.0), float2(-1.0, 3.0) };\n";
  out << "  float2 uv[3] = { float2(0.0, 1.0), float2(2.0, 1.0), float2(0.0, -1.0) };\n";
  out << "  out.position = float4(p[vid % 3], 0.0, 1.0);\n";
  out << "  out.uv = uv[vid % 3];\n";
  out << "  return out;\n";
  out << "}\n";
  out << "// variant " << variantHash << "\n";
  return out.str();
}

std::string makeTexturedFragmentSource(u64 variantHash, bool forceOpaqueAlpha) {
  std::ostringstream out;
  out << "#include <metal_stdlib>\nusing namespace metal;\n";
  out << "struct VSOut { float4 position [[position, invariant]]; float2 uv; };\n";
  out << "fragment float4 dxmt9_fs(VSOut in [[stage_in]], texture2d<float> tex0 [[texture(0)]], "
         "sampler samp0 [[sampler(0)]]) {\n";
  out << "  float4 color = tex0.sample(samp0, in.uv);\n";
  if (forceOpaqueAlpha) {
    out << "  color.a = 1.0;\n";
  }
  out << "  return color;\n";
  out << "}\n";
  out << "// variant " << variantHash << "\n";
  return out.str();
}

std::string makeStretchFragmentSource(u64 variantHash, std::array<std::uint8_t, 4> swizzle) {
  auto laneExpr = [](std::uint8_t code) noexcept -> const char* {
    switch (code) {
      case 0u:
        return "0.0f";
      case 1u:
        return "1.0f";
      case 2u:
        return "color.r";
      case 3u:
        return "color.g";
      case 4u:
        return "color.b";
      case 5u:
        return "color.a";
      default:
        return "0.0f";
    }
  };
  std::ostringstream out;
  out << "#include <metal_stdlib>\nusing namespace metal;\n";
  out << "struct VSOut { float4 position [[position, invariant]]; float2 uv; };\n";
  out << "fragment float4 dxmt9_fs(VSOut in [[stage_in]], texture2d<float> tex0 [[texture(0)]], "
         "sampler samp0 [[sampler(0)]]) {\n";
  out << "  float4 color = tex0.sample(samp0, in.uv);\n";
  out << "  return float4(" << laneExpr(swizzle[0]) << ", " << laneExpr(swizzle[1]) << ", "
      << laneExpr(swizzle[2]) << ", " << laneExpr(swizzle[3]) << ");\n";
  out << "}\n";
  out << "// variant " << variantHash << "\n";
  return out.str();
}

std::string makeYuvStretchFragmentSource(u64 variantHash, core::Format yuvFormat, bool linear) {
  std::ostringstream out;
  out << "#include <metal_stdlib>\nusing namespace metal;\n";
  out << "struct VSOut { float4 position [[position, invariant]]; float2 uv; };\n";
  out << "static inline float4 dxmt9_bt601_limited(float rawY, float rawU, float rawV) {\n";
  out << "  float y = 1.16438356f * (rawY - (16.0f / 255.0f));\n";
  out << "  float cb = rawU - (128.0f / 255.0f);\n";
  out << "  float cr = rawV - (128.0f / 255.0f);\n";
  out << "  float r = saturate(y + 1.59602678f * cr);\n";
  out << "  float g = saturate(y - 0.39176229f * cb - 0.81296765f * cr);\n";
  out << "  float b = saturate(y + 2.01723214f * cb);\n";
  out << "  return float4(r, g, b, 1.0f);\n";
  out << "}\n";
  if (yuvFormat == core::Format::YV12) {
    out << "fragment float4 dxmt9_fs(VSOut in [[stage_in]],\n";
    out << "                         texture2d<float> tex0 [[texture(0)]],\n";
    out << "                         texture2d<float> tex1 [[texture(1)]],\n";
    out << "                         texture2d<float> tex2 [[texture(2)]],\n";
    out << "                         sampler samp0 [[sampler(0)]]) {\n";
    out << "  float rawY = tex0.sample(samp0, in.uv).r;\n";
    out << "  float rawV = tex1.sample(samp0, in.uv).r;\n";
    out << "  float rawU = tex2.sample(samp0, in.uv).r;\n";
    out << "  return dxmt9_bt601_limited(rawY, rawU, rawV);\n";
    out << "}\n";
  } else if (yuvFormat == core::Format::NV12) {
    out << "fragment float4 dxmt9_fs(VSOut in [[stage_in]],\n";
    out << "                         texture2d<float> tex0 [[texture(0)]],\n";
    out << "                         texture2d<float> tex1 [[texture(1)]],\n";
    out << "                         sampler samp0 [[sampler(0)]]) {\n";
    out << "  float rawY = tex0.sample(samp0, in.uv).r;\n";
    out << "  float2 uv = tex1.sample(samp0, in.uv).rg;\n";
    out << "  return dxmt9_bt601_limited(rawY, uv.x, uv.y);\n";
    out << "}\n";
  } else {
    const bool isYuy2 = (yuvFormat == core::Format::YUY2);
    if (linear) {
      out << "static inline float dxmt9_read_packed_luma(texture2d<float> tex0, uint x, uint y) "
             "{\n";
      out << "  float4 p = tex0.read(uint2(x >> 1u, y));\n";
      out << (isYuy2 ? "  return ((x & 1u) == 0u) ? p.r : p.b;\n"
                     : "  return ((x & 1u) == 0u) ? p.g : p.a;\n");
      out << "}\n";
    }
    out << "fragment float4 dxmt9_fs(VSOut in [[stage_in]],\n";
    out << "                         texture2d<float> tex0 [[texture(0)]],\n";
    out << "                         sampler samp0 [[sampler(0)]]) {\n";
    out << "  uint packedW = max(1u, tex0.get_width());\n";
    out << "  uint fullW = packedW * 2u;\n";
    out << "  uint h = max(1u, tex0.get_height());\n";
    out << "  float2 uv = saturate(in.uv);\n";
    out << "  float4 chroma = tex0.sample(samp0, uv);\n";
    if (isYuy2) {
      out << "  float rawU = chroma.g;\n";
      out << "  float rawV = chroma.a;\n";
    } else {
      out << "  float rawU = chroma.r;\n";
      out << "  float rawV = chroma.b;\n";
    }
    if (linear) {
      out << "  float fx = clamp(uv.x * float(fullW) - 0.5f, 0.0f, float(fullW - 1u));\n";
      out << "  float fy = clamp(uv.y * float(h) - 0.5f, 0.0f, float(h - 1u));\n";
      out << "  uint x0 = uint(floor(fx)); uint x1 = min(x0 + 1u, fullW - 1u);\n";
      out << "  uint y0 = uint(floor(fy)); uint y1 = min(y0 + 1u, h - 1u);\n";
      out << "  float tx = fx - float(x0); float ty = fy - float(y0);\n";
      out << "  float l0 = mix(dxmt9_read_packed_luma(tex0, x0, y0), "
             "dxmt9_read_packed_luma(tex0, x1, y0), tx);\n";
      out << "  float l1 = mix(dxmt9_read_packed_luma(tex0, x0, y1), "
             "dxmt9_read_packed_luma(tex0, x1, y1), tx);\n";
      out << "  float rawY = mix(l0, l1, ty);\n";
    } else {
      out << "  uint x = min(uint(uv.x * float(fullW)), fullW - 1u);\n";
      out << "  uint y = min(uint(uv.y * float(h)), h - 1u);\n";
      out << "  float4 p = tex0.read(uint2(x >> 1u, y));\n";
      out << (isYuy2 ? "  float rawY = ((x & 1u) == 0u) ? p.r : p.b;\n"
                     : "  float rawY = ((x & 1u) == 0u) ? p.g : p.a;\n");
    }
    out << "  return dxmt9_bt601_limited(rawY, rawU, rawV);\n";
    out << "}\n";
  }
  out << "// variant " << variantHash << "\n";
  return out.str();
}

std::string makeGammaApplyFragmentSource(u64 variantHash, bool forceOpaqueAlpha) {
  // The GammaUniforms layout mirrors core::GammaRamp / D3DGAMMARAMP byte-
  // for-byte (3 * 256 * u16, total 1.5 KB). setFragmentBytes copies the
  // POD straight from SwapDesc::gammaRamp — no MTLBuffer needed. The 8-bit
  // quantize is intentional: D3D9 gamma ramps are documented as a 256-entry
  // LUT indexed by the source channel scaled to 0..255, so a deeper sample
  // doesn't gain precision (the upper 8 bits already pick the entry).
  std::ostringstream out;
  out << "#include <metal_stdlib>\nusing namespace metal;\n";
  out << "struct VSOut { float4 position [[position, invariant]]; float2 uv; };\n";
  out << "struct GammaUniforms {\n";
  out << "  ushort red[" << core::kMaxGammaRampEntries << "];\n";
  out << "  ushort green[" << core::kMaxGammaRampEntries << "];\n";
  out << "  ushort blue[" << core::kMaxGammaRampEntries << "];\n";
  out << "};\n";
  out << "fragment float4 dxmt9_fs(VSOut in [[stage_in]],\n";
  out << "                          texture2d<float> tex0 [[texture(0)]],\n";
  out << "                          sampler samp0 [[sampler(0)]],\n";
  out << "                          constant GammaUniforms& ramp [[buffer(0)]]) {\n";
  out << "  float4 color = tex0.sample(samp0, in.uv);\n";
  out << "  uint ri = uint(saturate(color.r) * 255.0 + 0.5);\n";
  out << "  uint gi = uint(saturate(color.g) * 255.0 + 0.5);\n";
  out << "  uint bi = uint(saturate(color.b) * 255.0 + 0.5);\n";
  out << "  float4 mapped;\n";
  out << "  mapped.r = float(ramp.red[ri])   * (1.0 / 65535.0);\n";
  out << "  mapped.g = float(ramp.green[gi]) * (1.0 / 65535.0);\n";
  out << "  mapped.b = float(ramp.blue[bi])  * (1.0 / 65535.0);\n";
  if (forceOpaqueAlpha) {
    out << "  mapped.a = 1.0;\n";
  } else {
    out << "  mapped.a = color.a;\n";
  }
  out << "  return mapped;\n";
  out << "}\n";
  out << "// variant " << variantHash << "\n";
  return out.str();
}

std::string makeHdrPresentFragmentSource(u64 variantHash, bool forceOpaqueAlpha, bool sourceIsFloat,
                                         bool applyGamma) {
  std::ostringstream out;
  out << "#include <metal_stdlib>\nusing namespace metal;\n";
  out << "struct VSOut { float4 position [[position, invariant]]; float2 uv; };\n";
  out << "struct HdrPresentUniforms { float paperWhiteScale; float pad0; float pad1; float pad2; "
         "};\n";
  if (applyGamma) {
    out << "struct GammaUniforms { ushort red[256]; ushort green[256]; ushort blue[256]; };\n";
  }
  out << "static inline float dxmt9_srgb_to_linear(float c) {\n";
  out << "  c = max(0.0f, c);\n";
  out << "  return (c <= 0.04045f) ? (c * (1.0f / 12.92f)) "
         ": pow((c + 0.055f) * (1.0f / 1.055f), 2.4f);\n";
  out << "}\n";
  out << "fragment float4 dxmt9_fs(VSOut in [[stage_in]],\n";
  out << "                         texture2d<float> tex0 [[texture(0)]],\n";
  out << "                         sampler samp0 [[sampler(0)]],\n";
  out << "                         constant HdrPresentUniforms& hdr [[buffer(0)]]";
  if (applyGamma) {
    out << ",\n                         constant GammaUniforms& ramp [[buffer(1)]]";
  }
  out << ") {\n";
  out << "  float4 color = tex0.sample(samp0, in.uv);\n";
  if (applyGamma) {
    out << "  uint ir = uint(clamp(color.r * 255.0f + 0.5f, 0.0f, 255.0f));\n";
    out << "  uint ig = uint(clamp(color.g * 255.0f + 0.5f, 0.0f, 255.0f));\n";
    out << "  uint ib = uint(clamp(color.b * 255.0f + 0.5f, 0.0f, 255.0f));\n";
    out << "  color.r = float(ramp.red[ir]) * (1.0f / 65535.0f);\n";
    out << "  color.g = float(ramp.green[ig]) * (1.0f / 65535.0f);\n";
    out << "  color.b = float(ramp.blue[ib]) * (1.0f / 65535.0f);\n";
  }
  if (sourceIsFloat) {
    out << "  float3 rgb = float3(isfinite(color.r) ? max(0.0f, color.r) : 0.0f,\n";
    out << "                      isfinite(color.g) ? max(0.0f, color.g) : 0.0f,\n";
    out << "                      isfinite(color.b) ? max(0.0f, color.b) : 0.0f);\n";
    out << "  color.rgb = rgb * max(0.1f, hdr.paperWhiteScale);\n";
  } else {
    out << "  float scale = max(0.1f, hdr.paperWhiteScale);\n";
    out << "  color.r = dxmt9_srgb_to_linear(color.r) * scale;\n";
    out << "  color.g = dxmt9_srgb_to_linear(color.g) * scale;\n";
    out << "  color.b = dxmt9_srgb_to_linear(color.b) * scale;\n";
  }
  if (forceOpaqueAlpha) {
    out << "  color.a = 1.0f;\n";
  }
  out << "  return color;\n";
  out << "}\n";
  out << "// variant " << variantHash << "\n";
  return out.str();
}

// Library / Archive constructors moved to dxmt9_shader_archive.mm so
// dxmt9_shader_sources.cpp stays pure C++.

std::string makeShaderPrelude(const ShaderPreludeOptions& options) {
  using namespace dxmt9::core;
  std::ostringstream out;
  out << "#include <metal_stdlib>\nusing namespace metal;\n";
  // Per-category uniform structs. Layouts are routed by stage and update
  // cadence: see specs/backend/draw-uniforms.
  out << "struct VsConsts {\n";
  out << "  float4 vsFloatConst[" << kMaxVertexConstants << "];\n";
  out << "  int4 vsIntConst[" << kMaxIntegerConstants << "];\n";
  out << "  uint vsBoolConst[" << kMaxBoolConstants << "];\n";
  out << "};\n";
  out << "struct PsConsts {\n";
  out << "  float4 psFloatConst[" << kMaxPixelConstants << "];\n";
  out << "  int4 psIntConst[" << kMaxIntegerConstants << "];\n";
  out << "  uint psBoolConst[" << kMaxBoolConstants << "];\n";
  out << "};\n";
  out << "struct FfpVsConsts {\n";
  out << "  float4 ffpWorldViewProj[4];\n";
  out << "  float4 ffpWorldView[4];\n";
  out << "  float4 ffpNormalMatrix[4];\n";
  out << "  float4 materialEmissive;\n";
  out << "  float4 materialAmbient;\n";
  out << "  float4 materialDiffuse;\n";
  out << "  float4 materialSpecular;\n";
  out << "  float4 globalAmbient;\n";
  out << "  float4 materialPower;\n";
  out << "  float4 lightDiffuse[" << kMaxLights << "];\n";
  out << "  float4 lightSpecular[" << kMaxLights << "];\n";
  out << "  float4 lightAmbient[" << kMaxLights << "];\n";
  out << "  float4 lightDirection[" << kMaxLights << "];\n";
  // Point/Spot: xyz=position, w=range. Spot: lightDirection holds the
  // spot-cone axis (D3D9 reuses the directional `Direction` field).
  out << "  float4 lightPosition[" << kMaxLights << "];\n";
  // Point/Spot atten poly + spot falloff exponent: x=A0, y=A1, z=A2,
  // w=falloff.
  out << "  float4 lightAttenuation[" << kMaxLights << "];\n";
  // Spot only: x=cos(theta/2), y=cos(phi/2), zw=reserved.
  out << "  float4 lightSpotCone[" << kMaxLights << "];\n";
  out << "  float4 ffpBlendWorldViewProj[4][4];\n";
  out << "  float4 ffpBlendWorldView[4][4];\n";
  out << "  float4 ffpBlendNormalMatrix[4][4];\n";
  out << "  float4 ffpTextureTransforms[" << kMaxTextureStages << "][4];\n";
  out << "  float4 clipPlanes[" << kMaxClipPlanes << "];\n";
  out << "  float2 halfPixelFixup;\n";
  out << "  float2 viewportOrigin;\n";
  out << "  float2 viewportSize;\n";
  out << "  float fogStart;\n";
  out << "  float fogEnd;\n";
  out << "  float fogDensity;\n";
  out << "  uint fogMode;\n";
  out << "  uint rangeFog;\n";
  out << "  uint clipPlaneMask;\n";
  out << "  float pointSize;\n";
  out << "  float pointSizeMin;\n";
  out << "  float pointSizeMax;\n";
  out << "  float pointScaleA;\n";
  out << "  float pointScaleB;\n";
  out << "  float pointScaleC;\n";
  out << "  float tweenFactor;\n";
  out << "  float _pad1;\n";
  out << "};\n";
  out << "struct ProgVsFixupConsts {\n";
  out << "  float4 clipPlanes[" << kMaxClipPlanes << "];\n";
  out << "  float2 halfPixelFixup;\n";
  out << "  uint clipPlaneMask;\n";
  out << "  float pointSize;\n";
  out << "  float pointSizeMin;\n";
  out << "  float pointSizeMax;\n";
  out << "  float _pad0;\n";
  out << "  float _pad1;\n";
  out << "};\n";
  out << "struct FfpPsConsts {\n";
  out << "  float4 textureFactor;\n";
  out << "  float4 stageConstants[" << kMaxTextureStages << "];\n";
  out << "  float alphaRef;\n";
  out << "  float fogStart;\n";
  out << "  float fogEnd;\n";
  out << "  float fogDensity;\n";
  out << "  uint alphaTestEnable;\n";
  out << "  uint alphaTestFunc;\n";
  out << "  uint fogMode;\n";
  out << "  uint fogSource;\n";
  out << "  float4 bumpEnvMat[" << kMaxTextureStages << "];\n";
  out << "  float2 bumpEnvLum[" << kMaxTextureStages << "];\n";
  out << "  float4 fogColor;\n";
  out << "};\n";
  out << "inline float dxmt9_compute_fog_factor(uint fogMode, float fogDepth,\n";
  out << "                                      float fogStart, float fogEnd,\n";
  out << "                                      float fogDensity) {\n";
  out << "  float fog = 1.0f;\n";
  out << "  if (fogMode == 1u) {\n";
  out << "    fog = saturate(exp(-fogDensity * fogDepth));\n";
  out << "  } else if (fogMode == 2u) {\n";
  out << "    float d = fogDensity * fogDepth;\n";
  out << "    fog = saturate(exp(-(d * d)));\n";
  out << "  } else if (fogMode == 3u) {\n";
  out << "    float span = fogEnd - fogStart;\n";
  out << "    fog = fabs(span) < 1.0e-6f ? (fogDepth < fogEnd ? 1.0f : 0.0f)\n";
  out << "                               : saturate((fogEnd - fogDepth) / span);\n";
  out << "  }\n";
  out << "  return fog;\n";
  out << "}\n";
  out << "inline float4 dxmt9_apply_fog(float4 color, constant FfpPsConsts& ffpPs,\n";
  out << "                              float fogDepth, float vertexFog) {\n";
  out << "  float fog = ffpPs.fogSource == 1u ? saturate(vertexFog) :\n";
  out << "      dxmt9_compute_fog_factor(ffpPs.fogMode, fogDepth,\n";
  out << "                               ffpPs.fogStart, ffpPs.fogEnd,\n";
  out << "                               ffpPs.fogDensity);\n";
  out << "  return float4(mix(ffpPs.fogColor.rgb, color.rgb, fog), color.a);\n";
  out << "}\n";
  out << "struct DrawVolatile {\n";
  out << "  int vertexBaseIndex;\n";
  out << "  uint vertexStreamOffset;\n";
  out << "  uint vertexStreamStride;\n";
  out << "  uint vsBoolMask;\n";
  out << "  uint streamInstanceDivisors[16];\n";
  out << "};\n";
  // H228 — per-draw fragment alpha-test immediate (host struct
  // dxmt9::state::FsVolatile, setFragmentBytes at fragment buffer 5). The
  // alpha-test tail is a single shader variant reading this at runtime;
  // alphaTest is 0 for off, else the D3DCMPFUNC (1..8).
  out << "struct FsVolatile {\n";
  out << "  uint alphaTest;\n";
  out << "  float alphaRef;\n";
  out << "  uint sampleMask;\n";
  out << "  uint psBoolMask;\n";
  out << "};\n";
  out << "struct VSOut {\n";
  out << "  float4 position [[position, invariant]];\n";
  if (vsoutEmitColor(options.vsOutLayout)) {
    out << "  float4 color" << colorInterpolationAttribute(options.flatColor, options.centroidColor)
        << ";\n";
  }
  if (vsoutEmitSecondaryColor(options.vsOutLayout)) {
    out << "  float4 secondaryColor"
        << colorInterpolationAttribute(options.flatSecondaryColor, options.centroidSecondaryColor)
        << ";\n";
  }
  for (size_t i = 0; i < kMaxVsOutTexcoords; ++i) {
    if (!vsoutEmitTexcoord(options.vsOutLayout, i)) {
      continue;
    }
    const bool centroid = (options.centroidTexcoordMask & (1u << i)) != 0u;
    const std::uint8_t w = vsoutTexcoordWidth(options.vsOutLayout, i);
    out << "  " << vsoutTexcoordMslType(w) << " texcoord" << i << centroidAttribute(centroid)
        << ";\n";
  }
  for (size_t i = 0; i < options.vsOutLayout.extraVaryingCount && i < kMaxVsOutExtraVaryings; ++i) {
    const bool centroid = (options.centroidExtraVaryingMask & (1u << i)) != 0u;
    out << "  float4 extraVarying" << i << centroidAttribute(centroid) << ";\n";
  }
  if (vsoutEmitFogFactor(options.vsOutLayout)) {
    out << "  float fogFactor" << centroidAttribute(options.centroidFogFactor) << ";\n";
  }
  if (vsoutEmitPointSize(options.vsOutLayout)) {
    out << "  float pointSize [[point_size]];\n";
  }
  if (options.withClipDistances) {
    // D3D9 supports up to 6 clip planes via D3DRS_CLIPPLANEENABLE.
    // Single active plane uses scalar `clipDistance0 [[clip_distance]]`;
    // multiple active planes use `float clipDistance [[clip_distance]] [6]`
    // on VSOut only (Metal rejects `float[6]` inside fragment `[[stage_in]]`,
    // so fragment shaders never set `withClipDistances`).
    if (options.withClipDistanceArray) {
      out << "  float clipDistance [[clip_distance]] [6];\n";
    } else {
      out << "  float clipDistance0 [[clip_distance]];\n";
    }
  }
  out << "};\n";
  out << "inline float4 dxmt9_project_coord(float4 coord) {\n";
  out << "  const float invW = 1.0f / coord.w;\n";
  out << "  return float4(coord.xyz * invW, 1.0f);\n";
  out << "}\n";
  out << "inline ushort dxmt9_load_u16_le(const device uchar* base, uint offset) {\n";
  out << "  return ushort(base[offset]) | (ushort(base[offset + 1u]) << 8u);\n";
  out << "}\n";
  out << "inline uint dxmt9_load_u32_le(const device uchar* base, uint offset) {\n";
  out << "  return uint(base[offset]) | (uint(base[offset + 1u]) << 8u) |\n";
  out << "         (uint(base[offset + 2u]) << 16u) | (uint(base[offset + 3u]) << 24u);\n";
  out << "}\n";
  out << "inline float dxmt9_load_f32(const device uchar* base, uint offset) {\n";
  out << "  return as_type<float>(dxmt9_load_u32_le(base, offset));\n";
  out << "}\n";
  out << "inline float2 dxmt9_load_f32x2(const device uchar* base, uint offset) {\n";
  out << "  return float2(dxmt9_load_f32(base, offset), dxmt9_load_f32(base, offset + 4u));\n";
  out << "}\n";
  out << "inline float4 dxmt9_load_f32x4(const device uchar* base, uint offset) {\n";
  out << "  return float4(dxmt9_load_f32(base, offset), dxmt9_load_f32(base, offset + 4u),\n";
  out << "                dxmt9_load_f32(base, offset + 8u), dxmt9_load_f32(base, offset + "
         "12u));\n";
  out << "}\n";
  out << "inline float3 dxmt9_load_f32x3(const device uchar* base, uint offset) {\n";
  out << "  return float3(dxmt9_load_f32(base, offset), dxmt9_load_f32(base, offset + 4u),\n";
  out << "                dxmt9_load_f32(base, offset + 8u));\n";
  out << "}\n";
  out << "inline float4 dxmt9_load_d3dcolor(const device uchar* base, uint offset) {\n";
  out << "  return float4(float(base[offset + 2u]), float(base[offset + 1u]),\n";
  out << "                float(base[offset + 0u]), float(base[offset + 3u])) / 255.0f;\n";
  out << "}\n";
  out << "inline float2 dxmt9_load_i16x2(const device uchar* base, uint offset) {\n";
  out << "  return float2(float(short(dxmt9_load_u16_le(base, offset))),\n";
  out << "                float(short(dxmt9_load_u16_le(base, offset + 2u))));\n";
  out << "}\n";
  out << "inline float4 dxmt9_load_i16x4(const device uchar* base, uint offset) {\n";
  out << "  return float4(float(short(dxmt9_load_u16_le(base, offset))),\n";
  out << "                float(short(dxmt9_load_u16_le(base, offset + 2u))),\n";
  out << "                float(short(dxmt9_load_u16_le(base, offset + 4u))),\n";
  out << "                float(short(dxmt9_load_u16_le(base, offset + 6u))));\n";
  out << "}\n";
  out << "inline float2 dxmt9_load_i16x2_snorm(const device uchar* base, uint offset) {\n";
  out << "  return clamp(dxmt9_load_i16x2(base, offset) / 32767.0f, float2(-1.0f), "
         "float2(1.0f));\n";
  out << "}\n";
  out << "inline float4 dxmt9_load_i16x4_snorm(const device uchar* base, uint offset) {\n";
  out << "  return clamp(dxmt9_load_i16x4(base, offset) / 32767.0f, float4(-1.0f), "
         "float4(1.0f));\n";
  out << "}\n";
  out << "inline float2 dxmt9_load_u16x2_unorm(const device uchar* base, uint offset) {\n";
  out << "  return float2(float(dxmt9_load_u16_le(base, offset)),\n";
  out << "                float(dxmt9_load_u16_le(base, offset + 2u))) / 65535.0f;\n";
  out << "}\n";
  out << "inline float4 dxmt9_load_u16x4_unorm(const device uchar* base, uint offset) {\n";
  out << "  return float4(float(dxmt9_load_u16_le(base, offset)),\n";
  out << "                float(dxmt9_load_u16_le(base, offset + 2u)),\n";
  out << "                float(dxmt9_load_u16_le(base, offset + 4u)),\n";
  out << "                float(dxmt9_load_u16_le(base, offset + 6u))) / 65535.0f;\n";
  out << "}\n";
  out << "inline float4 dxmt9_load_u8x4(const device uchar* base, uint offset) {\n";
  out << "  return float4(float(base[offset + 0u]), float(base[offset + 1u]),\n";
  out << "                float(base[offset + 2u]), float(base[offset + 3u]));\n";
  out << "}\n";
  out << "inline float4 dxmt9_load_u8x4_unorm(const device uchar* base, uint offset) {\n";
  out << "  return dxmt9_load_u8x4(base, offset) / 255.0f;\n";
  out << "}\n";
  out << "inline float dxmt9_load_f16(const device uchar* base, uint offset) {\n";
  out << "  return float(as_type<half>(dxmt9_load_u16_le(base, offset)));\n";
  out << "}\n";
  out << "inline float2 dxmt9_load_f16x2(const device uchar* base, uint offset) {\n";
  out << "  return float2(dxmt9_load_f16(base, offset), dxmt9_load_f16(base, offset + 2u));\n";
  out << "}\n";
  out << "inline float4 dxmt9_load_f16x4(const device uchar* base, uint offset) {\n";
  out << "  return float4(dxmt9_load_f16(base, offset), dxmt9_load_f16(base, offset + 2u),\n";
  out << "                dxmt9_load_f16(base, offset + 4u), dxmt9_load_f16(base, offset + 6u));\n";
  out << "}\n";
  out << "inline float4 dxmt9_load_udec3(const device uchar* base, uint offset) {\n";
  out << "  const uint raw = dxmt9_load_u32_le(base, offset);\n";
  out << "  return float4(float(raw & 0x3ffu), float((raw >> 10) & 0x3ffu), float((raw >> 20) & "
         "0x3ffu), 1.0f);\n";
  out << "}\n";
  out << "inline float dxmt9_snorm10(uint raw) {\n";
  out << "  int value = int(raw & 0x3ffu);\n";
  out << "  if (value >= 512) value -= 1024;\n";
  out << "  return clamp(float(value) / 511.0f, -1.0f, 1.0f);\n";
  out << "}\n";
  out << "inline float4 dxmt9_load_dec3n(const device uchar* base, uint offset) {\n";
  out << "  const uint raw = dxmt9_load_u32_le(base, offset);\n";
  out << "  return float4(dxmt9_snorm10(raw), dxmt9_snorm10(raw >> 10), dxmt9_snorm10(raw >> 20), "
         "1.0f);\n";
  out << "}\n";
  out << "inline float4 dxmt9_apply_texture_arg_flags(float4 value, uint arg) {\n";
  out << "  if ((arg & 0x20u) != 0u) value = value.aaaa;\n";
  out << "  if ((arg & 0x10u) != 0u) value = float4(1.0f) - value;\n";
  out << "  return value;\n";
  out << "}\n";
  out << "inline float4 dxmt9_select_texture_arg(uint arg, float4 current, float4 diffuse,\n";
  out << "                                       float4 specular, float4 texture, float4 "
         "tfactor,\n";
  out << "                                       float4 temp, float4 stageConstant) {\n";
  out << "  float4 value = current;\n";
  out << "  switch (arg & 0x0fu) {\n";
  out << "    case 0u: value = diffuse; break;\n";
  out << "    case 1u: value = current; break;\n";
  out << "    case 2u: value = texture; break;\n";
  out << "    case 3u: value = tfactor; break;\n";
  out << "    case 4u: value = specular; break;\n";
  out << "    case 5u: value = temp; break;\n";
  out << "    case 6u: value = stageConstant; break;\n";
  out << "    default: value = current; break;\n";
  out << "  }\n";
  out << "  return dxmt9_apply_texture_arg_flags(value, arg);\n";
  out << "}\n";
  out << "inline float4 dxmt9_select_texcoord(VSOut in, uint index) {\n";
  out << "  switch (index) {\n";
  bool hasTexcoord0 = false;
  for (size_t i = 0; i < kMaxVsOutTexcoords; ++i) {
    if (!vsoutEmitTexcoord(options.vsOutLayout, i)) {
      continue;
    }
    hasTexcoord0 = hasTexcoord0 || i == 0u;
    const std::uint8_t w = vsoutTexcoordWidth(options.vsOutLayout, i);
    out << "    case " << i << "u: return "
        << vsoutWidenTexcoordExpr("in.texcoord" + std::to_string(i), w) << ";\n";
  }
  if (hasTexcoord0) {
    const std::uint8_t w0 = vsoutTexcoordWidth(options.vsOutLayout, 0u);
    out << "    default: return " << vsoutWidenTexcoordExpr("in.texcoord0", w0) << ";\n";
  } else {
    out << "    default: return float4(0.0f, 0.0f, 0.0f, 1.0f);\n";
  }
  out << "  }\n";
  out << "}\n";
  out << "inline float4 dxmt9_apply_texture_op(uint op, float4 arg1, float4 arg2, float4 current) "
         "{\n";
  out << "  switch (op) {\n";
  out << "    case 1u: return current;\n";
  out << "    case 2u: return arg1;\n";
  out << "    case 3u: return arg2;\n";
  out << "    case 4u: return arg1 * arg2;\n";
  out << "    case 5u: return saturate(arg1 * arg2 * 2.0f);\n";
  out << "    case 6u: return saturate(arg1 * arg2 * 4.0f);\n";
  out << "    case 7u: return saturate(arg1 + arg2);\n";
  out << "    case 8u: return saturate(arg1 + arg2 - float4(0.5f));\n";
  out << "    case 9u: return saturate((arg1 + arg2 - float4(0.5f)) * 2.0f);\n";
  out << "    case 10u: return saturate(arg1 - arg2);\n";
  out << "    case 11u: return saturate(arg1 + arg2 - arg1 * arg2);\n";
  out << "    case 24u: {\n";
  out << "      float value = clamp(dot(arg1.rgb * 2.0f - 1.0f, arg2.rgb * 2.0f - 1.0f), 0.0f, "
         "1.0f);\n";
  out << "      return float4(value, value, value, value);\n";
  out << "    }\n";
  out << "    case 26u: return mix(arg2, arg1, current);\n";
  out << "    default: return arg1;\n";
  out << "  }\n";
  out << "}\n";
  out << "inline float4 dxmt9_apply_texture_transform(float4 coord,\n";
  out << "                                            constant FfpVsConsts& ffpVs,\n";
  out << "                                            uint stage,\n";
  out << "                                            uint flags) {\n";
  out << "  const uint count = flags & 0xffu;\n";
  out << "  if (count < 2u || count > 4u) {\n";
  out << "    return coord;\n";
  out << "  }\n";
  out << "  // D3D9 row-vector multiply: coord * M (FfpSemantics.lean, R-VERIF-27.4).\n";
  out << "  // Projection (D3DTTFF_PROJECTED = 0x100) runs per-pixel in the FS.\n";
  out << "  float4 transformed = coord.x * ffpVs.ffpTextureTransforms[stage][0]\n";
  out << "                     + coord.y * ffpVs.ffpTextureTransforms[stage][1]\n";
  out << "                     + coord.z * ffpVs.ffpTextureTransforms[stage][2]\n";
  out << "                     + coord.w * ffpVs.ffpTextureTransforms[stage][3];\n";
  out << "  if (count == 1u) {\n";
  out << "    return float4(transformed.x, 0.0f, 0.0f, 1.0f);\n";
  out << "  }\n";
  out << "  if (count == 2u) {\n";
  out << "    return float4(transformed.xy, 0.0f, 1.0f);\n";
  out << "  }\n";
  out << "  if (count == 3u) {\n";
  out << "    return float4(transformed.xyz, 1.0f);\n";
  out << "  }\n";
  out << "  return transformed;\n";
  out << "}\n";
  return out.str();
}

std::string makeShaderPrelude(bool withClipDistances) {
  ShaderPreludeOptions options;
  options.withClipDistances = withClipDistances;
  return makeShaderPrelude(options);
}

}  // namespace dxmt9::shaders
