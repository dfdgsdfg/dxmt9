#if defined(WINE_UNIX_LIB)
#include "dxmt9/wineunixlib.h"
#include "../winemetal_thunks.hpp"
#include "dxmt9_bridge_ops.generated.h"

// Reserved ABI-hash handler — slot 0 of the unified dispatch table. Returns
// the codegen-time dxmt9::bridge::kBridgeAbiHash so the PE-side DllMain in
// src/winemetal/main.c can detect a winemetal_dxmt9.dll/winemetal_dxmt9.so
// version skew before any bridge call is dispatched.
extern "C" NTSTATUS dxmt9_winemetal_abi_hash_unix_call(void*);

#define DXMT9_BRIDGE_UNIX_ENTRY(thunk, wow64) \
  extern "C" NTSTATUS thunk(void*);           \
  extern "C" NTSTATUS wow64(void*);
#include "dxmt9_wine_unix_entries.generated.h"
#undef DXMT9_BRIDGE_UNIX_ENTRY

static_assert(DXMT9_WINEMETAL_CALL_ABI_HASH == 0,
              "ABI-hash handshake slot is reserved at fixed index 0");
static_assert(DXMT9_WINEMETAL_BRIDGE_OP_BASE == 1,
              "bridge entry table starts at slot 1 (after abi-hash)");

extern "C" DECLSPEC_EXPORT const unixlib_entry_t __wine_unix_call_funcs[] = {
    &dxmt9_winemetal_abi_hash_unix_call,  // slot 0
#define DXMT9_BRIDGE_UNIX_ENTRY(thunk, wow64) &thunk,
#include "dxmt9_wine_unix_entries.generated.h"
#undef DXMT9_BRIDGE_UNIX_ENTRY
};

static_assert(sizeof(__wine_unix_call_funcs) / sizeof(__wine_unix_call_funcs[0]) ==
                  static_cast<unsigned>(dxmt9::bridge::BridgeOpcode::dxmt9c_bridge_op_count),
              "winemetal unix dispatch array size mismatch — codegen and unix.cpp out of sync");

extern "C" DECLSPEC_EXPORT const unixlib_entry_t __wine_unix_call_wow64_funcs[] = {
    &dxmt9_winemetal_abi_hash_unix_call,  // slot 0
#define DXMT9_BRIDGE_UNIX_ENTRY(thunk, wow64) &wow64,
#include "dxmt9_wine_unix_entries.generated.h"
#undef DXMT9_BRIDGE_UNIX_ENTRY
};

static_assert(
    sizeof(__wine_unix_call_wow64_funcs) / sizeof(__wine_unix_call_wow64_funcs[0]) ==
        static_cast<unsigned>(dxmt9::bridge::BridgeOpcode::dxmt9c_bridge_op_count),
    "winemetal unix wow64 dispatch array size mismatch — codegen and unix.cpp out of sync");

#endif
