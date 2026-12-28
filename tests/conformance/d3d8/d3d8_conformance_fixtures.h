/*
 * Clean-room shared harness for the 32-bit x86 PE D3D8 conformance suite.
 *
 * Wine behavioral oracles (never copied):
 * - dlls/d3d8/tests/device.c
 * - dlls/d3d8/tests/stateblock.c
 * - dlls/d3d8/tests/visual.c
 */

#pragma once

#ifndef DXMT9_TESTS_D3D8_CONFORMANCE_FIXTURES_H
#define DXMT9_TESTS_D3D8_CONFORMANCE_FIXTURES_H

#define WIN32_LEAN_AND_MEAN
#define COBJMACROS
#include <windows.h>
#include <initguid.h>
#include <d3d8.h>

#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef ARRAY_SIZE
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#endif

#ifndef D3D_DEBUG_INFO_FLAG
#define D3D_DEBUG_INFO_FLAG 0x80000000u
#endif

typedef IDirect3D8*(WINAPI* PFN_Direct3DCreate8)(UINT sdk_version);
typedef HRESULT(WINAPI* PFN_ValidatePixelShader)(const DWORD* ps, const D3DCAPS8* caps,
                                                 BOOL return_errors, char** errors);
typedef HRESULT(WINAPI* PFN_ValidateVertexShader)(const DWORD* vs, const DWORD* decl,
                                                  const D3DCAPS8* caps, BOOL return_errors,
                                                  char** errors);
typedef void(WINAPI* PFN_DebugSetMute)(void);
typedef void*(WINAPI* PFN_D3D8GetSWInfo)(void);

struct d3d8_api {
  HMODULE module;
  PFN_Direct3DCreate8 create8;
  PFN_ValidatePixelShader validate_ps;
  PFN_ValidateVertexShader validate_vs;
  PFN_DebugSetMute debug_set_mute;
  PFN_D3D8GetSWInfo get_sw_info;
};

struct test_case8 {
  const char* name;
  void (*func)(const struct d3d8_api* api);
};

extern const char* current_test8;
extern unsigned int checks_run8;
extern unsigned int checks_failed8;
extern unsigned int tests_skipped8;

static inline void print_hr8(char* buffer, size_t size, HRESULT hr) {
  snprintf(buffer, size, "0x%08lx", (unsigned long)(DWORD)hr);
}

static inline void report_failure8(const char* file, int line, const char* fmt, ...) {
  va_list args;

  ++checks_failed8;
  printf("FAIL %s:%d [%s] ", file, line, current_test8);
  va_start(args, fmt);
  vprintf(fmt, args);
  va_end(args);
  printf("\n");
}

static inline void check_true8_at(const char* file, int line, bool condition, const char* expr) {
  ++checks_run8;
  if (!condition) report_failure8(file, line, "expected true: %s", expr);
}

static inline void check_hr8_at(const char* file, int line, HRESULT actual, HRESULT expected,
                                const char* expr) {
  char actual_buf[16];
  char expected_buf[16];

  ++checks_run8;
  if (actual == expected) return;

  print_hr8(actual_buf, sizeof(actual_buf), actual);
  print_hr8(expected_buf, sizeof(expected_buf), expected);
  report_failure8(file, line, "%s returned %s, expected %s", expr, actual_buf, expected_buf);
}

static inline void check_succeeded8_at(const char* file, int line, HRESULT actual,
                                       const char* expr) {
  char actual_buf[16];

  ++checks_run8;
  if (SUCCEEDED(actual)) return;

  print_hr8(actual_buf, sizeof(actual_buf), actual);
  report_failure8(file, line, "%s failed with %s", expr, actual_buf);
}

#define CHECK_TRUE8(expr) check_true8_at(__FILE__, __LINE__, !!(expr), #expr)
#define CHECK_HR8(expr, expected)                              \
  do {                                                         \
    HRESULT hr__ = (expr);                                     \
    check_hr8_at(__FILE__, __LINE__, hr__, (expected), #expr); \
  } while (0)
#define CHECK_SUCCEEDED8(expr)                            \
  do {                                                    \
    HRESULT hr__ = (expr);                                \
    check_succeeded8_at(__FILE__, __LINE__, hr__, #expr); \
  } while (0)

static inline HWND create_d3d8_test_window(UINT width, UINT height) {
  static const char class_name[] = "dxmt9_d3d8_conformance_wnd";
  static bool registered = false;
  if (!registered) {
    WNDCLASSA wc;
    memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc = DefWindowProcA;
    wc.hInstance = GetModuleHandleA(NULL);
    wc.lpszClassName = class_name;
    if (RegisterClassA(&wc) || GetLastError() == ERROR_CLASS_ALREADY_EXISTS) {
      registered = true;
    }
  }
  return CreateWindowA(class_name, "dxmt9-d3d8-conformance", WS_OVERLAPPEDWINDOW, 0, 0,
                       (int)(width + 16), (int)(height + 40), NULL, NULL, GetModuleHandleA(NULL),
                       NULL);
}

static inline IDirect3DDevice8* create_d3d8_test_device(const struct d3d8_api* api, HWND hwnd,
                                                        UINT width, UINT height,
                                                        IDirect3D8** out_d3d8) {
  IDirect3D8* d3d8 = api->create8(D3D_SDK_VERSION);
  if (!d3d8) return NULL;

  D3DDISPLAYMODE dm;
  memset(&dm, 0, sizeof(dm));
  if (FAILED(IDirect3D8_GetAdapterDisplayMode(d3d8, D3DADAPTER_DEFAULT, &dm))) {
    IDirect3D8_Release(d3d8);
    return NULL;
  }

  D3DPRESENT_PARAMETERS pp;
  memset(&pp, 0, sizeof(pp));
  pp.Windowed = TRUE;
  pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
  pp.BackBufferWidth = width;
  pp.BackBufferHeight = height;
  pp.BackBufferFormat = dm.Format;
  pp.BackBufferCount = 1;
  pp.EnableAutoDepthStencil = TRUE;
  pp.AutoDepthStencilFormat = D3DFMT_D24S8;
  pp.hDeviceWindow = hwnd;

  IDirect3DDevice8* dev = NULL;
  HRESULT hr = IDirect3D8_CreateDevice(d3d8, D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, hwnd,
                                       D3DCREATE_SOFTWARE_VERTEXPROCESSING, &pp, &dev);
  if (FAILED(hr)) {
    pp.AutoDepthStencilFormat = D3DFMT_D16;
    hr = IDirect3D8_CreateDevice(d3d8, D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, hwnd,
                                 D3DCREATE_SOFTWARE_VERTEXPROCESSING, &pp, &dev);
  }
  if (FAILED(hr)) {
    IDirect3D8_Release(d3d8);
    return NULL;
  }

  if (out_d3d8) {
    *out_d3d8 = d3d8;
  } else {
    IDirect3D8_Release(d3d8);
  }
  return dev;
}

static inline bool read_backbuffer_pixel8(IDirect3DDevice8* dev, UINT width, UINT height, UINT x,
                                          UINT y, DWORD* out_argb) {
  IDirect3DSurface8* rt = NULL;
  IDirect3DSurface8* img = NULL;
  D3DSURFACE_DESC desc;
  bool ok = false;

  (void)width;
  (void)height;
  if (FAILED(IDirect3DDevice8_GetRenderTarget(dev, &rt)) || !rt) return false;
  memset(&desc, 0, sizeof(desc));
  if (SUCCEEDED(IDirect3DSurface8_GetDesc(rt, &desc)) && x < desc.Width && y < desc.Height &&
      SUCCEEDED(
          IDirect3DDevice8_CreateImageSurface(dev, desc.Width, desc.Height, desc.Format, &img)) &&
      img) {
    if (SUCCEEDED(IDirect3DDevice8_CopyRects(dev, rt, NULL, 0, img, NULL))) {
      D3DLOCKED_RECT lr;
      memset(&lr, 0, sizeof(lr));
      if (SUCCEEDED(IDirect3DSurface8_LockRect(img, &lr, NULL, D3DLOCK_READONLY))) {
        const BYTE* row = (const BYTE*)lr.pBits + (size_t)y * (size_t)lr.Pitch;
        *out_argb = ((const DWORD*)row)[x];
        ok = true;
        IDirect3DSurface8_UnlockRect(img);
      }
    }
    IDirect3DSurface8_Release(img);
  }
  IDirect3DSurface8_Release(rt);
  return ok;
}

void test_d3d8_exports_and_sdk_version(const struct d3d8_api* api);
void test_d3d8_adapter_modes_and_identifier(const struct d3d8_api* api);
void test_d3d8_caps_clamping_and_multisample(const struct d3d8_api* api);
void test_d3d8_present_params_and_swapchain(const struct d3d8_api* api);

void test_d3d8_vertex_shader_decl_and_handles(const struct d3d8_api* api);
void test_d3d8_pixel_shader_handles_and_constants(const struct d3d8_api* api);
void test_d3d8_tss_sampler_and_render_states(const struct d3d8_api* api);
void test_d3d8_stateblock_tokens_and_shadows(const struct d3d8_api* api);

void test_d3d8_rt_ds_null_preservation_and_wrapper_identity(const struct d3d8_api* api);
void test_d3d8_image_surface_desc_and_copyrects(const struct d3d8_api* api);
void test_d3d8_indexed_base_vertex_and_visual_clear_draw(const struct d3d8_api* api);

void test_d3d8_volume_and_cube_textures(const struct d3d8_api* api);
void test_d3d8_copyrects_subrects_and_offsets(const struct d3d8_api* api);
void test_d3d8_additional_swapchain_visual_and_reset_recovery(const struct d3d8_api* api);
void test_d3d8_mixed_vp_swvp_toggle_and_reset(const struct d3d8_api* api);
void test_d3d8_draw_up_and_multistream_d3dvsd_visual(const struct d3d8_api* api);
void test_d3d8_clip_planes_and_stencil_visual(const struct d3d8_api* api);
void test_d3d8_ps1x_legacy_tex_ops_visual(const struct d3d8_api* api);
void test_d3d8_vs11_d3dvsd_const_and_skip_visual(const struct d3d8_api* api);
void test_d3d8_r8g8b8_format_contract(const struct d3d8_api* api);

#endif
