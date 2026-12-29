// @formal-binding: domain=present lean=Dxmt9Semantics.WsiLifecycleSemantics
#import <AppKit/AppKit.h>
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <QuartzCore/CAMetalLayer.h>
#import <objc/message.h>

#include "present/wsi/dxmt9_presenter_macdrv.hpp"
#include "generated/d3d9_present_params_tables.generated.hpp"

#include "metal_base/dxmt9_metal_direct.hpp"
#include "perf/dxmt9_queue.hpp"
#include "dxmt9/wsi_surface_protocol.hpp"
#include "config/config.hpp"
#include "log/log.hpp"

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <memory>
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
      (macdrv_functions && macdrv_functions->macdrv_create_metal_device)
          ? macdrv_functions->macdrv_create_metal_device
          : resolveMacdrvSymbol<macdrv_metal_device (*)(void)>("macdrv_create_metal_device");
  if (!pfn_create_metal_device) {
    return kNullObjHandle;
  }
  return reinterpret_cast<obj_handle_t>(pfn_create_metal_device());
}

extern "C" void MacdrvMetalDevice_release(obj_handle_t device) {
  auto* macdrv_functions = resolveMacdrvSymbol<macdrv_functions_t*>("macdrv_functions");
  auto pfn_release_metal_device =
      (macdrv_functions && macdrv_functions->macdrv_release_metal_device)
          ? macdrv_functions->macdrv_release_metal_device
          : resolveMacdrvSymbol<void (*)(macdrv_metal_device)>("macdrv_release_metal_device");
  if (pfn_release_metal_device && device) {
    pfn_release_metal_device(reinterpret_cast<macdrv_metal_device>(device));
  }
}

extern "C" obj_handle_t CreateMetalViewFromHWND(intptr_t hwnd, obj_handle_t device,
                                                obj_handle_t* layer) {
  auto* macdrv_functions = resolveMacdrvSymbol<macdrv_functions_t*>("macdrv_functions");
  auto pfn_get_win_data = (macdrv_functions && macdrv_functions->get_win_data)
                              ? macdrv_functions->get_win_data
                              : resolveMacdrvSymbol<macdrv_win_data* (*)(HWND)>("get_win_data");
  auto pfn_release_win_data =
      (macdrv_functions && macdrv_functions->release_win_data)
          ? macdrv_functions->release_win_data
          : resolveMacdrvSymbol<void (*)(macdrv_win_data*)>("release_win_data");
  auto pfn_create_metal_view =
      (macdrv_functions && macdrv_functions->macdrv_view_create_metal_view)
          ? macdrv_functions->macdrv_view_create_metal_view
          : resolveMacdrvSymbol<macdrv_metal_view (*)(macdrv_view, macdrv_metal_device)>(
                "macdrv_view_create_metal_view");
  auto pfn_get_metal_layer = (macdrv_functions && macdrv_functions->macdrv_view_get_metal_layer)
                                 ? macdrv_functions->macdrv_view_get_metal_layer
                                 : resolveMacdrvSymbol<macdrv_metal_layer (*)(macdrv_metal_view)>(
                                       "macdrv_view_get_metal_layer");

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
      (macdrv_functions && macdrv_functions->macdrv_view_release_metal_view)
          ? macdrv_functions->macdrv_view_release_metal_view
          : resolveMacdrvSymbol<void (*)(macdrv_metal_view)>("macdrv_view_release_metal_view");
  if (pfn_release_metal_view && view) {
    pfn_release_metal_view(reinterpret_cast<macdrv_metal_view>(view));
  }
}

namespace dxmt9::presentimpl {

namespace {

class LegacyHostViewClaimRegistry {
public:
  bool retain(obj_handle_t view, bool createdByDxmt9 = true) noexcept {
    if (!view) {
      return false;
    }
    try {
      std::lock_guard lock(mutex_);
      auto [it, inserted] = claims_.emplace(view, ClaimEntry{1u, createdByDxmt9});
      if (!inserted) {
        ++it->second.claims;
      }
      return true;
    } catch (...) {
      return false;
    }
  }

  bool release(obj_handle_t view, bool* outCreatedByDxmt9 = nullptr) noexcept {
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
      const auto transition = wsi::releaseLegacyHostViewClaim(it->second.claims);
      if (!transition.valid) {
        return false;
      }
      if (outCreatedByDxmt9) {
        *outCreatedByDxmt9 = it->second.createdByDxmt9;
      }
      if (transition.remainingClaims == 0u) {
        claims_.erase(it);
      } else {
        it->second.claims = transition.remainingClaims;
      }
      return transition.releaseHostView;
    } catch (...) {
      // A cold teardown synchronization failure leaks the claim rather than
      // risking a release through an aliased/stale Wine pointer.
      return false;
    }
  }

private:
  struct ClaimEntry {
    std::size_t claims = 0u;
    bool createdByDxmt9 = false;
  };

  std::mutex mutex_;
  std::unordered_map<obj_handle_t, ClaimEntry> claims_;
};

LegacyHostViewClaimRegistry& legacyHostViewClaims() {
  static LegacyHostViewClaimRegistry registry;
  return registry;
}

bool hasLegacyMacdrvExports() noexcept {
  auto* macdrv_functions = resolveMacdrvSymbol<macdrv_functions_t*>("macdrv_functions");
  const auto pfnCreateDev =
      (macdrv_functions && macdrv_functions->macdrv_create_metal_device)
          ? macdrv_functions->macdrv_create_metal_device
          : resolveMacdrvSymbol<macdrv_metal_device (*)(void)>("macdrv_create_metal_device");
  const auto pfnGetWinData = (macdrv_functions && macdrv_functions->get_win_data)
                                 ? macdrv_functions->get_win_data
                                 : resolveMacdrvSymbol<macdrv_win_data* (*)(HWND)>("get_win_data");
  const auto pfnCreateView =
      (macdrv_functions && macdrv_functions->macdrv_view_create_metal_view)
          ? macdrv_functions->macdrv_view_create_metal_view
          : resolveMacdrvSymbol<macdrv_metal_view (*)(macdrv_view, macdrv_metal_device)>(
                "macdrv_view_create_metal_view");
  const auto pfnGetLayer = (macdrv_functions && macdrv_functions->macdrv_view_get_metal_layer)
                               ? macdrv_functions->macdrv_view_get_metal_layer
                               : resolveMacdrvSymbol<macdrv_metal_layer (*)(macdrv_metal_view)>(
                                     "macdrv_view_get_metal_layer");
  return pfnCreateDev && pfnGetWinData && pfnCreateView && pfnGetLayer;
}

struct OwnedAcquireResult {
  obj_handle_t layerHandle = kNullObjHandle;
  obj_handle_t metalViewHandle = kNullObjHandle;
  obj_handle_t metalDeviceHandle = kNullObjHandle;
  bool createdView = false;
};

void releaseOwnedCocoaHandles(obj_handle_t layerHandle, obj_handle_t metalViewHandle,
                              obj_handle_t metalDeviceHandle, bool detachView) noexcept {
  auto teardown = ^{
    @autoreleasepool {
      if (metalViewHandle) {
        if (detachView) {
          [(NSView*)metalViewHandle removeFromSuperview];
        }
        NSObject_release(metalViewHandle);
      }
      if (layerHandle) {
        NSObject_release(layerHandle);
      }
      if (metalDeviceHandle) {
        NSObject_release(metalDeviceHandle);
      }
    }
  };
  if ([NSThread isMainThread]) {
    teardown();
  } else {
    CFRunLoopRef mainLoop = CFRunLoopGetMain();
    CFRunLoopPerformBlock(mainLoop, kCFRunLoopCommonModes, teardown);
    CFRunLoopWakeUp(mainLoop);
  }
}

OwnedAcquireResult acquireOwnedLayerOnMainThread(u64 hwnd) noexcept {
  @autoreleasepool {
    if (!NSApp) {
      return {};
    }
    Class wineWindowClass = NSClassFromString(@"WineWindow");
    if (!wineWindowClass) {
      return {};
    }
    SEL selHwnd = @selector(hwnd);
    SEL selClosing = @selector(closing);
    SEL selNewMetalView = @selector(newMetalViewWithDevice:);
    using GetHwndFn = void* (*)(id, SEL);
    using GetClosingFn = BOOL (*)(id, SEL);
    using NewMetalViewFn = id (*)(id, SEL, id);

    NSArray<NSWindow*>* windows = [NSApp windows];
    NSWindow* matchedWindow = nil;
    std::size_t matchCount = 0u;
    for (NSWindow* win in windows) {
      if (![win isKindOfClass:wineWindowClass] || ![win respondsToSelector:selHwnd]) {
        continue;
      }
      if ([win respondsToSelector:selClosing] &&
          reinterpret_cast<GetClosingFn>(objc_msgSend)(win, selClosing) != NO) {
        continue;
      }
      void* winHwnd = reinterpret_cast<GetHwndFn>(objc_msgSend)(win, selHwnd);
      if (reinterpret_cast<std::uintptr_t>(winHwnd) == static_cast<std::uintptr_t>(hwnd)) {
        matchedWindow = win;
        ++matchCount;
      }
    }
    if (matchCount != 1u || !matchedWindow) {
      return {};
    }

    NSView* contentView = [matchedWindow contentView];
    if (!contentView || ![contentView respondsToSelector:selNewMetalView]) {
      return {};
    }

    // A60: Snapshot existing WineMetalView subviews so we know whether
    // newMetalViewWithDevice: returned a freshly allocated +1 view or an
    // existing unretained view.
    std::vector<const void*> existingViews;
    for (NSView* sub in [contentView subviews]) {
      if ([NSStringFromClass([sub class]) isEqualToString:@"WineMetalView"]) {
        existingViews.push_back(reinterpret_cast<const void*>(sub));
      }
    }

    const obj_handle_t devHandle = ::dxmt9CopyDefaultMetalDevice();
    if (!devHandle) {
      return {};
    }
    id metalView = reinterpret_cast<NewMetalViewFn>(objc_msgSend)(contentView, selNewMetalView,
                                                                  reinterpret_cast<id>(devHandle));
    if (!metalView) {
      NSObject_release(devHandle);
      return {};
    }
    bool wasPreExisting = false;
    const void* returnedPtr = reinterpret_cast<const void*>(metalView);
    for (const void* existing : existingViews) {
      if (existing == returnedPtr) {
        wasPreExisting = true;
        break;
      }
    }
    const obj_handle_t metalViewHandle = reinterpret_cast<obj_handle_t>(metalView);
    if (wasPreExisting) {
      NSObject_retain(metalViewHandle);
    }

    CALayer* rawLayer = [(NSView*)metalView layer];
    if (!rawLayer || ![rawLayer isKindOfClass:[CAMetalLayer class]]) {
      if (!wasPreExisting) {
        [(NSView*)metalView removeFromSuperview];
      }
      NSObject_release(metalViewHandle);
      NSObject_release(devHandle);
      return {};
    }
    const obj_handle_t layerHandle = reinterpret_cast<obj_handle_t>(rawLayer);
    NSObject_retain(layerHandle);
    return {layerHandle, metalViewHandle, devHandle, !wasPreExisting};
  }
}

struct OwnedAcquireWaitState {
  std::mutex mutex;
  std::condition_variable cv;
  bool done = false;
  bool timedOut = false;
  OwnedAcquireResult result{};
};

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

LayerAcquisition acquireOwnedLayerForHwnd(u64 hwnd, u64 seqId) {
  if (!hwnd) {
    return {};
  }
  if (hasLegacyMacdrvExports()) {
    LayerAcquisition legacy = acquireLegacyLayerForHwnd(hwnd, seqId);
    if (legacy.valid()) {
      return legacy;
    }
  }
  traceEvent("owned-layer.ensure.begin", seqId, hwnd);
  OwnedAcquireResult acquired{};
  if ([NSThread isMainThread]) {
    acquired = acquireOwnedLayerOnMainThread(hwnd);
  } else {
    auto state = std::make_shared<OwnedAcquireWaitState>();
    CFRunLoopRef mainLoop = CFRunLoopGetMain();
    CFRunLoopPerformBlock(mainLoop, kCFRunLoopCommonModes, ^{
      OwnedAcquireResult r = acquireOwnedLayerOnMainThread(hwnd);
      bool shouldDiscard = false;
      {
        std::lock_guard lock(state->mutex);
        if (state->timedOut) {
          shouldDiscard = true;
        } else {
          state->result = r;
          state->done = true;
        }
      }
      if (shouldDiscard) {
        releaseOwnedCocoaHandles(r.layerHandle, r.metalViewHandle, r.metalDeviceHandle,
                                 r.createdView);
      } else {
        state->cv.notify_one();
      }
    });
    CFRunLoopWakeUp(mainLoop);
    std::unique_lock lock(state->mutex);
    if (!state->cv.wait_for(lock, std::chrono::seconds(5), [&] { return state->done; })) {
      state->timedOut = true;
      dxmt9::util::logf(dxmt9::util::LogLevel::Warn, "dxmt9-wsi",
                        "owned-layer main-thread lookup timed out hwnd=0x%llx",
                        static_cast<unsigned long long>(hwnd));
      traceEvent("owned-layer.timeout", seqId, hwnd);
      return {};
    }
    acquired = state->result;
  }

  if (!acquired.layerHandle || !acquired.metalViewHandle) {
    releaseOwnedCocoaHandles(acquired.layerHandle, acquired.metalViewHandle,
                             acquired.metalDeviceHandle, acquired.createdView);
    traceEvent("owned-layer.nil", seqId, hwnd);
    return {};
  }
  if (!legacyHostViewClaims().retain(acquired.metalViewHandle, acquired.createdView)) {
    releaseOwnedCocoaHandles(acquired.layerHandle, acquired.metalViewHandle,
                             acquired.metalDeviceHandle, acquired.createdView);
    traceEvent("owned-layer.claim-failed", seqId, hwnd);
    return {};
  }
  traceEvent("owned-layer.ok", seqId, hwnd);
  LayerAcquisition result{};
  result.state =
      OwnedCocoaLayer{acquired.layerHandle, acquired.metalViewHandle, acquired.metalDeviceHandle};
  return result;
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
          [](const OwnedCocoaLayer& layer) {
            bool createdByDxmt9 = false;
            const bool isFinal =
                layer.metalViewHandle &&
                legacyHostViewClaims().release(layer.metalViewHandle, &createdByDxmt9);
            releaseOwnedCocoaHandles(layer.layerHandle, layer.metalViewHandle,
                                     layer.metalDeviceHandle, isFinal && createdByDxmt9);
          },
      },
      acquisition.state);
  acquisition.state = EmptyLayer{};
}

}  // namespace dxmt9::presentimpl
