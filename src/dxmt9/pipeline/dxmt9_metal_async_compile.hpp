#pragma once

#include "../metal/dxmt9_metal_handle.hpp"
#include "../shader/dxmt9_vertex_descriptor.hpp"

#include <cstdint>
#include <functional>
#include <optional>
#include <string>

namespace dxmt9::metal_async {

struct Metal4FragmentConstants {
  bool active = false;
  std::uint32_t x8AlphaOneTextureMask = 0u;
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

// Loads a read-only Metal 4 MTL4Archive from `path` (plus optional `path + ".delta"`
// layered archive if present), wrapped in the opaque WMT::BinaryArchive handle.
// Returns an empty reference when the file does not exist or fails validation;
// when `outErrorCode` is non-null, writes the NSError code on failure (0 otherwise).
WMT::Reference<WMT::BinaryArchive> loadMetal4Archive(WMT::Device device, const std::string& path,
                                                     std::int64_t* outErrorCode = nullptr);

void compileRenderPipelineAsync(
    WMT::Reference<WMT::Device> device, Metal4RenderStageFunctions stages,
    WMTRenderPipelineInfo info, WMT::Reference<WMT::BinaryArchive> archive,
    std::function<void(WMT::Reference<WMT::RenderPipelineState>, bool archiveHit)> onDone,
    std::optional<shaders::VertexDescriptorSpec> vertexDescriptor = std::nullopt);

WMT::Reference<WMT::RenderPipelineState> compileRenderPipelineSync(
    WMT::Device device, const Metal4RenderStageFunctions& stages, const WMTRenderPipelineInfo& info,
    WMT::BinaryArchive archive, bool& outArchiveHit,
    const shaders::VertexDescriptorSpec* vertexDescriptor = nullptr);

// Serializes the per-device MTL4PipelineDataSetSerializer binaries to `path`
// (or `path + ".delta"` when `writeDelta` is true so existing base entries are preserved).
bool serializeMetal4Archive(WMT::Device device, const std::string& path, bool writeDelta,
                            std::string& errorOut);

}  // namespace dxmt9::metal_async
