#include "core_state_fixture.hpp"

#include <bit>

namespace dxmt9::core {

void DeviceState::reset() {
  viewport = {};
  scissorRect = {};
  scissorEnabled = false;
  renderStates.clear();
  for (auto& stage : textureStageStates) {
    stage.clear();
  }
  for (auto& sampler : samplerStates) {
    sampler.clear();
  }
  transforms.clear();
  lights = {};
  lightEnabled.fill(false);
  material = {};
  streamBuffers.fill(nullptr);
  streamOffsets.fill(0);
  streamStrides.fill(0);
  streamFrequencies.fill(1);
  indexBuffer.reset();
  indexType = IndexType::UInt16;
  vertexDecl = {};
  fvf = 0;
  vertexShader = {};
  pixelShader = {};
  vsConst = {};
  psConst = {};
  clipPlanes = {};
  textures.fill(nullptr);
  renderTargets = {};
  depthStencil = {};
  inScene = false;

  renderStates.set(RS_LIGHTING, 1);
  // Wine d3d9: RS_SHADEMODE default is D3DSHADE_GOURAUD (2);
  // RS_LASTPIXEL = TRUE; RS_CLIPPING = TRUE; RS_COLORVERTEX = TRUE;
  // RS_LOCALVIEWER = TRUE; RS_MULTISAMPLEMASK = 0xffffffff;
  // RS_MULTISAMPLEANTIALIAS = TRUE.
  // visual_shademode_render_state_policy /
  // visual_sample_mask_render_state_policy.
  renderStates.set(9u /*RS_SHADEMODE*/, 2u);
  renderStates.set(16u /*RS_LASTPIXEL*/, 1u);
  renderStates.set(136u /*RS_CLIPPING*/, 1u);
  renderStates.set(141u /*RS_COLORVERTEX*/, 1u);
  renderStates.set(142u /*RS_LOCALVIEWER*/, 1u);
  renderStates.set(161u /*RS_MULTISAMPLEANTIALIAS*/, 1u);
  renderStates.set(162u /*RS_MULTISAMPLEMASK*/, 0xffffffffu);
  renderStates.set(RS_SPECULAR_ENABLE, 0);
  renderStates.set(RS_NORMALIZE_NORMALS, 0);
  renderStates.set(RS_FOG_TABLE_MODE, static_cast<u32>(FogMode::None));
  renderStates.set(RS_FOG_FROM_VERTEX, static_cast<u32>(FogMode::None));
  renderStates.set(RS_RANGE_FOG, 0);
  renderStates.set(RS_ALPHA_TEST_ENABLE, 0);
  renderStates.set(RS_ALPHA_FUNC, static_cast<u32>(CompareFunc::Always));
  renderStates.set(RS_ALPHA_REF, 0);
  renderStates.set(RS_FOG_ENABLE, 0);
  renderStates.set(RS_FOG_COLOR, 0);
  renderStates.set(RS_FOG_START, std::bit_cast<u32>(0.0f));
  renderStates.set(RS_FOG_END, std::bit_cast<u32>(1.0f));
  renderStates.set(RS_FOG_DENSITY, std::bit_cast<u32>(1.0f));
  renderStates.set(RS_AMBIENT, 0);
  renderStates.set(RS_DIFFUSE_MATERIAL_SOURCE, 1);
  renderStates.set(RS_SPECULAR_MATERIAL_SOURCE, 2);
  renderStates.set(RS_AMBIENT_MATERIAL_SOURCE, 0);
  renderStates.set(RS_EMISSIVE_MATERIAL_SOURCE, 0);
  renderStates.set(RS_VERTEX_BLEND, 0);
  renderStates.set(RS_CLIP_PLANE_ENABLE, 0);
  renderStates.set(RS_POINT_SPRITE_ENABLE, 0);
  renderStates.set(RS_POINT_SCALE_ENABLE, 0);
  renderStates.set(RS_CULL_MODE, static_cast<u32>(CullMode::Ccw));
  renderStates.set(RS_Z_WRITE_ENABLE, 1);
  renderStates.set(RS_Z_FUNC, static_cast<u32>(CompareFunc::LessEqual));
  renderStates.set(RS_SRC_BLEND, static_cast<u32>(BlendFactor::One));
  renderStates.set(RS_DEST_BLEND, static_cast<u32>(BlendFactor::Zero));
  renderStates.set(RS_BLEND_OP, static_cast<u32>(BlendOp::Add));
  renderStates.set(RS_COLOR_WRITE_ENABLE, 0xf);
  // Per-RT color-write masks default to all channels so MRT slots 1..3 match
  // RT0's default and single-RT apps (which only touch slot 168) are unaffected.
  renderStates.set(RS_COLOR_WRITE_ENABLE1, 0xf);
  renderStates.set(RS_COLOR_WRITE_ENABLE2, 0xf);
  renderStates.set(RS_COLOR_WRITE_ENABLE3, 0xf);
  renderStates.set(RS_Z_ENABLE, 1);
  renderStates.set(RS_ALPHABLEND_ENABLE, 0);
  renderStates.set(RS_BLEND_FACTOR, 0xffffffffu);
  renderStates.set(RS_SEPARATE_ALPHA_BLEND_ENABLE, 0);
  renderStates.set(RS_SRC_BLEND_ALPHA, static_cast<u32>(BlendFactor::One));
  renderStates.set(RS_DEST_BLEND_ALPHA, static_cast<u32>(BlendFactor::Zero));
  renderStates.set(RS_BLEND_OP_ALPHA, static_cast<u32>(BlendOp::Add));
  renderStates.set(RS_STENCIL_ENABLE, 0);
  renderStates.set(RS_STENCIL_FUNC, static_cast<u32>(CompareFunc::Always));
  renderStates.set(RS_STENCIL_FAIL, static_cast<u32>(StencilOp::Keep));
  renderStates.set(RS_STENCIL_ZFAIL, static_cast<u32>(StencilOp::Keep));
  renderStates.set(RS_STENCIL_PASS, static_cast<u32>(StencilOp::Keep));
  renderStates.set(RS_STENCIL_REF, 0);
  renderStates.set(RS_STENCIL_MASK, 0xffffffffu);
  renderStates.set(RS_STENCIL_WRITEMASK, 0xffffffffu);
  renderStates.set(RS_STENCIL_CCW_FUNC, static_cast<u32>(CompareFunc::Always));
  renderStates.set(RS_STENCIL_CCW_FAIL, static_cast<u32>(StencilOp::Keep));
  renderStates.set(RS_STENCIL_CCW_ZFAIL, static_cast<u32>(StencilOp::Keep));
  renderStates.set(RS_STENCIL_CCW_PASS, static_cast<u32>(StencilOp::Keep));
  renderStates.set(RS_STENCIL_CCW_REF, 0);
  renderStates.set(RS_STENCIL_CCW_MASK, 0xffffffffu);
  renderStates.set(RS_STENCIL_CCW_WRITEMASK, 0xffffffffu);

  for (size_t stageIndex = 0; stageIndex < textureStageStates.size(); ++stageIndex) {
    auto& stage = textureStageStates[stageIndex];
    stage.set(TSS_COLOR_OP,
              static_cast<u32>(stageIndex == 0 ? TextureOp::Modulate : TextureOp::Disable));
    stage.set(TSS_COLOR_ARG1, 2);  // D3DTA_TEXTURE
    stage.set(TSS_COLOR_ARG2, 1);  // D3DTA_CURRENT
    stage.set(TSS_ALPHA_OP,
              static_cast<u32>(stageIndex == 0 ? TextureOp::SelectArg1 : TextureOp::Disable));
    stage.set(TSS_ALPHA_ARG1, 2);  // D3DTA_TEXTURE
    stage.set(TSS_ALPHA_ARG2, 1);  // D3DTA_CURRENT
    stage.set(TSS_RESULT_ARG, 1);  // D3DTA_CURRENT
    stage.set(TSS_TEXCOORD_INDEX, static_cast<u32>(stageIndex));
    stage.set(TSS_TEXTURE_TRANSFORM_FLAGS, 0);
    stage.set(TSS_CONSTANT, 0);
    stage.set(TSS_TEXTURE_TYPE, 0);
  }

  for (auto& sampler : samplerStates) {
    sampler.set(SAMP_MIN_FILTER, 1);
    sampler.set(SAMP_MAG_FILTER, 1);
    sampler.set(SAMP_MIP_FILTER, 0);
    sampler.set(SAMP_ADDRESS_U, 1);
    sampler.set(SAMP_ADDRESS_V, 1);
    sampler.set(SAMP_ADDRESS_W, 1);
    sampler.set(SAMP_MAX_ANISOTROPY, 1);
    sampler.set(SAMP_MIPMAP_LOD_BIAS, 0);
    sampler.set(SAMP_BORDER_COLOR, 0);
  }

  material.diffuse = {1.0f, 1.0f, 1.0f, 1.0f};
}

}  // namespace dxmt9::core
