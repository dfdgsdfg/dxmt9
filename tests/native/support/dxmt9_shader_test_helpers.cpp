#include "core_state_fixture.hpp"
#include "shader/dxmt9_draw_shader.hpp"
#include "shader/dxmt9_draw_state.hpp"
#include "shader/dxmt9_shader_decoder.hpp"
#include "shader/dxmt9_shader_translator.hpp"

#include <algorithm>

namespace dxmt9::drawshader {

namespace {

::dxmt9::core::TextureType textureTypeFromStateValue(::dxmt9::core::u32 value) {
  using ::dxmt9::core::TextureType;
  switch (value) {
    case static_cast<::dxmt9::core::u32>(TextureType::Cube):
    case 5u:  // D3DRTYPE_CUBETEXTURE
      return TextureType::Cube;
    case static_cast<::dxmt9::core::u32>(TextureType::Volume):
    case 4u:  // D3DRTYPE_VOLUMETEXTURE
      return TextureType::Volume;
    case static_cast<::dxmt9::core::u32>(TextureType::TwoD):
    case 3u:  // D3DRTYPE_TEXTURE
    default:
      return TextureType::TwoD;
  }
}

}  // namespace

ShaderSourceContext makeShaderSourceContext(const ::dxmt9::core::fixture::DrawDesc& desc) {
  using namespace ::dxmt9::core;
  const auto layout = fixture::makeDrawShaderLayoutContext(desc);
  ShaderSourceContext context{};
  context.vertexDecl = layout.vertexDecl;
  context.vertexShader = layout.vertexShader;
  context.pixelShader = layout.pixelShader;
  for (std::size_t i = 0; i < context.textures.size(); ++i) {
    context.textures[i] = desc.textures[i].handle != Handle{};
    context.textureTypes[i] = textureTypeFromStateValue(desc.textures[i].stageStates.valueOr(
        TSS_TEXTURE_TYPE, static_cast<u32>(TextureType::TwoD)));
  }
  context.sampleCount = std::max(1u, desc.rts.color[0].sampleCount);
  context.clipPlaneMask = layout.clipPlaneMask;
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

}  // namespace dxmt9::drawshader

namespace dxmt9::translator::test {

::dxmt9::d3d9bc::ShaderIR decodeD3DBytecodeForTest(const ::dxmt9::core::ShaderRef& shader,
                                                   bool vertex,
                                                   const ::dxmt9::core::fixture::DrawDesc& desc) {
  return detail_::translateD3DBytecodeToShaderIR(
      shader, vertex, ::dxmt9::drawshader::makeShaderSourceContext(desc));
}

}  // namespace dxmt9::translator::test
