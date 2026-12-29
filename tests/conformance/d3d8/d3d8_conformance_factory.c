/*
 * Clean-room D3D8 factory, exports, caps, and swap-chain conformance tests.
 * Behavioral oracle: Wine dlls/d3d8/tests/device.c.
 */

#include "d3d8_conformance_fixtures.h"

void test_d3d8_exports_and_sdk_version(const struct d3d8_api* api) {
  IDirect3D8* d3d = NULL;

  CHECK_TRUE8(api->create8 != NULL);
  CHECK_TRUE8(api->validate_ps != NULL);
  CHECK_TRUE8(api->validate_vs != NULL);
  CHECK_TRUE8(api->debug_set_mute != NULL);
  CHECK_TRUE8(api->get_sw_info != NULL);

  d3d = api->create8(120);
  CHECK_TRUE8(d3d != NULL);
  if (d3d) IDirect3D8_Release(d3d);

  d3d = api->create8(D3D_SDK_VERSION);
  CHECK_TRUE8(d3d != NULL);
  if (d3d) IDirect3D8_Release(d3d);

  d3d = api->create8(D3D_SDK_VERSION | D3D_DEBUG_INFO_FLAG);
  CHECK_TRUE8(d3d != NULL);
  if (d3d) IDirect3D8_Release(d3d);

  if (api->validate_ps) {
    char* errs = (char*)(uintptr_t)0xdeadbeefu;
    HRESULT hr = api->validate_ps(NULL, NULL, TRUE, &errs);
    CHECK_TRUE8(FAILED(hr));
  }
  if (api->validate_vs) {
    char* errs = (char*)(uintptr_t)0xdeadbeefu;
    HRESULT hr = api->validate_vs(NULL, NULL, NULL, TRUE, &errs);
    CHECK_TRUE8(FAILED(hr));
  }
  if (api->debug_set_mute) api->debug_set_mute();
  if (api->get_sw_info) {
    void* info = api->get_sw_info();
    (void)info;
  }
}

void test_d3d8_adapter_modes_and_identifier(const struct d3d8_api* api) {
  IDirect3D8* d3d = api->create8(D3D_SDK_VERSION);
  CHECK_TRUE8(d3d != NULL);
  if (!d3d) return;

  UINT count = IDirect3D8_GetAdapterCount(d3d);
  CHECK_TRUE8(count >= 1);

  UINT modes = IDirect3D8_GetAdapterModeCount(d3d, D3DADAPTER_DEFAULT);
  CHECK_TRUE8(modes >= 1);

  if (modes >= 1) {
    D3DDISPLAYMODE dm;
    memset(&dm, 0, sizeof(dm));
    CHECK_SUCCEEDED8(IDirect3D8_EnumAdapterModes(d3d, D3DADAPTER_DEFAULT, 0, &dm));
    CHECK_TRUE8(dm.Width > 0 && dm.Height > 0);
  }

  D3DDISPLAYMODE sentinel;
  memset(&sentinel, 0xA5, sizeof(sentinel));
  D3DDISPLAYMODE probe = sentinel;
  CHECK_HR8(IDirect3D8_EnumAdapterModes(d3d, D3DADAPTER_DEFAULT, modes + 64, &probe),
            D3DERR_INVALIDCALL);
  CHECK_TRUE8(memcmp(&probe, &sentinel, sizeof(sentinel)) == 0);

  D3DADAPTER_IDENTIFIER8 id_no_whql;
  D3DADAPTER_IDENTIFIER8 id_whql;
  memset(&id_no_whql, 0, sizeof(id_no_whql));
  memset(&id_whql, 0, sizeof(id_whql));
  CHECK_SUCCEEDED8(
      IDirect3D8_GetAdapterIdentifier(d3d, D3DADAPTER_DEFAULT, D3DENUM_NO_WHQL_LEVEL, &id_no_whql));
  CHECK_TRUE8(id_no_whql.WHQLLevel == 0);
  CHECK_SUCCEEDED8(IDirect3D8_GetAdapterIdentifier(d3d, D3DADAPTER_DEFAULT, 0, &id_whql));
  CHECK_TRUE8(id_no_whql.VendorId == id_whql.VendorId);

  IDirect3D8_Release(d3d);
}

void test_d3d8_caps_clamping_and_multisample(const struct d3d8_api* api) {
  IDirect3D8* d3d = api->create8(D3D_SDK_VERSION);
  CHECK_TRUE8(d3d != NULL);
  if (!d3d) return;

  D3DCAPS8 caps;
  memset(&caps, 0, sizeof(caps));
  CHECK_SUCCEEDED8(IDirect3D8_GetDeviceCaps(d3d, D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, &caps));
  CHECK_TRUE8(caps.VertexShaderVersion <= D3DVS_VERSION(1, 1));
  CHECK_TRUE8(caps.PixelShaderVersion <= D3DPS_VERSION(1, 4));
  CHECK_TRUE8(caps.MaxVertexShaderConst <= 256);

  D3DDISPLAYMODE dm;
  memset(&dm, 0, sizeof(dm));
  if (SUCCEEDED(IDirect3D8_GetAdapterDisplayMode(d3d, D3DADAPTER_DEFAULT, &dm))) {
    CHECK_SUCCEEDED8(IDirect3D8_CheckDeviceMultiSampleType(d3d, D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL,
                                                           dm.Format, TRUE, D3DMULTISAMPLE_NONE));
  }

  /* Upstream WineD3D baseline is a FIXME stub returning WINED3D_OK. */
  CHECK_HR8(IDirect3D8_RegisterSoftwareDevice(d3d, NULL), D3DERR_INVALIDCALL);

  IDirect3D8_Release(d3d);
}

void test_d3d8_present_params_and_swapchain(const struct d3d8_api* api) {
  HWND hwnd = create_d3d8_test_window(64, 64);
  CHECK_TRUE8(hwnd != NULL);
  if (!hwnd) return;

  IDirect3D8* d3d = NULL;
  IDirect3DDevice8* dev = create_d3d8_test_device(api, hwnd, 64, 64, &d3d);
  CHECK_TRUE8(dev != NULL);
  if (!dev) {
    if (d3d) IDirect3D8_Release(d3d);
    DestroyWindow(hwnd);
    return;
  }

  IDirect3DSurface8* bb0 = NULL;
  CHECK_SUCCEEDED8(IDirect3DDevice8_GetBackBuffer(dev, 0, D3DBACKBUFFER_TYPE_MONO, &bb0));
  if (bb0) {
    D3DSURFACE_DESC desc;
    memset(&desc, 0, sizeof(desc));
    CHECK_SUCCEEDED8(IDirect3DSurface8_GetDesc(bb0, &desc));
    CHECK_TRUE8(desc.Width == 64 && desc.Height == 64);
    IDirect3DSurface8_Release(bb0);
  }

  D3DDISPLAYMODE dm;
  memset(&dm, 0, sizeof(dm));
  CHECK_SUCCEEDED8(IDirect3D8_GetAdapterDisplayMode(d3d, D3DADAPTER_DEFAULT, &dm));

  D3DPRESENT_PARAMETERS pp;
  memset(&pp, 0, sizeof(pp));
  pp.Windowed = TRUE;
  pp.SwapEffect = D3DSWAPEFFECT_COPY_VSYNC;
  pp.BackBufferWidth = 32;
  pp.BackBufferHeight = 32;
  pp.BackBufferFormat = dm.Format;
  pp.BackBufferCount = 1;
  pp.hDeviceWindow = hwnd;

  IDirect3DSwapChain8* sc = NULL;
  HRESULT hr = IDirect3DDevice8_CreateAdditionalSwapChain(dev, &pp, &sc);
  CHECK_SUCCEEDED8(hr);
  if (SUCCEEDED(hr) && sc) {
    IDirect3DSurface8* sc_bb = NULL;
    CHECK_SUCCEEDED8(IDirect3DSwapChain8_GetBackBuffer(sc, 0, D3DBACKBUFFER_TYPE_MONO, &sc_bb));
    if (sc_bb) IDirect3DSurface8_Release(sc_bb);
    IDirect3DSwapChain8_Release(sc);
  }

  pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
  pp.BackBufferWidth = 64;
  pp.BackBufferHeight = 64;
  CHECK_SUCCEEDED8(IDirect3DDevice8_Reset(dev, &pp));

  IDirect3DDevice8_Release(dev);
  IDirect3D8_Release(d3d);
  DestroyWindow(hwnd);
}
