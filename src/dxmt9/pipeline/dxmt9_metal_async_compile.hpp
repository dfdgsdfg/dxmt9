#pragma once

#include "../metal_base/dxmt9_metal_handle.hpp"
#include "../shader/dxmt9_vertex_descriptor.hpp"

#include <cstdint>
#include <expected>
#include <functional>
#include <optional>
#include <string>

namespace dxmt9::metal_async {

struct Metal4FragmentConstants {
  bool active = false;
  std::uint32_t alphaTestFunc = 0u;
  std::uint32_t fogConfig = 0u;
};

struct Metal4RenderStageFunctions {
  WMT::Reference<WMT::Library> vertexLibrary{};
  std::string vertexName{"dxmt9_vs"};
  WMT::Reference<WMT::Library> fragmentLibrary{};
  std::string fragmentName{"dxmt9_fs"};
  Metal4FragmentConstants fragmentConstants{};
  bool colorAttachmentMappingInherited = false;
};

bool useDirectAsyncMetalCompile() noexcept;

WMT::Reference<WMT::Library> compileLibrarySync(WMT::Device device, const std::string& source);

void compileLibraryAsync(WMT::Reference<WMT::Device> device, std::string source,
                         std::function<void(WMT::Reference<WMT::Library>)> onDone);

struct ArchiveLoadError {
  enum class Kind : std::uint8_t {
    NotFound = 0,
    Unavailable = 1,
    MetalError = 2,
  };
  Kind kind = Kind::Unavailable;
  std::int64_t code = 0;
};

// Loads a read-only Metal 4 MTL4Archive from `path` (plus rolling `.delta.0..3`
// companion archives if present), wrapped in the opaque WMT::Archive handle.
// Returns `ArchiveLoadError` when the file does not exist, Metal 4 is unavailable,
// or validation fails.
std::expected<WMT::Reference<WMT::Archive>, ArchiveLoadError> loadMetal4Archive(
    WMT::Device device, const std::string& path);

// Releases companion delta archives retained for `base` before `base` is dropped.
void releaseMetal4ArchiveDeltas(WMT::Archive base) noexcept;

WMT::Reference<WMT::RenderPipelineState> compileRenderPipelineSync(
    WMT::Device device, const Metal4RenderStageFunctions& stages, const WMTRenderPipelineInfo& info,
    WMT::Archive archive, bool& outArchiveHit,
    const shaders::VertexDescriptorSpec* vertexDescriptor = nullptr);

// Serializes the per-device MTL4PipelineDataSetSerializer binaries to `path`
// (or `path + ".delta"` when `writeDelta` is true so existing base entries are preserved).
std::expected<void, std::string> serializeMetal4Archive(WMT::Device device, const std::string& path,
                                                        bool writeDelta);

}  // namespace dxmt9::metal_async
