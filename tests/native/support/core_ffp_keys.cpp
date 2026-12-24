#include "core_state_fixture.hpp"
#include "util_overloaded.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <span>
#include <type_traits>

namespace dxmt9::core {

namespace {

constexpr u64 kFnvOffset = 1469598103934665603ull;
constexpr u64 kFnvPrime = 1099511628211ull;

u64 hashCombine(u64 seed, u64 value) {
  seed ^= value;
  seed *= kFnvPrime;
  return seed;
}

template <typename T>
u64 hashTrivial(const T& value) {
  static_assert(std::is_trivially_copyable_v<T>);
  const auto* bytes = reinterpret_cast<const std::byte*>(std::addressof(value));
  u64 hash = kFnvOffset;
  for (size_t i = 0; i < sizeof(T); ++i) {
    hash ^= static_cast<u64>(bytes[i]);
    hash *= kFnvPrime;
  }
  return hash;
}

u64 hashStateDigest(std::size_t count, u64 rollingHash) {
  u64 hash = hashCombine(kFnvOffset, static_cast<u64>(count));
  hash = hashCombine(hash, rollingHash);
  return hash;
}

template <std::size_t MaxEntries>
u64 hashStateMap(const StateValueTable<MaxEntries>& values) {
  return hashStateDigest(values.size(), values.rollingHash);
}

template <std::size_t MaxEntries, std::size_t SourceEntries>
FlatStateSet<MaxEntries> makeFlatStateSet(const StateValueTable<SourceEntries>& values) {
  FlatStateSet<MaxEntries> set{};
  set.hash = hashStateMap(values);
  set.overflow = values.size() > MaxEntries;
  for (const auto& entry : values) {
    if (set.count >= MaxEntries) {
      break;
    }
    set.entries[set.count++] = FlatStateEntry{.state = entry.first, .value = entry.second};
  }
  // StateValueTable iterates unique keys in ascending order; no sort is needed.
  return set;
}

constexpr auto kFlatRenderStatePreservedKeys = std::to_array<u32>({
    RS_Z_ENABLE,
    RS_FILL_MODE,
    9u,  // D3DRS_SHADEMODE.
    RS_Z_WRITE_ENABLE,
    RS_ALPHA_TEST_ENABLE,
    16u,  // D3DRS_LASTPIXEL.
    RS_SRC_BLEND,
    RS_DEST_BLEND,
    RS_CULL_MODE,
    RS_Z_FUNC,
    RS_ALPHA_REF,
    RS_ALPHA_FUNC,
    26u,  // D3DRS_DITHERENABLE.
    RS_ALPHABLEND_ENABLE,
    RS_FOG_ENABLE,
    RS_SPECULAR_ENABLE,
    RS_FOG_COLOR,
    RS_FOG_TABLE_MODE,
    RS_FOG_START,
    RS_FOG_END,
    RS_FOG_DENSITY,
    RS_RANGE_FOG,
    RS_STENCIL_ENABLE,
    RS_STENCIL_FAIL,
    RS_STENCIL_ZFAIL,
    RS_STENCIL_PASS,
    RS_STENCIL_FUNC,
    RS_STENCIL_REF,
    RS_STENCIL_MASK,
    RS_STENCIL_WRITEMASK,
    RS_TEXTURE_FACTOR,
    RS_WRAP0,
    RS_WRAP1,
    RS_WRAP2,
    RS_WRAP3,
    RS_WRAP4,
    RS_WRAP5,
    RS_WRAP6,
    RS_WRAP7,
    RS_CLIPPING,
    RS_LIGHTING,
    RS_AMBIENT,
    RS_FOG_FROM_VERTEX,
    141u,  // D3DRS_COLORVERTEX.
    RS_LOCAL_VIEWER,
    RS_NORMALIZE_NORMALS,
    RS_DIFFUSE_MATERIAL_SOURCE,
    RS_SPECULAR_MATERIAL_SOURCE,
    RS_AMBIENT_MATERIAL_SOURCE,
    RS_EMISSIVE_MATERIAL_SOURCE,
    RS_VERTEX_BLEND,
    RS_CLIP_PLANE_ENABLE,
    RS_POINTSIZE,
    RS_POINTSIZE_MIN,
    RS_POINT_SPRITE_ENABLE,
    RS_POINT_SCALE_ENABLE,
    RS_POINTSCALE_A,
    RS_POINTSCALE_B,
    RS_POINTSCALE_C,
    161u,  // D3DRS_MULTISAMPLEANTIALIAS.
    162u,  // D3DRS_MULTISAMPLEMASK.
    163u,  // D3DRS_PATCHEDGESTYLE.
    RS_POINTSIZE_MAX,
    RS_INDEXED_VERTEX_BLEND_ENABLE,
    RS_COLOR_WRITE_ENABLE,
    170u,  // D3DRS_TWEENFACTOR.
    RS_BLEND_OP,
    172u,  // D3DRS_POSITIONDEGREE.
    173u,  // D3DRS_NORMALDEGREE.
    RS_SCISSOR_TEST_ENABLE,
    RS_SLOPE_SCALE_DEPTH_BIAS,
    176u,  // D3DRS_ANTIALIASEDLINEENABLE.
    178u,  // D3DRS_MINTESSELLATIONLEVEL.
    179u,  // D3DRS_MAXTESSELLATIONLEVEL.
    180u,  // D3DRS_ADAPTIVETESS_X.
    RS_ADAPTIVETESS_Y,
    182u,  // D3DRS_ADAPTIVETESS_Z.
    183u,  // D3DRS_ADAPTIVETESS_W.
    184u,  // D3DRS_ENABLEADAPTIVETESSELLATION.
    RS_TWO_SIDED_STENCIL_MODE,
    RS_STENCIL_CCW_FAIL,
    RS_STENCIL_CCW_ZFAIL,
    RS_STENCIL_CCW_PASS,
    RS_STENCIL_CCW_FUNC,
    RS_COLOR_WRITE_ENABLE1,
    RS_COLOR_WRITE_ENABLE2,
    RS_COLOR_WRITE_ENABLE3,
    RS_BLEND_FACTOR,
    RS_SRGB_WRITE_ENABLE,
    RS_DEPTH_BIAS,
    RS_WRAP8,
    RS_WRAP9,
    RS_WRAP10,
    RS_WRAP11,
    RS_WRAP12,
    RS_WRAP13,
    RS_WRAP14,
    RS_WRAP15,
    RS_SEPARATE_ALPHA_BLEND_ENABLE,
    RS_SRC_BLEND_ALPHA,
    RS_DEST_BLEND_ALPHA,
    RS_BLEND_OP_ALPHA,
});

template <std::size_t MaxEntries, typename StateTable>
void appendFlatStateEntryIfPresent(FlatStateSet<MaxEntries>& set, const StateTable& values,
                                   u32 state) {
  for (u32 i = 0; i < set.count; ++i) {
    if (set.entries[i].state == state) {
      return;
    }
  }
  if (set.count >= MaxEntries || !values.contains(state)) {
    return;
  }
  set.entries[set.count++] = FlatStateEntry{.state = state, .value = values.at(state)};
}

template <std::size_t MaxEntries, std::size_t SourceEntries, std::size_t PreserveCount>
FlatStateSet<MaxEntries> makePrioritizedFlatStateSet(
    const StateValueTable<SourceEntries>& values,
    const std::array<u32, PreserveCount>& preservedStates) {
  if (values.size() <= MaxEntries) {
    return makeFlatStateSet<MaxEntries>(values);
  }
  FlatStateSet<MaxEntries> set{};
  set.hash = hashStateMap(values);
  set.overflow = values.size() > MaxEntries;

  for (const u32 state : preservedStates) {
    appendFlatStateEntryIfPresent(set, values, state);
  }
  for (const auto& entry : values) {
    appendFlatStateEntryIfPresent(set, values, entry.first);
  }
  std::sort(set.entries.begin(), set.entries.begin() + set.count,
            [](const FlatStateEntry& a, const FlatStateEntry& b) { return a.state < b.state; });
  return set;
}

u64 hashVertexDeclElements(const VertexDeclSnapshot& decl) {
  u64 hash = hashCombine(kFnvOffset, static_cast<u64>(decl.elements.size()));
  hash = hashCombine(hash, decl.fvf);
  for (const auto& element : decl.elements) {
    hash = hashCombine(hash, hashTrivial(element));
  }
  return hash;
}

u64 hashShaderRefSummary(const ShaderRef& shader) {
  u64 hash = hashCombine(kFnvOffset, static_cast<u64>(shader.kind()));
  hash = hashCombine(hash, shader.hash);
  const u64 bcHash =
      std::visit(util::Overloaded{
                     [](const ShaderRef::BytecodePayload& p) -> u64 { return p.bytecode.hash; },
                     [](const ShaderRef::Empty&) -> u64 { return 0ull; },
                     [](const ShaderRef::FfpVertexPayload&) -> u64 { return 0ull; },
                     [](const ShaderRef::FfpPixelPayload&) -> u64 { return 0ull; },
                 },
                 shader.payload);
  hash = hashCombine(hash, bcHash);
  return hash;
}

u64 hashTextureTransforms(const std::array<Matrix4x4, kMaxTextureStages>& transforms) {
  u64 hash = hashCombine(kFnvOffset, transforms.size());
  for (const auto& transform : transforms) {
    hash = hashCombine(hash, hashTrivial(transform));
  }
  return hash;
}

bool matrixIsIdentity(const Matrix4x4& matrix) {
  for (u32 row = 0; row < 4; ++row) {
    for (u32 col = 0; col < 4; ++col) {
      const float expected = row == col ? 1.0f : 0.0f;
      if (std::fabs(matrix.m[row * 4 + col] - expected) > 1.0e-6f) {
        return false;
      }
    }
  }
  return true;
}

u32 nonIdentityTextureTransformStageMask(
    const std::array<Matrix4x4, kMaxTextureStages>& transforms) {
  u32 mask = 0;
  for (u32 stage = 0; stage < transforms.size(); ++stage) {
    if (!matrixIsIdentity(transforms[stage])) {
      mask |= 1u << stage;
    }
  }
  return mask;
}

u64 hashBlendWorldViewProj(const std::array<Matrix4x4, 4>& transforms) {
  u64 hash = hashCombine(kFnvOffset, transforms.size());
  for (const auto& transform : transforms) {
    hash = hashCombine(hash, hashTrivial(transform));
  }
  return hash;
}

u64 hashClipPlanes(const std::array<ClipPlane, kMaxClipPlanes>& planes) {
  u64 hash = hashCombine(kFnvOffset, planes.size());
  for (const auto& plane : planes) {
    hash = hashCombine(hash, hashTrivial(plane));
  }
  return hash;
}

u64 hashViewportScissor(const ViewportScissor& viewport) {
  u64 hash = hashCombine(kFnvOffset, hashTrivial(viewport.viewport));
  hash = hashCombine(hash, hashTrivial(viewport.scissor));
  hash = hashCombine(hash, viewport.scissorEnabled ? 1u : 0u);
  return hash;
}

u64 hashFfpVertexKey(const FfpVertexKey& key) {
  u64 hash = kFnvOffset;
  hash = hashCombine(hash, static_cast<u64>(key.lightingEnabled));
  hash = hashCombine(hash, static_cast<u64>(key.specularEnabled));
  hash = hashCombine(hash, static_cast<u64>(key.normalizeNormals));
  hash = hashCombine(hash, static_cast<u64>(key.localViewer));
  hash = hashCombine(hash, static_cast<u64>(key.colorVertexEnabled));
  for (bool enabled : key.lightEnabled) {
    hash = hashCombine(hash, static_cast<u64>(enabled));
  }
  for (u32 type : key.lightType) {
    hash = hashCombine(hash, type);
  }
  for (u32 mode : key.colorMaterialMode) {
    hash = hashCombine(hash, mode);
  }
  hash = hashCombine(hash, static_cast<u64>(key.fogMode));
  hash = hashCombine(hash, static_cast<u64>(key.fogFromVertex));
  hash = hashCombine(hash, static_cast<u64>(key.rangeFog));
  for (u32 value : key.texCoordGen) {
    hash = hashCombine(hash, value);
  }
  for (u32 value : key.texTransformFlags) {
    hash = hashCombine(hash, value);
  }
  hash = hashCombine(hash, key.vertexBlend);
  hash = hashCombine(hash, static_cast<u64>(key.indexedVertexBlend));
  hash = hashCombine(hash, key.clipPlaneMask);
  hash = hashCombine(hash, static_cast<u64>(key.pointSpriteEnable));
  hash = hashCombine(hash, static_cast<u64>(key.pointScaleEnable));
  return hash;
}

u64 hashFfpPixelKey(const FfpPixelKey& key) {
  u64 hash = kFnvOffset;
  for (const auto& stage : key.stages) {
    hash = hashCombine(hash, stage.colorOp);
    hash = hashCombine(hash, stage.colorArg1);
    hash = hashCombine(hash, stage.colorArg2);
    hash = hashCombine(hash, stage.colorArg0);
    hash = hashCombine(hash, stage.alphaOp);
    hash = hashCombine(hash, stage.alphaArg1);
    hash = hashCombine(hash, stage.alphaArg2);
    hash = hashCombine(hash, stage.alphaArg0);
    hash = hashCombine(hash, stage.resultArg);
    hash = hashCombine(hash, stage.texType);
    hash = hashCombine(hash, stage.texCoordIndex);
    hash = hashCombine(hash, stage.texTransformFlags);
  }
  hash = hashCombine(hash, static_cast<u64>(key.fogMode));
  hash = hashCombine(hash, static_cast<u64>(key.alphaTestEnable));
  hash = hashCombine(hash, key.alphaTestFunc);
  hash = hashCombine(hash, static_cast<u64>(key.pointSpriteEnable));
  hash = hashCombine(hash, static_cast<u64>(key.specularEnabled));
  hash = hashCombine(hash, static_cast<u64>(key.flatShading));
  hash = hashCombine(hash, static_cast<u64>(key.programmableVertexShader));
  return hash;
}

}  // namespace

namespace fixture {

FlatDrawStateKey makeFlatDrawStateKey(const DrawDesc& desc) {
  FlatDrawStateKey key{};

  for (size_t i = 0; i < kMaxStreams; ++i) {
    const auto& stream = desc.vertexDecl.streams[i];
    key.streamBuffers[i] = stream.buffer ? stream.buffer->handle() : Handle{};
    key.streamOffsets[i] = stream.offset;
    key.streamStrides[i] = stream.stride;
    key.streamFrequencies[i] = desc.streamFrequencies[i];
    if (key.streamBuffers[i]) {
      key.streamMask |= 1u << i;
    }
  }

  key.indexBuffer = desc.indexBuffer;
  key.vertexElementCount = static_cast<u32>(desc.vertexDecl.elements.size());
  key.fvf = desc.vertexDecl.fvf;
  key.vertexDeclHash = hashVertexDeclElements(desc.vertexDecl);
  key.vertexShaderKind = desc.vertexShader.kind();
  key.pixelShaderKind = desc.pixelShader.kind();
  key.vertexShaderHash = hashShaderRefSummary(desc.vertexShader);
  key.pixelShaderHash = hashShaderRefSummary(desc.pixelShader);
  key.vertexConstantsHash = hashTrivial(desc.vsConst);
  key.pixelConstantsHash = hashTrivial(desc.psConst);

  for (size_t i = 0; i < kMaxTextures; ++i) {
    key.textures[i] = desc.textures[i].handle;
    key.textureLods[i] = desc.textures[i].lod;
    if (key.textures[i]) {
      key.textureMask |= 1u << i;
    }
    if (i < kMaxTextureStages) {
      key.textureStageStateHashes[i] = hashStateMap(desc.textures[i].stageStates);
    }
  }

  for (size_t i = 0; i < kMaxSamplers; ++i) {
    key.samplerStateHashes[i] = hashStateMap(desc.samplers[i].states);
    if (!desc.samplers[i].states.empty()) {
      key.samplerStateMask |= 1u << i;
    }
  }

  key.renderStateHash = hashStateMap(desc.rs.values);
  key.colorAttachments = desc.rts.color;
  key.depthStencil = desc.rts.depthStencil;
  for (size_t i = 0; i < kMaxRenderTargets; ++i) {
    if (key.colorAttachments[i].handle) {
      key.renderTargetMask |= 1u << i;
    }
  }

  key.viewportHash = hashViewportScissor(desc.viewport);
  key.worldViewProjHash = hashTrivial(desc.worldViewProj);
  key.ffpBlendWorldViewProjHash = hashBlendWorldViewProj(desc.ffpBlendWorldViewProj);
  key.textureTransformsHash = hashTextureTransforms(desc.textureTransforms);
  key.nonIdentityTextureTransformStageMask =
      nonIdentityTextureTransformStageMask(desc.textureTransforms);
  key.clipPlaneMask = desc.clipPlaneMask;
  key.clipPlanesHash = hashClipPlanes(desc.clipPlanes);

  return key;
}

FlatDrawStateRecord makeFlatDrawStateRecord(const DrawDesc& desc) {
  FlatDrawStateRecord record{};
  record.key = makeFlatDrawStateKey(desc);
  record.streamBuffers = record.key.streamBuffers;
  record.streamOffsets = record.key.streamOffsets;
  record.streamStrides = record.key.streamStrides;
  record.streamFrequencies = record.key.streamFrequencies;
  record.streamMask = record.key.streamMask;
  record.indexBuffer = record.key.indexBuffer;
  record.textures = record.key.textures;
  record.textureLods = record.key.textureLods;
  record.textureMask = record.key.textureMask;
  record.renderStates = makePrioritizedFlatStateSet<kMaxFlatRenderStates>(
      desc.rs.values, kFlatRenderStatePreservedKeys);
  for (size_t i = 0; i < kMaxTextureStages; ++i) {
    record.textureStageStates[i] =
        makeFlatStateSet<kMaxFlatTextureStageStates>(desc.textures[i].stageStates);
  }
  for (size_t i = 0; i < kMaxSamplers; ++i) {
    record.samplerStates[i] = makeFlatStateSet<kMaxSamplerStates>(desc.samplers[i].states);
  }
  record.colorAttachments = record.key.colorAttachments;
  record.depthStencil = record.key.depthStencil;
  record.renderTargetMask = record.key.renderTargetMask;
  record.viewport = desc.viewport;
  record.vertexConstantsHash = record.key.vertexConstantsHash;
  record.pixelConstantsHash = record.key.pixelConstantsHash;
  record.worldViewProjHash = record.key.worldViewProjHash;
  record.ffpBlendWorldViewProjHash = record.key.ffpBlendWorldViewProjHash;
  record.textureTransformsHash = record.key.textureTransformsHash;
  record.nonIdentityTextureTransformStageMask = record.key.nonIdentityTextureTransformStageMask;
  record.clipPlaneMask = record.key.clipPlaneMask;
  record.clipPlanesHash = record.key.clipPlanesHash;
  return record;
}

DrawShaderLayoutContext makeDrawShaderLayoutContext(const DrawDesc& desc) {
  DrawShaderLayoutContext context{};
  context.vertexDecl = desc.vertexDecl;
  context.vertexShader = desc.vertexShader;
  context.pixelShader = desc.pixelShader;
  context.clipPlaneMask = desc.clipPlaneMask;
  return context;
}

}  // namespace fixture

FfpVertexKey makeFfpVertexKey(const DeviceState& state) {
  FfpVertexKey key;
  key.lightingEnabled =
      state.renderStates.contains(RS_LIGHTING) && state.renderStates.at(RS_LIGHTING) != 0;
  key.specularEnabled = state.renderStates.contains(RS_SPECULAR_ENABLE) &&
                        state.renderStates.at(RS_SPECULAR_ENABLE) != 0;
  key.normalizeNormals = state.renderStates.contains(RS_NORMALIZE_NORMALS) &&
                         state.renderStates.at(RS_NORMALIZE_NORMALS) != 0;
  key.localViewer =
      !state.renderStates.contains(RS_LOCAL_VIEWER) || state.renderStates.at(RS_LOCAL_VIEWER) != 0;
  key.colorVertexEnabled = !state.renderStates.contains(141u /*RS_COLORVERTEX*/) ||
                           state.renderStates.at(141u /*RS_COLORVERTEX*/) != 0;
  for (size_t i = 0; i < kMaxLights; ++i) {
    key.lightEnabled[i] = state.lightEnabled[i];
    key.lightType[i] = static_cast<u32>(state.lights[i].type);
  }
  auto materialSourceState = [&](u32 stateKey) {
    if (!key.colorVertexEnabled) {
      return 0u;
    }
    return state.renderStates.contains(stateKey) ? state.renderStates.at(stateKey) : 0u;
  };
  key.colorMaterialMode[0] = materialSourceState(RS_EMISSIVE_MATERIAL_SOURCE);
  key.colorMaterialMode[1] = materialSourceState(RS_AMBIENT_MATERIAL_SOURCE);
  key.colorMaterialMode[2] = materialSourceState(RS_DIFFUSE_MATERIAL_SOURCE);
  key.colorMaterialMode[3] = materialSourceState(RS_SPECULAR_MATERIAL_SOURCE);
  const auto tableFogMode = static_cast<FogMode>(state.renderStates.contains(RS_FOG_TABLE_MODE)
                                                     ? state.renderStates.at(RS_FOG_TABLE_MODE)
                                                     : 0);
  const auto vertexFogMode = static_cast<FogMode>(state.renderStates.contains(RS_FOG_FROM_VERTEX)
                                                      ? state.renderStates.at(RS_FOG_FROM_VERTEX)
                                                      : 0);
  key.fogMode = tableFogMode != FogMode::None ? tableFogMode : vertexFogMode;
  key.fogFromVertex = state.renderStates.contains(RS_FOG_FROM_VERTEX) &&
                      state.renderStates.at(RS_FOG_FROM_VERTEX) != 0;
  key.rangeFog =
      state.renderStates.contains(RS_RANGE_FOG) && state.renderStates.at(RS_RANGE_FOG) != 0;
  for (size_t i = 0; i < kMaxTextureStages; ++i) {
    key.texCoordGen[i] = state.textureStageStates[i].contains(TSS_TEXCOORD_INDEX)
                             ? state.textureStageStates[i].at(TSS_TEXCOORD_INDEX)
                             : 0;
    key.texTransformFlags[i] = state.textureStageStates[i].contains(TSS_TEXTURE_TRANSFORM_FLAGS)
                                   ? state.textureStageStates[i].at(TSS_TEXTURE_TRANSFORM_FLAGS)
                                   : 0;
  }
  key.vertexBlend =
      state.renderStates.contains(RS_VERTEX_BLEND) ? state.renderStates.at(RS_VERTEX_BLEND) : 0;
  key.indexedVertexBlend = state.renderStates.contains(RS_INDEXED_VERTEX_BLEND_ENABLE) &&
                           state.renderStates.at(RS_INDEXED_VERTEX_BLEND_ENABLE) != 0;
  key.clipPlaneMask = state.renderStates.contains(RS_CLIP_PLANE_ENABLE)
                          ? state.renderStates.at(RS_CLIP_PLANE_ENABLE)
                          : 0;
  key.pointSpriteEnable = state.renderStates.contains(RS_POINT_SPRITE_ENABLE) &&
                          state.renderStates.at(RS_POINT_SPRITE_ENABLE) != 0;
  key.pointScaleEnable = state.renderStates.contains(RS_POINT_SCALE_ENABLE) &&
                         state.renderStates.at(RS_POINT_SCALE_ENABLE) != 0;
  key.hash = hashFfpVertexKey(key);
  return key;
}

FfpPixelKey makeFfpPixelKey(const DeviceState& state) {
  FfpPixelKey key;
  for (size_t stage = 0; stage < kMaxTextureStages; ++stage) {
    const auto& map = state.textureStageStates[stage];
    auto& out = key.stages[stage];
    out.colorOp = map.contains(TSS_COLOR_OP) ? map.at(TSS_COLOR_OP) : 0;
    out.colorArg1 = map.contains(TSS_COLOR_ARG1) ? map.at(TSS_COLOR_ARG1) : 0;
    out.colorArg2 = map.contains(TSS_COLOR_ARG2) ? map.at(TSS_COLOR_ARG2) : 0;
    out.colorArg0 = map.contains(TSS_COLOR_ARG0) ? map.at(TSS_COLOR_ARG0) : 1;
    out.alphaOp = map.contains(TSS_ALPHA_OP) ? map.at(TSS_ALPHA_OP) : 0;
    out.alphaArg1 = map.contains(TSS_ALPHA_ARG1) ? map.at(TSS_ALPHA_ARG1) : 0;
    out.alphaArg2 = map.contains(TSS_ALPHA_ARG2) ? map.at(TSS_ALPHA_ARG2) : 0;
    out.alphaArg0 = map.contains(TSS_ALPHA_ARG0) ? map.at(TSS_ALPHA_ARG0) : 1;
    out.resultArg = map.contains(TSS_RESULT_ARG) ? map.at(TSS_RESULT_ARG) : 0;
    out.texType = map.contains(TSS_TEXTURE_TYPE) ? map.at(TSS_TEXTURE_TYPE) : 0;
    out.texCoordIndex = map.contains(TSS_TEXCOORD_INDEX) ? map.at(TSS_TEXCOORD_INDEX) : 0;
    out.texTransformFlags =
        map.contains(TSS_TEXTURE_TRANSFORM_FLAGS) ? map.at(TSS_TEXTURE_TRANSFORM_FLAGS) : 0;
  }
  const auto tableFogMode = static_cast<FogMode>(state.renderStates.contains(RS_FOG_TABLE_MODE)
                                                     ? state.renderStates.at(RS_FOG_TABLE_MODE)
                                                     : 0);
  const auto vertexFogMode = static_cast<FogMode>(state.renderStates.contains(RS_FOG_FROM_VERTEX)
                                                      ? state.renderStates.at(RS_FOG_FROM_VERTEX)
                                                      : 0);
  key.fogMode = tableFogMode != FogMode::None ? tableFogMode : vertexFogMode;
  key.alphaTestEnable = state.renderStates.contains(RS_ALPHA_TEST_ENABLE) &&
                        state.renderStates.at(RS_ALPHA_TEST_ENABLE) != 0;
  key.alphaTestFunc =
      state.renderStates.contains(RS_ALPHA_FUNC) ? state.renderStates.at(RS_ALPHA_FUNC) : 0;
  key.pointSpriteEnable = state.renderStates.contains(RS_POINT_SPRITE_ENABLE) &&
                          state.renderStates.at(RS_POINT_SPRITE_ENABLE) != 0;
  key.specularEnabled = state.renderStates.contains(RS_SPECULAR_ENABLE) &&
                        state.renderStates.at(RS_SPECULAR_ENABLE) != 0;
  key.flatShading = state.renderStates.contains(RS_SHADE_MODE) &&
                    state.renderStates.at(RS_SHADE_MODE) == static_cast<u32>(ShadeMode::Flat);
  key.programmableVertexShader = state.vertexShader.isBytecode();
  key.hash = hashFfpPixelKey(key);
  return key;
}

}  // namespace dxmt9::core
