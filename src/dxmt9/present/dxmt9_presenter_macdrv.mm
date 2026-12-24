// @formal-binding: domain=present lean=Dxmt9Semantics.WsiLifecycleSemantics
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#include "dxmt9_presenter_macdrv.hpp"
#include "generated/d3d9_present_params_tables.generated.hpp"

#include "metal_base/dxmt9_metal_direct.hpp"
#include "perf/dxmt9_queue.hpp"
#include "dxmt9/wsi_surface_protocol.hpp"
#include "config/config.hpp"
#include "log/log.hpp"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <mutex>
#include <sstream>
#include <unordered_map>
#include <vector>

namespace {

using macdrv_metal_device = struct macdrv_opaque_metal_device*;
using macdrv_metal_view = struct macdrv_opaque_metal_view*;
using macdrv_metal_layer = struct macdrv_opaque_metal_layer*;
using macdrv_view = struct macdrv_opaque_view*;
using HWND = struct opaque_HWND*;

struct macdrv_win_data {
  HWND hwnd;
  void* cocoa_window;
  macdrv_view cocoa_view;
  macdrv_view client_cocoa_view;
};

struct macdrv_functions_t {
  void (*macdrv_init_display_devices)(BOOL);
  struct macdrv_win_data* (*get_win_data)(HWND hwnd);
  void (*release_win_data)(struct macdrv_win_data* data);
  void* (*macdrv_get_cocoa_window)(HWND hwnd, BOOL require_on_screen);
  macdrv_metal_device (*macdrv_create_metal_device)(void);
  void (*macdrv_release_metal_device)(macdrv_metal_device d);
  macdrv_metal_view (*macdrv_view_create_metal_view)(macdrv_view v, macdrv_metal_device d);
  macdrv_metal_layer (*macdrv_view_get_metal_layer)(macdrv_metal_view v);
  void (*macdrv_view_release_metal_view)(macdrv_metal_view v);
  void (*on_main_thread)(void (^b)(void));
};

template <typename T>
T resolveMacdrvSymbol(const char* name) {
  return reinterpret_cast<T>(dlsym(RTLD_DEFAULT, name));
}

bool isPlausibleObjectHandle(obj_handle_t obj) noexcept {
  return dxmt9::d3d9::generated::isPlausibleObjCHandle(static_cast<std::uint64_t>(obj));
}

}  // namespace

extern "C" void NSObject_retain(obj_handle_t obj) {
  if (!obj || !isPlausibleObjectHandle(obj)) {
    return;
  }
  [(id)obj retain];
}

extern "C" void NSObject_release(obj_handle_t obj) {
  if (!obj || !isPlausibleObjectHandle(obj)) {
    return;
  }
  [(id)obj release];
}

extern "C" obj_handle_t dxmt9CopyDefaultMetalDevice(void) {
  @autoreleasepool {
    id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
    if (dev) {
      return reinterpret_cast<obj_handle_t>(dev);
    }
    auto devices = dxmt9::metal_direct::adoptObjC(MTLCopyAllDevices());
    if (devices && [devices.get() count] > 0) {
      auto first =
          dxmt9::metal_direct::ScopedObjC<id<MTLDevice>>::retain([devices.get() objectAtIndex:0]);
      return reinterpret_cast<obj_handle_t>(first.release());
    }
    return kNullObjHandle;
  }
}

extern "C" obj_handle_t MacdrvMetalDevice_create(void) {
  auto* macdrv_functions = resolveMacdrvSymbol<macdrv_functions_t*>("macdrv_functions");
  auto pfn_create_metal_device =
      macdrv_functions ? macdrv_functions->macdrv_create_metal_device : nullptr;
  if (!pfn_create_metal_device) {
    return kNullObjHandle;
  }
  return reinterpret_cast<obj_handle_t>(pfn_create_metal_device());
}

extern "C" void MacdrvMetalDevice_release(obj_handle_t device) {
  auto* macdrv_functions = resolveMacdrvSymbol<macdrv_functions_t*>("macdrv_functions");
  auto pfn_release_metal_device =
      macdrv_functions ? macdrv_functions->macdrv_release_metal_device : nullptr;
  if (pfn_release_metal_device && device) {
    pfn_release_metal_device(reinterpret_cast<macdrv_metal_device>(device));
  }
}

extern "C" obj_handle_t CreateMetalViewFromHWND(intptr_t hwnd, obj_handle_t device,
                                                obj_handle_t* layer) {
  auto* macdrv_functions = resolveMacdrvSymbol<macdrv_functions_t*>("macdrv_functions");
  auto pfn_get_win_data = macdrv_functions ? macdrv_functions->get_win_data : nullptr;
  auto pfn_release_win_data = macdrv_functions ? macdrv_functions->release_win_data : nullptr;
  auto pfn_create_metal_view =
      macdrv_functions ? macdrv_functions->macdrv_view_create_metal_view : nullptr;
  auto pfn_get_metal_layer =
      macdrv_functions ? macdrv_functions->macdrv_view_get_metal_layer : nullptr;

  if (!pfn_get_win_data || !pfn_release_win_data || !pfn_create_metal_view ||
      !pfn_get_metal_layer) {
    if (layer) {
      *layer = kNullObjHandle;
    }
    return kNullObjHandle;
  }

  macdrv_win_data* win_data = pfn_get_win_data(reinterpret_cast<HWND>(hwnd));
  if (!win_data) {
    if (layer) {
      *layer = kNullObjHandle;
    }
    return kNullObjHandle;
  }

  if (!win_data->client_cocoa_view) {
    pfn_release_win_data(win_data);
    if (layer) {
      *layer = kNullObjHandle;
    }
    return kNullObjHandle;
  }

  macdrv_metal_view metal_view = nullptr;
  obj_handle_t layer_handle = kNullObjHandle;
  @autoreleasepool {
    // A60: macdrv's newMetalViewWithDevice: returns an existing WineMetalView
    // without retaining it when winemac (e.g. its EGL/GL client surface)
    // already attached one. Take our own retain so dxmt9's later
    // ReleaseMetalView balances without over-releasing winemac's view.
    std::vector<const void*> existingViews;
    id clientView = reinterpret_cast<id>(win_data->client_cocoa_view);
    if ([clientView respondsToSelector:@selector(subviews)]) {
      NSArray* subviews = (NSArray*)[clientView performSelector:@selector(subviews)];
      for (id sub in subviews) {
        if ([NSStringFromClass([sub class]) isEqualToString:@"WineMetalView"]) {
          existingViews.push_back(reinterpret_cast<const void*>(sub));
        }
      }
    }
    metal_view = pfn_create_metal_view(win_data->client_cocoa_view,
                                       reinterpret_cast<macdrv_metal_device>(device));
    if (metal_view) {
      const void* returnedPtr = reinterpret_cast<const void*>(metal_view);
      for (const void* existing : existingViews) {
        if (existing == returnedPtr) {
          CFRetain(reinterpret_cast<CFTypeRef>(metal_view));
          break;
        }
      }
      layer_handle = reinterpret_cast<obj_handle_t>(pfn_get_metal_layer(metal_view));
    }
  }
  obj_handle_t view_handle = reinterpret_cast<obj_handle_t>(metal_view);
  pfn_release_win_data(win_data);

  if (layer) {
    *layer = layer_handle;
  }
  return view_handle;
}

extern "C" void ReleaseMetalView(obj_handle_t view) {
  auto* macdrv_functions = resolveMacdrvSymbol<macdrv_functions_t*>("macdrv_functions");
  auto pfn_release_metal_view =
      macdrv_functions ? macdrv_functions->macdrv_view_release_metal_view : nullptr;
  if (pfn_release_metal_view && view) {
    pfn_release_metal_view(reinterpret_cast<macdrv_metal_view>(view));
  }
}

namespace dxmt9::presentimpl {

namespace {

class LegacyHostViewClaimRegistry {
public:
  bool retain(obj_handle_t view) noexcept {
    if (!view) {
      return false;
    }
    try {
      std::lock_guard lock(mutex_);
      ++claims_[view];
      return true;
    } catch (...) {
      return false;
    }
  }

  bool release(obj_handle_t view) noexcept {
    if (!view) {
      return false;
    }
    try {
      std::lock_guard lock(mutex_);
      const auto it = claims_.find(view);
      if (it == claims_.end()) {
        // Unknown ownership is never permission to destroy a Wine host view.
        return false;
      }
      const auto transition = wsi::releaseLegacyHostViewClaim(it->second);
      if (!transition.valid) {
        return false;
      }
      if (transition.remainingClaims == 0u) {
        claims_.erase(it);
      } else {
        it->second = transition.remainingClaims;
      }
      return transition.releaseHostView;
    } catch (...) {
      // A cold teardown synchronization failure leaks the claim rather than
      // risking a release through an aliased/stale Wine pointer.
      return false;
    }
  }

private:
  std::mutex mutex_;
  std::unordered_map<obj_handle_t, std::size_t> claims_;
};

LegacyHostViewClaimRegistry& legacyHostViewClaims() {
  static LegacyHostViewClaimRegistry registry;
  return registry;
}

}  // namespace

void traceEvent(const char* event, u64 seqId, u64 hwnd) {
  using namespace dxmt9::core::metalqueue;
  if (!queueTraceEnabled()) {
    return;
  }
  const u64 threshold = queueTraceFromSeq();
  if (threshold != 0 && seqId != 0 && seqId < threshold) {
    return;
  }
  std::ostringstream out;
  out << "[dxmt9-present] " << event << " seq=" << static_cast<unsigned long long>(seqId)
      << " hwnd=" << static_cast<unsigned long long>(hwnd);
  emitQueueTraceLine(out.str());
}

LayerAcquisition borrowLayerForHwnd(u64 hwnd, u64 layerToken, u64 seqId) {
  if (!d3d9::generated::canBorrowLayerToken(hwnd, layerToken)) {
    return {};
  }
  traceEvent("layer.ensure.begin", seqId, hwnd);
  LayerAcquisition result{};
  result.state = BorrowedLayer{static_cast<obj_handle_t>(layerToken)};
  traceEvent("extescape-layer.ok", seqId, hwnd);
  return result;
}

LayerAcquisition acquireLegacyLayerForHwnd(u64 hwnd, u64 seqId) {
  if (!hwnd) {
    return {};
  }
  traceEvent("legacy-layer.ensure.begin", seqId, hwnd);

  // This function is reachable only after PE selected an exact manifest entry
  // qualified as legacy-macdrv-symbols:<runtime-id>. The unix helpers resolve
  // the aggregate macdrv_functions table only; direct per-symbol dlsym is not
  // supported.
  const obj_handle_t macdrvDevice = ::MacdrvMetalDevice_create();
  if (macdrvDevice != kNullObjHandle) {
    traceEvent("metal-device.ok", seqId, hwnd);

    obj_handle_t layerHandle = kNullObjHandle;
    const obj_handle_t metalView =
        ::CreateMetalViewFromHWND(static_cast<intptr_t>(hwnd), macdrvDevice, &layerHandle);
    if (metalView != kNullObjHandle && layerHandle != kNullObjHandle) {
      traceEvent("metal-view.ok", seqId, hwnd);
      // Retain the layer for ourselves; winemetal returns +1 on the view but
      // the layer is -[macdrv_view metalLayer] which is +0.
      NSObject_retain(layerHandle);
      if (!legacyHostViewClaims().retain(metalView)) {
        NSObject_release(layerHandle);
        ::ReleaseMetalView(metalView);
        ::MacdrvMetalDevice_release(macdrvDevice);
        traceEvent("metal-view.claim-failed", seqId, hwnd);
        return {};
      }
      LayerAcquisition result{};
      result.state = OwnedLegacyLayer{layerHandle, metalView, macdrvDevice};
      return result;
    }
    traceEvent("metal-view.nil", seqId, hwnd);
    if (metalView != kNullObjHandle) {
      ::ReleaseMetalView(metalView);
    }
    ::MacdrvMetalDevice_release(macdrvDevice);
  } else {
    traceEvent("metal-device.nil", seqId, hwnd);
  }

  traceEvent("legacy-view.nil", seqId, hwnd);
  return {};
}

void releaseLayerAcquisition(LayerAcquisition& acquisition) {
  std::visit(
      util::Overloaded{
          [](EmptyLayer) {},
          [](const BorrowedLayer&) {},
          [](const OwnedLegacyLayer& layer) {
            if (layer.metalViewHandle && legacyHostViewClaims().release(layer.metalViewHandle)) {
              ::ReleaseMetalView(layer.metalViewHandle);
            }
            if (layer.layerHandle) {
              NSObject_release(layer.layerHandle);
            }
            if (layer.macdrvDeviceHandle) {
              ::MacdrvMetalDevice_release(layer.macdrvDeviceHandle);
            }
          },
      },
      acquisition.state);
  acquisition.state = EmptyLayer{};
}

}  // namespace dxmt9::presentimpl
