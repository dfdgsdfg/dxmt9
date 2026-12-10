#include "device_c_provider_api.hpp"
#include "device_c_direct_queue.hpp"

#define DXMT9_DRAIN_OR_RETURN(...)                     \
  do {                                                 \
    if (!dxmt9::d3d9::drainDirectQueue(__VA_ARGS__)) { \
      return dxmt9::d3d9::DirectQueueFailure{};        \
    }                                                  \
  } while (false)
#define DXMT9_TERMINAL_OR_RETURN(owner)            \
  do {                                             \
    if (dxmt9::d3d9::directQueueTerminal(owner)) { \
      return dxmt9::d3d9::DirectQueueFailure{};    \
    }                                              \
  } while (false)

extern "C" D9CSwapChain* dxmt9c_device_get_swap_chain(D9CDevice* arg0, uint32_t index) {
  try {
    DXMT9_TERMINAL_OR_RETURN(arg0);
    return dxmt9p_device_get_swap_chain(arg0, index);
  } catch (...) {
    return nullptr;
  }
}

extern "C" uint32_t dxmt9c_device_get_swap_chain_count(D9CDevice* arg0) {
  DXMT9_TERMINAL_OR_RETURN(arg0);
  return dxmt9p_device_get_swap_chain_count(arg0);
}

extern "C" D9CSwapChain* dxmt9c_device_create_additional_swap_chain(D9CDevice* arg0,
                                                                    const D9CPresentParams* arg1) {
  try {
    DXMT9_DRAIN_OR_RETURN(arg0, "dxmt9c_device_create_additional_swap_chain");
    return dxmt9p_device_create_additional_swap_chain(arg0, arg1);
  } catch (...) {
    return nullptr;
  }
}

extern "C" int32_t dxmt9c_swapchain_adopt_wsi_surface(D9CSwapChain* arg0,
                                                      const D9CWsiSurfaceBinding* arg1) {
  try {
    DXMT9_DRAIN_OR_RETURN(arg0, "dxmt9c_swapchain_adopt_wsi_surface");
    return dxmt9p_swapchain_adopt_wsi_surface(arg0, arg1);
  } catch (...) {
    return dxmt9::core::D3DERR_NOTAVAILABLE;
  }
}

extern "C" int32_t dxmt9c_swapchain_teardown_wsi_surface(D9CSwapChain* arg0) {
  try {
    DXMT9_DRAIN_OR_RETURN(arg0, "dxmt9c_swapchain_teardown_wsi_surface");
    return dxmt9p_swapchain_teardown_wsi_surface(arg0);
  } catch (...) {
    return dxmt9::core::D3DERR_NOTAVAILABLE;
  }
}

extern "C" D9CQuery* dxmt9c_device_create_query(D9CDevice* arg0, uint32_t type) {
  DXMT9_TERMINAL_OR_RETURN(arg0);
  return dxmt9p_device_create_query(arg0, type);
}

// StateBlock provider operations update only producer-thread CPU mirrors
// (`core::Device::state()`, `stateBlockRecording`, `stateBlockBaseState`),
// which DirectWire's worker/Metal encoder never reads. Terminal check suffices;
// draining the Metal GPU queue here stalls every StateBlock::Apply().
extern "C" D9CStateBlock* dxmt9c_device_create_state_block(D9CDevice* arg0, uint32_t type) {
  DXMT9_TERMINAL_OR_RETURN(arg0);
  return dxmt9p_device_create_state_block(arg0, type);
}

extern "C" int32_t dxmt9c_device_begin_state_block(D9CDevice* arg0) {
  DXMT9_TERMINAL_OR_RETURN(arg0);
  return dxmt9p_device_begin_state_block(arg0);
}

extern "C" int32_t dxmt9c_device_end_state_block(D9CDevice* arg0, D9CStateBlock** arg1) {
  DXMT9_TERMINAL_OR_RETURN(arg0);
  return dxmt9p_device_end_state_block(arg0, arg1);
}

// Lifetime-only addref/release calls in this file deliberately remain
// reachable after terminal publication so fail-stop cannot prevent teardown.
extern "C" void dxmt9c_swapchain_addref(D9CSwapChain* arg0) {
  dxmt9p_swapchain_addref(arg0);
}

extern "C" uint32_t dxmt9c_swapchain_release(D9CSwapChain* arg0) {
  return dxmt9p_swapchain_release(arg0);
}

extern "C" int32_t dxmt9c_swapchain_present(D9CSwapChain* arg0, const D9CRect* src,
                                            const D9CRect* dst, uint64_t destWindow,
                                            const void* dirtyRegion, uint32_t flags) {
  // D9CSwapChain is opaque here (this TU only sees the ABI-facing
  // dxmt9/device_c.h), so this calls the D9CSwapChain* overload of
  // drainDirectQueue -- defined in device_c_replay_offload.cpp, which
  // resolves the `owner` backpointer set at swapchain creation (see
  // device_c_common.hpp) and fences through it. GT1's PE path presents via
  // the PRESENT record (already ordered in-queue by commit_chunk), so this
  // only protects the alternate direct-present path.
  DXMT9_DRAIN_OR_RETURN(arg0, "dxmt9c_swapchain_present");
  return dxmt9p_swapchain_present(arg0, src, dst, destWindow, dirtyRegion, flags);
}

extern "C" D9CSurface* dxmt9c_swapchain_get_back_buffer(D9CSwapChain* arg0, uint32_t index,
                                                        uint32_t type) {
  DXMT9_TERMINAL_OR_RETURN(arg0);
  return dxmt9p_swapchain_get_back_buffer(arg0, index, type);
}

extern "C" D9CSurface* dxmt9c_swapchain_get_depth_stencil(D9CSwapChain* arg0) {
  DXMT9_TERMINAL_OR_RETURN(arg0);
  return dxmt9p_swapchain_get_depth_stencil(arg0);
}

extern "C" int32_t dxmt9c_swapchain_get_present_params(D9CSwapChain* arg0, D9CPresentParams* arg1) {
  DXMT9_TERMINAL_OR_RETURN(arg0);
  return dxmt9p_swapchain_get_present_params(arg0, arg1);
}

extern "C" void dxmt9c_query_addref(D9CQuery* arg0) {
  dxmt9p_query_addref(arg0);
}

extern "C" uint32_t dxmt9c_query_release(D9CQuery* arg0) {
  return dxmt9p_query_release(arg0);
}

extern "C" int32_t dxmt9c_query_get_wire_identity(D9CQuery* arg0, D9CWireObjectIdentity* out) {
  DXMT9_TERMINAL_OR_RETURN(arg0);
  return dxmt9p_query_get_wire_identity(arg0, out);
}

extern "C" int32_t dxmt9c_query_issue(D9CQuery* arg0, uint32_t flags) {
  DXMT9_DRAIN_OR_RETURN(arg0, "dxmt9c_query_issue");
  return dxmt9p_query_issue(arg0, flags);
}

extern "C" int32_t dxmt9c_query_get_data(D9CQuery* arg0, void* data, uint32_t size,
                                         uint32_t flags) {
  return dxmt9::d3d9::pollDirectWireQueryData(arg0, data, size, flags);
}

extern "C" int32_t dxmt9c_query_get_data_wait_hint(D9CQuery* arg0, void* data, uint32_t size,
                                                   uint32_t flags, uint64_t* outWaitTarget,
                                                   uint32_t* outWaitKind, uint32_t* outEpoch) {
  return dxmt9::d3d9::pollDirectWireQueryDataWithHint(arg0, data, size, flags, outWaitTarget,
                                                      outWaitKind, outEpoch);
}

extern "C" uint32_t dxmt9c_query_get_shared_slot(D9CQuery* arg0) {
  if (!arg0 || dxmt9::d3d9::directQueueTerminal(arg0)) {
    return D9C_SHARED_QUERY_INVALID_SLOT;
  }
  return dxmt9p_query_get_shared_slot(arg0);
}

extern "C" uint32_t dxmt9c_query_get_data_size(D9CQuery* arg0) {
  DXMT9_TERMINAL_OR_RETURN(arg0);
  return dxmt9p_query_get_data_size(arg0);
}

extern "C" uint32_t dxmt9c_query_get_type(D9CQuery* arg0) {
  DXMT9_TERMINAL_OR_RETURN(arg0);
  return dxmt9p_query_get_type(arg0);
}

extern "C" void dxmt9c_stateblock_addref(D9CStateBlock* arg0) {
  dxmt9p_stateblock_addref(arg0);
}

extern "C" uint32_t dxmt9c_stateblock_release(D9CStateBlock* arg0) {
  return dxmt9p_stateblock_release(arg0);
}

extern "C" int32_t dxmt9c_stateblock_capture(D9CStateBlock* arg0) {
  DXMT9_TERMINAL_OR_RETURN(arg0);
  return dxmt9p_stateblock_capture(arg0);
}

extern "C" int32_t dxmt9c_stateblock_apply(D9CStateBlock* arg0) {
  DXMT9_TERMINAL_OR_RETURN(arg0);
  return dxmt9p_stateblock_apply(arg0);
}

#undef DXMT9_TERMINAL_OR_RETURN
#undef DXMT9_DRAIN_OR_RETURN
