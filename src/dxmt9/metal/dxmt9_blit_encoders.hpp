#pragma once

// Metal 4 cold-path readback & canonical depth conversion helpers plus pure
// clear/format geometry utilities shared by DirectWire and native unit tests.

#include "dxmt9/core.hpp"
#include "../pipeline/dxmt9_pipeline_cache.hpp"
#include "../resources/dxmt9_resource_pool.hpp"
#include "../metal_base/dxmt9_metal_handle.hpp"

#include <optional>

namespace dxmt9 {
class CommandQueue;
}

namespace dxmt9::encoders {

using u32 = std::uint32_t;

// Pure rectangle transform shared by the clipped-clear encoder and native
// truth-table tests. Empty/inverted/out-of-bounds rectangles return no draw;
// non-empty rectangles are clipped to the attachment extent.
std::optional<WMTScissorRect> clipClearRect(const core::Rect& rect, u32 width, u32 height) noexcept;

// Clear is not a lifetime-ending discard. Even after a resolve, a later
// partial operation must be able to load the original attachment samples.
constexpr WMTStoreAction clearColorStoreAction(bool hasResolve) noexcept {
  return hasResolve ? WMTStoreActionStoreAndMultisampleResolve : WMTStoreActionStore;
}

// Synchronous GetRenderTargetData-style readback over Metal 4. Copies the
// source surface directly into a shared readback buffer on the single
// MTL4CommandQueue and awaits GPU completion.
bool readbackSurface(CommandQueue& queue, resources::Pool& pool, WMT::Reference<WMT::Device> device,
                     const core::BackendLimits& limits, const core::ReadbackDesc& desc,
                     core::ReadbackPixels& pixels);

}  // namespace dxmt9::encoders
