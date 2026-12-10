#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#include "../winemetal.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>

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

// Bridge defense-in-depth (winemetal hardening): a real Objective-C object
// pointer is always at least 8-byte aligned on macOS. Reject corrupted handles
// before objc_msgSend dispatches so a bogus value never SIGSEGV/SIGBUSes on
// retain/release.
constexpr uintptr_t kObjcHandleAlignmentMask = 0x7;

bool gBridgeVerboseInit = false;
bool gBridgeVerbose = false;

inline bool bridgeVerbose() {
  if (!gBridgeVerboseInit) {
    const char* v = std::getenv("DXMT9_BRIDGE_VERBOSE");
    gBridgeVerbose = v && v[0] != '\0' && std::strcmp(v, "0") != 0;
    gBridgeVerboseInit = true;
  }
  return gBridgeVerbose;
}

inline bool isPlausibleObjectHandle(obj_handle_t obj) {
  if ((obj & kObjcHandleAlignmentMask) != 0) {
    if (bridgeVerbose()) {
      fprintf(stderr, "winemetal: rejecting misaligned handle 0x%llx (likely stale)\n",
              static_cast<unsigned long long>(obj));
    }
    return false;
  }
  return true;
}

}  // namespace

extern "C" void NSObject_retain(obj_handle_t obj) {
  if (!obj) {
    return;
  }
  if (!isPlausibleObjectHandle(obj)) {
    return;
  }
  [(id)obj retain];
}

extern "C" void NSObject_release(obj_handle_t obj) {
  if (!obj) {
    return;
  }
  if (!isPlausibleObjectHandle(obj)) {
    return;
  }
  [(id)obj release];
}

extern "C" obj_handle_t NSArray_object(obj_handle_t array, uint64_t index) {
  if (!array) {
    return NULL_OBJECT_HANDLE;
  }
  return (obj_handle_t)[(NSArray*)array objectAtIndex:index];
}

extern "C" uint64_t NSArray_count(obj_handle_t array) {
  if (!array) {
    return 0;
  }
  return [(NSArray*)array count];
}

extern "C" obj_handle_t WMTCopyAllDevices() {
  return (obj_handle_t)MTLCopyAllDevices();
}

extern "C" obj_handle_t MacdrvMetalDevice_create() {
  auto* macdrv_functions = resolveMacdrvSymbol<macdrv_functions_t*>("macdrv_functions");
  auto pfn_create_metal_device =
      macdrv_functions ? macdrv_functions->macdrv_create_metal_device : nullptr;
  if (!pfn_create_metal_device) {
    return NULL_OBJECT_HANDLE;
  }
  return (obj_handle_t)pfn_create_metal_device();
}

extern "C" void MacdrvMetalDevice_release(obj_handle_t device) {
  auto* macdrv_functions = resolveMacdrvSymbol<macdrv_functions_t*>("macdrv_functions");
  auto pfn_release_metal_device =
      macdrv_functions ? macdrv_functions->macdrv_release_metal_device : nullptr;
  if (pfn_release_metal_device && device) {
    pfn_release_metal_device((macdrv_metal_device)device);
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

  macdrv_win_data* win_data = pfn_get_win_data((HWND)hwnd);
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

  macdrv_metal_view metal_view =
      pfn_create_metal_view(win_data->client_cocoa_view, (macdrv_metal_device)device);
  obj_handle_t view_handle = (obj_handle_t)metal_view;
  obj_handle_t layer_handle =
      metal_view ? (obj_handle_t)pfn_get_metal_layer(metal_view) : NULL_OBJECT_HANDLE;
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
    pfn_release_metal_view((macdrv_metal_view)view);
  }
}
