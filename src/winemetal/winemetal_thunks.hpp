#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Reserved fixed-position unix-call IDs owned by winemetal_dxmt9.so's
// __wine_unix_call dispatch table. Slot DXMT9_WINEMETAL_CALL_ABI_HASH (= 0)
// does not drift when dxmt9c_* prototypes are added or removed; its handler
// returns the unix-side dxmt9::bridge::kBridgeAbiHash so the PE-side DllMain
// detects winemetal_dxmt9.dll/winemetal_dxmt9.so version skew at load time.
enum dxmt9_winemetal_call_id {
  DXMT9_WINEMETAL_CALL_ABI_HASH = 0,
  DXMT9_WINEMETAL_CALL_RESERVED_COUNT = 1,
};

// First slot consumed by the generated device_c bridge entries — read by
// gen_wine_bridge.py when writing dxmt9_bridge_ops.generated.h.
#define DXMT9_WINEMETAL_BRIDGE_OP_BASE DXMT9_WINEMETAL_CALL_RESERVED_COUNT

// Layout for the params struct passed to slot DXMT9_WINEMETAL_CALL_ABI_HASH.
// Pointer-free POD so the same struct works for native, PE→ELF, and wow64
// dispatch paths without translation.
typedef struct Dxmt9WinemetalAbiHashParams {
  uint64_t hash;
} Dxmt9WinemetalAbiHashParams;

#ifdef __cplusplus
}
#endif
