#include "device_c_provider_api.hpp"
#include "device_c_direct_queue.hpp"

#define DXMT9_DRAIN_OR_RETURN(...)                     \
  do {                                                 \
    if (!dxmt9::d3d9::drainDirectQueue(__VA_ARGS__)) { \
      return dxmt9::d3d9::DirectQueueFailure{};        \
    }                                                  \
  } while (false)
#define DXMT9_DRAIN_OR_RETURN_VOID(...)                \
  do {                                                 \
    if (!dxmt9::d3d9::drainDirectQueue(__VA_ARGS__)) { \
      return;                                          \
    }                                                  \
  } while (false)
#define DXMT9_TERMINAL_OR_RETURN(device)            \
  do {                                              \
    if (dxmt9::d3d9::directQueueTerminal(device)) { \
      return dxmt9::d3d9::DirectQueueFailure{};     \
    }                                               \
  } while (false)

extern "C" uint32_t dxmt9c_device_release(D9CDevice* arg0) {
  // Teardown must remain reachable after fail-stop; it observes the terminal
  // result but still enters the provider solely to release device ownership.
  (void)dxmt9::d3d9::drainDirectQueue(arg0, "dxmt9c_device_release");
  return dxmt9p_device_release(arg0);
}

extern "C" int32_t dxmt9c_device_negotiate_command_chunk(D9CDevice* arg0,
                                                         D9CCommandChunkNegotiation* arg1) {
  DXMT9_DRAIN_OR_RETURN(arg0, "dxmt9c_device_negotiate_command_chunk");
  return dxmt9p_device_negotiate_command_chunk(arg0, arg1);
}

extern "C" int32_t dxmt9c_device_get_shared_progress(D9CDevice* arg0, uint64_t* outAddress) {
  DXMT9_TERMINAL_OR_RETURN(arg0);
  return dxmt9p_device_get_shared_progress(arg0, outAddress);
}

extern "C" int32_t dxmt9c_device_get_caps(D9CDevice* arg0, D9CCaps* out) {
  DXMT9_TERMINAL_OR_RETURN(arg0);
  return dxmt9p_device_get_caps(arg0, out);
}

extern "C" int32_t dxmt9c_device_test_cooperative_level(D9CDevice* arg0) {
  DXMT9_TERMINAL_OR_RETURN(arg0);
  return dxmt9p_device_test_cooperative_level(arg0);
}

extern "C" int32_t dxmt9c_device_check_device_state(D9CDevice* arg0, uint64_t destWindow) {
  DXMT9_TERMINAL_OR_RETURN(arg0);
  return dxmt9p_device_check_device_state(arg0, destWindow);
}

extern "C" int32_t dxmt9c_device_reset(D9CDevice* arg0, const D9CPresentParams* arg1) {
  DXMT9_DRAIN_OR_RETURN(arg0, "dxmt9c_device_reset");
  return dxmt9p_device_reset(arg0, arg1);
}

extern "C" int32_t dxmt9c_device_reset_ex(D9CDevice* arg0, const D9CPresentParams* arg1,
                                          const D9CDisplayModeEx* arg2) {
  DXMT9_DRAIN_OR_RETURN(arg0, "dxmt9c_device_reset_ex");
  return dxmt9p_device_reset_ex(arg0, arg1, arg2);
}

extern "C" int32_t dxmt9c_device_present(D9CDevice* arg0, const D9CRect* src, const D9CRect* dst,
                                         uint64_t destWindowOverride, const void* dirtyRegion,
                                         uint32_t flags) {
  DXMT9_DRAIN_OR_RETURN(arg0, "dxmt9c_device_present");
  return dxmt9p_device_present(arg0, src, dst, destWindowOverride, dirtyRegion, flags);
}

// Scene markers are deliberately NOT drain-fenced: begin/endScene are pure
// scene-flag toggles (core_state.cpp Device::beginScene/endScene) with no
// replay-dependent reads, and they arrive once per frame — fencing them
// forces a full pipeline drain every frame, which defeats the offload's
// producer/worker overlap (measured 12 fps vs 16 fps baseline).
extern "C" int32_t dxmt9c_device_set_transform(D9CDevice* arg0, uint32_t state,
                                               const D9CMatrix* arg2) {
  DXMT9_DRAIN_OR_RETURN(arg0, "dxmt9c_device_set_transform");
  return dxmt9p_device_set_transform(arg0, state, arg2);
}

extern "C" int32_t dxmt9c_device_get_transform(D9CDevice* arg0, uint32_t state, D9CMatrix* arg2) {
  DXMT9_DRAIN_OR_RETURN(arg0, "dxmt9c_device_get_transform");
  return dxmt9p_device_get_transform(arg0, state, arg2);
}

extern "C" int32_t dxmt9c_device_set_light(D9CDevice* arg0, uint32_t index, const D9CLight* arg2) {
  DXMT9_DRAIN_OR_RETURN(arg0, "dxmt9c_device_set_light");
  return dxmt9p_device_set_light(arg0, index, arg2);
}

extern "C" int32_t dxmt9c_device_light_enable(D9CDevice* arg0, uint32_t index, uint32_t enable) {
  DXMT9_DRAIN_OR_RETURN(arg0, "dxmt9c_device_light_enable");
  return dxmt9p_device_light_enable(arg0, index, enable);
}

extern "C" uint32_t dxmt9c_device_get_render_state(D9CDevice* arg0, uint32_t state) {
  DXMT9_DRAIN_OR_RETURN(arg0, "dxmt9c_device_get_render_state");
  return dxmt9p_device_get_render_state(arg0, state);
}

extern "C" uint32_t dxmt9c_device_get_texture_stage_state(D9CDevice* arg0, uint32_t stage,
                                                          uint32_t type) {
  DXMT9_DRAIN_OR_RETURN(arg0, "dxmt9c_device_get_texture_stage_state");
  return dxmt9p_device_get_texture_stage_state(arg0, stage, type);
}

extern "C" uint32_t dxmt9c_device_get_sampler_state(D9CDevice* arg0, uint32_t sampler,
                                                    uint32_t type) {
  DXMT9_DRAIN_OR_RETURN(arg0, "dxmt9c_device_get_sampler_state");
  return dxmt9p_device_get_sampler_state(arg0, sampler, type);
}

extern "C" int32_t dxmt9c_device_set_render_target(D9CDevice* arg0, uint32_t index,
                                                   D9CSurface* arg2) {
  DXMT9_DRAIN_OR_RETURN(arg0, "dxmt9c_device_set_render_target");
  return dxmt9p_device_set_render_target(arg0, index, arg2);
}

extern "C" D9CSurface* dxmt9c_device_get_render_target(D9CDevice* arg0, uint32_t index) {
  DXMT9_DRAIN_OR_RETURN(arg0, "dxmt9c_device_get_render_target");
  return dxmt9p_device_get_render_target(arg0, index);
}

extern "C" int32_t dxmt9c_device_set_depth_stencil(D9CDevice* arg0, D9CSurface* arg1) {
  DXMT9_DRAIN_OR_RETURN(arg0, "dxmt9c_device_set_depth_stencil");
  return dxmt9p_device_set_depth_stencil(arg0, arg1);
}

extern "C" D9CSurface* dxmt9c_device_get_depth_stencil(D9CDevice* arg0) {
  DXMT9_DRAIN_OR_RETURN(arg0, "dxmt9c_device_get_depth_stencil");
  return dxmt9p_device_get_depth_stencil(arg0);
}

extern "C" int32_t dxmt9c_device_commit_chunk(D9CDevice* arg0, const D9CCommandChunk* chunk) {
  return dxmt9p_device_commit_chunk(arg0, chunk);
}

extern "C" int32_t dxmt9c_device_commit_chunk_segmented(
    D9CDevice* arg0, const D9CCommandChunkSegmentedTransportV1* transport) {
  return dxmt9p_device_commit_chunk_segmented(arg0, transport);
}

extern "C" int32_t dxmt9c_device_commit_shared_command_slot(
    D9CDevice* arg0, uint32_t slotIndex, uint32_t wireBytes,
    const D9CCommandChunkProducerIdentity* producerIdentity) {
  return dxmt9p_device_commit_shared_command_slot(arg0, slotIndex, wireBytes, producerIdentity);
}

extern "C" int32_t dxmt9c_device_update_surface(D9CDevice* arg0, D9CSurface* src,
                                                const D9CRect* srcRect, D9CSurface* dst,
                                                const D9CRect* dstPt) {
  DXMT9_DRAIN_OR_RETURN(arg0, "dxmt9c_device_update_surface");
  return dxmt9p_device_update_surface(arg0, src, srcRect, dst, dstPt);
}

extern "C" int32_t dxmt9c_device_update_texture(D9CDevice* arg0, D9CTexture* src, D9CTexture* dst) {
  DXMT9_DRAIN_OR_RETURN(arg0, "dxmt9c_device_update_texture");
  return dxmt9p_device_update_texture(arg0, src, dst);
}

extern "C" int32_t dxmt9c_device_set_maximum_frame_latency(D9CDevice* arg0, uint32_t arg1) {
  DXMT9_DRAIN_OR_RETURN(arg0, "dxmt9c_device_set_maximum_frame_latency");
  return dxmt9p_device_set_maximum_frame_latency(arg0, arg1);
}

extern "C" uint32_t dxmt9c_device_get_maximum_frame_latency(D9CDevice* arg0) {
  DXMT9_TERMINAL_OR_RETURN(arg0);
  return dxmt9p_device_get_maximum_frame_latency(arg0);
}

extern "C" int32_t dxmt9c_device_wait_for_vblank(D9CDevice* arg0, uint32_t swapChainIndex) {
  DXMT9_DRAIN_OR_RETURN(arg0, "dxmt9c_device_wait_for_vblank");
  return dxmt9p_device_wait_for_vblank(arg0, swapChainIndex);
}

extern "C" int32_t dxmt9c_device_check_device_multisample(D9CDevice* arg0, uint32_t fmt,
                                                          uint32_t msType, uint32_t windowed) {
  DXMT9_TERMINAL_OR_RETURN(arg0);
  return dxmt9p_device_check_device_multisample(arg0, fmt, msType, windowed);
}

#undef DXMT9_DRAIN_OR_RETURN_VOID
#undef DXMT9_DRAIN_OR_RETURN
