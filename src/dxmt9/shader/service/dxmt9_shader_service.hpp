#pragma once

#include "dxmt9/winemetal.h"

#include <cstdint>
#include <string>

namespace dxmt9::core::shader_service {

using u64 = std::uint64_t;

struct ShaderAttributionKeys {
  u64 irHash = 0;
  u64 sourceHash = 0;
};

u64 compile(const WinemetalShaderCompileRequest& request);
std::string source(u64 shaderHandle);
u64 sourceSize(u64 shaderHandle);
ShaderAttributionKeys attributionKeys(u64 shaderHandle);
void destroy(u64 shaderHandle);

}  // namespace dxmt9::core::shader_service

namespace dxmt9::core {

std::string makeShaderSourceFromRequest(const WinemetalShaderCompileRequest& request);

}  // namespace dxmt9::core
