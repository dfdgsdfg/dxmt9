#include "dxmt9_draw_shader.hpp"

#include "dxmt9_draw_state.hpp"
#include "dxmt9_ffp_shaders.hpp"
#include "dxmt9_shader_sources.hpp"
#include "dxmt9_shader_translator.hpp"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <span>
#include <system_error>

namespace dxmt9::drawshader {

using namespace ::dxmt9::core;

namespace {

const char* shaderDumpDir() {
  static const char* dir = std::getenv("DXMT_DUMP_SHADER_DIR");
  return dir;
}

void maybeDumpShaderSource(const char* label, u64 shaderHash, const std::string& source) {
  const char* dir = shaderDumpDir();
  if (!dir || !label) {
    return;
  }
  std::error_code ec;
  std::filesystem::create_directories(dir, ec);
  const u64 sourceHash = hashBytes(std::as_bytes(std::span(source)));
  const auto path = std::filesystem::path(dir) /
                    (std::string(label) + "-shader-" + std::to_string(shaderHash) +
                     "-source-" + std::to_string(sourceHash) + ".metal");
  if (std::filesystem::exists(path, ec)) {
    return;
  }
  std::ofstream out(path, std::ios::binary);
  if (!out) {
    return;
  }
  out.write(source.data(), static_cast<std::streamsize>(source.size()));
}

TextureType textureTypeFromStateValue(u32 value) {
  switch (value) {
    case static_cast<u32>(TextureType::Cube):
    case 5u:  // D3DRTYPE_CUBETEXTURE
      return TextureType::Cube;
    case static_cast<u32>(TextureType::Volume):
    case 4u:  // D3DRTYPE_VOLUMETEXTURE
      return TextureType::Volume;
    case static_cast<u32>(TextureType::TwoD):
    case 3u:  // D3DRTYPE_TEXTURE
    default:
      return TextureType::TwoD;
  }
}

}  // namespace

std::uint32_t activeFragmentTextureMaskForShader(
    const ShaderRef& pixelShader,
    std::uint32_t textureMask) {
  constexpr std::uint32_t fragmentMask =
      (1u << core::kMaxFragmentSamplers) - 1u;
  std::uint32_t activeMask = textureMask & fragmentMask;
  if (pixelShader.kind != ShaderRef::Kind::FixedFunctionPixel ||
      !pixelShader.pixelKey.has_value()) {
    return activeMask;
  }

  std::uint32_t ffpMask = 0u;
  const auto& key = *pixelShader.pixelKey;
  for (std::size_t stage = 0; stage < core::kMaxTextureStages; ++stage) {
    const bool stageEnabled =
        key.stages[stage].colorOp != static_cast<u32>(TextureOp::Disable) ||
        key.stages[stage].alphaOp != static_cast<u32>(TextureOp::Disable);
    if (stageEnabled) {
      ffpMask |= 1u << stage;
    }
  }
  return activeMask & ffpMask;
}

namespace {

bool envFlag(const char* name) {
  const char* env = std::getenv(name);
  return env && env[0] != '\0' && std::strcmp(env, "0") != 0;
}

bool hashListContains(const char* text, std::uint64_t hash) {
  if (!text || text[0] == '\0') {
    return true;
  }

  const char* cursor = text;
  while (*cursor) {
    while (*cursor == ',' || *cursor == ';' || *cursor == ':' ||
           *cursor == ' ' || *cursor == '\t' || *cursor == '\n') {
      ++cursor;
    }
    if (!*cursor) {
      break;
    }

    char* end = nullptr;
    const auto value = std::strtoull(cursor, &end, 0);
    if (end == cursor) {
      while (*cursor && *cursor != ',' && *cursor != ';' && *cursor != ':' &&
             *cursor != ' ' && *cursor != '\t' && *cursor != '\n') {
        ++cursor;
      }
      continue;
    }
    if (static_cast<std::uint64_t>(value) == hash) {
      return true;
    }
    cursor = end;
  }
  return false;
}

bool trimAllowlistMatches(std::uint64_t vsHash, std::uint64_t psHash) {
  const char* vsHashes = std::getenv("DXMT9_TRIM_UNUSED_VARYINGS_VS_HASHES");
  const char* psHashes = std::getenv("DXMT9_TRIM_UNUSED_VARYINGS_PS_HASHES");
  return hashListContains(vsHashes, vsHash) &&
         hashListContains(psHashes, psHash);
}

void keepTexcoord(shaders::VSOutLayout& layout, std::uint32_t index) {
  if (index < core::kMaxTextureStages) {
    layout.texcoordMask |= 1u << index;
  }
}

shaders::VSOutLayout ffpPixelVaryingLivenessImpl(
    const core::FfpPixelKey& key,
    std::uint32_t textureMask,
    bool fogActive,
    bool stripFogForDebug) {
  auto layout = shaders::minimalVSOutLayout();
  keepTexcoord(layout, 0u);
  // makeFfpPixelSource currently materializes these unconditionally as
  // `color`, `current`, `diffuse`, and `specular`.
  layout.color = true;
  layout.secondaryColor = true;
  if (fogActive && !stripFogForDebug && key.fogMode != FogMode::None) {
    layout.fogFactor = true;
  }

  const bool debugFfpUv = envFlag("DXMT_DEBUG_FFP_UV");
  const bool debugFfpTexture = envFlag("DXMT_DEBUG_FFP_TEXTURE");
  const bool debugFfpAlpha = envFlag("DXMT_DEBUG_FFP_ALPHA");
  if (debugFfpUv) {
    keepTexcoord(layout, 0u);
  }

  for (std::size_t stage = 0; stage < core::kMaxTextureStages; ++stage) {
    const auto& stageKey = key.stages[stage];
    const bool stageEnabled =
        stageKey.colorOp != static_cast<u32>(TextureOp::Disable) ||
        stageKey.alphaOp != static_cast<u32>(TextureOp::Disable);
    if (!stageEnabled || (textureMask & (1u << stage)) == 0u) {
      continue;
    }
    if (!key.pointSpriteEnable || debugFfpTexture || debugFfpAlpha ||
        ((stageKey.colorOp == 22u || stageKey.colorOp == 23u) && stage > 0u)) {
      keepTexcoord(layout, static_cast<std::uint32_t>(stage));
    }
  }
  return layout;
}

}  // namespace

bool vsoutTrimAllowlistMatches(std::uint64_t vsHash, std::uint64_t psHash) {
  return trimAllowlistMatches(vsHash, psHash);
}

shaders::VSOutLayout resolveFfpPixelVaryingLiveness(
    const core::FfpPixelKey& key,
    std::uint32_t textureMask,
    bool fogActive,
    bool stripFogForDebug) {
  auto layout = ffpPixelVaryingLivenessImpl(key, textureMask, fogActive, stripFogForDebug);
  layout.pointSize = true;
  return layout;
}

shaders::VSOutLayout resolveVSOutLayoutForShaderPair(const ShaderSourceContext& context) {
  if (!shaders::vsoutTrimEnabled() ||
      !trimAllowlistMatches(context.vertexShader.hash, context.pixelShader.hash)) {
    return shaders::fullVSOutLayout();
  }

  shaders::VSOutLayout layout = shaders::fullVSOutLayout();
  if (context.pixelShader.kind == ShaderRef::Kind::Bytecode) {
    layout = translator::collectTranslatedFragmentVaryingLiveness(
        context.pixelShader, context);
  } else if (context.pixelShader.kind == ShaderRef::Kind::FixedFunctionPixel &&
             context.pixelShader.pixelKey.has_value()) {
    std::uint32_t textureMask = 0u;
    for (std::size_t stage = 0; stage < core::kMaxTextureStages; ++stage) {
      if (context.textures[stage]) {
        textureMask |= 1u << stage;
      }
    }
    layout = ffpPixelVaryingLivenessImpl(
        *context.pixelShader.pixelKey,
        textureMask,
        context.fogActive && !context.stripFogAlphaTestForTileBase,
        context.stripFogForDebug);
  }
  // point_size is consumed by rasterization rather than the fragment shader.
  // It must survive fragment-input liveness trimming so a programmable VS
  // with no oPts write can still receive D3DRS_POINTSIZE.
  layout.pointSize = true;
  return layout;
}

ShaderSourceContext makeShaderSourceContext(const DrawShaderLayoutContext& layout,
                                            const FlatDrawStateRecord& hot) {
  ShaderSourceContext context{};
  context.vertexDecl = layout.vertexDecl;
  context.vertexShader = layout.vertexShader;
  context.pixelShader = layout.pixelShader;
  const std::uint32_t activeFragmentTextureMask =
      activeFragmentTextureMaskForShader(layout.pixelShader, hot.textureMask);
  for (std::size_t i = 0; i < context.textures.size(); ++i) {
    const bool fragmentSlot = i < core::kMaxFragmentSamplers;
    context.textures[i] =
        hot.textures[i] != Handle{} &&
        (!fragmentSlot || ((activeFragmentTextureMask & (1u << i)) != 0u));
    if (i < hot.textureStageStates.size()) {
      context.textureTypes[i] = textureTypeFromStateValue(
          flatStateOr(hot.textureStageStates[i], TSS_TEXTURE_TYPE, static_cast<u32>(TextureType::TwoD)));
    }
  }
  context.sampleCount = std::max(1u, hot.colorAttachments[0].sampleCount);
  context.clipPlaneMask = layout.clipPlaneMask;
  context.unboundTextureFallback = true;
  context.enableHalfVSOut = shaders::vsoutProbeHalfEnabled();
  // H224 + Early-Z gating — resolve the compile-time fog and alpha-test tail
  // gates from the same flat render state that feeds FfpPsConsts / FsVolatile
  // uploads (single-source predicates in dxmt9_draw_state), keeping emitted MSL,
  // PSO key bits, and uploaded constants in lockstep. Alpha-test compare func
  // stays runtime-evaluated via FsVolatile so func changes share one PSO.
  context.fogActive = state::fragmentFogCouldApply(hot.renderStates);
  context.alphaTestActive = state::fragmentAlphaTestEnabled(hot.renderStates);
  {
    const u32 sampleMask = flatStateOr(hot.renderStates, RS_MULTISAMPLE_MASK, 0xffffffffu);
    const u32 allSampleBits =
        context.sampleCount >= 32u ? 0xffffffffu : ((1u << context.sampleCount) - 1u);
    context.multisampleMaskActive =
        context.sampleCount > 1u && ((sampleMask & allSampleBits) != allSampleBits);
  }
  return context;
}

ShaderSourceContext makeShaderSourceContext(const fixture::DrawDesc& desc) {
  const auto layout = fixture::makeDrawShaderLayoutContext(desc);
  ShaderSourceContext context{};
  context.vertexDecl = layout.vertexDecl;
  context.vertexShader = layout.vertexShader;
  context.pixelShader = layout.pixelShader;
  for (std::size_t i = 0; i < context.textures.size(); ++i) {
    context.textures[i] = desc.textures[i].handle != Handle{};
    context.textureTypes[i] = textureTypeFromStateValue(
        desc.textures[i].stageStates.valueOr(TSS_TEXTURE_TYPE, static_cast<u32>(TextureType::TwoD)));
  }
  context.sampleCount = std::max(1u, desc.rts.color[0].sampleCount);
  context.clipPlaneMask = layout.clipPlaneMask;
  context.enableHalfVSOut = shaders::vsoutProbeHalfEnabled();
  // Mirror the production flat-state overload so fixture-generated sources
  // carry the same compile-time fog and alpha-test tail gates for the same
  // logical draw state.
  context.fogActive = state::fragmentFogCouldApply(desc.rs);
  context.alphaTestActive = state::fragmentAlphaTestEnabled(desc.rs);
  {
    const auto it = desc.rs.values.find(RS_MULTISAMPLE_MASK);
    const u32 sampleMask = it != desc.rs.values.end() ? it->second : 0xffffffffu;
    const u32 allSampleBits =
        context.sampleCount >= 32u ? 0xffffffffu : ((1u << context.sampleCount) - 1u);
    context.multisampleMaskActive =
        context.sampleCount > 1u && ((sampleMask & allSampleBits) != allSampleBits);
  }
  return context;
}

std::string makeDrawShaderSource(const ShaderSourceContext& context, bool vertex) {
  if (vertex) {
    if (context.vertexShader.kind == ShaderRef::Kind::Bytecode) {
      auto source = translator::makeTranslatedVertexSource(context.vertexShader, context);
      maybeDumpShaderSource("translated-vs", context.vertexShader.hash, source);
      return source;
    }
    if (context.vertexShader.kind == ShaderRef::Kind::FixedFunctionVertex && context.vertexShader.vertexKey) {
      auto source = ffp::makeFfpVertexSource(*context.vertexShader.vertexKey, context);
      maybeDumpShaderSource("ffp-vs", context.vertexShader.hash, source);
      return source;
    }
    const u64 variantHash = context.vertexShader.hash ^ context.clipPlaneMask ^ context.sampleCount;
    auto source = context.textures[0] ? shaders::makeTexturedVertexSource(variantHash)
                                      : shaders::makeGenericVertexSource(variantHash);
    maybeDumpShaderSource("builtin-vs", variantHash, source);
    return source;
  }

  if (context.pixelShader.kind == ShaderRef::Kind::Bytecode) {
    auto source = translator::makeTranslatedFragmentSource(context.pixelShader, context);
    maybeDumpShaderSource("translated-fs", context.pixelShader.hash, source);
    return source;
  }
  if (context.pixelShader.kind == ShaderRef::Kind::FixedFunctionPixel && context.pixelShader.pixelKey) {
    auto source = ffp::makeFfpPixelSource(*context.pixelShader.pixelKey, context);
    maybeDumpShaderSource("ffp-fs", context.pixelShader.hash, source);
    return source;
  }
  const u64 variantHash = context.pixelShader.hash ^ context.clipPlaneMask ^ context.sampleCount;
  auto source = context.textures[0] ? shaders::makeTexturedFragmentSource(variantHash)
                                    : shaders::makeGenericFragmentSource(ColorRGBA{1.0f, 1.0f, 1.0f, 1.0f},
                                                                          variantHash);
  maybeDumpShaderSource("builtin-fs", variantHash, source);
  return source;
}

}  // namespace dxmt9::drawshader
