#pragma once

#include "metal_base/dxmt9_objc_handle.hpp"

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

struct AirStageArtifact {
  std::vector<std::uint8_t> metallibBytes{};
  metal_base::MtlLibraryHandle preloadedLibrary{};
  std::uint64_t hash = 0;
  std::size_t byteSize = 0;
};

struct AirShaderPair {
  AirStageArtifact vertex{};
  AirStageArtifact fragment{};
  bool fragmentlessDepthOnly = false;

  std::size_t totalBytes() const noexcept { return vertex.byteSize + fragment.byteSize; }
};

using CompiledDrawShaderArtifact = std::variant<MslShaderPair, AirShaderPair>;

inline ShaderBackendKind artifactBackendKind(const CompiledDrawShaderArtifact& artifact) noexcept {
  return std::holds_alternative<AirShaderPair>(artifact) ? ShaderBackendKind::DirectAir
                                                         : ShaderBackendKind::Msl;
}

}  // namespace dxmt9::pipeline
