#include "device_c_provider.hpp"

// Frozen ABI entries reject legacy capture until the PE/schema cutover.
extern "C" int32_t dxmt9c_device_classify_render_tape_primary_backbuffer(D9CDevice*, const D9CWireObjectIdentity*, uint32_t* ) { return dxmt9::core::D3DERR_INVALIDCALL; }
extern "C" int32_t dxmt9c_device_reserve_render_tape_present_capture(D9CDevice*) { return dxmt9::core::D3DERR_INVALIDCALL; }
extern "C" int32_t dxmt9c_device_finish_render_tape_present_capture(D9CDevice*, D9CRenderTapePresentCaptureResult* , void* , uint64_t) { return dxmt9::core::D3DERR_INVALIDCALL; }
extern "C" int32_t dxmt9c_device_finish_render_tape_present_source_capture(D9CDevice*, D9CRenderTapePresentSourceCaptureResult* , void* , uint64_t) { return dxmt9::core::D3DERR_INVALIDCALL; }
extern "C" int32_t dxmt9c_device_finish_render_tape_identity_capture(D9CDevice*, uint64_t, D9CRenderTapeIdentityCaptureResult* , void* , uint64_t) { return dxmt9::core::D3DERR_INVALIDCALL; }
extern "C" int32_t dxmt9c_device_begin_render_tape_identity_capture_v3(D9CDevice*, uint64_t, uint64_t) { return dxmt9::core::D3DERR_INVALIDCALL; }
extern "C" int32_t dxmt9c_device_note_render_tape_identity_cut_v3(D9CDevice*, uint64_t, uint64_t, uint64_t, uint32_t) { return dxmt9::core::D3DERR_INVALIDCALL; }
extern "C" int32_t dxmt9c_device_finish_render_tape_identity_capture_v3(D9CDevice*, uint64_t, uint64_t, uint64_t, D9CRenderTapeIdentityCaptureV3Result* , void* , uint64_t) { return dxmt9::core::D3DERR_INVALIDCALL; }
extern "C" void dxmt9c_device_cancel_render_tape_identity_capture_v3(D9CDevice*, uint64_t, uint64_t) {  }
extern "C" int32_t dxmt9c_device_begin_render_tape_identity_capture_v4(D9CDevice*, uint64_t, uint64_t, D9CRenderTapeIdentityCaptureV4ArmResult* ) { return dxmt9::core::D3DERR_INVALIDCALL; }
extern "C" int32_t dxmt9c_device_note_render_tape_identity_cut_v4(D9CDevice*, uint64_t, uint64_t, uint64_t, uint64_t, uint32_t) { return dxmt9::core::D3DERR_INVALIDCALL; }
extern "C" int32_t dxmt9c_device_finish_render_tape_identity_capture_v4(D9CDevice*, uint64_t, uint64_t, uint64_t, uint64_t, D9CRenderTapeIdentityCaptureV4Result* , void* , uint64_t) { return dxmt9::core::D3DERR_INVALIDCALL; }
extern "C" void dxmt9c_device_cancel_render_tape_identity_capture_v4(D9CDevice*, uint64_t, uint64_t, uint64_t) {  }
extern "C" int32_t dxmt9c_device_wait_render_tape_event_completion(D9CDevice*, uint64_t, uint64_t) { return dxmt9::core::D3DERR_INVALIDCALL; }
extern "C" void dxmt9c_device_cancel_render_tape_present_capture(D9CDevice*) {  }
extern "C" int32_t dxmt9c_device_capture_render_tape_d24x8_snapshot(D9CDevice*, const D9CRenderTapeD24X8SnapshotRequest* , D9CRenderTapeD24X8SnapshotResult* , void* , uint64_t) { return dxmt9::core::D3DERR_INVALIDCALL; }
extern "C" int32_t dxmt9c_device_capture_render_tape_d24s8_snapshot(D9CDevice*, const D9CRenderTapeD24S8SnapshotRequest* , D9CRenderTapeD24S8SnapshotResult* , void* , uint64_t) { return dxmt9::core::D3DERR_INVALIDCALL; }
extern "C" int32_t dxmt9c_device_capture_render_tape_event_query_checkpoint(D9CDevice*, const D9CRenderTapeEventQueryCheckpointRequest* , D9CRenderTapeEventQueryCheckpointResult* ) { return dxmt9::core::D3DERR_INVALIDCALL; }
extern "C" int32_t dxmt9c_device_capture_render_tape_color_snapshot(D9CDevice*, const D9CRenderTapeColorSnapshotRequest* , D9CRenderTapeColorSnapshotResult* , void* , uint64_t) { return dxmt9::core::D3DERR_INVALIDCALL; }

extern "C" int32_t dxmt9c_device_wait_for_pending_work(D9CDevice* device) {
  return dxmt9::d3d9::drainDirectQueue(device)
      ? dxmt9::core::D3D_OK : dxmt9::core::D3DERR_DEVICELOST;
}
