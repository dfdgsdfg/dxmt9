#pragma once

#include "core_state_fixture.hpp"
#include "shader/abi/dxmt9_d3d9_bytecode.hpp"
#include "shader/service/dxmt9_draw_shader.hpp"
#include "shader/service/dxmt9_shader_translator.hpp"

namespace dxmt9::drawshader {

// Fixture bridge for tests and offline compile requests that start from
// a DrawDesc-shaped state fixture.
ShaderSourceContext makeShaderSourceContext(const core::fixture::DrawDesc& desc);

}  // namespace dxmt9::drawshader

namespace dxmt9::translator::test {

d3d9bc::ShaderIR decodeD3DBytecodeForTest(const core::ShaderRef& shader, bool vertex,
                                          const core::fixture::DrawDesc& desc);

}  // namespace dxmt9::translator::test
