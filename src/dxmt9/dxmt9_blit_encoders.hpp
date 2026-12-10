#pragma once

// Metal 4 cold-path readback & canonical depth conversion helpers plus pure
// clear/format geometry utilities shared by DirectWire and native unit tests.

#include "dxmt9/core.hpp"
#include "dxmt9_pipeline_cache.hpp"
#include "dxmt9_resource_pool.hpp"
#include "../winemetal/Metal.hpp"

#include <optional>

namespace dxmt9 { class CommandQueue; }

namespace dxmt9::encoders {

using u32 = std::uint32_t;

// Pure rectangle transform shared by the clipped-clear encoder and native
// truth-table tests. Empty/inverted/out-of-bounds rectangles return no draw;
// non-empty rectangles are clipped to the attachment extent.
std::optional<WMTScissorRect> clipClearRect(const core::Rect& rect,
                                            u32 width,
                                            u32 height) noexcept;

// Clear is not a lifetime-ending discard. Even after a resolve, a later
// partial operation must be able to load the original attachment samples.
constexpr WMTStoreAction clearColorStoreAction(bool hasResolve) noexcept {
  return hasResolve ? WMTStoreActionStoreAndMultisampleResolve : WMTStoreActionStore;
}

constexpr bool canonicalD24X8PhysicalFormatSupported(
    WMTPixelFormat format) noexcept {
  return format == WMTPixelFormatDepth24Unorm_Stencil8 ||
         format == WMTPixelFormatDepth32Float_Stencil8 ||
         format == WMTPixelFormatDepth32Float;
}

constexpr bool canonicalD24X8ReplayPhysicalFormatsCompatible(
    WMTPixelFormat captured, WMTPixelFormat replayed) noexcept {
  return canonicalD24X8PhysicalFormatSupported(captured) &&
         canonicalD24X8PhysicalFormatSupported(replayed);
}

// Synchronous GetRenderTargetData-style readback over Metal 4. Copies the
// source surface directly into a shared readback buffer on the single
// MTL4CommandQueue and awaits GPU completion.
bool readbackSurface(CommandQueue& queue,
                     resources::Pool& pool,
                     WMT::Reference<WMT::Device> device,
                     const core::BackendLimits& limits,
                     const core::ReadbackDesc& desc,
                     core::ReadbackPixels& pixels);

// Capture-only D24X8 conversion over Metal 4. Both directions use an explicit
// shader conversion to/from canonical float32 depth and validate the exact
// physical texture format selected from BackendLimits.
bool captureCanonicalD24X8Depth(CommandQueue& queue,
                                resources::Pool& pool,
                                WMT::Reference<WMT::Device> device,
                                const core::BackendLimits& limits,
                                core::SurfaceHandle source,
                                core::CanonicalD24X8Depth& depth);
bool seedCanonicalD24X8Depth(CommandQueue& queue,
                             resources::Pool& pool,
                             WMT::Reference<WMT::Device> device,
                             const core::BackendLimits& limits,
                             core::SurfaceHandle destination,
                             const core::CanonicalD24X8Depth& depth);

}  // namespace dxmt9::encoders
