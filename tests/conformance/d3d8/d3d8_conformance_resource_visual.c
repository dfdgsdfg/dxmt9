/*
 * Clean-room D3D8 RT/DS, wrapper identity, CopyRects, and visual draw tests.
 * Behavioral oracles: Wine dlls/d3d8/tests/{device,visual}.c.
 */

#include "d3d8_conformance_fixtures.h"

struct PosColorVertex {
  float x, y, z;
  DWORD color;
};

static const DWORD kSolidVs11[] = {
    0xFFFE0101u,                           /* vs_1_1 */
    0x00000001u, 0xC00F0000u, 0x90E40000u, /* mov oPos, v0 */
    0x00000001u, 0xD00F0000u, 0xA0E40000u, /* mov oD0, c0 */
    0x0000FFFFu,                           /* end */
};

static const DWORD kSolidPs11[] = {
    0xFFFF0101u,                           /* ps_1_1 */
    0x00000001u, 0x800F0000u, 0x90E40000u, /* mov r0, v0 */
    0x0000FFFFu,                           /* end */
};

void test_d3d8_rt_ds_null_preservation_and_wrapper_identity(const struct d3d8_api* api) {
  HWND hwnd = create_d3d8_test_window(64, 64);
  CHECK_TRUE8(hwnd != NULL);
  if (!hwnd) return;
  IDirect3DDevice8* dev = create_d3d8_test_device(api, hwnd, 64, 64, NULL);
  CHECK_TRUE8(dev != NULL);
  if (!dev) {
    DestroyWindow(hwnd);
    return;
  }

  IDirect3DSurface8* rt_a = NULL;
  IDirect3DSurface8* rt_b = NULL;
  CHECK_SUCCEEDED8(IDirect3DDevice8_GetRenderTarget(dev, &rt_a));
  CHECK_SUCCEEDED8(IDirect3DDevice8_GetRenderTarget(dev, &rt_b));
  CHECK_TRUE8(rt_a != NULL && rt_a == rt_b);

  IDirect3DSurface8* custom_rt = NULL;
  IDirect3DSurface8* custom_ds = NULL;
  CHECK_SUCCEEDED8(IDirect3DDevice8_CreateRenderTarget(dev, 32, 32, D3DFMT_A8R8G8B8,
                                                       D3DMULTISAMPLE_NONE, FALSE, &custom_rt));
  CHECK_SUCCEEDED8(IDirect3DDevice8_CreateDepthStencilSurface(dev, 32, 32, D3DFMT_D16,
                                                              D3DMULTISAMPLE_NONE, &custom_ds));
  if (custom_rt && custom_ds) {
    CHECK_SUCCEEDED8(IDirect3DDevice8_SetRenderTarget(dev, custom_rt, NULL));
    CHECK_SUCCEEDED8(IDirect3DDevice8_SetRenderTarget(dev, NULL, custom_ds));
    IDirect3DSurface8* cur_rt = NULL;
    IDirect3DSurface8* cur_ds = NULL;
    CHECK_SUCCEEDED8(IDirect3DDevice8_GetRenderTarget(dev, &cur_rt));
    CHECK_SUCCEEDED8(IDirect3DDevice8_GetDepthStencilSurface(dev, &cur_ds));
    CHECK_TRUE8(cur_rt == custom_rt);
    CHECK_TRUE8(cur_ds == custom_ds);
    if (cur_rt) IDirect3DSurface8_Release(cur_rt);
    if (cur_ds) IDirect3DSurface8_Release(cur_ds);
  }

  CHECK_SUCCEEDED8(IDirect3DDevice8_SetRenderTarget(dev, rt_a, NULL));
  if (custom_rt) IDirect3DSurface8_Release(custom_rt);
  if (custom_ds) IDirect3DSurface8_Release(custom_ds);
  if (rt_b) IDirect3DSurface8_Release(rt_b);
  if (rt_a) IDirect3DSurface8_Release(rt_a);

  IDirect3DDevice8_Release(dev);
  DestroyWindow(hwnd);
}

void test_d3d8_image_surface_desc_and_copyrects(const struct d3d8_api* api) {
  HWND hwnd = create_d3d8_test_window(64, 64);
  CHECK_TRUE8(hwnd != NULL);
  if (!hwnd) return;
  IDirect3DDevice8* dev = create_d3d8_test_device(api, hwnd, 64, 64, NULL);
  CHECK_TRUE8(dev != NULL);
  if (!dev) {
    DestroyWindow(hwnd);
    return;
  }

  IDirect3DSurface8* sys_a = NULL;
  IDirect3DSurface8* sys_b = NULL;
  IDirect3DSurface8* rt_a = NULL;
  IDirect3DSurface8* rt_b = NULL;
  CHECK_SUCCEEDED8(IDirect3DDevice8_CreateImageSurface(dev, 16, 16, D3DFMT_A8R8G8B8, &sys_a));
  CHECK_SUCCEEDED8(IDirect3DDevice8_CreateImageSurface(dev, 16, 16, D3DFMT_A8R8G8B8, &sys_b));
  CHECK_SUCCEEDED8(IDirect3DDevice8_CreateRenderTarget(dev, 16, 16, D3DFMT_A8R8G8B8,
                                                       D3DMULTISAMPLE_NONE, FALSE, &rt_a));
  CHECK_SUCCEEDED8(IDirect3DDevice8_CreateRenderTarget(dev, 16, 16, D3DFMT_A8R8G8B8,
                                                       D3DMULTISAMPLE_NONE, FALSE, &rt_b));

  if (sys_a && sys_b && rt_a && rt_b) {
    D3DSURFACE_DESC desc;
    memset(&desc, 0, sizeof(desc));
    CHECK_SUCCEEDED8(IDirect3DSurface8_GetDesc(sys_a, &desc));
    CHECK_TRUE8(desc.Size == 16u * 16u * 4u);

    D3DLOCKED_RECT lr;
    memset(&lr, 0, sizeof(lr));
    CHECK_SUCCEEDED8(IDirect3DSurface8_LockRect(sys_a, &lr, NULL, 0));
    for (UINT y = 0; y < 16; ++y) {
      DWORD* row = (DWORD*)((BYTE*)lr.pBits + (size_t)y * (size_t)lr.Pitch);
      for (UINT x = 0; x < 16; ++x)
        row[x] = 0xFF11AA55u;
    }
    CHECK_SUCCEEDED8(IDirect3DSurface8_UnlockRect(sys_a));

    /* SYSTEMMEM -> SYSTEMMEM */
    CHECK_SUCCEEDED8(IDirect3DDevice8_CopyRects(dev, sys_a, NULL, 0, sys_b, NULL));
    /* SYSTEMMEM -> DEFAULT */
    CHECK_SUCCEEDED8(IDirect3DDevice8_CopyRects(dev, sys_a, NULL, 0, rt_a, NULL));
    /* DEFAULT -> DEFAULT */
    CHECK_SUCCEEDED8(IDirect3DDevice8_CopyRects(dev, rt_a, NULL, 0, rt_b, NULL));
    /* DEFAULT -> SYSTEMMEM */
    memset(&lr, 0, sizeof(lr));
    CHECK_SUCCEEDED8(IDirect3DSurface8_LockRect(sys_b, &lr, NULL, 0));
    ((DWORD*)lr.pBits)[0] = 0u;
    CHECK_SUCCEEDED8(IDirect3DSurface8_UnlockRect(sys_b));
    CHECK_SUCCEEDED8(IDirect3DDevice8_CopyRects(dev, rt_b, NULL, 0, sys_b, NULL));
    CHECK_SUCCEEDED8(IDirect3DSurface8_LockRect(sys_b, &lr, NULL, D3DLOCK_READONLY));
    CHECK_TRUE8((((const DWORD*)lr.pBits)[0] & 0x00FFFFFFu) == 0x0011AA55u);
    CHECK_SUCCEEDED8(IDirect3DSurface8_UnlockRect(sys_b));
  }

  if (sys_a) IDirect3DSurface8_Release(sys_a);
  if (sys_b) IDirect3DSurface8_Release(sys_b);
  if (rt_a) IDirect3DSurface8_Release(rt_a);
  if (rt_b) IDirect3DSurface8_Release(rt_b);
  IDirect3DDevice8_Release(dev);
  DestroyWindow(hwnd);
}

void test_d3d8_indexed_base_vertex_and_visual_clear_draw(const struct d3d8_api* api) {
  HWND hwnd = create_d3d8_test_window(64, 64);
  CHECK_TRUE8(hwnd != NULL);
  if (!hwnd) return;
  IDirect3DDevice8* dev = create_d3d8_test_device(api, hwnd, 64, 64, NULL);
  CHECK_TRUE8(dev != NULL);
  if (!dev) {
    DestroyWindow(hwnd);
    return;
  }

  static const struct PosColorVertex kVerts[] = {
      /* Indices 0..2 unused sentinel */
      {0.0f, 0.0f, 0.5f, 0xFF0000FFu},
      {0.0f, 0.0f, 0.5f, 0xFF0000FFu},
      {0.0f, 0.0f, 0.5f, 0xFF0000FFu},
      /* Indices 3..5 reached via BaseVertexIndex = 3 */
      {-1.0f, -1.0f, 0.5f, 0xFF00FF00u},
      {-1.0f, 3.0f, 0.5f, 0xFF00FF00u},
      {3.0f, -1.0f, 0.5f, 0xFF00FF00u},
  };
  static const WORD kIndices[] = {0, 1, 2};

  IDirect3DVertexBuffer8* vb = NULL;
  IDirect3DIndexBuffer8* ib = NULL;
  CHECK_SUCCEEDED8(IDirect3DDevice8_CreateVertexBuffer(
      dev, sizeof(kVerts), 0, D3DFVF_XYZ | D3DFVF_DIFFUSE, D3DPOOL_MANAGED, &vb));
  CHECK_SUCCEEDED8(IDirect3DDevice8_CreateIndexBuffer(dev, sizeof(kIndices), 0, D3DFMT_INDEX16,
                                                      D3DPOOL_MANAGED, &ib));
  if (!vb || !ib) {
    if (vb) IDirect3DVertexBuffer8_Release(vb);
    if (ib) IDirect3DIndexBuffer8_Release(ib);
    IDirect3DDevice8_Release(dev);
    DestroyWindow(hwnd);
    return;
  }

  BYTE* ptr = NULL;
  CHECK_SUCCEEDED8(IDirect3DVertexBuffer8_Lock(vb, 0, sizeof(kVerts), &ptr, 0));
  memcpy(ptr, kVerts, sizeof(kVerts));
  CHECK_SUCCEEDED8(IDirect3DVertexBuffer8_Unlock(vb));

  CHECK_SUCCEEDED8(IDirect3DIndexBuffer8_Lock(ib, 0, sizeof(kIndices), &ptr, 0));
  memcpy(ptr, kIndices, sizeof(kIndices));
  CHECK_SUCCEEDED8(IDirect3DIndexBuffer8_Unlock(ib));

  static const DWORD kDecl[] = {
      D3DVSD_STREAM(0), D3DVSD_REG(D3DVSDE_POSITION, D3DVSDT_FLOAT3),
      D3DVSD_SKIP(1),   D3DVSD_CONST(0, 1),
      0x00000000u,      0x3F800000u,
      0x00000000u,      0x3F800000u, /* green (0,1,0,1) */
      D3DVSD_END(),
  };

  DWORD vs = 0;
  DWORD ps = 0;
  CHECK_SUCCEEDED8(IDirect3DDevice8_CreateVertexShader(dev, kDecl, kSolidVs11, &vs, 0));
  CHECK_SUCCEEDED8(IDirect3DDevice8_CreatePixelShader(dev, kSolidPs11, &ps));
  CHECK_SUCCEEDED8(IDirect3DDevice8_SetRenderState(dev, D3DRS_CULLMODE, D3DCULL_NONE));
  CHECK_SUCCEEDED8(IDirect3DDevice8_SetRenderState(dev, D3DRS_ZENABLE, FALSE));
  CHECK_SUCCEEDED8(IDirect3DDevice8_SetRenderState(dev, D3DRS_LIGHTING, FALSE));
  CHECK_SUCCEEDED8(IDirect3DDevice8_SetStreamSource(dev, 0, vb, sizeof(struct PosColorVertex)));
  CHECK_SUCCEEDED8(IDirect3DDevice8_SetIndices(dev, ib, 3));
  CHECK_SUCCEEDED8(IDirect3DDevice8_SetVertexShader(dev, vs));
  CHECK_SUCCEEDED8(IDirect3DDevice8_SetPixelShader(dev, ps));

  CHECK_SUCCEEDED8(IDirect3DDevice8_Clear(dev, 0, NULL, D3DCLEAR_TARGET, 0xFFFF0000u, 1.0f, 0));
  CHECK_SUCCEEDED8(IDirect3DDevice8_BeginScene(dev));
  CHECK_SUCCEEDED8(IDirect3DDevice8_DrawIndexedPrimitive(dev, D3DPT_TRIANGLELIST, 0, 3, 0, 1));
  CHECK_SUCCEEDED8(IDirect3DDevice8_EndScene(dev));

  DWORD px = 0;
  CHECK_TRUE8(read_backbuffer_pixel8(dev, 64, 64, 32, 32, &px));
  CHECK_TRUE8(((px >> 8) & 0xFFu) > 0xC0u && ((px >> 16) & 0xFFu) < 0x40u);

  if (vs) IDirect3DDevice8_DeleteVertexShader(dev, vs);
  if (ps) IDirect3DDevice8_DeletePixelShader(dev, ps);
  IDirect3DIndexBuffer8_Release(ib);
  IDirect3DVertexBuffer8_Release(vb);
  IDirect3DDevice8_Release(dev);
  DestroyWindow(hwnd);
}
