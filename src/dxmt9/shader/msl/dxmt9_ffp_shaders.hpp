#pragma once

// Metal Shading Language source generators for the D3D9 fixed-function
// pipeline (FFP). Vertex-layout decoding and hashing live in L0
// `shader/abi/dxmt9_ffp_vertex_layout.hpp`.

#include "shader/abi/dxmt9_ffp_vertex_layout.hpp"
#include "shader/abi/dxmt9_shader_source_context.hpp"

#include <string>

namespace dxmt9::ffp {

// Generate Metal Shading Language source for the FFP vertex / pixel
// shaders keyed by (key, ShaderSourceContext). Outputs a complete standalone MSL
// translation unit that can be passed to metal_base::MtlDeviceRef::newLibraryFromSource.
std::string makeFfpVertexSource(const core::FfpVertexKey& key,
                                const drawshader::ShaderSourceContext& context);
std::string makeFfpPixelSource(const core::FfpPixelKey& key,
                               const drawshader::ShaderSourceContext& context);

}  // namespace dxmt9::ffp
