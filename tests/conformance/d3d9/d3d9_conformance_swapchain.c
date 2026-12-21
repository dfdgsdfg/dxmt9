/*
 * Swap-chain / display-mode shaped conformance cases split from
 * d3d9_conformance.c.
 *
 * Wine behavioral oracle:
 * - dlls/d3d9/tests/device.c:test_swapchain_parameters
 * - dlls/d3d9/tests/d3d9ex.c:display mode Ex validation
 * Wine commit 6e073d28dee3af7f4c965daec94644e0f9f92727.
 */

#include "d3d9_conformance_fixtures.h"

struct present_validation_case {
  BOOL windowed;
  UINT backbuffer_count;
  D3DSWAPEFFECT swap_effect;
  UINT presentation_interval;
  HRESULT hr;
};

static void check_create_device_present_case(IDirect3D9* d3d9, HWND window,
                                             const D3DDISPLAYMODE* mode,
                                             const struct present_validation_case* test) {
  D3DPRESENT_PARAMETERS pp;
  IDirect3DDevice9* device;
  IDirect3DSwapChain9* swapchain = NULL;
  D3DPRESENT_PARAMETERS actual;
  HRESULT hr;

  pp = test->windowed ? default_present_parameters(window)
                      : default_fullscreen_present_parameters(window, mode);
  pp.SwapEffect = test->swap_effect;
  pp.BackBufferCount = test->backbuffer_count;
  pp.PresentationInterval = test->presentation_interval;

  device = (IDirect3DDevice9*)0xdeadbeef;
  hr = IDirect3D9_CreateDevice(d3d9, D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, window,
                               D3DCREATE_SOFTWARE_VERTEXPROCESSING, &pp, &device);
  CHECK_HR(hr, test->hr);

  if (FAILED(hr)) {
    CHECK_TRUE(device == NULL);
    return;
  }

  CHECK_TRUE(device != NULL && device != (IDirect3DDevice9*)0xdeadbeef);
  hr = IDirect3DDevice9_GetSwapChain(device, 0, &swapchain);
  CHECK_SUCCEEDED(hr);
  if (SUCCEEDED(hr)) {
    UINT expected_count = test->backbuffer_count ? test->backbuffer_count : 1;

    hr = IDirect3DSwapChain9_GetPresentParameters(swapchain, &actual);
    CHECK_HR(hr, D3D_OK);
    if (SUCCEEDED(hr)) {
      CHECK_TRUE(actual.SwapEffect == test->swap_effect);
      CHECK_TRUE(actual.BackBufferCount == expected_count);
      CHECK_TRUE(actual.Windowed == test->windowed);
      CHECK_TRUE(actual.PresentationInterval == test->presentation_interval);
    }
    IDirect3DSwapChain9_Release(swapchain);
  }
  IDirect3DDevice9_Release(device);
}

/*
 * Wine provenance: dlls/d3d9/tests/device.c
 * function: test_swapchain_parameters()
 * commit: 6e073d28dee3af7f4c965daec94644e0f9f92727
 */
void test_present_parameter_validation(const struct d3d9_api* api) {
  static const struct present_validation_case tests[] = {
      {TRUE, 1, 0, D3DPRESENT_INTERVAL_IMMEDIATE, D3DERR_INVALIDCALL},
      {TRUE, 2, D3DSWAPEFFECT_COPY, D3DPRESENT_INTERVAL_IMMEDIATE, D3DERR_INVALIDCALL},
      {TRUE, 4, D3DSWAPEFFECT_DISCARD, D3DPRESENT_INTERVAL_IMMEDIATE, D3DERR_INVALIDCALL},
      {TRUE, 1, D3DSWAPEFFECT_FLIPEX, D3DPRESENT_INTERVAL_IMMEDIATE, D3DERR_INVALIDCALL},
      {TRUE, 1, D3DSWAPEFFECT_DISCARD, 5, D3DERR_INVALIDCALL},
      {TRUE, 0, D3DSWAPEFFECT_COPY, D3DPRESENT_INTERVAL_IMMEDIATE, D3D_OK},
      {TRUE, 3, D3DSWAPEFFECT_DISCARD, D3DPRESENT_INTERVAL_IMMEDIATE, D3D_OK},
  };
  IDirect3D9* d3d9;
  D3DDISPLAYMODE mode;
  HWND window;
  HRESULT hr;
  unsigned int i;

  d3d9 = api->create9(D3D_SDK_VERSION);
  if (!d3d9) {
    skip_current_test("Direct3DCreate9 returned NULL");
    return;
  }

  window = create_test_window();
  CHECK_TRUE(window != NULL);
  if (!window) goto done_d3d9;

  memset(&mode, 0, sizeof(mode));
  hr = IDirect3D9_GetAdapterDisplayMode(d3d9, D3DADAPTER_DEFAULT, &mode);
  CHECK_SUCCEEDED(hr);
  if (FAILED(hr)) goto done_window;

  for (i = 0; i < ARRAY_SIZE(tests); ++i)
    check_create_device_present_case(d3d9, window, &mode, &tests[i]);

done_window:
  DestroyWindow(window);
done_d3d9:
  IDirect3D9_Release(d3d9);
}

/*
 * Wine provenance: dlls/d3d9/tests/device.c
 * function: test_window_position()
 * commit: 6e073d28dee3af7f4c965daec94644e0f9f92727
 */
void test_fullscreen_window_position_restore(const struct d3d9_api* api) {
  IDirect3DDevice9* device = NULL;
  D3DPRESENT_PARAMETERS pp;
  D3DDISPLAYMODE mode;
  MONITORINFO monitor_info;
  RECT window_rect;
  HMONITOR monitor;
  IDirect3D9* d3d9;
  HWND window;
  HRESULT hr;
  BOOL ret;

  d3d9 = api->create9(D3D_SDK_VERSION);
  if (!d3d9) {
    skip_current_test("Direct3DCreate9 returned NULL");
    return;
  }

  monitor = IDirect3D9_GetAdapterMonitor(d3d9, D3DADAPTER_DEFAULT);
  CHECK_TRUE(monitor != NULL);
  if (!monitor) goto done_d3d9;

  memset(&monitor_info, 0, sizeof(monitor_info));
  monitor_info.cbSize = sizeof(monitor_info);
  ret = GetMonitorInfoA(monitor, &monitor_info);
  CHECK_TRUE(ret);
  if (!ret) goto done_d3d9;

  memset(&mode, 0, sizeof(mode));
  hr = IDirect3D9_GetAdapterDisplayMode(d3d9, D3DADAPTER_DEFAULT, &mode);
  CHECK_HR(hr, D3D_OK);
  if (FAILED(hr)) goto done_d3d9;

  window = create_test_window();
  CHECK_TRUE(window != NULL);
  if (!window) goto done_d3d9;

  pp = default_fullscreen_present_parameters(window, &mode);
  pp.BackBufferWidth = monitor_info.rcMonitor.right - monitor_info.rcMonitor.left;
  pp.BackBufferHeight = monitor_info.rcMonitor.bottom - monitor_info.rcMonitor.top;

  hr = IDirect3D9_CreateDevice(d3d9, D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, window,
                               D3DCREATE_SOFTWARE_VERTEXPROCESSING, &pp, &device);
  if (FAILED(hr)) {
    skip_current_test("fullscreen CreateDevice failed");
    goto done_window;
  }

  pump_window_messages();
  ret = GetWindowRect(window, &window_rect);
  CHECK_TRUE(ret);
  if (ret) CHECK_TRUE(EqualRect(&window_rect, &monitor_info.rcMonitor));

  ret =
      SetWindowPos(window, NULL, monitor_info.rcMonitor.left + 11, monitor_info.rcMonitor.top + 13,
                   0, 0, SWP_NOZORDER | SWP_NOSIZE | SWP_NOACTIVATE);
  CHECK_TRUE(ret);

  hr = IDirect3DDevice9_Reset(device, &pp);
  CHECK_HR(hr, D3D_OK);
  if (SUCCEEDED(hr)) {
    pump_window_messages();
    ret = GetWindowRect(window, &window_rect);
    CHECK_TRUE(ret);
    if (ret) CHECK_TRUE(EqualRect(&window_rect, &monitor_info.rcMonitor));
  }

  IDirect3DDevice9_Release(device);

done_window:
  DestroyWindow(window);
done_d3d9:
  IDirect3D9_Release(d3d9);
}

/*
 * Wine provenance: dlls/d3d9/tests/device.c
 * function: test_swapchain_parameters()
 * commit: 6e073d28dee3af7f4c965daec94644e0f9f92727
 */
void test_present_parameter_normalization(const struct d3d9_api* api) {
  IDirect3DSwapChain9* swapchain = NULL;
  IDirect3DDevice9* device = NULL;
  D3DPRESENT_PARAMETERS actual;
  D3DPRESENT_PARAMETERS pp;
  IDirect3D9* d3d9;
  HWND window;
  HRESULT hr;

  d3d9 = api->create9(D3D_SDK_VERSION);
  if (!d3d9) {
    skip_current_test("Direct3DCreate9 returned NULL");
    return;
  }

  window = create_test_window();
  CHECK_TRUE(window != NULL);
  if (!window) goto done_d3d9;

  pp = default_present_parameters(window);
  pp.BackBufferCount = 0;
  pp.SwapEffect = D3DSWAPEFFECT_COPY;
  pp.PresentationInterval = D3DPRESENT_INTERVAL_IMMEDIATE;

  hr = IDirect3D9_CreateDevice(d3d9, D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, window,
                               D3DCREATE_SOFTWARE_VERTEXPROCESSING, &pp, &device);
  CHECK_HR(hr, D3D_OK);
  if (FAILED(hr)) goto done_window;

  hr = IDirect3DDevice9_GetSwapChain(device, 0, &swapchain);
  CHECK_HR(hr, D3D_OK);
  if (SUCCEEDED(hr)) {
    memset(&actual, 0xcc, sizeof(actual));
    hr = IDirect3DSwapChain9_GetPresentParameters(swapchain, &actual);
    CHECK_HR(hr, D3D_OK);
    if (SUCCEEDED(hr)) {
      CHECK_TRUE(actual.hDeviceWindow == window);
      CHECK_TRUE(actual.Windowed == TRUE);
      CHECK_TRUE(actual.SwapEffect == D3DSWAPEFFECT_COPY);
      CHECK_TRUE(actual.BackBufferCount == 1);
      CHECK_TRUE(actual.PresentationInterval == D3DPRESENT_INTERVAL_IMMEDIATE);
    }
    IDirect3DSwapChain9_Release(swapchain);
  }

  IDirect3DDevice9_Release(device);

done_window:
  DestroyWindow(window);
done_d3d9:
  IDirect3D9_Release(d3d9);
}

/*
 * Wine provenance: dlls/d3d9/tests/device.c
 * function: test_swapchain_parameters()
 * commit: 6e073d28dee3af7f4c965daec94644e0f9f92727
 */
void test_swapchain_backbuffer_getter_policy(const struct d3d9_api* api) {
  IDirect3DSurface9* backbuffer = NULL;
  IDirect3DSurface9* typed = NULL;
  IDirect3DSwapChain9* swapchain = NULL;
  IDirect3DSwapChain9* missing = NULL;
  IDirect3DDevice9* device = NULL;
  D3DPRESENT_PARAMETERS actual;
  IDirect3D9* d3d9;
  HWND window;
  HRESULT hr;

  d3d9 = api->create9(D3D_SDK_VERSION);
  if (!d3d9) {
    skip_current_test("Direct3DCreate9 returned NULL");
    return;
  }

  window = create_test_window();
  CHECK_TRUE(window != NULL);
  if (!window) goto done_d3d9;

  device = create_base_device(d3d9, window);
  if (!device) goto done_window;

  hr = IDirect3DDevice9_GetSwapChain(device, 0, &swapchain);
  CHECK_HR(hr, D3D_OK);
  if (FAILED(hr)) goto done_device;

  memset(&actual, 0xcc, sizeof(actual));
  hr = IDirect3DSwapChain9_GetPresentParameters(swapchain, &actual);
  CHECK_HR(hr, D3D_OK);
  if (SUCCEEDED(hr)) CHECK_TRUE(actual.BackBufferCount == 1);

  CHECK_HR(IDirect3DSwapChain9_GetBackBuffer(swapchain, 0, D3DBACKBUFFER_TYPE_MONO, NULL),
           D3DERR_INVALIDCALL);

  backbuffer = (IDirect3DSurface9*)0xdeadbeef;
  hr = IDirect3DDevice9_GetBackBuffer(device, 1, 0, D3DBACKBUFFER_TYPE_MONO, &backbuffer);
  CHECK_HR(hr, D3DERR_INVALIDCALL);
  CHECK_TRUE(backbuffer == NULL);

  backbuffer = (IDirect3DSurface9*)0xdeadbeef;
  hr = IDirect3DDevice9_GetBackBuffer(device, 0, 1, D3DBACKBUFFER_TYPE_MONO, &backbuffer);
  CHECK_HR(hr, D3DERR_INVALIDCALL);
  CHECK_TRUE(backbuffer == NULL);

  backbuffer = NULL;
  hr = IDirect3DSwapChain9_GetBackBuffer(swapchain, 0, D3DBACKBUFFER_TYPE_MONO, &backbuffer);
  CHECK_HR(hr, D3D_OK);
  CHECK_TRUE(backbuffer != NULL);
  if (!backbuffer) goto done_swapchain;

  typed = NULL;
  hr = IDirect3DSwapChain9_GetBackBuffer(swapchain, 0, D3DBACKBUFFER_TYPE_LEFT, &typed);
  CHECK_HR(hr, D3D_OK);
  CHECK_TRUE(typed == backbuffer);
  if (typed) IDirect3DSurface9_Release(typed);

  typed = NULL;
  hr = IDirect3DSwapChain9_GetBackBuffer(swapchain, 0, D3DBACKBUFFER_TYPE_RIGHT, &typed);
  CHECK_HR(hr, D3D_OK);
  CHECK_TRUE(typed == backbuffer);
  if (typed) IDirect3DSurface9_Release(typed);

  typed = NULL;
  hr = IDirect3DSwapChain9_GetBackBuffer(swapchain, 0, (D3DBACKBUFFER_TYPE)0xdeadbeef, &typed);
  CHECK_HR(hr, D3D_OK);
  CHECK_TRUE(typed == backbuffer);
  if (typed) IDirect3DSurface9_Release(typed);

  typed = NULL;
  hr = IDirect3DDevice9_GetBackBuffer(device, 0, 0, D3DBACKBUFFER_TYPE_LEFT, &typed);
  CHECK_HR(hr, D3D_OK);
  CHECK_TRUE(typed == backbuffer);
  if (typed) IDirect3DSurface9_Release(typed);

  typed = NULL;
  hr = IDirect3DDevice9_GetBackBuffer(device, 0, 0, (D3DBACKBUFFER_TYPE)0xdeadbeef, &typed);
  CHECK_HR(hr, D3D_OK);
  CHECK_TRUE(typed == backbuffer);
  if (typed) IDirect3DSurface9_Release(typed);

  missing = (IDirect3DSwapChain9*)0xdeadbeef;
  hr = IDirect3DDevice9_GetSwapChain(device, 1, &missing);
  CHECK_HR(hr, D3DERR_INVALIDCALL);
  CHECK_TRUE(missing == NULL);

done_swapchain:
  if (backbuffer) IDirect3DSurface9_Release(backbuffer);
  IDirect3DSwapChain9_Release(swapchain);
done_device:
  IDirect3DDevice9_Release(device);
done_window:
  DestroyWindow(window);
done_d3d9:
  IDirect3D9_Release(d3d9);
}

/*
 * Wine provenance: dlls/d3d9/tests/device.c
 * function: test_swapchain_parameters()
 * commit: 6e073d28dee3af7f4c965daec94644e0f9f92727
 */
void test_additional_swapchain_backbuffer_bounds(const struct d3d9_api* api) {
  IDirect3DSwapChain9* swapchain0 = NULL;
  IDirect3DSwapChain9* swapchain1 = NULL;
  IDirect3DSwapChain9* swapchain2 = NULL;
  IDirect3DDevice9* device = NULL;
  IDirect3DSurface9* backbuffer;
  D3DPRESENT_PARAMETERS pp;
  D3DPRESENT_PARAMETERS actual;
  IDirect3D9* d3d9;
  HWND window;
  HRESULT hr;

  d3d9 = api->create9(D3D_SDK_VERSION);
  if (!d3d9) {
    skip_current_test("Direct3DCreate9 returned NULL");
    return;
  }

  window = create_test_window();
  CHECK_TRUE(window != NULL);
  if (!window) goto done_d3d9;

  device = create_base_device(d3d9, window);
  if (!device) goto done_window;

  pp = default_present_parameters(window);
  pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
  pp.BackBufferFormat = D3DFMT_A8R8G8B8;
  pp.BackBufferCount = 0;
  hr = IDirect3DDevice9_CreateAdditionalSwapChain(device, &pp, &swapchain0);
  CHECK_HR(hr, D3D_OK);
  if (SUCCEEDED(hr)) {
    CHECK_TRUE(pp.BackBufferCount == 1);
    CHECK_TRUE(pp.hDeviceWindow == NULL);

    backbuffer = NULL;
    hr = IDirect3DSwapChain9_GetBackBuffer(swapchain0, 0, D3DBACKBUFFER_TYPE_MONO, &backbuffer);
    CHECK_HR(hr, D3D_OK);
    CHECK_TRUE(backbuffer != NULL);
    if (backbuffer) IDirect3DSurface9_Release(backbuffer);

    backbuffer = (IDirect3DSurface9*)0xdeadbeef;
    hr = IDirect3DSwapChain9_GetBackBuffer(swapchain0, 1, D3DBACKBUFFER_TYPE_MONO, &backbuffer);
    CHECK_HR(hr, D3DERR_INVALIDCALL);
    CHECK_TRUE(backbuffer == (IDirect3DSurface9*)0xdeadbeef);
  }

  pp = default_present_parameters(window);
  pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
  pp.BackBufferFormat = D3DFMT_A8R8G8B8;
  pp.BackBufferCount = 1;
  pp.hDeviceWindow = NULL;
  hr = IDirect3DDevice9_CreateAdditionalSwapChain(device, &pp, &swapchain1);
  CHECK_HR(hr, D3D_OK);
  if (SUCCEEDED(hr)) {
    memset(&actual, 0xcc, sizeof(actual));
    hr = IDirect3DSwapChain9_GetPresentParameters(swapchain1, &actual);
    CHECK_HR(hr, D3D_OK);
    if (SUCCEEDED(hr)) CHECK_TRUE(actual.hDeviceWindow == window);

    backbuffer = NULL;
    hr = IDirect3DSwapChain9_GetBackBuffer(swapchain1, 0, D3DBACKBUFFER_TYPE_MONO, &backbuffer);
    CHECK_HR(hr, D3D_OK);
    CHECK_TRUE(backbuffer != NULL);
    if (backbuffer) IDirect3DSurface9_Release(backbuffer);

    backbuffer = (IDirect3DSurface9*)0xdeadbeef;
    hr = IDirect3DSwapChain9_GetBackBuffer(swapchain1, 1, D3DBACKBUFFER_TYPE_MONO, &backbuffer);
    CHECK_HR(hr, D3DERR_INVALIDCALL);
    CHECK_TRUE(backbuffer == (IDirect3DSurface9*)0xdeadbeef);
  }

  pp = default_present_parameters(window);
  pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
  pp.BackBufferFormat = D3DFMT_A8R8G8B8;
  pp.BackBufferCount = 2;
  hr = IDirect3DDevice9_CreateAdditionalSwapChain(device, &pp, &swapchain2);
  CHECK_HR(hr, D3D_OK);
  if (SUCCEEDED(hr)) {
    UINT i;

    for (i = 0; i < 2; ++i) {
      backbuffer = NULL;
      hr = IDirect3DSwapChain9_GetBackBuffer(swapchain2, i, D3DBACKBUFFER_TYPE_MONO, &backbuffer);
      CHECK_HR(hr, D3D_OK);
      CHECK_TRUE(backbuffer != NULL);
      if (backbuffer) IDirect3DSurface9_Release(backbuffer);
    }

    backbuffer = (IDirect3DSurface9*)0xdeadbeef;
    hr = IDirect3DSwapChain9_GetBackBuffer(swapchain2, 2, D3DBACKBUFFER_TYPE_MONO, &backbuffer);
    CHECK_HR(hr, D3DERR_INVALIDCALL);
    CHECK_TRUE(backbuffer == (IDirect3DSurface9*)0xdeadbeef);
  }

  if (swapchain2) IDirect3DSwapChain9_Release(swapchain2);
  if (swapchain1) IDirect3DSwapChain9_Release(swapchain1);
  if (swapchain0) IDirect3DSwapChain9_Release(swapchain0);
  IDirect3DDevice9_Release(device);

done_window:
  DestroyWindow(window);
done_d3d9:
  IDirect3D9_Release(d3d9);
}

/* Wine d3d9ex.c: display mode Ex validates Size and honors filter shape. */
void test_display_mode_ex_size_filter_smoke(const struct d3d9_api* api) {
  IDirect3D9Ex* d3d9ex;
  IDirect3D9* d3d9 = NULL;
  D3DDISPLAYMODE mode;
  D3DDISPLAYMODEEX mode_ex;
  D3DDISPLAYMODEFILTER filter;
  D3DDISPLAYROTATION rotation = (D3DDISPLAYROTATION)0xdeadbeef;
  UINT adapter_count;
  UINT mode_count;
  HRESULT hr;

  d3d9ex = create_d3d9ex(api);
  if (!d3d9ex) return;

  adapter_count = IDirect3D9Ex_GetAdapterCount(d3d9ex);
  if (!adapter_count) {
    skip_current_test("no adapters available");
    goto done;
  }

  memset(&mode_ex, 0, sizeof(mode_ex));
  hr = IDirect3D9Ex_GetAdapterDisplayModeEx(d3d9ex, D3DADAPTER_DEFAULT, &mode_ex, &rotation);
  CHECK_HR(hr, D3DERR_INVALIDCALL);

  memset(&mode_ex, 0, sizeof(mode_ex));
  mode_ex.Size = sizeof(mode_ex);
  hr = IDirect3D9Ex_GetAdapterDisplayModeEx(d3d9ex, adapter_count + 1, &mode_ex, &rotation);
  CHECK_HR(hr, D3DERR_INVALIDCALL);

  memset(&mode_ex, 0, sizeof(mode_ex));
  mode_ex.Size = sizeof(mode_ex);
  hr = IDirect3D9Ex_GetAdapterDisplayModeEx(d3d9ex, D3DADAPTER_DEFAULT, &mode_ex, &rotation);
  CHECK_SUCCEEDED(hr);
  if (FAILED(hr)) goto done;

  hr = IDirect3D9Ex_QueryInterface(d3d9ex, &IID_IDirect3D9, (void**)&d3d9);
  CHECK_HR(hr, S_OK);
  if (FAILED(hr)) goto done;

  memset(&mode, 0, sizeof(mode));
  hr = IDirect3D9_GetAdapterDisplayMode(d3d9, D3DADAPTER_DEFAULT, &mode);
  CHECK_SUCCEEDED(hr);
  if (SUCCEEDED(hr)) {
    CHECK_TRUE(mode_ex.Size == sizeof(mode_ex));
    CHECK_TRUE(mode_ex.Width == mode.Width);
    CHECK_TRUE(mode_ex.Height == mode.Height);
    CHECK_TRUE(mode_ex.RefreshRate == mode.RefreshRate);
    CHECK_TRUE(mode_ex.Format == mode.Format);
    CHECK_TRUE(mode_ex.ScanLineOrdering != 0);
  }

  memset(&filter, 0, sizeof(filter));
  filter.Size = sizeof(filter);
  filter.Format = mode_ex.Format;
  mode_count = IDirect3D9Ex_GetAdapterModeCountEx(d3d9ex, D3DADAPTER_DEFAULT, &filter);
  CHECK_TRUE(mode_count > 0);

  if (mode_count > 0) {
    memset(&mode_ex, 0, sizeof(mode_ex));
    mode_ex.Size = sizeof(mode_ex);
    hr = IDirect3D9Ex_EnumAdapterModesEx(d3d9ex, D3DADAPTER_DEFAULT, &filter, 0, &mode_ex);
    CHECK_SUCCEEDED(hr);
    if (SUCCEEDED(hr)) {
      CHECK_TRUE(mode_ex.Size == sizeof(mode_ex));
      CHECK_TRUE(mode_ex.Format == filter.Format);
    }
  }

done:
  if (d3d9) IDirect3D9_Release(d3d9);
  IDirect3D9Ex_Release(d3d9ex);
}

/*
 * Wine provenance: dlls/d3d9/tests/d3d9ex.c
 * functions: test_get_adapter_luid(), test_get_adapter_displaymode_ex()
 * commit: 6e073d28dee3af7f4c965daec94644e0f9f92727
 */
void test_ex_adapter_luid_display_mode(const struct d3d9_api* api) {
  D3DDISPLAYROTATION rotation = (D3DDISPLAYROTATION)0xdeadbeef;
  IDirect3D9Ex* d3d9ex;
  IDirect3D9* d3d9 = NULL;
  D3DDISPLAYMODEEX mode_ex;
  D3DDISPLAYMODE mode;
  UINT adapter_count;
  LUID luid_a;
  LUID luid_b;
  HRESULT hr;

  d3d9ex = create_d3d9ex(api);
  if (!d3d9ex) return;

  adapter_count = IDirect3D9Ex_GetAdapterCount(d3d9ex);
  if (!adapter_count) {
    skip_current_test("no adapters available");
    goto done;
  }

  memset(&luid_a, 0xcc, sizeof(luid_a));
  CHECK_HR(IDirect3D9Ex_GetAdapterLUID(d3d9ex, D3DADAPTER_DEFAULT, &luid_a), D3D_OK);
  memset(&luid_b, 0, sizeof(luid_b));
  CHECK_HR(IDirect3D9Ex_GetAdapterLUID(d3d9ex, D3DADAPTER_DEFAULT, &luid_b), D3D_OK);
  CHECK_TRUE(luid_a.LowPart == luid_b.LowPart);
  CHECK_TRUE(luid_a.HighPart == luid_b.HighPart);
  CHECK_HR(IDirect3D9Ex_GetAdapterLUID(d3d9ex, adapter_count, &luid_b), D3DERR_INVALIDCALL);
  CHECK_HR(IDirect3D9Ex_GetAdapterLUID(d3d9ex, D3DADAPTER_DEFAULT, NULL), D3DERR_INVALIDCALL);

  memset(&mode_ex, 0, sizeof(mode_ex));
  mode_ex.Size = sizeof(mode_ex);
  hr = IDirect3D9Ex_GetAdapterDisplayModeEx(d3d9ex, D3DADAPTER_DEFAULT, &mode_ex, &rotation);
  CHECK_HR(hr, D3D_OK);
  if (FAILED(hr)) goto done;

  hr = IDirect3D9Ex_QueryInterface(d3d9ex, &IID_IDirect3D9, (void**)&d3d9);
  CHECK_HR(hr, S_OK);
  if (FAILED(hr)) goto done;

  memset(&mode, 0, sizeof(mode));
  hr = IDirect3D9_GetAdapterDisplayMode(d3d9, D3DADAPTER_DEFAULT, &mode);
  CHECK_HR(hr, D3D_OK);
  if (SUCCEEDED(hr)) {
    CHECK_TRUE(mode_ex.Width == mode.Width);
    CHECK_TRUE(mode_ex.Height == mode.Height);
    CHECK_TRUE(mode_ex.RefreshRate == mode.RefreshRate);
    CHECK_TRUE(mode_ex.Format == mode.Format);
  }
  CHECK_TRUE(rotation != (D3DDISPLAYROTATION)0xdeadbeef);

  memset(&mode_ex, 0, sizeof(mode_ex));
  CHECK_HR(IDirect3D9Ex_GetAdapterDisplayModeEx(d3d9ex, D3DADAPTER_DEFAULT, &mode_ex, &rotation),
           D3DERR_INVALIDCALL);
  mode_ex.Size = sizeof(mode_ex);
  CHECK_HR(IDirect3D9Ex_GetAdapterDisplayModeEx(d3d9ex, adapter_count, &mode_ex, &rotation),
           D3DERR_INVALIDCALL);

done:
  if (d3d9) IDirect3D9_Release(d3d9);
  IDirect3D9Ex_Release(d3d9ex);
}

/*
 * Wine provenance: dlls/d3d9/tests/d3d9ex.c
 * function: test_get_adapter_displaymode_ex()
 * commit: 6e073d28dee3af7f4c965daec94644e0f9f92727
 */
void test_ex_adapter_display_mode_null_rotation(const struct d3d9_api* api) {
  IDirect3D9Ex* d3d9ex;
  IDirect3D9* d3d9 = NULL;
  D3DDISPLAYMODEEX mode_ex;
  D3DDISPLAYMODE mode;
  UINT adapter_count;
  HRESULT hr;

  d3d9ex = create_d3d9ex(api);
  if (!d3d9ex) return;

  adapter_count = IDirect3D9Ex_GetAdapterCount(d3d9ex);
  if (!adapter_count) {
    skip_current_test("no adapters available");
    goto done;
  }

  hr = IDirect3D9Ex_QueryInterface(d3d9ex, &IID_IDirect3D9, (void**)&d3d9);
  CHECK_HR(hr, S_OK);
  if (FAILED(hr)) goto done;

  memset(&mode, 0, sizeof(mode));
  hr = IDirect3D9_GetAdapterDisplayMode(d3d9, D3DADAPTER_DEFAULT, &mode);
  CHECK_HR(hr, D3D_OK);
  if (FAILED(hr)) goto done;

  memset(&mode_ex, 0, sizeof(mode_ex));
  mode_ex.Size = sizeof(mode_ex);
  hr = IDirect3D9Ex_GetAdapterDisplayModeEx(d3d9ex, D3DADAPTER_DEFAULT, &mode_ex, NULL);
  CHECK_HR(hr, D3D_OK);
  if (SUCCEEDED(hr)) {
    CHECK_TRUE(mode_ex.Size == sizeof(mode_ex));
    CHECK_TRUE(mode_ex.Width == mode.Width);
    CHECK_TRUE(mode_ex.Height == mode.Height);
    CHECK_TRUE(mode_ex.RefreshRate == mode.RefreshRate);
    CHECK_TRUE(mode_ex.Format == mode.Format);
    CHECK_TRUE(mode_ex.ScanLineOrdering != 0);
  }

done:
  if (d3d9) IDirect3D9_Release(d3d9);
  IDirect3D9Ex_Release(d3d9ex);
}

/*
 * Wine provenance: dlls/d3d9/tests/d3d9ex.c
 * function: test_reset_ex()
 * commit: 6e073d28dee3af7f4c965daec94644e0f9f92727
 */
void test_ex_adapter_mode_enum_bounds(const struct d3d9_api* api) {
  D3DDISPLAYMODEFILTER filter;
  D3DDISPLAYMODEEX current;
  D3DDISPLAYMODEEX mode;
  IDirect3D9Ex* d3d9ex;
  UINT adapter_count;
  UINT mode_count;
  HRESULT hr;

  d3d9ex = create_d3d9ex(api);
  if (!d3d9ex) return;

  adapter_count = IDirect3D9Ex_GetAdapterCount(d3d9ex);
  if (!adapter_count) {
    skip_current_test("no adapters available");
    goto done;
  }

  memset(&current, 0, sizeof(current));
  current.Size = sizeof(current);
  hr = IDirect3D9Ex_GetAdapterDisplayModeEx(d3d9ex, D3DADAPTER_DEFAULT, &current, NULL);
  CHECK_HR(hr, D3D_OK);
  if (FAILED(hr)) goto done;

  memset(&filter, 0, sizeof(filter));
  filter.Size = sizeof(filter);
  filter.Format = current.Format;
  mode_count = IDirect3D9Ex_GetAdapterModeCountEx(d3d9ex, D3DADAPTER_DEFAULT, &filter);
  CHECK_TRUE(mode_count > 0);
  CHECK_TRUE(IDirect3D9Ex_GetAdapterModeCountEx(d3d9ex, adapter_count, &filter) == 0);
  if (!mode_count) goto done;

  memset(&mode, 0, sizeof(mode));
  mode.Size = sizeof(mode);
  hr = IDirect3D9Ex_EnumAdapterModesEx(d3d9ex, D3DADAPTER_DEFAULT, &filter, 0, &mode);
  CHECK_HR(hr, D3D_OK);
  if (SUCCEEDED(hr)) {
    CHECK_TRUE(mode.Size == sizeof(mode));
    CHECK_TRUE(mode.Width > 0);
    CHECK_TRUE(mode.Height > 0);
    CHECK_TRUE(mode.Format == filter.Format);
    CHECK_TRUE(mode.ScanLineOrdering != 0);
  }

  memset(&mode, 0, sizeof(mode));
  mode.Size = sizeof(mode);
  CHECK_HR(IDirect3D9Ex_EnumAdapterModesEx(d3d9ex, D3DADAPTER_DEFAULT, &filter, mode_count, &mode),
           D3DERR_INVALIDCALL);

  memset(&mode, 0, sizeof(mode));
  mode.Size = sizeof(mode);
  CHECK_HR(IDirect3D9Ex_EnumAdapterModesEx(d3d9ex, adapter_count, &filter, 0, &mode),
           D3DERR_INVALIDCALL);

done:
  IDirect3D9Ex_Release(d3d9ex);
}

/*
 * Wine provenance: dlls/d3d9/tests/d3d9ex.c
 * function: test_swapchain_get_displaymode_ex()
 * commit: 6e073d28dee3af7f4c965daec94644e0f9f92727
 */
void test_ex_swapchain_display_mode(const struct d3d9_api* api) {
  IDirect3DSwapChain9Ex* swapchain_ex = NULL;
  D3DDISPLAYROTATION rotation;
  IDirect3DSwapChain9* swapchain = NULL;
  IDirect3DDevice9Ex* device = NULL;
  D3DDISPLAYMODEEX mode_ex;
  IDirect3D9Ex* d3d9ex;
  HWND window;
  HRESULT hr;

  d3d9ex = create_d3d9ex(api);
  if (!d3d9ex) return;

  window = create_test_window();
  CHECK_TRUE(window != NULL);
  if (!window) goto done_d3d9;

  device = create_ex_device(d3d9ex, window);
  if (!device) goto done_window;

  memset(&mode_ex, 0, sizeof(mode_ex));
  CHECK_HR(IDirect3DDevice9Ex_GetDisplayModeEx(device, 0, &mode_ex, &rotation), D3DERR_INVALIDCALL);

  memset(&mode_ex, 0, sizeof(mode_ex));
  mode_ex.Size = sizeof(mode_ex);
  rotation = (D3DDISPLAYROTATION)0xdeadbeef;
  hr = IDirect3DDevice9Ex_GetDisplayModeEx(device, 0, &mode_ex, &rotation);
  CHECK_HR(hr, D3D_OK);
  if (SUCCEEDED(hr)) {
    CHECK_TRUE(mode_ex.Width > 0);
    CHECK_TRUE(mode_ex.Height > 0);
    CHECK_TRUE(mode_ex.Format != D3DFMT_UNKNOWN);
    CHECK_TRUE(rotation != (D3DDISPLAYROTATION)0xdeadbeef);
  }

  CHECK_HR(IDirect3DDevice9Ex_GetDisplayModeEx(device, 1, &mode_ex, &rotation), D3DERR_INVALIDCALL);

  hr = IDirect3DDevice9Ex_GetSwapChain(device, 0, &swapchain);
  CHECK_HR(hr, D3D_OK);
  if (FAILED(hr)) goto done_device;

  hr = IDirect3DSwapChain9_QueryInterface(swapchain, &IID_IDirect3DSwapChain9Ex,
                                          (void**)&swapchain_ex);
  CHECK_HR(hr, S_OK);
  if (FAILED(hr)) goto done_device;

  memset(&mode_ex, 0, sizeof(mode_ex));
  CHECK_HR(IDirect3DSwapChain9Ex_GetDisplayModeEx(swapchain_ex, &mode_ex, &rotation),
           D3DERR_INVALIDCALL);

  memset(&mode_ex, 0, sizeof(mode_ex));
  mode_ex.Size = sizeof(mode_ex);
  rotation = (D3DDISPLAYROTATION)0xdeadbeef;
  hr = IDirect3DSwapChain9Ex_GetDisplayModeEx(swapchain_ex, &mode_ex, &rotation);
  CHECK_HR(hr, D3D_OK);
  if (SUCCEEDED(hr)) {
    CHECK_TRUE(mode_ex.Width > 0);
    CHECK_TRUE(mode_ex.Height > 0);
    CHECK_TRUE(mode_ex.Format != D3DFMT_UNKNOWN);
    CHECK_TRUE(rotation != (D3DDISPLAYROTATION)0xdeadbeef);
  }

done_device:
  if (swapchain_ex) IDirect3DSwapChain9Ex_Release(swapchain_ex);
  if (swapchain) IDirect3DSwapChain9_Release(swapchain);
  IDirect3DDevice9Ex_Release(device);
done_window:
  DestroyWindow(window);
done_d3d9:
  IDirect3D9Ex_Release(d3d9ex);
}

/*
 * Wine provenance: dlls/d3d9/tests/d3d9ex.c
 * function: test_swapchain_get_displaymode_ex()
 * commit: 6e073d28dee3af7f4c965daec94644e0f9f92727
 */
void test_ex_swapchain_display_mode_null_rotation(const struct d3d9_api* api) {
  IDirect3DSwapChain9Ex* swapchain_ex = NULL;
  IDirect3DSwapChain9* swapchain = NULL;
  IDirect3DDevice9Ex* device = NULL;
  D3DDISPLAYMODEEX mode_ex;
  D3DDISPLAYMODE mode;
  IDirect3D9Ex* d3d9ex;
  HWND window;
  HRESULT hr;

  d3d9ex = create_d3d9ex(api);
  if (!d3d9ex) return;

  window = create_test_window();
  CHECK_TRUE(window != NULL);
  if (!window) goto done_d3d9;

  device = create_ex_device(d3d9ex, window);
  if (!device) goto done_window;

  memset(&mode, 0, sizeof(mode));
  hr = IDirect3DDevice9Ex_GetDisplayMode(device, 0, &mode);
  CHECK_HR(hr, D3D_OK);
  if (FAILED(hr)) goto done_device;

  memset(&mode_ex, 0, sizeof(mode_ex));
  mode_ex.Size = sizeof(mode_ex);
  hr = IDirect3DDevice9Ex_GetDisplayModeEx(device, 0, &mode_ex, NULL);
  CHECK_HR(hr, D3D_OK);
  if (SUCCEEDED(hr)) {
    CHECK_TRUE(mode_ex.Size == sizeof(mode_ex));
    CHECK_TRUE(mode_ex.Width == mode.Width);
    CHECK_TRUE(mode_ex.Height == mode.Height);
    CHECK_TRUE(mode_ex.RefreshRate == mode.RefreshRate);
    CHECK_TRUE(mode_ex.Format == mode.Format);
    CHECK_TRUE(mode_ex.ScanLineOrdering != 0);
  }

  hr = IDirect3DDevice9Ex_GetSwapChain(device, 0, &swapchain);
  CHECK_HR(hr, D3D_OK);
  if (FAILED(hr)) goto done_device;

  hr = IDirect3DSwapChain9_QueryInterface(swapchain, &IID_IDirect3DSwapChain9Ex,
                                          (void**)&swapchain_ex);
  CHECK_HR(hr, S_OK);
  if (FAILED(hr)) goto done_device;

  memset(&mode, 0, sizeof(mode));
  hr = IDirect3DSwapChain9Ex_GetDisplayMode(swapchain_ex, &mode);
  CHECK_HR(hr, D3D_OK);
  if (FAILED(hr)) goto done_device;

  memset(&mode_ex, 0, sizeof(mode_ex));
  mode_ex.Size = sizeof(mode_ex);
  hr = IDirect3DSwapChain9Ex_GetDisplayModeEx(swapchain_ex, &mode_ex, NULL);
  CHECK_HR(hr, D3D_OK);
  if (SUCCEEDED(hr)) {
    CHECK_TRUE(mode_ex.Size == sizeof(mode_ex));
    CHECK_TRUE(mode_ex.Width == mode.Width);
    CHECK_TRUE(mode_ex.Height == mode.Height);
    CHECK_TRUE(mode_ex.RefreshRate == mode.RefreshRate);
    CHECK_TRUE(mode_ex.Format == mode.Format);
    CHECK_TRUE(mode_ex.ScanLineOrdering != 0);
  }

done_device:
  if (swapchain_ex) IDirect3DSwapChain9Ex_Release(swapchain_ex);
  if (swapchain) IDirect3DSwapChain9_Release(swapchain);
  IDirect3DDevice9Ex_Release(device);
done_window:
  DestroyWindow(window);
done_d3d9:
  IDirect3D9Ex_Release(d3d9ex);
}

/*
 * Wine provenance: dlls/d3d9/tests/d3d9ex.c
 * function: test_frame_latency()
 * commit: 6e073d28dee3af7f4c965daec94644e0f9f92727
 */
void test_ex_frame_latency_state(const struct d3d9_api* api) {
  IDirect3DDevice9Ex* device = NULL;
  IDirect3D9Ex* d3d9ex;
  UINT latency;
  HWND window;
  HRESULT hr;

  d3d9ex = create_d3d9ex(api);
  if (!d3d9ex) return;

  window = create_test_window();
  CHECK_TRUE(window != NULL);
  if (!window) goto done_d3d9;

  device = create_ex_device(d3d9ex, window);
  if (!device) goto done_window;

  latency = 0xdeadbeef;
  hr = IDirect3DDevice9Ex_GetMaximumFrameLatency(device, &latency);
  CHECK_HR(hr, D3D_OK);
  if (SUCCEEDED(hr)) CHECK_TRUE(latency == 3);

  CHECK_HR(IDirect3DDevice9Ex_GetMaximumFrameLatency(device, NULL), D3DERR_INVALIDCALL);
  CHECK_HR(IDirect3DDevice9Ex_SetMaximumFrameLatency(device, 31), D3DERR_INVALIDCALL);

  CHECK_HR(IDirect3DDevice9Ex_SetMaximumFrameLatency(device, 1), D3D_OK);
  latency = 0;
  hr = IDirect3DDevice9Ex_GetMaximumFrameLatency(device, &latency);
  CHECK_HR(hr, D3D_OK);
  CHECK_TRUE(latency == 1);

  /* Wine dlls/d3d9/tests/d3d9ex.c:4211-4216: latency 0 resets to default (3). */
  CHECK_HR(IDirect3DDevice9Ex_SetMaximumFrameLatency(device, 0), D3D_OK);
  latency = 0xdeadbeef;
  hr = IDirect3DDevice9Ex_GetMaximumFrameLatency(device, &latency);
  CHECK_HR(hr, D3D_OK);
  CHECK_TRUE(latency == 3);

  IDirect3DDevice9Ex_Release(device);

done_window:
  DestroyWindow(window);
done_d3d9:
  IDirect3D9Ex_Release(d3d9ex);
}

/*
 * Wine provenance: dlls/d3d9/tests/device.c
 * function: test_lockable_backbuffer()
 * commit: 6e073d28dee3af7f4c965daec94644e0f9f92727
 */
void test_lockable_backbuffer_lock_policy(const struct d3d9_api* api) {
  IDirect3DSurface9* backbuffer = NULL;
  IDirect3DDevice9* device = NULL;
  D3DPRESENT_PARAMETERS pp;
  D3DLOCKED_RECT locked;
  IDirect3D9* d3d9;
  HWND window;
  HRESULT hr;

  d3d9 = api->create9(D3D_SDK_VERSION);
  if (!d3d9) {
    skip_current_test("Direct3DCreate9 returned NULL");
    return;
  }

  window = create_test_window();
  CHECK_TRUE(window != NULL);
  if (!window) goto done_d3d9;

  pp = default_present_parameters(window);
  pp.Flags = D3DPRESENTFLAG_LOCKABLE_BACKBUFFER;
  hr = IDirect3D9_CreateDevice(d3d9, D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, window,
                               D3DCREATE_SOFTWARE_VERTEXPROCESSING, &pp, &device);
  CHECK_HR(hr, D3D_OK);
  if (FAILED(hr)) goto done_window;

  hr = IDirect3DDevice9_GetBackBuffer(device, 0, 0, D3DBACKBUFFER_TYPE_MONO, &backbuffer);
  CHECK_HR(hr, D3D_OK);
  if (SUCCEEDED(hr)) {
    memset(&locked, 0xcc, sizeof(locked));
    hr = IDirect3DSurface9_LockRect(backbuffer, &locked, NULL, D3DLOCK_READONLY);
    CHECK_HR(hr, D3D_OK);
    if (SUCCEEDED(hr)) {
      CHECK_TRUE(locked.pBits != NULL);
      CHECK_TRUE(locked.Pitch != 0);
      CHECK_HR(IDirect3DSurface9_UnlockRect(backbuffer), D3D_OK);
    }
    IDirect3DSurface9_Release(backbuffer);
    backbuffer = NULL;
  }

  IDirect3DDevice9_Release(device);
  device = NULL;

  pp = default_present_parameters(window);
  hr = IDirect3D9_CreateDevice(d3d9, D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, window,
                               D3DCREATE_SOFTWARE_VERTEXPROCESSING, &pp, &device);
  CHECK_HR(hr, D3D_OK);
  if (FAILED(hr)) goto done_window;

  hr = IDirect3DDevice9_GetBackBuffer(device, 0, 0, D3DBACKBUFFER_TYPE_MONO, &backbuffer);
  CHECK_HR(hr, D3D_OK);
  if (SUCCEEDED(hr)) {
    memset(&locked, 0xcc, sizeof(locked));
    CHECK_HR(IDirect3DSurface9_LockRect(backbuffer, &locked, NULL, D3DLOCK_READONLY),
             D3DERR_INVALIDCALL);
    IDirect3DSurface9_Release(backbuffer);
  }

  IDirect3DDevice9_Release(device);

done_window:
  DestroyWindow(window);
done_d3d9:
  IDirect3D9_Release(d3d9);
}

/*
 * Wine provenance: dlls/d3d9/tests/device.c
 * function: test_lockable_backbuffer()
 * commit: 6e073d28dee3af7f4c965daec94644e0f9f92727
 */
void test_nonlockable_backbuffer_getdc_policy(const struct d3d9_api* api) {
  IDirect3DSurface9* backbuffer = NULL;
  IDirect3DDevice9* device = NULL;
  D3DLOCKED_RECT locked;
  IDirect3D9* d3d9;
  HWND window;
  HRESULT hr;
  HDC dc;

  d3d9 = api->create9(D3D_SDK_VERSION);
  if (!d3d9) {
    skip_current_test("Direct3DCreate9 returned NULL");
    return;
  }

  window = create_test_window();
  CHECK_TRUE(window != NULL);
  if (!window) goto done_d3d9;

  device = create_base_device(d3d9, window);
  if (!device) goto done_window;

  hr = IDirect3DDevice9_GetBackBuffer(device, 0, 0, D3DBACKBUFFER_TYPE_MONO, &backbuffer);
  CHECK_HR(hr, D3D_OK);
  if (SUCCEEDED(hr)) {
    memset(&locked, 0xcc, sizeof(locked));
    CHECK_HR(IDirect3DSurface9_LockRect(backbuffer, &locked, NULL, D3DLOCK_DISCARD),
             D3DERR_INVALIDCALL);

    dc = (HDC)(ULONG_PTR)0xdeadbeef;
    CHECK_HR(IDirect3DSurface9_GetDC(backbuffer, &dc), D3DERR_INVALIDCALL);
    CHECK_TRUE(dc == (HDC)(ULONG_PTR)0xdeadbeef);

    IDirect3DSurface9_Release(backbuffer);
  }

  IDirect3DDevice9_Release(device);

done_window:
  DestroyWindow(window);
done_d3d9:
  IDirect3D9_Release(d3d9);
}

/*
 * Wine provenance: dlls/d3d9/tests/device.c
 * function: test_lockable_backbuffer()
 * commit: 6e073d28dee3af7f4c965daec94644e0f9f92727
 */
void test_reset_lockable_backbuffer_policy(const struct d3d9_api* api) {
  IDirect3DSwapChain9* swapchain = NULL;
  IDirect3DSurface9* backbuffer = NULL;
  IDirect3DDevice9* device = NULL;
  D3DPRESENT_PARAMETERS actual;
  D3DPRESENT_PARAMETERS pp;
  D3DLOCKED_RECT locked;
  IDirect3D9* d3d9;
  HWND window;
  HRESULT hr;

  d3d9 = api->create9(D3D_SDK_VERSION);
  if (!d3d9) {
    skip_current_test("Direct3DCreate9 returned NULL");
    return;
  }

  window = create_test_window();
  CHECK_TRUE(window != NULL);
  if (!window) goto done_d3d9;

  device = create_base_device(d3d9, window);
  if (!device) goto done_window;

  pp = default_present_parameters(window);
  pp.BackBufferFormat = D3DFMT_A8R8G8B8;
  pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
  pp.Flags = D3DPRESENTFLAG_LOCKABLE_BACKBUFFER;

  hr = IDirect3DDevice9_Reset(device, &pp);
  CHECK_HR(hr, D3D_OK);
  if (FAILED(hr)) goto done_device;

  hr = IDirect3DDevice9_GetSwapChain(device, 0, &swapchain);
  CHECK_HR(hr, D3D_OK);
  if (SUCCEEDED(hr)) {
    memset(&actual, 0xcc, sizeof(actual));
    hr = IDirect3DSwapChain9_GetPresentParameters(swapchain, &actual);
    CHECK_HR(hr, D3D_OK);
    if (SUCCEEDED(hr)) {
      CHECK_TRUE((actual.Flags & D3DPRESENTFLAG_LOCKABLE_BACKBUFFER) != 0);
      CHECK_TRUE(actual.SwapEffect == D3DSWAPEFFECT_DISCARD);
    }
    IDirect3DSwapChain9_Release(swapchain);
  }

  hr = IDirect3DDevice9_GetBackBuffer(device, 0, 0, D3DBACKBUFFER_TYPE_MONO, &backbuffer);
  CHECK_HR(hr, D3D_OK);
  if (SUCCEEDED(hr)) {
    memset(&locked, 0xcc, sizeof(locked));
    hr = IDirect3DSurface9_LockRect(backbuffer, &locked, NULL, D3DLOCK_DISCARD);
    CHECK_HR(hr, D3D_OK);
    if (SUCCEEDED(hr)) {
      CHECK_TRUE(locked.pBits != NULL);
      CHECK_TRUE(locked.Pitch != 0);
      CHECK_HR(IDirect3DSurface9_UnlockRect(backbuffer), D3D_OK);
    }
    IDirect3DSurface9_Release(backbuffer);
  }

done_device:
  IDirect3DDevice9_Release(device);
done_window:
  DestroyWindow(window);
done_d3d9:
  IDirect3D9_Release(d3d9);
}

/*
 * Wine provenance: dlls/d3d9/tests/device.c
 * function: test_swapchain_multisample_reset()
 * commit: 6e073d28dee3af7f4c965daec94644e0f9f92727
 */
void test_swapchain_multisample_reset(const struct d3d9_api* api) {
  IDirect3DSwapChain9* swapchain = NULL;
  IDirect3DDevice9* device = NULL;
  D3DPRESENT_PARAMETERS pp;
  DWORD quality_levels = 0;
  IDirect3D9* d3d9;
  HWND window;
  HRESULT hr;

  d3d9 = api->create9(D3D_SDK_VERSION);
  if (!d3d9) {
    skip_current_test("Direct3DCreate9 returned NULL");
    return;
  }

  hr = IDirect3D9_CheckDeviceMultiSampleType(d3d9, D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL,
                                             D3DFMT_A8R8G8B8, TRUE, D3DMULTISAMPLE_2_SAMPLES,
                                             &quality_levels);
  if (hr == D3DERR_NOTAVAILABLE || !quality_levels) {
    skip_current_test("2x multisample A8R8G8B8 swapchains are unavailable");
    goto done_d3d9;
  }
  CHECK_HR(hr, D3D_OK);

  window = create_test_window();
  CHECK_TRUE(window != NULL);
  if (!window) goto done_d3d9;

  pp = default_present_parameters(window);
  pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
  pp.BackBufferFormat = D3DFMT_A8R8G8B8;
  hr = IDirect3D9_CreateDevice(d3d9, D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, window,
                               D3DCREATE_SOFTWARE_VERTEXPROCESSING, &pp, &device);
  CHECK_HR(hr, D3D_OK);
  if (FAILED(hr)) goto done_window;

  CHECK_HR(IDirect3DDevice9_Clear(device, 0, NULL, D3DCLEAR_TARGET, 0xffffffff, 1.0f, 0), D3D_OK);

  hr = IDirect3DDevice9_GetSwapChain(device, 0, &swapchain);
  CHECK_HR(hr, D3D_OK);
  if (SUCCEEDED(hr)) {
    memset(&pp, 0xcc, sizeof(pp));
    hr = IDirect3DSwapChain9_GetPresentParameters(swapchain, &pp);
    CHECK_HR(hr, D3D_OK);
    if (SUCCEEDED(hr)) CHECK_TRUE(pp.MultiSampleType == D3DMULTISAMPLE_NONE);
    IDirect3DSwapChain9_Release(swapchain);
  }

  pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
  pp.MultiSampleType = D3DMULTISAMPLE_2_SAMPLES;
  pp.MultiSampleQuality = quality_levels - 1;
  CHECK_HR(IDirect3DDevice9_Reset(device, &pp), D3D_OK);
  CHECK_HR(IDirect3DDevice9_Clear(device, 0, NULL, D3DCLEAR_TARGET, 0xffffffff, 1.0f, 0), D3D_OK);

  IDirect3DDevice9_Release(device);

done_window:
  DestroyWindow(window);
done_d3d9:
  IDirect3D9_Release(d3d9);
}

/*
 * Wine provenance: dlls/d3d9/tests/d3d9ex.c
 * function: test_swapchain_get_displaymode_ex
 * commit: 6e073d28dee3af7f4c965daec94644e0f9f92727
 */
void test_swapchain_get_display_mode_ex_policy(const struct d3d9_api* api) {
  IDirect3DSwapChain9Ex* swapchain_ex = NULL;
  IDirect3DSwapChain9* swapchain = NULL;
  IDirect3DDevice9Ex* device = NULL;
  D3DDISPLAYROTATION rotation;
  D3DDISPLAYMODEEX mode_ex;
  IDirect3D9Ex* d3d9ex;
  HWND window;
  HRESULT hr;

  d3d9ex = create_d3d9ex(api);
  if (!d3d9ex) return;

  window = create_test_window();
  CHECK_TRUE(window != NULL);
  if (!window) goto done_d3d9;

  device = create_ex_device(d3d9ex, window);
  if (!device) goto done_window;

  hr = IDirect3DDevice9Ex_GetSwapChain(device, 0, &swapchain);
  CHECK_HR(hr, D3D_OK);
  if (FAILED(hr)) goto done_device;

  hr = IDirect3DSwapChain9_QueryInterface(swapchain, &IID_IDirect3DSwapChain9Ex,
                                          (void**)&swapchain_ex);
  CHECK_HR(hr, S_OK);
  if (FAILED(hr)) goto done_device;

  /* NULL out-pointer probe: D3DERR_INVALIDCALL. */
  rotation = (D3DDISPLAYROTATION)0xdeadbeef;
  CHECK_HR(IDirect3DSwapChain9Ex_GetDisplayModeEx(swapchain_ex, NULL, &rotation),
           D3DERR_INVALIDCALL);

  /* Successful call: validate Size, Format family, and rotation enum. */
  memset(&mode_ex, 0, sizeof(mode_ex));
  mode_ex.Size = sizeof(mode_ex);
  rotation = (D3DDISPLAYROTATION)0xdeadbeef;
  hr = IDirect3DSwapChain9Ex_GetDisplayModeEx(swapchain_ex, &mode_ex, &rotation);
  CHECK_HR(hr, D3D_OK);
  if (SUCCEEDED(hr)) {
    CHECK_TRUE(mode_ex.Size == sizeof(D3DDISPLAYMODEEX));
    CHECK_TRUE(mode_ex.Width > 0);
    CHECK_TRUE(mode_ex.Height > 0);
    CHECK_TRUE(mode_ex.Format == D3DFMT_X8R8G8B8 || mode_ex.Format == D3DFMT_A8R8G8B8 ||
               mode_ex.Format == D3DFMT_R5G6B5);
    CHECK_TRUE(rotation == D3DDISPLAYROTATION_IDENTITY || rotation == D3DDISPLAYROTATION_90 ||
               rotation == D3DDISPLAYROTATION_180 || rotation == D3DDISPLAYROTATION_270);
  }

done_device:
  if (swapchain_ex) IDirect3DSwapChain9Ex_Release(swapchain_ex);
  if (swapchain) IDirect3DSwapChain9_Release(swapchain);
  IDirect3DDevice9Ex_Release(device);
done_window:
  DestroyWindow(window);
done_d3d9:
  IDirect3D9Ex_Release(d3d9ex);
}

/*
 * Wine provenance: dlls/d3d9/tests/d3d9ex.c
 * function: test_get_adapter_luid
 * commit: 6e073d28dee3af7f4c965daec94644e0f9f92727
 */
void test_ex_get_adapter_luid_policy(const struct d3d9_api* api) {
  IDirect3D9Ex* d3d9ex;
  UINT adapter_count;
  LUID luid;
  HRESULT hr;

  d3d9ex = create_d3d9ex(api);
  if (!d3d9ex) return;

  adapter_count = IDirect3D9Ex_GetAdapterCount(d3d9ex);
  if (!adapter_count) {
    skip_current_test("no adapters available");
    goto done;
  }

  /* Successful call: LUID must not be all-zero. */
  memset(&luid, 0, sizeof(luid));
  hr = IDirect3D9Ex_GetAdapterLUID(d3d9ex, D3DADAPTER_DEFAULT, &luid);
  CHECK_HR(hr, D3D_OK);
  if (SUCCEEDED(hr)) CHECK_TRUE(luid.LowPart != 0 || luid.HighPart != 0);

  /* Invalid adapter ordinal: D3DERR_INVALIDCALL. */
  memset(&luid, 0xcc, sizeof(luid));
  CHECK_HR(IDirect3D9Ex_GetAdapterLUID(d3d9ex, adapter_count, &luid), D3DERR_INVALIDCALL);

  /* NULL out-pointer: D3DERR_INVALIDCALL. */
  CHECK_HR(IDirect3D9Ex_GetAdapterLUID(d3d9ex, D3DADAPTER_DEFAULT, NULL), D3DERR_INVALIDCALL);

done:
  IDirect3D9Ex_Release(d3d9ex);
}

/*
 * Wine provenance: dlls/d3d9/tests/d3d9ex.c
 * function: test_get_adapter_displaymode_ex
 * commit: 6e073d28dee3af7f4c965daec94644e0f9f92727
 */
void test_ex_get_adapter_display_mode_ex_policy(const struct d3d9_api* api) {
  D3DDISPLAYROTATION rotation;
  D3DDISPLAYMODEEX mode_ex;
  IDirect3D9Ex* d3d9ex;
  UINT adapter_count;
  HRESULT hr;

  d3d9ex = create_d3d9ex(api);
  if (!d3d9ex) return;

  adapter_count = IDirect3D9Ex_GetAdapterCount(d3d9ex);
  if (!adapter_count) {
    skip_current_test("no adapters available");
    goto done;
  }

  /* Successful call with rotation out-pointer: validate Size + rotation. */
  memset(&mode_ex, 0, sizeof(mode_ex));
  mode_ex.Size = sizeof(mode_ex);
  rotation = (D3DDISPLAYROTATION)0xdeadbeef;
  hr = IDirect3D9Ex_GetAdapterDisplayModeEx(d3d9ex, D3DADAPTER_DEFAULT, &mode_ex, &rotation);
  CHECK_HR(hr, D3D_OK);
  if (SUCCEEDED(hr)) {
    CHECK_TRUE(mode_ex.Size == sizeof(D3DDISPLAYMODEEX));
    CHECK_TRUE(mode_ex.Width > 0);
    CHECK_TRUE(mode_ex.Height > 0);
    CHECK_TRUE(mode_ex.Format != D3DFMT_UNKNOWN);
    CHECK_TRUE(rotation == D3DDISPLAYROTATION_IDENTITY || rotation == D3DDISPLAYROTATION_90 ||
               rotation == D3DDISPLAYROTATION_180 || rotation == D3DDISPLAYROTATION_270);
  }

  /* NULL rotation is allowed: still succeeds and preserves Size. */
  memset(&mode_ex, 0, sizeof(mode_ex));
  mode_ex.Size = sizeof(mode_ex);
  hr = IDirect3D9Ex_GetAdapterDisplayModeEx(d3d9ex, D3DADAPTER_DEFAULT, &mode_ex, NULL);
  CHECK_HR(hr, D3D_OK);
  if (SUCCEEDED(hr)) CHECK_TRUE(mode_ex.Size == sizeof(D3DDISPLAYMODEEX));

  /* Invalid adapter ordinal: D3DERR_INVALIDCALL. */
  memset(&mode_ex, 0, sizeof(mode_ex));
  mode_ex.Size = sizeof(mode_ex);
  CHECK_HR(IDirect3D9Ex_GetAdapterDisplayModeEx(d3d9ex, adapter_count, &mode_ex, &rotation),
           D3DERR_INVALIDCALL);

done:
  IDirect3D9Ex_Release(d3d9ex);
}

/*
 * Wine provenance: dlls/d3d9/tests/device.c, dlls/d3d9/tests/d3d9ex.c
 * function: test_backbuffer_resize
 * commit: 6e073d28dee3af7f4c965daec94644e0f9f92727
 */
void test_backbuffer_resize_present_parameter_policy(const struct d3d9_api* api) {
  IDirect3DSurface9* backbuffer = NULL;
  IDirect3DDevice9Ex* device = NULL;
  IDirect3DDevice9* base_device = NULL;
  D3DPRESENT_PARAMETERS pp;
  D3DSURFACE_DESC desc;
  IDirect3D9Ex* d3d9ex;
  HWND window;
  HRESULT hr;

  d3d9ex = create_d3d9ex(api);
  if (!d3d9ex) return;

  window = create_test_window();
  CHECK_TRUE(window != NULL);
  if (!window) goto done_d3d9;

  /* Start with a small swapchain. */
  pp = default_present_parameters(window);
  pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
  pp.BackBufferFormat = D3DFMT_A8R8G8B8;
  pp.BackBufferWidth = 320;
  pp.BackBufferHeight = 240;
  hr = IDirect3D9Ex_CreateDeviceEx(d3d9ex, D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, window,
                                   D3DCREATE_SOFTWARE_VERTEXPROCESSING, &pp, NULL, &device);
  if (FAILED(hr)) {
    skip_current_test("CreateDeviceEx with small swapchain failed");
    goto done_window;
  }

  /* ResetEx with larger BackBufferWidth/Height should resize. */
  pp = default_present_parameters(window);
  pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
  pp.BackBufferFormat = D3DFMT_A8R8G8B8;
  pp.BackBufferWidth = 800;
  pp.BackBufferHeight = 600;
  hr = IDirect3DDevice9Ex_ResetEx(device, &pp, NULL);
  CHECK_HR(hr, D3D_OK);
  if (SUCCEEDED(hr)) {
    hr = IDirect3DDevice9Ex_GetBackBuffer(device, 0, 0, D3DBACKBUFFER_TYPE_MONO, &backbuffer);
    CHECK_HR(hr, D3D_OK);
    if (SUCCEEDED(hr) && backbuffer) {
      memset(&desc, 0, sizeof(desc));
      hr = IDirect3DSurface9_GetDesc(backbuffer, &desc);
      CHECK_HR(hr, D3D_OK);
      if (SUCCEEDED(hr)) {
        CHECK_TRUE(desc.Width == 800);
        CHECK_TRUE(desc.Height == 600);
      }
      IDirect3DSurface9_Release(backbuffer);
      backbuffer = NULL;
    }
  }

  IDirect3DDevice9Ex_Release(device);
  device = NULL;

  /* Non-Ex Reset with mismatched present-parameter size: spec-tolerant.
     * Wine returns either D3DERR_INVALIDCALL or S_OK depending on focus
     * window. Only assert the HRESULT lands in that two-value set. */
  pp = default_present_parameters(window);
  pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
  pp.BackBufferFormat = D3DFMT_A8R8G8B8;
  pp.BackBufferWidth = 320;
  pp.BackBufferHeight = 240;
  hr = IDirect3D9Ex_CreateDevice((IDirect3D9*)d3d9ex, D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, window,
                                 D3DCREATE_SOFTWARE_VERTEXPROCESSING, &pp, &base_device);
  if (FAILED(hr)) goto done_window;

  pp.BackBufferWidth = 1024;
  pp.BackBufferHeight = 768;
  hr = IDirect3DDevice9_Reset(base_device, &pp);
  CHECK_TRUE(hr == D3D_OK || hr == D3DERR_INVALIDCALL);

  IDirect3DDevice9_Release(base_device);

done_window:
  if (device) IDirect3DDevice9Ex_Release(device);
  DestroyWindow(window);
done_d3d9:
  IDirect3D9Ex_Release(d3d9ex);
}

/*
 * Wine provenance: dlls/d3d9/tests/device.c
 * function: test_swapchain()
 * commit: 6e073d28dee3af7f4c965daec94644e0f9f92727
 *
 * Mirrors the GetBackBuffer ordinal-bounds policy at the
 * GetSwapChain(idx) level: an implicit swapchain device must accept
 * every index in [0, GetNumberOfSwapChains()) and reject every index
 * at or above that count with D3DERR_INVALIDCALL, clearing the
 * out-pointer. A NULL out-pointer is also rejected with
 * D3DERR_INVALIDCALL.
 */
void test_device_get_swap_chain_bounds_policy(const struct d3d9_api* api) {
  IDirect3DSwapChain9* swapchain = NULL;
  IDirect3DDevice9* device = NULL;
  IDirect3D9* d3d9;
  HWND window;
  UINT count;
  UINT i;
  HRESULT hr;

  d3d9 = api->create9(D3D_SDK_VERSION);
  if (!d3d9) {
    skip_current_test("Direct3DCreate9 returned NULL");
    return;
  }

  window = create_test_window();
  CHECK_TRUE(window != NULL);
  if (!window) goto done_d3d9;

  device = create_base_device(d3d9, window);
  if (!device) goto done_window;

  count = IDirect3DDevice9_GetNumberOfSwapChains(device);
  CHECK_TRUE(count >= 1);

  for (i = 0; i < count; ++i) {
    swapchain = NULL;
    hr = IDirect3DDevice9_GetSwapChain(device, i, &swapchain);
    CHECK_HR(hr, D3D_OK);
    CHECK_TRUE(swapchain != NULL);
    if (swapchain) {
      IDirect3DSwapChain9_Release(swapchain);
      swapchain = NULL;
    }
  }

  swapchain = (IDirect3DSwapChain9*)0xdeadbeef;
  hr = IDirect3DDevice9_GetSwapChain(device, count, &swapchain);
  CHECK_HR(hr, D3DERR_INVALIDCALL);
  CHECK_TRUE(swapchain == NULL);

  swapchain = (IDirect3DSwapChain9*)0xdeadbeef;
  hr = IDirect3DDevice9_GetSwapChain(device, 999, &swapchain);
  CHECK_HR(hr, D3DERR_INVALIDCALL);
  CHECK_TRUE(swapchain == NULL);

  hr = IDirect3DDevice9_GetSwapChain(device, 0, NULL);
  CHECK_HR(hr, D3DERR_INVALIDCALL);

  IDirect3DDevice9_Release(device);

done_window:
  DestroyWindow(window);
done_d3d9:
  IDirect3D9_Release(d3d9);
}

/* dxmt9-policy: compare the COM projections to an independent User32 display scan.
 * Run with default d3d9.forceAspectRatio. No desktop mode changes are needed. */
static BOOL wine_display_row(const DEVMODEW* dm, const D3DCAPS9* caps, D3DDISPLAYMODEEX* row) {
  const DWORD required = DM_PELSWIDTH | DM_PELSHEIGHT | DM_BITSPERPEL;
  if ((dm->dmFields & required) != required || !dm->dmPelsWidth || !dm->dmPelsHeight ||
      dm->dmPelsWidth > caps->MaxTextureWidth || dm->dmPelsHeight > caps->MaxTextureHeight ||
      (dm->dmBitsPerPel != 16 && dm->dmBitsPerPel != 32))
    return FALSE;
  row->Size = sizeof(*row);
  row->Width = dm->dmPelsWidth;
  row->Height = dm->dmPelsHeight;
  row->Format = dm->dmBitsPerPel == 32 ? D3DFMT_X8R8G8B8 : D3DFMT_R5G6B5;
  row->RefreshRate = (dm->dmFields & DM_DISPLAYFREQUENCY) && dm->dmDisplayFrequency > 1
                         ? dm->dmDisplayFrequency
                         : 0;
  row->ScanLineOrdering = (dm->dmFields & DM_DISPLAYFLAGS) && (dm->dmDisplayFlags & DM_INTERLACED)
                              ? D3DSCANLINEORDERING_INTERLACED
                              : D3DSCANLINEORDERING_PROGRESSIVE;
  return TRUE;
}

static void check_wine_view(IDirect3D9Ex* factory, const D3DDISPLAYMODEEX* rows, UINT length,
                            D3DFORMAT format, D3DSCANLINEORDERING scan, BOOL base, BOOL wildcard) {
  D3DDISPLAYMODEFILTER filter = {sizeof(filter), format, scan};
  const D3DDISPLAYMODEFILTER* query = wildcard ? NULL : &filter;
  UINT index = 0;
  for (UINT i = 0; i < length; ++i) {
    const D3DDISPLAYMODEEX* expected = &rows[i];
    if ((format && expected->Format != format) || (scan && expected->ScanLineOrdering != scan))
      continue;
    if (base) {
      BOOL duplicate = FALSE;
      for (UINT j = 0; j < i; ++j) {
        if (rows[j].Format == format && rows[j].Width == expected->Width &&
            rows[j].Height == expected->Height && rows[j].RefreshRate == expected->RefreshRate)
          duplicate = TRUE;
      }
      if (duplicate) continue;
      D3DDISPLAYMODE mode = {0};
      CHECK_HR(IDirect3D9Ex_EnumAdapterModes(factory, 0, format, index, &mode), D3D_OK);
      CHECK_TRUE(mode.Format == format && mode.Width == expected->Width &&
                 mode.Height == expected->Height && mode.RefreshRate == expected->RefreshRate);
    } else {
      D3DDISPLAYMODEEX mode = {0};
      mode.Size = sizeof(mode);
      CHECK_HR(IDirect3D9Ex_EnumAdapterModesEx(factory, 0, query, index, &mode), D3D_OK);
      CHECK_TRUE(!memcmp(&mode, expected, sizeof(mode)));
    }
    ++index;
  }
  if (base) {
    D3DDISPLAYMODE mode = {0};
    mode.Width = 0xdeadbeef;
    CHECK_TRUE(IDirect3D9Ex_GetAdapterModeCount(factory, 0, format) == index);
    CHECK_HR(IDirect3D9Ex_EnumAdapterModes(factory, 0, format, index, &mode), D3DERR_INVALIDCALL);
    CHECK_TRUE(mode.Width == 0xdeadbeef);
  } else {
    D3DDISPLAYMODEEX mode = {0};
    mode.Size = sizeof(mode);
    mode.Width = 0xdeadbeef;
    CHECK_TRUE(IDirect3D9Ex_GetAdapterModeCountEx(factory, 0, query) == index);
    CHECK_HR(IDirect3D9Ex_EnumAdapterModesEx(factory, 0, query, index, &mode), D3DERR_INVALIDCALL);
    CHECK_TRUE(mode.Width == 0xdeadbeef);
  }
}

static void check_wine_fullscreen_mode(const struct d3d9_api* api, IDirect3D9Ex* factory,
                                       D3DDISPLAYMODEEX mode) {
  HWND window = create_test_window();
  IDirect3DDevice9Ex* device = NULL;
  D3DPRESENT_PARAMETERS pp = default_present_parameters(window);
  CHECK_TRUE(window != NULL);
  if (!window) return;
  pp.Windowed = FALSE;
  pp.BackBufferWidth = mode.Width;
  pp.BackBufferHeight = mode.Height;
  pp.BackBufferFormat = D3DFMT_A8R8G8B8;
  printf("Wine fullscreen %ux%u@%u\n", mode.Width, mode.Height, mode.RefreshRate);
  IDirect3D9* base = api->create9(D3D_SDK_VERSION);
  CHECK_TRUE(base != NULL);
  if (base) {
    IDirect3DDevice9* base_device = NULL;
    D3DPRESENT_PARAMETERS params = pp;
    params.FullScreen_RefreshRateInHz = mode.RefreshRate;
    CHECK_HR(IDirect3D9_CreateDevice(base, 0, D3DDEVTYPE_HAL, window,
                                     D3DCREATE_SOFTWARE_VERTEXPROCESSING, &params, &base_device),
             D3D_OK);
    CHECK_TRUE(base_device != NULL);
    if (base_device) {
      params.FullScreen_RefreshRateInHz = 0x7fffffff;
      CHECK_HR(IDirect3DDevice9_Reset(base_device, &params), D3DERR_INVALIDCALL);
      CHECK_HR(IDirect3DDevice9_TestCooperativeLevel(base_device), D3DERR_DEVICENOTRESET);
      params.FullScreen_RefreshRateInHz = 0;
      CHECK_HR(IDirect3DDevice9_Reset(base_device, &params), D3D_OK);
      CHECK_HR(IDirect3DDevice9_TestCooperativeLevel(base_device), D3D_OK);
      IDirect3DDevice9_Release(base_device);
    }
    IDirect3D9_Release(base);
  }
  CHECK_HR(IDirect3D9Ex_CheckDeviceType(factory, 0, D3DDEVTYPE_HAL, mode.Format,
                                        pp.BackBufferFormat, FALSE),
           D3D_OK);
  const UINT hz = mode.RefreshRate;
  mode.RefreshRate = 0x7fffffff;
  CHECK_HR(IDirect3D9Ex_CreateDeviceEx(factory, 0, D3DDEVTYPE_HAL, window,
                                       D3DCREATE_SOFTWARE_VERTEXPROCESSING, &pp, &mode, &device),
           D3DERR_INVALIDCALL);
  CHECK_TRUE(!device);
  mode.RefreshRate = hz;
  HRESULT hr = IDirect3D9Ex_CreateDeviceEx(
      factory, 0, D3DDEVTYPE_HAL, window, D3DCREATE_SOFTWARE_VERTEXPROCESSING, &pp, &mode, &device);
  CHECK_HR(hr, D3D_OK);
  CHECK_TRUE(device != NULL);
  if (device) {
    D3DDISPLAYMODEEX invalid = mode;
    invalid.RefreshRate = 0x7fffffff;
    CHECK_HR(IDirect3DDevice9Ex_ResetEx(device, &pp, &invalid), D3DERR_INVALIDCALL);
    CHECK_HR(IDirect3DDevice9Ex_TestCooperativeLevel(device), D3D_OK);
    mode.RefreshRate = 0;
    CHECK_HR(IDirect3DDevice9Ex_ResetEx(device, &pp, &mode), D3D_OK);
    pp.Windowed = TRUE;
    pp.BackBufferWidth = 317;
    pp.BackBufferHeight = 231;
    CHECK_HR(IDirect3DDevice9Ex_ResetEx(device, &pp, NULL), D3D_OK);
    IDirect3DDevice9Ex_Release(device);
  }
  DestroyWindow(window);
}

void test_wine_display_modes_policy(const struct d3d9_api* api) {
  IDirect3D9Ex* factory = NULL;
  D3DADAPTER_IDENTIFIER9 id = {0};
  D3DCAPS9 caps = {0};
  MONITORINFOEXW info = {0};
  char name[CCHDEVICENAME] = {0};
  DEVMODEW dm = {0};
  D3DDISPLAYMODEEX desktop = {0}, current = {0}, *rows = NULL;
  D3DDISPLAYROTATION rotation = 0;
  const D3DFORMAT formats[] = {D3DFMT_X8R8G8B8, D3DFMT_R5G6B5};
  UINT length = 0;
  CHECK_TRUE(api->create9ex != NULL);
  if (!api->create9ex) return;
  CHECK_HR(api->create9ex(D3D_SDK_VERSION, &factory), D3D_OK);
  CHECK_TRUE(factory != NULL);
  if (!factory) return;
  HMONITOR monitor = IDirect3D9Ex_GetAdapterMonitor(factory, 0);
  info.cbSize = sizeof(info);
  if (!monitor || !GetMonitorInfoW(monitor, (MONITORINFO*)&info)) {
    CHECK_TRUE(FALSE);
    goto done;
  }
  CHECK_TRUE(info.dwFlags & MONITORINFOF_PRIMARY);
  CHECK_TRUE(IDirect3D9Ex_GetAdapterMonitor(factory, IDirect3D9Ex_GetAdapterCount(factory)) ==
             NULL);
  CHECK_TRUE(WideCharToMultiByte(CP_ACP, 0, info.szDevice, -1, name, sizeof(name), NULL, NULL));
  CHECK_HR(IDirect3D9Ex_GetAdapterIdentifier(factory, 0, 0, &id), D3D_OK);
  CHECK_TRUE(!strncmp(name, id.DeviceName, sizeof(name)));
  CHECK_HR(IDirect3D9Ex_GetDeviceCaps(factory, 0, D3DDEVTYPE_HAL, &caps), D3D_OK);
  dm.dmSize = sizeof(dm);
  if (!EnumDisplaySettingsExW(info.szDevice, ENUM_CURRENT_SETTINGS, &dm, 0) ||
      !wine_display_row(&dm, &caps, &desktop)) {
    CHECK_TRUE(FALSE);
    goto done;
  }
  current.Size = sizeof(current);
  CHECK_HR(IDirect3D9Ex_GetAdapterDisplayModeEx(factory, 0, &current, &rotation), D3D_OK);
  CHECK_TRUE(!memcmp(&current, &desktop, sizeof(desktop)));
  CHECK_TRUE(rotation ==
             ((dm.dmFields & DM_DISPLAYORIENTATION) && dm.dmDisplayOrientation <= DMDO_270
                  ? D3DDISPLAYROTATION_IDENTITY + dm.dmDisplayOrientation
                  : D3DDISPLAYROTATION_IDENTITY));
  for (UINT f = 0; f < ARRAY_SIZE(formats); ++f) {
    if (FAILED(IDirect3D9Ex_CheckDeviceFormat(factory, 0, D3DDEVTYPE_HAL, desktop.Format,
                                              D3DUSAGE_RENDERTARGET, D3DRTYPE_SURFACE, formats[f])))
      continue;
    for (DWORD i = 0;; ++i) {
      D3DDISPLAYMODEEX candidate = {0};
      memset(&dm, 0, sizeof(dm));
      dm.dmSize = sizeof(dm);
      if (!EnumDisplaySettingsExW(info.szDevice, i, &dm, 0)) break;
      if (!wine_display_row(&dm, &caps, &candidate) || candidate.Format != formats[f]) continue;
      UINT j = 0;
      while (j < length && memcmp(&candidate, &rows[j], sizeof(candidate)))
        ++j;
      if (j != length) continue;
      D3DDISPLAYMODEEX* next = realloc(rows, (length + 1) * sizeof(*rows));
      if (!next) {
        CHECK_TRUE(FALSE);
        goto done;
      }
      rows = next;
      rows[length++] = candidate;
    }
  }
  const D3DDISPLAYMODEEX* expected = length ? rows : &desktop;
  if (!length) length = 1;
  printf("Wine display %s current=%ux%u distinct=%u\n", name, desktop.Width, desktop.Height,
         length);
  for (UINT i = 0; i < length; ++i)
    printf("Wine mode %ux%u@%u format=%u scan=%u\n", expected[i].Width, expected[i].Height,
           expected[i].RefreshRate, expected[i].Format, expected[i].ScanLineOrdering);
  for (UINT f = 0; f < ARRAY_SIZE(formats); ++f) {
    check_wine_view(factory, expected, length, formats[f], 0, TRUE, FALSE);
    for (UINT scan = 0; scan <= 2; ++scan)
      check_wine_view(factory, expected, length, formats[f], scan, FALSE, FALSE);
  }
  check_wine_view(factory, expected, length, 0, 0, FALSE, TRUE);
  check_wine_view(factory, expected, length, 0, 0, FALSE, FALSE);
  check_wine_view(factory, expected, length, D3DFMT_A8R8G8B8, 0, TRUE, FALSE);
  check_wine_view(factory, expected, length, D3DFMT_A8R8G8B8, 0, FALSE, FALSE);
  check_wine_view(factory, expected, length, 0, (D3DSCANLINEORDERING)3, FALSE, FALSE);
  D3DDISPLAYMODEFILTER bad = {0};
  CHECK_TRUE(!IDirect3D9Ex_GetAdapterModeCountEx(factory, 0, &bad));
  CHECK_HR(IDirect3D9Ex_EnumAdapterModesEx(factory, 0, &bad, 0, &current), D3DERR_INVALIDCALL);
  CHECK_TRUE(!memcmp(&current, &desktop, sizeof(desktop)));
  const D3DDISPLAYMODEEX* fullscreen = NULL;
  for (UINT i = 0; i < length; ++i) {
    if (expected[i].Format != D3DFMT_X8R8G8B8) continue;
    if (!fullscreen) fullscreen = &expected[i];
    if (expected[i].Width == 1280 && expected[i].Height == 800) {
      fullscreen = &expected[i];
      break;
    }
  }
  if (fullscreen) check_wine_fullscreen_mode(api, factory, *fullscreen);
done:
  free(rows);
  IDirect3D9Ex_Release(factory);
}
