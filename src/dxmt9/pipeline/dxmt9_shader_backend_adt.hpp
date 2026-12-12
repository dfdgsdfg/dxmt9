#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <variant>
#include <vector>

namespace dxmt9::pipeline {

/// Dual shader backend contract: every draw shader pair is emitted as either
/// Metal Shading Language source (compiled via MTL4Compiler) or clean-room
/// Direct AIR `.metallib` bitcode (loaded via MTLDevice::newLibraryWithData:).
enum class ShaderBackendKind : std::uint8_t {
  Msl = 0,
  DirectAir = 1,
};

struct MslShaderPair {
  std::string vertexSource;
  std::string fragmentSource;
  std::uint64_t vertexHash = 0;
  std::uint64_t fragmentHash = 0;
  bool fragmentlessDepthOnly = false;

  std::size_t totalBytes() const noexcept { return vertexSource.size() + fragmentSource.size(); }
};

struct AirShaderPair {
  std::vector<std::uint8_t> vertexMetallib;
  std::vector<std::uint8_t> fragmentMetallib;
  std::uint64_t vertexHash = 0;
  std::uint64_t fragmentHash = 0;
  bool fragmentlessDepthOnly = false;

  std::size_t totalBytes() const noexcept {
    return vertexMetallib.size() + fragmentMetallib.size();
  }
};

using CompiledDrawShaderArtifact = std::variant<MslShaderPair, AirShaderPair>;

inline ShaderBackendKind artifactBackendKind(const CompiledDrawShaderArtifact& artifact) noexcept {
  return std::holds_alternative<AirShaderPair>(artifact) ? ShaderBackendKind::DirectAir
                                                         : ShaderBackendKind::Msl;
}

}  // namespace dxmt9::pipeline
