// makeShaderSourceFromRequest: translate a winemetal shader compile request
// into MSL source. Moved out of backend_metal.mm in Step 3e as the final
// content there after MetalBackendDevice was dissolved into DeviceImpl.

#include "dxmt9/core.hpp"
#include "dxmt9/winemetal.h"
#include "shader/service/dxmt9_draw_shader.hpp"
#include "shader/msl/dxmt9_ffp_shaders.hpp"

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

namespace dxmt9::core {

namespace {

using u8 = std::uint8_t;
using u32 = std::uint32_t;

using dxmt9::drawshader::makeDrawShaderSource;
using dxmt9::drawshader::ShaderSourceContext;

std::string makeShaderSourceFromRequestInternal(const WinemetalShaderCompileRequest& request) {
  ShaderSourceContext context{};
  context.sampleCount = std::max<u32>(1u, request.sampleCount);
  context.clipPlaneMask = request.clipPlaneMask;
  context.alphaTestActive = request.alphaTestEnable != 0;
  context.textures[0] = request.textured != 0;

  std::vector<u8> bytecode;
  if (request.bytecode && request.bytecodeSize > 0) {
    const auto* bytes = static_cast<const u8*>(request.bytecode);
    bytecode.assign(bytes, bytes + request.bytecodeSize);
  }

  switch (request.kind) {
    case WinemetalShaderKind_D3DBytecodeVertex: {
      ShaderBytecode code;
      code.bytes = std::move(bytecode);
      code.hash = request.bytecodeHash;
      const u64 hash = code.hash;
      context.vertexShader = ShaderRef::makeBytecode(hash, std::move(code));
      return makeDrawShaderSource(context, true).value_or(std::string{});
    }
    case WinemetalShaderKind_D3DBytecodePixel: {
      ShaderBytecode code;
      code.bytes = std::move(bytecode);
      code.hash = request.bytecodeHash;
      const u64 hash = code.hash;
      context.pixelShader = ShaderRef::makeBytecode(hash, std::move(code));
      return makeDrawShaderSource(context, false).value_or(std::string{});
    }
    case WinemetalShaderKind_FfpVertex: {
      FfpVertexKey key = request.variantKey
                             ? *reinterpret_cast<const FfpVertexKey*>(request.variantKey)
                             : FfpVertexKey{};
      const u64 hash = key.hash;
      context.vertexShader = ShaderRef::makeFfpVertex(hash, std::move(key));
      return makeDrawShaderSource(context, true).value_or(std::string{});
    }
    case WinemetalShaderKind_FfpPixel: {
      FfpPixelKey key = request.variantKey
                            ? *reinterpret_cast<const FfpPixelKey*>(request.variantKey)
                            : FfpPixelKey{};
      const u64 hash = key.hash;
      context.pixelShader = ShaderRef::makeFfpPixel(hash, std::move(key));
      return makeDrawShaderSource(context, false).value_or(std::string{});
    }
  }
  return {};
}

}  // namespace

std::string makeShaderSourceFromRequest(const WinemetalShaderCompileRequest& request) {
  return makeShaderSourceFromRequestInternal(request);
}

}  // namespace dxmt9::core
