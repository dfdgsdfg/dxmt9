#pragma once

#include "../winemetal/Metal.hpp"

#include <functional>
#include <string>

namespace dxmt9::metal_async {

bool useDirectAsyncMetalCompile() noexcept;

void compileLibraryAsync(
    WMT::Reference<WMT::Device> device,
    std::string source,
    std::function<void(WMT::Reference<WMT::Library>)> onDone);

void compileRenderPipelineAsync(
    WMT::Reference<WMT::Device> device,
    WMT::Reference<WMT::Function> vertexFunction,
    WMT::Reference<WMT::Function> fragmentFunction,
    WMTRenderPipelineInfo info,
    WMT::Reference<WMT::BinaryArchive> archive,
    std::function<void(WMT::Reference<WMT::RenderPipelineState>, bool archiveHit)> onDone);

WMT::Reference<WMT::RenderPipelineState> compileRenderPipelineSync(
    WMT::Device device,
    const WMTRenderPipelineInfo& info,
    WMT::BinaryArchive archive,
    bool& outArchiveHit);

bool serializeBinaryArchive(
    WMT::BinaryArchive archive,
    const std::string& path,
    std::string& errorOut);

}  // namespace dxmt9::metal_async
