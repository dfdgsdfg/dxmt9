#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#include "dxmt9_presenter_macdrv.hpp"

#include "../metal_base/dxmt9_metal_handle.hpp"
#include "../perf/dxmt9_queue.hpp"
#include "dxmt9/wsi_surface_protocol.hpp"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <mutex>
#include <sstream>
#include <unordered_map>

namespace {

typedef struct macdrv_opaque_metal_device* macdrv_metal_device;
typedef struct macdrv_opaque_metal_view* macdrv_metal_view;
typedef struct macdrv_opaque_metal_layer* macdrv_metal_layer;
typedef struct macdrv_opaque_view* macdrv_view;
typedef struct opaque_HWND* HWND;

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

constexpr uintptr_t kObjcHandleAlignmentMask = 0x7;

bool bridgeVerbose() noexcept {
  static const bool enabled = []() noexcept {
    const char* v = std::getenv("DXMT9_BRIDGE_VERBOSE");
    return v && v[0] != '\0' && std::strcmp(v, "0") != 0;
  }();
  return enabled;
}

bool isPlausibleObjectHandle(obj_handle_t obj) noexcept {
  if ((obj & kObjcHandleAlignmentMask) != 0) {
    if (bridgeVerbose()) {
      std::fprintf(stderr, "dxmt9: rejecting misaligned handle 0x%llx (likely stale)\n",
                   static_cast<unsigned long long>(obj));
    }
    return false;
  }
  return true;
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
    NSArray<id<MTLDevice>>* devices = MTLCopyAllDevices();
    obj_handle_t result = NULL_OBJECT_HANDLE;
    if (devices && [devices count] > 0) {
      id<MTLDevice> first = [devices objectAtIndex:0];
      [first retain];
      result = reinterpret_cast<obj_handle_t>(first);
    }
    [devices release];
    return result;
  }
}

extern "C" obj_handle_t MacdrvMetalDevice_create(void) {
  auto* macdrv_functions = resolveMacdrvSymbol<macdrv_functions_t*>("macdrv_functions");
  auto pfn_create_metal_device =
      macdrv_functions ? macdrv_functions->macdrv_create_metal_device : nullptr;
  if (!pfn_create_metal_device) {
    return NULL_OBJECT_HANDLE;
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
      *layer = NULL_OBJECT_HANDLE;
    }
    return NULL_OBJECT_HANDLE;
  }

  macdrv_win_data* win_data = pfn_get_win_data(reinterpret_cast<HWND>(hwnd));
  if (!win_data) {
    if (layer) {
      *layer = NULL_OBJECT_HANDLE;
    }
    return NULL_OBJECT_HANDLE;
  }

  if (!win_data->client_cocoa_view) {
    pfn_release_win_data(win_data);
    if (layer) {
      *layer = NULL_OBJECT_HANDLE;
    }
    return NULL_OBJECT_HANDLE;
  }

  macdrv_metal_view metal_view = pfn_create_metal_view(
      win_data->client_cocoa_view, reinterpret_cast<macdrv_metal_device>(device));
  obj_handle_t view_handle = reinterpret_cast<obj_handle_t>(metal_view);
  obj_handle_t layer_handle =
      metal_view ? reinterpret_cast<obj_handle_t>(pfn_get_metal_layer(metal_view))
                 : NULL_OBJECT_HANDLE;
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
  LayerAcquisition result{};
  if (!hwnd || !layerToken) {
    return result;
  }
  traceEvent("layer.ensure.begin", seqId, hwnd);
  result.layerHandle = static_cast<obj_handle_t>(layerToken);
  traceEvent("extescape-layer.ok", seqId, hwnd);
  return result;
}

LayerAcquisition acquireLegacyLayerForHwnd(u64 hwnd, u64 seqId) {
  LayerAcquisition result{};
  if (!hwnd) {
    return result;
  }
  traceEvent("legacy-layer.ensure.begin", seqId, hwnd);

  // This function is reachable only after PE selected an exact manifest entry
  // qualified as legacy-macdrv-symbols:<runtime-id>. The unix helpers resolve
  // the aggregate macdrv_functions table only; direct per-symbol dlsym is not
  // supported.
  auto macdrvDevice = WMT::CreateMacdrvMetalDevice();
  if (macdrvDevice) {
    result.macdrvDeviceHandle = macdrvDevice.handle;
    traceEvent("metal-device.ok", seqId, hwnd);

    WMT::MetalLayer layer;
    auto metalView = WMT::CreateMetalViewFromHWND(static_cast<intptr_t>(hwnd), macdrvDevice, layer);
    if (metalView && layer) {
      traceEvent("metal-view.ok", seqId, hwnd);
      // Retain the layer for ourselves; winemetal returns +1 on the view but
      // the layer is -[macdrv_view metalLayer] which is +0.
      NSObject_retain(layer.handle);
      result.layerHandle = layer.handle;
      result.metalViewHandle = metalView.handle;
      result.ownsLayer = true;
      if (!legacyHostViewClaims().retain(result.metalViewHandle)) {
        result.metalViewHandle = 0;
        NSObject_release(result.layerHandle);
        result.layerHandle = 0;
        result.ownsLayer = false;
        WMT::MacdrvMetalDevice{result.macdrvDeviceHandle}.release();
        result.macdrvDeviceHandle = 0;
        traceEvent("metal-view.claim-failed", seqId, hwnd);
        return {};
      }
      return result;
    }
    traceEvent("metal-view.nil", seqId, hwnd);
  } else {
    traceEvent("metal-device.nil", seqId, hwnd);
  }

  traceEvent("legacy-view.nil", seqId, hwnd);
  releaseLayerAcquisition(result);
  return result;
}

void releaseLayerAcquisition(LayerAcquisition& acquisition) {
  if (acquisition.metalViewHandle) {
    if (legacyHostViewClaims().release(acquisition.metalViewHandle)) {
      WMT::MacdrvMetalView{acquisition.metalViewHandle}.release();
    }
    acquisition.metalViewHandle = 0;
  }
  if (acquisition.layerHandle && acquisition.ownsLayer) {
    NSObject_release(acquisition.layerHandle);
  }
  acquisition.layerHandle = 0;
  acquisition.ownsLayer = false;
  if (acquisition.macdrvDeviceHandle) {
    WMT::MacdrvMetalDevice{acquisition.macdrvDeviceHandle}.release();
    acquisition.macdrvDeviceHandle = 0;
  }
}

}  // namespace dxmt9::presentimpl
