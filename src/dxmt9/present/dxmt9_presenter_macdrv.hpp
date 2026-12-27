#pragma once

// macdrv-interop shim for Presenter. Pure C interface so Presenter itself can
// stay in a .cpp file; all ObjC lives in dxmt9_presenter_macdrv.mm.

#include "metal_base/dxmt9_metal_types.hpp"
#include "util_overloaded.hpp"

#include <cstdint>
#include <variant>

namespace dxmt9::presentimpl {

using u64 = std::uint64_t;

struct EmptyLayer {};

struct BorrowedLayer {
  obj_handle_t layerHandle = 0;  // unretained ExtEscape-pinned token
};

struct OwnedLegacyLayer {
  obj_handle_t layerHandle = 0;         // retained +1
  obj_handle_t metalViewHandle = 0;     // macdrv MetalView
  obj_handle_t macdrvDeviceHandle = 0;  // macdrv MetalDevice
};

struct OwnedCocoaLayer {
  obj_handle_t layerHandle = 0;        // retained +1 CAMetalLayer
  obj_handle_t metalViewHandle = 0;    // retained +1 WineMetalView
  obj_handle_t metalDeviceHandle = 0;  // retained +1 id<MTLDevice>
};

// Per-hwnd resources acquired from macdrv (or the direct-layer fallback).
// Owned by exactly one Presenter; released via releaseLayerAcquisition().
struct LayerAcquisition {
  std::variant<EmptyLayer, BorrowedLayer, OwnedLegacyLayer, OwnedCocoaLayer> state{};

  bool valid() const noexcept { return layerHandle() != 0; }
  bool ownsLayer() const noexcept {
    return std::holds_alternative<OwnedLegacyLayer>(state) ||
           std::holds_alternative<OwnedCocoaLayer>(state);
  }
  obj_handle_t layerHandle() const noexcept {
    return std::visit(
        util::Overloaded{
            [](EmptyLayer) -> obj_handle_t { return 0; },
            [](const BorrowedLayer& layer) -> obj_handle_t { return layer.layerHandle; },
            [](const OwnedLegacyLayer& layer) -> obj_handle_t { return layer.layerHandle; },
            [](const OwnedCocoaLayer& layer) -> obj_handle_t { return layer.layerHandle; },
        },
        state);
  }
};

// Trace an event to the queue trace log (opt-in via DXMT9_TRACE_QUEUE).
void traceEvent(const char* event, u64 seqId, u64 hwnd);

// Adopt a Wine-pinned borrowed CAMetalLayer token from the ExtEscape path.
LayerAcquisition borrowLayerForHwnd(u64 hwnd, u64 layerToken, u64 seqId);

// Exact-qualified legacy aggregate-table path. The PE protocol selector must
// qualify the runtime before calling this function.
LayerAcquisition acquireLegacyLayerForHwnd(u64 hwnd, u64 seqId);

// Stock WineHQ/Gcenx/Heroic fallback: tries legacy macdrv exports first when
// present, otherwise resolves WineWindow via the AppKit/ObjC runtime and owns
// the WineMetalView / CAMetalLayer directly.
LayerAcquisition acquireOwnedLayerForHwnd(u64 hwnd, u64 seqId);

// Release all handles owned by the given LayerAcquisition.
void releaseLayerAcquisition(LayerAcquisition& acquisition);

}  // namespace dxmt9::presentimpl
