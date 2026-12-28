/*
 * Clean-room extended D3D8 conformance tests covering volume/cube textures,
 * CopyRects sub-rects, additional swapchain + Reset recovery, MIXED VP / SWVP /
 * ProcessVertices, Draw*UP + multi-stream D3DVSD, clip planes + stencil,
 * ps_1_1..ps_1_4 legacy tex ops, D3DVSD_CONST re-patching, and D3DFMT_R8G8B8.
 *
 * Behavioral oracles: Wine dlls/d3d8/tests/{device,stateblock,visual}.c.
 */

#include "d3d8_conformance_fixtures.h"

#include <math.h>

static IDirect3DDevice8* create_d3d8_device_with_flags(const struct d3d8_api* api, HWND hwnd,
                                                       UINT width, UINT height, DWORD flags,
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
  HRESULT hr =
      IDirect3D8_CreateDevice(d3d8, D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, hwnd, flags, &pp, &dev);
  if (FAILED(hr)) {
    pp.AutoDepthStencilFormat = D3DFMT_D16;
    hr = IDirect3D8_CreateDevice(d3d8, D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, hwnd, flags, &pp, &dev);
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

static DWORD float_to_bits(float v) {
  DWORD bits = 0;
  memcpy(&bits, &v, sizeof(bits));
  return bits;
}

static void set_identity_matrix(D3DMATRIX* m) {
  memset(m, 0, sizeof(*m));
  m->_11 = 1.0f;
  m->_22 = 1.0f;
  m->_33 = 1.0f;
  m->_44 = 1.0f;
}

static void set_identity_transforms(IDirect3DDevice8* dev) {
  D3DMATRIX id;
  set_identity_matrix(&id);
  CHECK_SUCCEEDED8(IDirect3DDevice8_SetTransform(dev, D3DTS_WORLD, &id));
  CHECK_SUCCEEDED8(IDirect3DDevice8_SetTransform(dev, D3DTS_VIEW, &id));
  CHECK_SUCCEEDED8(IDirect3DDevice8_SetTransform(dev, D3DTS_PROJECTION, &id));
}

static void fill_surface_solid(IDirect3DSurface8* surf, UINT width, UINT height, DWORD color) {
  D3DLOCKED_RECT lr;
  memset(&lr, 0, sizeof(lr));
  CHECK_SUCCEEDED8(IDirect3DSurface8_LockRect(surf, &lr, NULL, 0));
  if (lr.pBits) {
    for (UINT y = 0; y < height; ++y) {
      DWORD* row = (DWORD*)((BYTE*)lr.pBits + (size_t)y * (size_t)lr.Pitch);
      for (UINT x = 0; x < width; ++x) row[x] = color;
    }
    CHECK_SUCCEEDED8(IDirect3DSurface8_UnlockRect(surf));
  }
}

static void fill_surface_subrect(IDirect3DSurface8* surf, const RECT* rect, DWORD color) {
  D3DLOCKED_RECT lr;
  memset(&lr, 0, sizeof(lr));
  CHECK_SUCCEEDED8(IDirect3DSurface8_LockRect(surf, &lr, NULL, 0));
  if (lr.pBits) {
    for (LONG y = rect->top; y < rect->bottom; ++y) {
      DWORD* row = (DWORD*)((BYTE*)lr.pBits + (size_t)y * (size_t)lr.Pitch);
      for (LONG x = rect->left; x < rect->right; ++x) row[x] = color;
    }
    CHECK_SUCCEEDED8(IDirect3DSurface8_UnlockRect(surf));
  }
}

static IDirect3DTexture8* create_solid_texture8(IDirect3DDevice8* dev, UINT w, UINT h,
                                                DWORD color) {
  IDirect3DTexture8* tex = NULL;
  if (FAILED(IDirect3DDevice8_CreateTexture(dev, w, h, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED,
                                            &tex)) ||
      !tex) {
    return NULL;
  }
  D3DLOCKED_RECT lr;
  memset(&lr, 0, sizeof(lr));
  if (SUCCEEDED(IDirect3DTexture8_LockRect(tex, 0, &lr, NULL, 0)) && lr.pBits) {
    for (UINT y = 0; y < h; ++y) {
      DWORD* row = (DWORD*)((BYTE*)lr.pBits + (size_t)y * (size_t)lr.Pitch);
      for (UINT x = 0; x < w; ++x) row[x] = color;
    }
    IDirect3DTexture8_UnlockRect(tex, 0);
  }
  return tex;
}

static IDirect3DTexture8* create_quadrant_texture8(IDirect3DDevice8* dev) {
  IDirect3DTexture8* tex = NULL;
  if (FAILED(IDirect3DDevice8_CreateTexture(dev, 2, 2, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED,
                                            &tex)) ||
      !tex) {
    return NULL;
  }
  D3DLOCKED_RECT lr;
  memset(&lr, 0, sizeof(lr));
  if (SUCCEEDED(IDirect3DTexture8_LockRect(tex, 0, &lr, NULL, 0)) && lr.pBits) {
    DWORD* row0 = (DWORD*)lr.pBits;
    DWORD* row1 = (DWORD*)((BYTE*)lr.pBits + (size_t)lr.Pitch);
    row0[0] = 0xFFFF0000u; /* TL: red */
    row0[1] = 0xFFFFFF00u; /* TR: yellow */
    row1[0] = 0xFF0000FFu; /* BL: blue */
    row1[1] = 0xFF00FF00u; /* BR: green */
    IDirect3DTexture8_UnlockRect(tex, 0);
  }
  return tex;
}

static UINT px_r(DWORD argb) { return (argb >> 16) & 0xFFu; }
static UINT px_g(DWORD argb) { return (argb >> 8) & 0xFFu; }
static UINT px_b(DWORD argb) { return argb & 0xFFu; }

struct PosColorRhwVertex {
  float x, y, z, rhw;
  DWORD color;
};

struct PosColorVertexExt {
  float x, y, z;
  DWORD color;
};

struct PosUv2Vertex {
  float x, y, z;
  float u0, v0;
  float u1, v1;
};

/* ------------------------------------------------------------------------- */
/* 1. Volume & Cube textures                                                 */
/* ------------------------------------------------------------------------- */
void test_d3d8_volume_and_cube_textures(const struct d3d8_api* api) {
  HWND hwnd = create_d3d8_test_window(64, 64);
  CHECK_TRUE8(hwnd != NULL);
  if (!hwnd) return;
  IDirect3DDevice8* dev = create_d3d8_test_device(api, hwnd, 64, 64, NULL);
  CHECK_TRUE8(dev != NULL);
  if (!dev) {
    DestroyWindow(hwnd);
    return;
  }

  IDirect3DVolumeTexture8* vol_tex = NULL;
  CHECK_SUCCEEDED8(IDirect3DDevice8_CreateVolumeTexture(dev, 4, 4, 4, 2, 0, D3DFMT_A8R8G8B8,
                                                        D3DPOOL_MANAGED, &vol_tex));
  if (vol_tex) {
    CHECK_TRUE8(IDirect3DVolumeTexture8_GetType(vol_tex) == D3DRTYPE_VOLUMETEXTURE);
    CHECK_TRUE8(IDirect3DVolumeTexture8_GetLevelCount(vol_tex) == 2u);

    D3DVOLUME_DESC vd0;
    D3DVOLUME_DESC vd1;
    memset(&vd0, 0, sizeof(vd0));
    memset(&vd1, 0, sizeof(vd1));
    CHECK_SUCCEEDED8(IDirect3DVolumeTexture8_GetLevelDesc(vol_tex, 0, &vd0));
    CHECK_SUCCEEDED8(IDirect3DVolumeTexture8_GetLevelDesc(vol_tex, 1, &vd1));
    CHECK_TRUE8(vd0.Width == 4u && vd0.Height == 4u && vd0.Depth == 4u &&
                vd0.Format == D3DFMT_A8R8G8B8 && vd0.Size == 256u);
    CHECK_TRUE8(vd1.Width == 2u && vd1.Height == 2u && vd1.Depth == 2u && vd1.Size == 32u);

    IDirect3DVolume8* vol_a = NULL;
    IDirect3DVolume8* vol_b = NULL;
    CHECK_SUCCEEDED8(IDirect3DVolumeTexture8_GetVolumeLevel(vol_tex, 0, &vol_a));
    CHECK_SUCCEEDED8(IDirect3DVolumeTexture8_GetVolumeLevel(vol_tex, 0, &vol_b));
    CHECK_TRUE8(vol_a != NULL && vol_a == vol_b);

    if (vol_a) {
      D3DVOLUME_DESC vol_desc;
      memset(&vol_desc, 0, sizeof(vol_desc));
      CHECK_SUCCEEDED8(IDirect3DVolume8_GetDesc(vol_a, &vol_desc));
      CHECK_TRUE8(vol_desc.Size == 256u);

      IDirect3DVolumeTexture8* container = NULL;
      CHECK_SUCCEEDED8(IDirect3DVolume8_GetContainer(vol_a, &IID_IDirect3DVolumeTexture8,
                                                     (void**)&container));
      CHECK_TRUE8(container == vol_tex);
      if (container) IDirect3DVolumeTexture8_Release(container);
    }

    static const DWORD kSliceColors[4] = {
        0xFFCC1111u,
        0xFF11CC11u,
        0xFF1111CCu,
        0xFFCCCC11u,
    };
    D3DLOCKED_BOX lbox;
    memset(&lbox, 0, sizeof(lbox));
    CHECK_SUCCEEDED8(IDirect3DVolumeTexture8_LockBox(vol_tex, 0, &lbox, NULL, 0));
    if (lbox.pBits) {
      for (UINT z = 0; z < 4; ++z) {
        BYTE* slice = (BYTE*)lbox.pBits + (size_t)z * (size_t)lbox.SlicePitch;
        for (UINT y = 0; y < 4; ++y) {
          DWORD* row = (DWORD*)(slice + (size_t)y * (size_t)lbox.RowPitch);
          for (UINT x = 0; x < 4; ++x) row[x] = kSliceColors[z];
        }
      }
      CHECK_SUCCEEDED8(IDirect3DVolumeTexture8_UnlockBox(vol_tex, 0));
    }
    CHECK_SUCCEEDED8(IDirect3DVolumeTexture8_AddDirtyBox(vol_tex, NULL));

    if (vol_a) {
      memset(&lbox, 0, sizeof(lbox));
      CHECK_SUCCEEDED8(IDirect3DVolume8_LockBox(vol_a, &lbox, NULL, D3DLOCK_READONLY));
      if (lbox.pBits) {
        for (UINT z = 0; z < 4; ++z) {
          const BYTE* slice = (const BYTE*)lbox.pBits + (size_t)z * (size_t)lbox.SlicePitch;
          const DWORD* row = (const DWORD*)(slice + 2u * (size_t)lbox.RowPitch);
          CHECK_TRUE8(row[1] == kSliceColors[z]);
        }
        CHECK_SUCCEEDED8(IDirect3DVolume8_UnlockBox(vol_a));
      }
    }

    CHECK_SUCCEEDED8(IDirect3DDevice8_SetTexture(dev, 0, (IDirect3DBaseTexture8*)vol_tex));
    IDirect3DBaseTexture8* bound = NULL;
    CHECK_SUCCEEDED8(IDirect3DDevice8_GetTexture(dev, 0, &bound));
    CHECK_TRUE8(bound == (IDirect3DBaseTexture8*)vol_tex);
    if (bound) IDirect3DBaseTexture8_Release(bound);
    CHECK_SUCCEEDED8(IDirect3DDevice8_SetTexture(dev, 0, NULL));

    if (vol_b) IDirect3DVolume8_Release(vol_b);
    if (vol_a) IDirect3DVolume8_Release(vol_a);
    IDirect3DVolumeTexture8_Release(vol_tex);
  }

  IDirect3DCubeTexture8* cube_tex = NULL;
  CHECK_SUCCEEDED8(IDirect3DDevice8_CreateCubeTexture(dev, 8, 2, 0, D3DFMT_A8R8G8B8,
                                                      D3DPOOL_MANAGED, &cube_tex));
  if (cube_tex) {
    CHECK_TRUE8(IDirect3DCubeTexture8_GetType(cube_tex) == D3DRTYPE_CUBETEXTURE);
    CHECK_TRUE8(IDirect3DCubeTexture8_GetLevelCount(cube_tex) == 2u);

    D3DSURFACE_DESC cd0;
    memset(&cd0, 0, sizeof(cd0));
    CHECK_SUCCEEDED8(IDirect3DCubeTexture8_GetLevelDesc(cube_tex, 0, &cd0));
    CHECK_TRUE8(cd0.Width == 8u && cd0.Height == 8u && cd0.Size == 256u);

    IDirect3DSurface8* face_a = NULL;
    IDirect3DSurface8* face_b = NULL;
    CHECK_SUCCEEDED8(
        IDirect3DCubeTexture8_GetCubeMapSurface(cube_tex, D3DCUBEMAP_FACE_POSITIVE_X, 0, &face_a));
    CHECK_SUCCEEDED8(
        IDirect3DCubeTexture8_GetCubeMapSurface(cube_tex, D3DCUBEMAP_FACE_POSITIVE_X, 0, &face_b));
    CHECK_TRUE8(face_a != NULL && face_a == face_b);
    if (face_a) {
      IDirect3DCubeTexture8* container = NULL;
      CHECK_SUCCEEDED8(
          IDirect3DSurface8_GetContainer(face_a, &IID_IDirect3DCubeTexture8, (void**)&container));
      CHECK_TRUE8(container == cube_tex);
      if (container) IDirect3DCubeTexture8_Release(container);
    }

    static const DWORD kFaceColors[6] = {
        0xFFFF1111u, 0xFF11FF11u, 0xFF1111FFu, 0xFFFFFF11u, 0xFFFF11FFu, 0xFF11FFFFu,
    };
    for (UINT f = 0; f < 6; ++f) {
      D3DCUBEMAP_FACES face = (D3DCUBEMAP_FACES)f;
      D3DLOCKED_RECT lr;
      memset(&lr, 0, sizeof(lr));
      CHECK_SUCCEEDED8(IDirect3DCubeTexture8_LockRect(cube_tex, face, 0, &lr, NULL, 0));
      if (lr.pBits) {
        for (UINT y = 0; y < 8; ++y) {
          DWORD* row = (DWORD*)((BYTE*)lr.pBits + (size_t)y * (size_t)lr.Pitch);
          for (UINT x = 0; x < 8; ++x) row[x] = kFaceColors[f];
        }
        CHECK_SUCCEEDED8(IDirect3DCubeTexture8_UnlockRect(cube_tex, face, 0));
      }
      CHECK_SUCCEEDED8(IDirect3DCubeTexture8_AddDirtyRect(cube_tex, face, NULL));
    }

    D3DLOCKED_RECT lr;
    memset(&lr, 0, sizeof(lr));
    CHECK_SUCCEEDED8(IDirect3DCubeTexture8_LockRect(cube_tex, D3DCUBEMAP_FACE_POSITIVE_X, 0, &lr,
                                                    NULL, D3DLOCK_READONLY));
    if (lr.pBits) {
      CHECK_TRUE8(((const DWORD*)lr.pBits)[0] == kFaceColors[D3DCUBEMAP_FACE_POSITIVE_X]);
      CHECK_SUCCEEDED8(IDirect3DCubeTexture8_UnlockRect(cube_tex, D3DCUBEMAP_FACE_POSITIVE_X, 0));
    }
    memset(&lr, 0, sizeof(lr));
    CHECK_SUCCEEDED8(IDirect3DCubeTexture8_LockRect(cube_tex, D3DCUBEMAP_FACE_NEGATIVE_Z, 0, &lr,
                                                    NULL, D3DLOCK_READONLY));
    if (lr.pBits) {
      CHECK_TRUE8(((const DWORD*)lr.pBits)[0] == kFaceColors[D3DCUBEMAP_FACE_NEGATIVE_Z]);
      CHECK_SUCCEEDED8(IDirect3DCubeTexture8_UnlockRect(cube_tex, D3DCUBEMAP_FACE_NEGATIVE_Z, 0));
    }

    CHECK_SUCCEEDED8(IDirect3DDevice8_SetTexture(dev, 0, (IDirect3DBaseTexture8*)cube_tex));
    IDirect3DBaseTexture8* bound = NULL;
    CHECK_SUCCEEDED8(IDirect3DDevice8_GetTexture(dev, 0, &bound));
    CHECK_TRUE8(bound == (IDirect3DBaseTexture8*)cube_tex);
    if (bound) IDirect3DBaseTexture8_Release(bound);
    CHECK_SUCCEEDED8(IDirect3DDevice8_SetTexture(dev, 0, NULL));

    if (face_b) IDirect3DSurface8_Release(face_b);
    if (face_a) IDirect3DSurface8_Release(face_a);
    IDirect3DCubeTexture8_Release(cube_tex);
  }

  IDirect3DDevice8_Release(dev);
  DestroyWindow(hwnd);
}

/* ------------------------------------------------------------------------- */
/* 2. CopyRects sub-rects & destination offsets across all 4 pool routes     */
/* ------------------------------------------------------------------------- */
void test_d3d8_copyrects_subrects_and_offsets(const struct d3d8_api* api) {
  HWND hwnd = create_d3d8_test_window(64, 64);
  CHECK_TRUE8(hwnd != NULL);
  if (!hwnd) return;
  IDirect3DDevice8* dev = create_d3d8_test_device(api, hwnd, 64, 64, NULL);
  CHECK_TRUE8(dev != NULL);
  if (!dev) {
    DestroyWindow(hwnd);
    return;
  }

  IDirect3DSurface8* sys_src = NULL;
  IDirect3DSurface8* sys_zero = NULL;
  IDirect3DSurface8* sys_dst = NULL;
  IDirect3DSurface8* sys_xrgb = NULL;
  IDirect3DSurface8* rt_a = NULL;
  IDirect3DSurface8* rt_b = NULL;
  CHECK_SUCCEEDED8(IDirect3DDevice8_CreateImageSurface(dev, 16, 16, D3DFMT_A8R8G8B8, &sys_src));
  CHECK_SUCCEEDED8(IDirect3DDevice8_CreateImageSurface(dev, 16, 16, D3DFMT_A8R8G8B8, &sys_zero));
  CHECK_SUCCEEDED8(IDirect3DDevice8_CreateImageSurface(dev, 16, 16, D3DFMT_A8R8G8B8, &sys_dst));
  CHECK_SUCCEEDED8(IDirect3DDevice8_CreateImageSurface(dev, 16, 16, D3DFMT_X8R8G8B8, &sys_xrgb));
  CHECK_SUCCEEDED8(IDirect3DDevice8_CreateRenderTarget(dev, 16, 16, D3DFMT_A8R8G8B8,
                                                       D3DMULTISAMPLE_NONE, FALSE, &rt_a));
  CHECK_SUCCEEDED8(IDirect3DDevice8_CreateRenderTarget(dev, 16, 16, D3DFMT_A8R8G8B8,
                                                       D3DMULTISAMPLE_NONE, FALSE, &rt_b));

  if (sys_src && sys_zero && sys_dst && sys_xrgb && rt_a && rt_b) {
    const RECT r_red = {2, 2, 6, 6};
    const RECT r_blue = {8, 8, 12, 12};
    const RECT src_rects[2] = {r_red, r_blue};
    const POINT dst_pts[2] = {{10, 2}, {2, 10}};

    fill_surface_solid(sys_src, 16, 16, 0xFF000000u);
    fill_surface_subrect(sys_src, &r_red, 0xFFFF0000u);
    fill_surface_subrect(sys_src, &r_blue, 0xFF0000FFu);
    fill_surface_solid(sys_zero, 16, 16, 0xFF000000u);
    fill_surface_solid(sys_dst, 16, 16, 0xFF000000u);

    /* SYSTEMMEM -> SYSTEMMEM */
    CHECK_SUCCEEDED8(IDirect3DDevice8_CopyRects(dev, sys_src, src_rects, 2, sys_dst, dst_pts));
    D3DLOCKED_RECT lr;
    memset(&lr, 0, sizeof(lr));
    CHECK_SUCCEEDED8(IDirect3DSurface8_LockRect(sys_dst, &lr, NULL, D3DLOCK_READONLY));
    if (lr.pBits) {
      const DWORD px00 = ((const DWORD*)lr.pBits)[0];
      const DWORD px_r_dst =
          ((const DWORD*)((const BYTE*)lr.pBits + 3u * (size_t)lr.Pitch))[11];
      const DWORD px_b_dst =
          ((const DWORD*)((const BYTE*)lr.pBits + 11u * (size_t)lr.Pitch))[3];
      CHECK_TRUE8((px00 & 0x00FFFFFFu) == 0x00000000u);
      CHECK_TRUE8((px_r_dst & 0x00FFFFFFu) == 0x00FF0000u);
      CHECK_TRUE8((px_b_dst & 0x00FFFFFFu) == 0x000000FFu);
      CHECK_SUCCEEDED8(IDirect3DSurface8_UnlockRect(sys_dst));
    }

    /* SYSTEMMEM -> DEFAULT */
    CHECK_SUCCEEDED8(IDirect3DDevice8_CopyRects(dev, sys_zero, NULL, 0, rt_a, NULL));
    CHECK_SUCCEEDED8(IDirect3DDevice8_CopyRects(dev, sys_src, src_rects, 2, rt_a, dst_pts));

    /* DEFAULT -> DEFAULT */
    const RECT r_rt_src = {10, 2, 14, 6};
    const POINT pt_rt_dst = {4, 4};
    CHECK_SUCCEEDED8(IDirect3DDevice8_CopyRects(dev, sys_zero, NULL, 0, rt_b, NULL));
    CHECK_SUCCEEDED8(IDirect3DDevice8_CopyRects(dev, rt_a, &r_rt_src, 1, rt_b, &pt_rt_dst));

    /* DEFAULT -> SYSTEMMEM (GetRenderTargetData scratch + CPU sub-rect path) */
    const RECT r_read_src = {4, 4, 8, 8};
    const POINT pt_read_dst = {1, 1};
    fill_surface_solid(sys_dst, 16, 16, 0xFF000000u);
    CHECK_SUCCEEDED8(IDirect3DDevice8_CopyRects(dev, rt_b, &r_read_src, 1, sys_dst, &pt_read_dst));
    memset(&lr, 0, sizeof(lr));
    CHECK_SUCCEEDED8(IDirect3DSurface8_LockRect(sys_dst, &lr, NULL, D3DLOCK_READONLY));
    if (lr.pBits) {
      const DWORD px00 = ((const DWORD*)lr.pBits)[0];
      const DWORD px22 = ((const DWORD*)((const BYTE*)lr.pBits + 2u * (size_t)lr.Pitch))[2];
      CHECK_TRUE8((px00 & 0x00FFFFFFu) == 0x00000000u);
      CHECK_TRUE8((px22 & 0x00FFFFFFu) == 0x00FF0000u);
      CHECK_SUCCEEDED8(IDirect3DSurface8_UnlockRect(sys_dst));
    }

    /* Validation errors */
    CHECK_HR8(IDirect3DDevice8_CopyRects(dev, sys_src, NULL, 0, sys_xrgb, NULL),
              D3DERR_INVALIDCALL);
    const RECT r_oob = {12, 12, 20, 20};
    CHECK_HR8(IDirect3DDevice8_CopyRects(dev, sys_src, &r_oob, 1, sys_dst, NULL),
              D3DERR_INVALIDCALL);
  }

  if (sys_src) IDirect3DSurface8_Release(sys_src);
  if (sys_zero) IDirect3DSurface8_Release(sys_zero);
  if (sys_dst) IDirect3DSurface8_Release(sys_dst);
  if (sys_xrgb) IDirect3DSurface8_Release(sys_xrgb);
  if (rt_a) IDirect3DSurface8_Release(rt_a);
  if (rt_b) IDirect3DSurface8_Release(rt_b);
  IDirect3DDevice8_Release(dev);
  DestroyWindow(hwnd);
}

/* ------------------------------------------------------------------------- */
/* 3. Additional swap chain rendering & Reset shadow/resize recovery         */
/* ------------------------------------------------------------------------- */
void test_d3d8_additional_swapchain_visual_and_reset_recovery(const struct d3d8_api* api) {
  HWND hwnd = create_d3d8_test_window(64, 64);
  HWND hwnd2 = create_d3d8_test_window(32, 32);
  CHECK_TRUE8(hwnd != NULL && hwnd2 != NULL);
  if (!hwnd || !hwnd2) {
    if (hwnd) DestroyWindow(hwnd);
    if (hwnd2) DestroyWindow(hwnd2);
    return;
  }

  IDirect3D8* d3d = NULL;
  IDirect3DDevice8* dev = create_d3d8_test_device(api, hwnd, 64, 64, &d3d);
  CHECK_TRUE8(dev != NULL && d3d != NULL);
  if (!dev || !d3d) {
    if (dev) IDirect3DDevice8_Release(dev);
    if (d3d) IDirect3D8_Release(d3d);
    DestroyWindow(hwnd2);
    DestroyWindow(hwnd);
    return;
  }

  D3DDISPLAYMODE dm;
  memset(&dm, 0, sizeof(dm));
  CHECK_SUCCEEDED8(IDirect3D8_GetAdapterDisplayMode(d3d, D3DADAPTER_DEFAULT, &dm));

  IDirect3DSurface8* primary_bb = NULL;
  CHECK_SUCCEEDED8(IDirect3DDevice8_GetBackBuffer(dev, 0, D3DBACKBUFFER_TYPE_MONO, &primary_bb));

  D3DPRESENT_PARAMETERS pp2;
  memset(&pp2, 0, sizeof(pp2));
  pp2.Windowed = TRUE;
  pp2.SwapEffect = D3DSWAPEFFECT_COPY;
  pp2.BackBufferWidth = 32;
  pp2.BackBufferHeight = 32;
  pp2.BackBufferFormat = dm.Format;
  pp2.BackBufferCount = 1;
  pp2.hDeviceWindow = hwnd2;

  IDirect3DSwapChain8* sc2 = NULL;
  CHECK_SUCCEEDED8(IDirect3DDevice8_CreateAdditionalSwapChain(dev, &pp2, &sc2));
  if (sc2) {
    IDirect3DSurface8* bb2 = NULL;
    CHECK_SUCCEEDED8(IDirect3DSwapChain8_GetBackBuffer(sc2, 0, D3DBACKBUFFER_TYPE_MONO, &bb2));
    if (bb2) {
      CHECK_SUCCEEDED8(IDirect3DDevice8_SetRenderTarget(dev, bb2, NULL));
      CHECK_SUCCEEDED8(
          IDirect3DDevice8_Clear(dev, 0, NULL, D3DCLEAR_TARGET, 0xFF00CC44u, 1.0f, 0));
      DWORD px = 0;
      CHECK_TRUE8(read_backbuffer_pixel8(dev, 32, 32, 16, 16, &px));
      CHECK_TRUE8(px_r(px) < 0x10u && px_g(px) > 0xB8u && px_g(px) < 0xE0u && px_b(px) > 0x30u &&
                  px_b(px) < 0x58u);
      CHECK_SUCCEEDED8(IDirect3DSwapChain8_Present(sc2, NULL, NULL, NULL, NULL));
      if (primary_bb) CHECK_SUCCEEDED8(IDirect3DDevice8_SetRenderTarget(dev, primary_bb, NULL));
      IDirect3DSurface8_Release(bb2);
    }
    IDirect3DSwapChain8_Release(sc2);
  }
  if (primary_bb) IDirect3DSurface8_Release(primary_bb);

  CHECK_SUCCEEDED8(IDirect3DDevice8_SetRenderState(dev, D3DRS_ZBIAS, 9));
  CHECK_SUCCEEDED8(IDirect3DDevice8_SetRenderState(dev, D3DRS_PATCHSEGMENTS, float_to_bits(3.0f)));
  CHECK_SUCCEEDED8(IDirect3DDevice8_SetRenderState(dev, D3DRS_LINEPATTERN, 0x12345678u));
  CHECK_SUCCEEDED8(
      IDirect3DDevice8_SetTextureStageState(dev, 0, D3DTSS_ADDRESSU, D3DTADDRESS_CLAMP));

  D3DPRESENT_PARAMETERS pp;
  memset(&pp, 0, sizeof(pp));
  pp.Windowed = TRUE;
  pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
  pp.BackBufferWidth = 80;
  pp.BackBufferHeight = 60;
  pp.BackBufferFormat = dm.Format;
  pp.BackBufferCount = 1;
  pp.EnableAutoDepthStencil = TRUE;
  pp.AutoDepthStencilFormat = D3DFMT_D24S8;
  pp.hDeviceWindow = hwnd;
  HRESULT hr = IDirect3DDevice8_Reset(dev, &pp);
  if (FAILED(hr)) {
    pp.AutoDepthStencilFormat = D3DFMT_D16;
    hr = IDirect3DDevice8_Reset(dev, &pp);
  }
  CHECK_SUCCEEDED8(hr);

  if (SUCCEEDED(hr)) {
    IDirect3DSurface8* bb_post = NULL;
    CHECK_SUCCEEDED8(IDirect3DDevice8_GetBackBuffer(dev, 0, D3DBACKBUFFER_TYPE_MONO, &bb_post));
    if (bb_post) {
      D3DSURFACE_DESC desc;
      memset(&desc, 0, sizeof(desc));
      CHECK_SUCCEEDED8(IDirect3DSurface8_GetDesc(bb_post, &desc));
      CHECK_TRUE8(desc.Width == 80u && desc.Height == 60u);
      IDirect3DSurface8_Release(bb_post);
    }

    DWORD val = 0xDEADBEEFu;
    CHECK_SUCCEEDED8(IDirect3DDevice8_GetRenderState(dev, D3DRS_ZBIAS, &val));
    CHECK_TRUE8(val == 0u);
    CHECK_SUCCEEDED8(IDirect3DDevice8_GetRenderState(dev, D3DRS_PATCHSEGMENTS, &val));
    CHECK_TRUE8(val == 0u);
    CHECK_SUCCEEDED8(IDirect3DDevice8_GetRenderState(dev, D3DRS_LINEPATTERN, &val));
    CHECK_TRUE8(val == 0u);
    CHECK_SUCCEEDED8(IDirect3DDevice8_GetTextureStageState(dev, 0, D3DTSS_ADDRESSU, &val));
    CHECK_TRUE8(val == D3DTADDRESS_WRAP);

    CHECK_SUCCEEDED8(
        IDirect3DDevice8_Clear(dev, 0, NULL, D3DCLEAR_TARGET, 0xFF336699u, 1.0f, 0));
    DWORD px = 0;
    CHECK_TRUE8(read_backbuffer_pixel8(dev, 80, 60, 40, 30, &px));
    CHECK_TRUE8(px_r(px) > 0x20u && px_r(px) < 0x48u && px_g(px) > 0x52u && px_g(px) < 0x7Au &&
                px_b(px) > 0x85u && px_b(px) < 0xADu);
  }

  IDirect3DDevice8_Release(dev);
  IDirect3D8_Release(d3d);
  DestroyWindow(hwnd2);
  DestroyWindow(hwnd);
}

/* ------------------------------------------------------------------------- */
/* 4. MIXED vertex processing, SWVP toggle/StateBlock/Reset, ProcessVertices */
/* ------------------------------------------------------------------------- */
void test_d3d8_mixed_vp_swvp_toggle_and_reset(const struct d3d8_api* api) {
  HWND hwnd = create_d3d8_test_window(64, 64);
  CHECK_TRUE8(hwnd != NULL);
  if (!hwnd) return;

  IDirect3D8* d3d = NULL;
  IDirect3DDevice8* dev =
      create_d3d8_device_with_flags(api, hwnd, 64, 64, D3DCREATE_MIXED_VERTEXPROCESSING, &d3d);
  CHECK_TRUE8(dev != NULL && d3d != NULL);
  if (!dev || !d3d) {
    if (dev) IDirect3DDevice8_Release(dev);
    if (d3d) IDirect3D8_Release(d3d);
    DestroyWindow(hwnd);
    return;
  }

  DWORD swvp = 0xDEADBEEFu;
  CHECK_SUCCEEDED8(IDirect3DDevice8_GetRenderState(dev, D3DRS_SOFTWAREVERTEXPROCESSING, &swvp));
  CHECK_TRUE8(swvp == FALSE);

  CHECK_SUCCEEDED8(IDirect3DDevice8_SetRenderState(dev, D3DRS_SOFTWAREVERTEXPROCESSING, TRUE));
  CHECK_SUCCEEDED8(IDirect3DDevice8_GetRenderState(dev, D3DRS_SOFTWAREVERTEXPROCESSING, &swvp));
  CHECK_TRUE8(swvp == TRUE);

  DWORD sb = 0;
  CHECK_SUCCEEDED8(IDirect3DDevice8_BeginStateBlock(dev));
  CHECK_SUCCEEDED8(IDirect3DDevice8_SetRenderState(dev, D3DRS_SOFTWAREVERTEXPROCESSING, FALSE));
  CHECK_SUCCEEDED8(IDirect3DDevice8_EndStateBlock(dev, &sb));
  CHECK_SUCCEEDED8(IDirect3DDevice8_GetRenderState(dev, D3DRS_SOFTWAREVERTEXPROCESSING, &swvp));
  CHECK_TRUE8(swvp == TRUE);
  if (sb) {
    CHECK_SUCCEEDED8(IDirect3DDevice8_ApplyStateBlock(dev, sb));
    CHECK_SUCCEEDED8(IDirect3DDevice8_GetRenderState(dev, D3DRS_SOFTWAREVERTEXPROCESSING, &swvp));
    CHECK_TRUE8(swvp == FALSE);
    CHECK_SUCCEEDED8(IDirect3DDevice8_DeleteStateBlock(dev, sb));
  }

  CHECK_SUCCEEDED8(IDirect3DDevice8_SetRenderState(dev, D3DRS_SOFTWAREVERTEXPROCESSING, TRUE));
  D3DDISPLAYMODE dm;
  memset(&dm, 0, sizeof(dm));
  CHECK_SUCCEEDED8(IDirect3D8_GetAdapterDisplayMode(d3d, D3DADAPTER_DEFAULT, &dm));

  D3DPRESENT_PARAMETERS pp;
  memset(&pp, 0, sizeof(pp));
  pp.Windowed = TRUE;
  pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
  pp.BackBufferWidth = 64;
  pp.BackBufferHeight = 64;
  pp.BackBufferFormat = dm.Format;
  pp.BackBufferCount = 1;
  pp.EnableAutoDepthStencil = TRUE;
  pp.AutoDepthStencilFormat = D3DFMT_D24S8;
  pp.hDeviceWindow = hwnd;
  HRESULT hr = IDirect3DDevice8_Reset(dev, &pp);
  if (FAILED(hr)) {
    pp.AutoDepthStencilFormat = D3DFMT_D16;
    hr = IDirect3DDevice8_Reset(dev, &pp);
  }
  CHECK_SUCCEEDED8(hr);
  CHECK_SUCCEEDED8(IDirect3DDevice8_GetRenderState(dev, D3DRS_SOFTWAREVERTEXPROCESSING, &swvp));
  CHECK_TRUE8(swvp == FALSE);

  CHECK_SUCCEEDED8(IDirect3DDevice8_SetRenderState(dev, D3DRS_SOFTWAREVERTEXPROCESSING, TRUE));
  set_identity_transforms(dev);
  D3DVIEWPORT8 vp = {0, 0, 64, 64, 0.0f, 1.0f};
  CHECK_SUCCEEDED8(IDirect3DDevice8_SetViewport(dev, &vp));
  CHECK_SUCCEEDED8(IDirect3DDevice8_SetRenderState(dev, D3DRS_LIGHTING, FALSE));

  static const struct PosColorVertexExt kSrcVerts[3] = {
      {0.0f, 0.0f, 0.5f, 0xFF00FF00u},
      {1.0f, 0.0f, 0.5f, 0xFFFF0000u},
      {0.0f, 1.0f, 0.5f, 0xFF0000FFu},
  };
  IDirect3DVertexBuffer8* src_vb = NULL;
  IDirect3DVertexBuffer8* dst_vb = NULL;
  CHECK_SUCCEEDED8(IDirect3DDevice8_CreateVertexBuffer(
      dev, sizeof(kSrcVerts), 0, D3DFVF_XYZ | D3DFVF_DIFFUSE, D3DPOOL_MANAGED, &src_vb));
  CHECK_SUCCEEDED8(IDirect3DDevice8_CreateVertexBuffer(
      dev, 3u * sizeof(struct PosColorRhwVertex), 0, D3DFVF_XYZRHW | D3DFVF_DIFFUSE,
      D3DPOOL_SYSTEMMEM, &dst_vb));
  if (src_vb && dst_vb) {
    BYTE* ptr = NULL;
    CHECK_SUCCEEDED8(IDirect3DVertexBuffer8_Lock(src_vb, 0, sizeof(kSrcVerts), &ptr, 0));
    if (ptr) {
      memcpy(ptr, kSrcVerts, sizeof(kSrcVerts));
      CHECK_SUCCEEDED8(IDirect3DVertexBuffer8_Unlock(src_vb));
    }
    CHECK_SUCCEEDED8(IDirect3DDevice8_SetStreamSource(dev, 0, src_vb,
                                                      sizeof(struct PosColorVertexExt)));
    CHECK_SUCCEEDED8(IDirect3DDevice8_SetVertexShader(dev, D3DFVF_XYZ | D3DFVF_DIFFUSE));
    hr = IDirect3DDevice8_ProcessVertices(dev, 0, 0, 3, dst_vb, 0);
    CHECK_SUCCEEDED8(hr);
    if (SUCCEEDED(hr)) {
      ptr = NULL;
      CHECK_SUCCEEDED8(
          IDirect3DVertexBuffer8_Lock(dst_vb, 0, 3u * sizeof(struct PosColorRhwVertex), &ptr,
                                      D3DLOCK_READONLY));
      if (ptr) {
        const struct PosColorRhwVertex* out = (const struct PosColorRhwVertex*)ptr;
        CHECK_TRUE8(fabsf(out[0].x - 32.0f) < 1.0f && fabsf(out[0].y - 32.0f) < 1.0f &&
                    out[0].rhw > 0.0f);
        CHECK_SUCCEEDED8(IDirect3DVertexBuffer8_Unlock(dst_vb));
      }
    }
  }

  if (dst_vb) IDirect3DVertexBuffer8_Release(dst_vb);
  if (src_vb) IDirect3DVertexBuffer8_Release(src_vb);
  IDirect3DDevice8_Release(dev);
  IDirect3D8_Release(d3d);
  DestroyWindow(hwnd);
}

/* ------------------------------------------------------------------------- */
/* 5. DrawPrimitiveUP, DrawIndexedPrimitiveUP, multi-stream D3DVSD, FFP decl */
/* ------------------------------------------------------------------------- */
void test_d3d8_draw_up_and_multistream_d3dvsd_visual(const struct d3d8_api* api) {
  HWND hwnd = create_d3d8_test_window(64, 64);
  CHECK_TRUE8(hwnd != NULL);
  if (!hwnd) return;
  IDirect3DDevice8* dev = create_d3d8_test_device(api, hwnd, 64, 64, NULL);
  CHECK_TRUE8(dev != NULL);
  if (!dev) {
    DestroyWindow(hwnd);
    return;
  }

  CHECK_SUCCEEDED8(IDirect3DDevice8_SetRenderState(dev, D3DRS_CULLMODE, D3DCULL_NONE));
  CHECK_SUCCEEDED8(IDirect3DDevice8_SetRenderState(dev, D3DRS_ZENABLE, FALSE));
  CHECK_SUCCEEDED8(IDirect3DDevice8_SetRenderState(dev, D3DRS_LIGHTING, FALSE));
  CHECK_SUCCEEDED8(IDirect3DDevice8_SetTextureStageState(dev, 0, D3DTSS_COLOROP, D3DTOP_SELECTARG1));
  CHECK_SUCCEEDED8(IDirect3DDevice8_SetTextureStageState(dev, 0, D3DTSS_COLORARG1, D3DTA_DIFFUSE));

  /* Subtest A: DrawPrimitiveUP */
  const struct PosColorRhwVertex quad_red[4] = {
      {0.0f, 0.0f, 0.5f, 1.0f, 0xFFFF0000u},
      {64.0f, 0.0f, 0.5f, 1.0f, 0xFFFF0000u},
      {0.0f, 64.0f, 0.5f, 1.0f, 0xFFFF0000u},
      {64.0f, 64.0f, 0.5f, 1.0f, 0xFFFF0000u},
  };
  CHECK_SUCCEEDED8(IDirect3DDevice8_SetVertexShader(dev, D3DFVF_XYZRHW | D3DFVF_DIFFUSE));
  CHECK_SUCCEEDED8(IDirect3DDevice8_SetPixelShader(dev, 0));
  CHECK_SUCCEEDED8(IDirect3DDevice8_Clear(dev, 0, NULL, D3DCLEAR_TARGET, 0xFF000000u, 1.0f, 0));
  CHECK_SUCCEEDED8(IDirect3DDevice8_BeginScene(dev));
  CHECK_SUCCEEDED8(IDirect3DDevice8_DrawPrimitiveUP(dev, D3DPT_TRIANGLESTRIP, 2, quad_red,
                                                    sizeof(quad_red[0])));
  CHECK_SUCCEEDED8(IDirect3DDevice8_EndScene(dev));
  DWORD px = 0;
  CHECK_TRUE8(read_backbuffer_pixel8(dev, 64, 64, 32, 32, &px));
  CHECK_TRUE8(px_r(px) > 0xC0u && px_g(px) < 0x20u && px_b(px) < 0x20u);

  /* Subtest B: DrawIndexedPrimitiveUP */
  const struct PosColorRhwVertex quad_blue[4] = {
      {0.0f, 0.0f, 0.5f, 1.0f, 0xFF0000FFu},
      {64.0f, 0.0f, 0.5f, 1.0f, 0xFF0000FFu},
      {0.0f, 64.0f, 0.5f, 1.0f, 0xFF0000FFu},
      {64.0f, 64.0f, 0.5f, 1.0f, 0xFF0000FFu},
  };
  static const WORD kQuadIdx[6] = {0, 1, 2, 2, 1, 3};
  CHECK_SUCCEEDED8(IDirect3DDevice8_Clear(dev, 0, NULL, D3DCLEAR_TARGET, 0xFF000000u, 1.0f, 0));
  CHECK_SUCCEEDED8(IDirect3DDevice8_BeginScene(dev));
  CHECK_SUCCEEDED8(IDirect3DDevice8_DrawIndexedPrimitiveUP(
      dev, D3DPT_TRIANGLELIST, 0, 4, 2, kQuadIdx, D3DFMT_INDEX16, quad_blue,
      sizeof(quad_blue[0])));
  CHECK_SUCCEEDED8(IDirect3DDevice8_EndScene(dev));
  px = 0;
  CHECK_TRUE8(read_backbuffer_pixel8(dev, 64, 64, 32, 32, &px));
  CHECK_TRUE8(px_b(px) > 0xC0u && px_r(px) < 0x20u && px_g(px) < 0x20u);

  /* Subtest C: Multi-stream D3DVSD + vs_1_1 + ps_1_1 */
  static const float kPosStream[3][3] = {
      {-1.0f, -1.0f, 0.5f},
      {-1.0f, 3.0f, 0.5f},
      {3.0f, -1.0f, 0.5f},
  };
  static const DWORD kColStream[3] = {0xFF00FFFFu, 0xFF00FFFFu, 0xFF00FFFFu};
  IDirect3DVertexBuffer8* vb_pos = NULL;
  IDirect3DVertexBuffer8* vb_col = NULL;
  CHECK_SUCCEEDED8(IDirect3DDevice8_CreateVertexBuffer(dev, sizeof(kPosStream), 0, 0,
                                                       D3DPOOL_MANAGED, &vb_pos));
  CHECK_SUCCEEDED8(IDirect3DDevice8_CreateVertexBuffer(dev, sizeof(kColStream), 0, 0,
                                                       D3DPOOL_MANAGED, &vb_col));
  static const DWORD kMultiDecl[] = {
      D3DVSD_STREAM(0),
      D3DVSD_REG(D3DVSDE_POSITION, D3DVSDT_FLOAT3),
      D3DVSD_STREAM(1),
      D3DVSD_REG(D3DVSDE_DIFFUSE, D3DVSDT_D3DCOLOR),
      D3DVSD_END(),
  };
  static const DWORD kMultiVs[] = {
      0xFFFE0101u,                           /* vs_1_1 */
      0x00000001u, 0xC00F0000u, 0x90E40000u, /* mov oPos, v0 */
      0x00000001u, 0xD00F0000u, 0x90E40005u, /* mov oD0, v5 */
      0x0000FFFFu,                           /* end */
  };
  static const DWORD kPassthroughPs[] = {
      0xFFFF0101u,                           /* ps_1_1 */
      0x00000001u, 0x800F0000u, 0x90E40000u, /* mov r0, v0 */
      0x0000FFFFu,                           /* end */
  };
  if (vb_pos && vb_col) {
    BYTE* ptr = NULL;
    CHECK_SUCCEEDED8(IDirect3DVertexBuffer8_Lock(vb_pos, 0, sizeof(kPosStream), &ptr, 0));
    if (ptr) {
      memcpy(ptr, kPosStream, sizeof(kPosStream));
      CHECK_SUCCEEDED8(IDirect3DVertexBuffer8_Unlock(vb_pos));
    }
    ptr = NULL;
    CHECK_SUCCEEDED8(IDirect3DVertexBuffer8_Lock(vb_col, 0, sizeof(kColStream), &ptr, 0));
    if (ptr) {
      memcpy(ptr, kColStream, sizeof(kColStream));
      CHECK_SUCCEEDED8(IDirect3DVertexBuffer8_Unlock(vb_col));
    }

    DWORD vs = 0;
    DWORD ps = 0;
    CHECK_SUCCEEDED8(IDirect3DDevice8_CreateVertexShader(dev, kMultiDecl, kMultiVs, &vs, 0));
    CHECK_SUCCEEDED8(IDirect3DDevice8_CreatePixelShader(dev, kPassthroughPs, &ps));
    CHECK_SUCCEEDED8(IDirect3DDevice8_SetStreamSource(dev, 0, vb_pos, sizeof(float) * 3));
    CHECK_SUCCEEDED8(IDirect3DDevice8_SetStreamSource(dev, 1, vb_col, sizeof(DWORD)));
    CHECK_SUCCEEDED8(IDirect3DDevice8_SetVertexShader(dev, vs));
    CHECK_SUCCEEDED8(IDirect3DDevice8_SetPixelShader(dev, ps));
    CHECK_SUCCEEDED8(IDirect3DDevice8_Clear(dev, 0, NULL, D3DCLEAR_TARGET, 0xFF000000u, 1.0f, 0));
    CHECK_SUCCEEDED8(IDirect3DDevice8_BeginScene(dev));
    CHECK_SUCCEEDED8(IDirect3DDevice8_DrawPrimitive(dev, D3DPT_TRIANGLELIST, 0, 1));
    CHECK_SUCCEEDED8(IDirect3DDevice8_EndScene(dev));
    px = 0;
    CHECK_TRUE8(read_backbuffer_pixel8(dev, 64, 64, 32, 32, &px));
    CHECK_TRUE8(px_r(px) < 0x40u && px_g(px) > 0xC0u && px_b(px) > 0xC0u);
    if (vs) CHECK_SUCCEEDED8(IDirect3DDevice8_DeleteVertexShader(dev, vs));
    if (ps) CHECK_SUCCEEDED8(IDirect3DDevice8_DeletePixelShader(dev, ps));
  }
  if (vb_pos) IDirect3DVertexBuffer8_Release(vb_pos);
  if (vb_col) IDirect3DVertexBuffer8_Release(vb_col);

  /* Subtest D: FFP custom D3DVSD declaration with pFunc == NULL */
  static const DWORD kFfpDecl[] = {
      D3DVSD_STREAM(0),
      D3DVSD_REG(D3DVSDE_POSITION, D3DVSDT_FLOAT3),
      D3DVSD_REG(D3DVSDE_DIFFUSE, D3DVSDT_D3DCOLOR),
      D3DVSD_END(),
  };
  static const struct PosColorVertexExt kQuadYellow[4] = {
      {-1.0f, -1.0f, 0.5f, 0xFFFFFF00u},
      {1.0f, -1.0f, 0.5f, 0xFFFFFF00u},
      {-1.0f, 1.0f, 0.5f, 0xFFFFFF00u},
      {1.0f, 1.0f, 0.5f, 0xFFFFFF00u},
  };
  DWORD ffp_vs = 0;
  CHECK_SUCCEEDED8(IDirect3DDevice8_CreateVertexShader(dev, kFfpDecl, NULL, &ffp_vs, 0));
  if (ffp_vs) {
    set_identity_transforms(dev);
    CHECK_SUCCEEDED8(IDirect3DDevice8_SetVertexShader(dev, ffp_vs));
    CHECK_SUCCEEDED8(IDirect3DDevice8_SetPixelShader(dev, 0));
    CHECK_SUCCEEDED8(IDirect3DDevice8_Clear(dev, 0, NULL, D3DCLEAR_TARGET, 0xFF000000u, 1.0f, 0));
    CHECK_SUCCEEDED8(IDirect3DDevice8_BeginScene(dev));
    CHECK_SUCCEEDED8(IDirect3DDevice8_DrawPrimitiveUP(dev, D3DPT_TRIANGLESTRIP, 2, kQuadYellow,
                                                      sizeof(kQuadYellow[0])));
    CHECK_SUCCEEDED8(IDirect3DDevice8_EndScene(dev));
    px = 0;
    CHECK_TRUE8(read_backbuffer_pixel8(dev, 64, 64, 32, 32, &px));
    CHECK_TRUE8(px_r(px) > 0xC0u && px_g(px) > 0xC0u && px_b(px) < 0x40u);
    CHECK_SUCCEEDED8(IDirect3DDevice8_DeleteVertexShader(dev, ffp_vs));
  }

  static const DWORD kBadNormalDecl[] = {
      D3DVSD_STREAM(0),
      D3DVSD_REG(D3DVSDE_POSITION, D3DVSDT_FLOAT3),
      D3DVSD_REG(D3DVSDE_NORMAL, D3DVSDT_FLOAT2),
      D3DVSD_END(),
  };
  DWORD bad_vs = 0;
  CHECK_HR8(IDirect3DDevice8_CreateVertexShader(dev, kBadNormalDecl, NULL, &bad_vs, 0),
            D3DERR_INVALIDCALL);

  IDirect3DDevice8_Release(dev);
  DestroyWindow(hwnd);
}

/* ------------------------------------------------------------------------- */
/* 6. SetClipPlane / GetClipPlane and 2-pass stencil mask visual             */
/* ------------------------------------------------------------------------- */
void test_d3d8_clip_planes_and_stencil_visual(const struct d3d8_api* api) {
  HWND hwnd = create_d3d8_test_window(64, 64);
  CHECK_TRUE8(hwnd != NULL);
  if (!hwnd) return;
  IDirect3DDevice8* dev = create_d3d8_test_device(api, hwnd, 64, 64, NULL);
  CHECK_TRUE8(dev != NULL);
  if (!dev) {
    DestroyWindow(hwnd);
    return;
  }

  set_identity_transforms(dev);
  CHECK_SUCCEEDED8(IDirect3DDevice8_SetRenderState(dev, D3DRS_CULLMODE, D3DCULL_NONE));
  CHECK_SUCCEEDED8(IDirect3DDevice8_SetRenderState(dev, D3DRS_ZENABLE, FALSE));
  CHECK_SUCCEEDED8(IDirect3DDevice8_SetRenderState(dev, D3DRS_LIGHTING, FALSE));
  CHECK_SUCCEEDED8(IDirect3DDevice8_SetVertexShader(dev, D3DFVF_XYZ | D3DFVF_DIFFUSE));
  CHECK_SUCCEEDED8(IDirect3DDevice8_SetPixelShader(dev, 0));
  CHECK_SUCCEEDED8(IDirect3DDevice8_SetTextureStageState(dev, 0, D3DTSS_COLOROP, D3DTOP_SELECTARG1));
  CHECK_SUCCEEDED8(IDirect3DDevice8_SetTextureStageState(dev, 0, D3DTSS_COLORARG1, D3DTA_DIFFUSE));

  /* Subtest A: Clip plane x >= 0 */
  const float plane[4] = {1.0f, 0.0f, 0.0f, 0.0f};
  float got_plane[4] = {0.0f, 0.0f, 0.0f, 0.0f};
  CHECK_SUCCEEDED8(IDirect3DDevice8_SetClipPlane(dev, 0, plane));
  CHECK_SUCCEEDED8(IDirect3DDevice8_GetClipPlane(dev, 0, got_plane));
  CHECK_TRUE8(got_plane[0] == plane[0] && got_plane[1] == plane[1] && got_plane[2] == plane[2] &&
              got_plane[3] == plane[3]);

  static const struct PosColorVertexExt kQuadGreen[4] = {
      {-1.0f, -1.0f, 0.5f, 0xFF00FF00u},
      {1.0f, -1.0f, 0.5f, 0xFF00FF00u},
      {-1.0f, 1.0f, 0.5f, 0xFF00FF00u},
      {1.0f, 1.0f, 0.5f, 0xFF00FF00u},
  };
  CHECK_SUCCEEDED8(IDirect3DDevice8_SetRenderState(dev, D3DRS_CLIPPLANEENABLE, D3DCLIPPLANE0));
  CHECK_SUCCEEDED8(IDirect3DDevice8_Clear(dev, 0, NULL, D3DCLEAR_TARGET, 0xFF000000u, 1.0f, 0));
  CHECK_SUCCEEDED8(IDirect3DDevice8_BeginScene(dev));
  CHECK_SUCCEEDED8(IDirect3DDevice8_DrawPrimitiveUP(dev, D3DPT_TRIANGLESTRIP, 2, kQuadGreen,
                                                    sizeof(kQuadGreen[0])));
  CHECK_SUCCEEDED8(IDirect3DDevice8_EndScene(dev));

  DWORD px_left = 0;
  DWORD px_right = 0;
  CHECK_TRUE8(read_backbuffer_pixel8(dev, 64, 64, 16, 32, &px_left));
  CHECK_TRUE8(read_backbuffer_pixel8(dev, 64, 64, 48, 32, &px_right));
  CHECK_TRUE8(px_g(px_left) < 0x20u && px_g(px_right) > 0xC0u);
  CHECK_SUCCEEDED8(IDirect3DDevice8_SetRenderState(dev, D3DRS_CLIPPLANEENABLE, 0));

  /* Subtest B: 2-pass stencil mask (left half = 1) */
  static const struct PosColorVertexExt kLeftHalf[4] = {
      {-1.0f, -1.0f, 0.5f, 0xFFFFFFFFu},
      {0.0f, -1.0f, 0.5f, 0xFFFFFFFFu},
      {-1.0f, 1.0f, 0.5f, 0xFFFFFFFFu},
      {0.0f, 1.0f, 0.5f, 0xFFFFFFFFu},
  };
  static const struct PosColorVertexExt kQuadBlue[4] = {
      {-1.0f, -1.0f, 0.5f, 0xFF0000FFu},
      {1.0f, -1.0f, 0.5f, 0xFF0000FFu},
      {-1.0f, 1.0f, 0.5f, 0xFF0000FFu},
      {1.0f, 1.0f, 0.5f, 0xFF0000FFu},
  };
  CHECK_SUCCEEDED8(IDirect3DDevice8_Clear(
      dev, 0, NULL, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER | D3DCLEAR_STENCIL, 0xFF000000u, 1.0f, 0));
  CHECK_SUCCEEDED8(IDirect3DDevice8_BeginScene(dev));
  CHECK_SUCCEEDED8(IDirect3DDevice8_SetRenderState(dev, D3DRS_STENCILENABLE, TRUE));
  CHECK_SUCCEEDED8(IDirect3DDevice8_SetRenderState(dev, D3DRS_STENCILFUNC, D3DCMP_ALWAYS));
  CHECK_SUCCEEDED8(IDirect3DDevice8_SetRenderState(dev, D3DRS_STENCILPASS, D3DSTENCILOP_REPLACE));
  CHECK_SUCCEEDED8(IDirect3DDevice8_SetRenderState(dev, D3DRS_STENCILREF, 1));
  CHECK_SUCCEEDED8(IDirect3DDevice8_SetRenderState(dev, D3DRS_COLORWRITEENABLE, 0));
  CHECK_SUCCEEDED8(IDirect3DDevice8_DrawPrimitiveUP(dev, D3DPT_TRIANGLESTRIP, 2, kLeftHalf,
                                                    sizeof(kLeftHalf[0])));
  CHECK_SUCCEEDED8(IDirect3DDevice8_SetRenderState(dev, D3DRS_COLORWRITEENABLE, 0xFu));
  CHECK_SUCCEEDED8(IDirect3DDevice8_SetRenderState(dev, D3DRS_STENCILFUNC, D3DCMP_EQUAL));
  CHECK_SUCCEEDED8(IDirect3DDevice8_SetRenderState(dev, D3DRS_STENCILPASS, D3DSTENCILOP_KEEP));
  CHECK_SUCCEEDED8(IDirect3DDevice8_DrawPrimitiveUP(dev, D3DPT_TRIANGLESTRIP, 2, kQuadBlue,
                                                    sizeof(kQuadBlue[0])));
  CHECK_SUCCEEDED8(IDirect3DDevice8_EndScene(dev));

  px_left = 0;
  px_right = 0;
  CHECK_TRUE8(read_backbuffer_pixel8(dev, 64, 64, 16, 32, &px_left));
  CHECK_TRUE8(read_backbuffer_pixel8(dev, 64, 64, 48, 32, &px_right));
  CHECK_TRUE8(px_b(px_left) > 0xC0u && px_b(px_right) < 0x20u);

  IDirect3DDevice8_Release(dev);
  DestroyWindow(hwnd);
}

/* ------------------------------------------------------------------------- */
/* 7. ps_1_1..ps_1_4 legacy texture ops visual readback                      */
/* ------------------------------------------------------------------------- */
void test_d3d8_ps1x_legacy_tex_ops_visual(const struct d3d8_api* api) {
  HWND hwnd = create_d3d8_test_window(64, 64);
  CHECK_TRUE8(hwnd != NULL);
  if (!hwnd) return;
  IDirect3DDevice8* dev = create_d3d8_test_device(api, hwnd, 64, 64, NULL);
  CHECK_TRUE8(dev != NULL);
  if (!dev) {
    DestroyWindow(hwnd);
    return;
  }

  static const DWORD kDecl[] = {
      D3DVSD_STREAM(0),
      D3DVSD_REG(D3DVSDE_POSITION, D3DVSDT_FLOAT3),
      D3DVSD_REG(D3DVSDE_TEXCOORD0, D3DVSDT_FLOAT2),
      D3DVSD_REG(D3DVSDE_TEXCOORD1, D3DVSDT_FLOAT2),
      D3DVSD_END(),
  };
  static const DWORD kVsUv2[] = {
      0xFFFE0101u,                           /* vs_1_1 */
      0x00000001u, 0xC00F0000u, 0x90E40000u, /* mov oPos, v0 */
      0x00000001u, 0xE00F0000u, 0x90E40007u, /* mov oT0, v7 */
      0x00000001u, 0xE00F0001u, 0x90E40008u, /* mov oT1, v8 */
      0x0000FFFFu,                           /* end */
  };

  /* ps_1_2: tex t0; texreg2ar t1, t0; mov r0, t1 */
  static const DWORD kPsTexReg2Ar[] = {
      0xFFFF0102u,
      0x00000042u, 0xB00F0000u,
      0x00000045u, 0xB00F0001u, 0xB0E40000u,
      0x00000001u, 0x800F0000u, 0xB0E40001u,
      0x0000FFFFu,
  };
  /* ps_1_2: tex t0; texreg2gb t1, t0; mov r0, t1 */
  static const DWORD kPsTexReg2Gb[] = {
      0xFFFF0102u,
      0x00000042u, 0xB00F0000u,
      0x00000046u, 0xB00F0001u, 0xB0E40000u,
      0x00000001u, 0x800F0000u, 0xB0E40001u,
      0x0000FFFFu,
  };
  /* ps_1_1: tex t0; texbem t1, t0; mov r0, t1 */
  static const DWORD kPsTexBem[] = {
      0xFFFF0101u,
      0x00000042u, 0xB00F0000u,
      0x00000043u, 0xB00F0001u, 0xB0E40000u,
      0x00000001u, 0x800F0000u, 0xB0E40001u,
      0x0000FFFFu,
  };
  /* ps_1_4: texcrd r0.rgb, t0; phase; texld r0, r0; mul r0, r0, c0 */
  static const DWORD kPs14Phase[] = {
      0xFFFF0104u,
      0x00000040u, 0x80070000u, 0xB0E40000u,
      0x0000FFFDu,
      0x00000042u, 0x800F0000u, 0x80E40000u,
      0x00000005u, 0x800F0000u, 0x80E40000u, 0xA0E40000u,
      0x0000FFFFu,
  };

  IDirect3DTexture8* tex_quad = create_quadrant_texture8(dev);
  IDirect3DTexture8* tex_ar = create_solid_texture8(dev, 2, 2, 0xE0E02020u);
  IDirect3DTexture8* tex_gb = create_solid_texture8(dev, 2, 2, 0xFF2020E0u);
  IDirect3DTexture8* tex_bump = NULL;
  CHECK_SUCCEEDED8(
      IDirect3DDevice8_CreateTexture(dev, 2, 2, 1, 0, D3DFMT_V8U8, D3DPOOL_MANAGED, &tex_bump));
  if (tex_bump) {
    D3DLOCKED_RECT lr;
    memset(&lr, 0, sizeof(lr));
    if (SUCCEEDED(IDirect3DTexture8_LockRect(tex_bump, 0, &lr, NULL, 0)) && lr.pBits) {
      for (UINT y = 0; y < 2; ++y) {
        WORD* row = (WORD*)((BYTE*)lr.pBits + (size_t)y * (size_t)lr.Pitch);
        row[0] = 0x7F7Fu;
        row[1] = 0x7F7Fu;
      }
      IDirect3DTexture8_UnlockRect(tex_bump, 0);
    }
  }

  DWORD vs = 0;
  DWORD ps_ar = 0;
  DWORD ps_gb = 0;
  DWORD ps_bem = 0;
  DWORD ps_14 = 0;
  CHECK_SUCCEEDED8(IDirect3DDevice8_CreateVertexShader(dev, kDecl, kVsUv2, &vs, 0));
  CHECK_SUCCEEDED8(IDirect3DDevice8_CreatePixelShader(dev, kPsTexReg2Ar, &ps_ar));
  CHECK_SUCCEEDED8(IDirect3DDevice8_CreatePixelShader(dev, kPsTexReg2Gb, &ps_gb));
  CHECK_SUCCEEDED8(IDirect3DDevice8_CreatePixelShader(dev, kPsTexBem, &ps_bem));
  CHECK_SUCCEEDED8(IDirect3DDevice8_CreatePixelShader(dev, kPs14Phase, &ps_14));

  if (tex_quad && tex_ar && tex_gb && tex_bump && vs && ps_ar && ps_gb && ps_bem && ps_14) {
    CHECK_SUCCEEDED8(IDirect3DDevice8_SetRenderState(dev, D3DRS_CULLMODE, D3DCULL_NONE));
    CHECK_SUCCEEDED8(IDirect3DDevice8_SetRenderState(dev, D3DRS_ZENABLE, FALSE));
    CHECK_SUCCEEDED8(IDirect3DDevice8_SetRenderState(dev, D3DRS_LIGHTING, FALSE));
    CHECK_SUCCEEDED8(IDirect3DDevice8_SetVertexShader(dev, vs));
    for (DWORD stage = 0; stage < 2; ++stage) {
      CHECK_SUCCEEDED8(
          IDirect3DDevice8_SetTextureStageState(dev, stage, D3DTSS_MINFILTER, D3DTEXF_POINT));
      CHECK_SUCCEEDED8(
          IDirect3DDevice8_SetTextureStageState(dev, stage, D3DTSS_MAGFILTER, D3DTEXF_POINT));
      CHECK_SUCCEEDED8(
          IDirect3DDevice8_SetTextureStageState(dev, stage, D3DTSS_MIPFILTER, D3DTEXF_NONE));
      CHECK_SUCCEEDED8(
          IDirect3DDevice8_SetTextureStageState(dev, stage, D3DTSS_ADDRESSU, D3DTADDRESS_CLAMP));
      CHECK_SUCCEEDED8(
          IDirect3DDevice8_SetTextureStageState(dev, stage, D3DTSS_ADDRESSV, D3DTADDRESS_CLAMP));
    }

    const struct PosUv2Vertex quad_ar_gb[4] = {
        {-1.0f, -1.0f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f},
        {1.0f, -1.0f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f},
        {-1.0f, 1.0f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f},
        {1.0f, 1.0f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f},
    };

    /* Subtest A: texreg2ar -> BR green */
    CHECK_SUCCEEDED8(IDirect3DDevice8_SetTexture(dev, 0, (IDirect3DBaseTexture8*)tex_ar));
    CHECK_SUCCEEDED8(IDirect3DDevice8_SetTexture(dev, 1, (IDirect3DBaseTexture8*)tex_quad));
    CHECK_SUCCEEDED8(IDirect3DDevice8_SetPixelShader(dev, ps_ar));
    CHECK_SUCCEEDED8(IDirect3DDevice8_Clear(dev, 0, NULL, D3DCLEAR_TARGET, 0xFF000000u, 1.0f, 0));
    CHECK_SUCCEEDED8(IDirect3DDevice8_BeginScene(dev));
    CHECK_SUCCEEDED8(IDirect3DDevice8_DrawPrimitiveUP(dev, D3DPT_TRIANGLESTRIP, 2, quad_ar_gb,
                                                      sizeof(quad_ar_gb[0])));
    CHECK_SUCCEEDED8(IDirect3DDevice8_EndScene(dev));
    DWORD px = 0;
    CHECK_TRUE8(read_backbuffer_pixel8(dev, 64, 64, 32, 32, &px));
    CHECK_TRUE8(px_g(px) > 0xC0u && px_r(px) < 0x40u && px_b(px) < 0x40u);

    /* Subtest B: texreg2gb -> BL blue */
    CHECK_SUCCEEDED8(IDirect3DDevice8_SetTexture(dev, 0, (IDirect3DBaseTexture8*)tex_gb));
    CHECK_SUCCEEDED8(IDirect3DDevice8_SetPixelShader(dev, ps_gb));
    CHECK_SUCCEEDED8(IDirect3DDevice8_Clear(dev, 0, NULL, D3DCLEAR_TARGET, 0xFF000000u, 1.0f, 0));
    CHECK_SUCCEEDED8(IDirect3DDevice8_BeginScene(dev));
    CHECK_SUCCEEDED8(IDirect3DDevice8_DrawPrimitiveUP(dev, D3DPT_TRIANGLESTRIP, 2, quad_ar_gb,
                                                      sizeof(quad_ar_gb[0])));
    CHECK_SUCCEEDED8(IDirect3DDevice8_EndScene(dev));
    px = 0;
    CHECK_TRUE8(read_backbuffer_pixel8(dev, 64, 64, 32, 32, &px));
    CHECK_TRUE8(px_b(px) > 0xC0u && px_r(px) < 0x40u && px_g(px) < 0x40u);

    /* Subtest C: texbem (0.25, 0.25) + 0.5 * (1, 1) -> (0.75, 0.75) BR green */
    const struct PosUv2Vertex quad_bem[4] = {
        {-1.0f, -1.0f, 0.5f, 0.5f, 0.5f, 0.25f, 0.25f},
        {1.0f, -1.0f, 0.5f, 0.5f, 0.5f, 0.25f, 0.25f},
        {-1.0f, 1.0f, 0.5f, 0.5f, 0.5f, 0.25f, 0.25f},
        {1.0f, 1.0f, 0.5f, 0.5f, 0.5f, 0.25f, 0.25f},
    };
    CHECK_SUCCEEDED8(IDirect3DDevice8_SetTexture(dev, 0, (IDirect3DBaseTexture8*)tex_bump));
    CHECK_SUCCEEDED8(IDirect3DDevice8_SetTexture(dev, 1, (IDirect3DBaseTexture8*)tex_quad));
    CHECK_SUCCEEDED8(
        IDirect3DDevice8_SetTextureStageState(dev, 1, D3DTSS_BUMPENVMAT00, float_to_bits(0.5f)));
    CHECK_SUCCEEDED8(
        IDirect3DDevice8_SetTextureStageState(dev, 1, D3DTSS_BUMPENVMAT01, float_to_bits(0.0f)));
    CHECK_SUCCEEDED8(
        IDirect3DDevice8_SetTextureStageState(dev, 1, D3DTSS_BUMPENVMAT10, float_to_bits(0.0f)));
    CHECK_SUCCEEDED8(
        IDirect3DDevice8_SetTextureStageState(dev, 1, D3DTSS_BUMPENVMAT11, float_to_bits(0.5f)));
    CHECK_SUCCEEDED8(IDirect3DDevice8_SetPixelShader(dev, ps_bem));
    CHECK_SUCCEEDED8(IDirect3DDevice8_Clear(dev, 0, NULL, D3DCLEAR_TARGET, 0xFF000000u, 1.0f, 0));
    CHECK_SUCCEEDED8(IDirect3DDevice8_BeginScene(dev));
    CHECK_SUCCEEDED8(IDirect3DDevice8_DrawPrimitiveUP(dev, D3DPT_TRIANGLESTRIP, 2, quad_bem,
                                                      sizeof(quad_bem[0])));
    CHECK_SUCCEEDED8(IDirect3DDevice8_EndScene(dev));
    px = 0;
    CHECK_TRUE8(read_backbuffer_pixel8(dev, 64, 64, 32, 32, &px));
    CHECK_TRUE8(px_g(px) > 0xC0u && px_r(px) < 0x40u);

    /* Subtest D: ps_1_4 texcrd / phase / texld / mul */
    const struct PosUv2Vertex quad_14[4] = {
        {-1.0f, -1.0f, 0.5f, 0.75f, 0.75f, 0.0f, 0.0f},
        {1.0f, -1.0f, 0.5f, 0.75f, 0.75f, 0.0f, 0.0f},
        {-1.0f, 1.0f, 0.5f, 0.75f, 0.75f, 0.0f, 0.0f},
        {1.0f, 1.0f, 0.5f, 0.75f, 0.75f, 0.0f, 0.0f},
    };
    const float c0[4] = {0.5f, 0.5f, 1.0f, 1.0f};
    CHECK_SUCCEEDED8(IDirect3DDevice8_SetTexture(dev, 0, (IDirect3DBaseTexture8*)tex_quad));
    CHECK_SUCCEEDED8(IDirect3DDevice8_SetTexture(dev, 1, NULL));
    CHECK_SUCCEEDED8(IDirect3DDevice8_SetPixelShaderConstant(dev, 0, c0, 1));
    CHECK_SUCCEEDED8(IDirect3DDevice8_SetPixelShader(dev, ps_14));
    CHECK_SUCCEEDED8(IDirect3DDevice8_Clear(dev, 0, NULL, D3DCLEAR_TARGET, 0xFF000000u, 1.0f, 0));
    CHECK_SUCCEEDED8(IDirect3DDevice8_BeginScene(dev));
    CHECK_SUCCEEDED8(IDirect3DDevice8_DrawPrimitiveUP(dev, D3DPT_TRIANGLESTRIP, 2, quad_14,
                                                      sizeof(quad_14[0])));
    CHECK_SUCCEEDED8(IDirect3DDevice8_EndScene(dev));
    px = 0;
    CHECK_TRUE8(read_backbuffer_pixel8(dev, 64, 64, 32, 32, &px));
    CHECK_TRUE8(px_g(px) >= 0x60u && px_g(px) <= 0xA0u && px_r(px) < 0x20u && px_b(px) < 0x20u);
  }

  if (vs) IDirect3DDevice8_DeleteVertexShader(dev, vs);
  if (ps_ar) IDirect3DDevice8_DeletePixelShader(dev, ps_ar);
  if (ps_gb) IDirect3DDevice8_DeletePixelShader(dev, ps_gb);
  if (ps_bem) IDirect3DDevice8_DeletePixelShader(dev, ps_bem);
  if (ps_14) IDirect3DDevice8_DeletePixelShader(dev, ps_14);
  if (tex_bump) IDirect3DTexture8_Release(tex_bump);
  if (tex_gb) IDirect3DTexture8_Release(tex_gb);
  if (tex_ar) IDirect3DTexture8_Release(tex_ar);
  if (tex_quad) IDirect3DTexture8_Release(tex_quad);
  IDirect3DDevice8_Release(dev);
  DestroyWindow(hwnd);
}

/* ------------------------------------------------------------------------- */
/* 8. vs_1_1 D3DVSD_CONST re-patching & D3DVSD_SKIP visual verification      */
/* ------------------------------------------------------------------------- */
void test_d3d8_vs11_d3dvsd_const_and_skip_visual(const struct d3d8_api* api) {
  HWND hwnd = create_d3d8_test_window(64, 64);
  CHECK_TRUE8(hwnd != NULL);
  if (!hwnd) return;
  IDirect3DDevice8* dev = create_d3d8_test_device(api, hwnd, 64, 64, NULL);
  CHECK_TRUE8(dev != NULL);
  if (!dev) {
    DestroyWindow(hwnd);
    return;
  }

  static const DWORD kDeclRed[] = {
      D3DVSD_STREAM(0),
      D3DVSD_REG(D3DVSDE_POSITION, D3DVSDT_FLOAT3),
      D3DVSD_SKIP(1),
      D3DVSD_CONST(4, 1),
      0x3F800000u, 0x00000000u, 0x00000000u, 0x3F800000u, /* red */
      D3DVSD_END(),
  };
  static const DWORD kDeclGreen[] = {
      D3DVSD_STREAM(0),
      D3DVSD_REG(D3DVSDE_POSITION, D3DVSDT_FLOAT3),
      D3DVSD_SKIP(1),
      D3DVSD_CONST(4, 1),
      0x00000000u, 0x3F800000u, 0x00000000u, 0x3F800000u, /* green */
      D3DVSD_END(),
  };
  static const DWORD kVsC4[] = {
      0xFFFE0101u,                           /* vs_1_1 */
      0x00000001u, 0xC00F0000u, 0x90E40000u, /* mov oPos, v0 */
      0x00000001u, 0xD00F0000u, 0xA0E40004u, /* mov oD0, c4 */
      0x0000FFFFu,                           /* end */
  };
  static const DWORD kPsV0[] = {
      0xFFFF0101u,                           /* ps_1_1 */
      0x00000001u, 0x800F0000u, 0x90E40000u, /* mov r0, v0 */
      0x0000FFFFu,                           /* end */
  };

  struct PosSkipVertex {
    float x, y, z;
    DWORD dummy;
  };
  static const struct PosSkipVertex kVerts[3] = {
      {-1.0f, -1.0f, 0.5f, 0xDEADBEEFu},
      {-1.0f, 3.0f, 0.5f, 0xCAFEBABEu},
      {3.0f, -1.0f, 0.5f, 0x12345678u},
  };

  DWORD vs_red = 0;
  DWORD vs_green = 0;
  DWORD ps = 0;
  CHECK_SUCCEEDED8(IDirect3DDevice8_CreateVertexShader(dev, kDeclRed, kVsC4, &vs_red, 0));
  CHECK_SUCCEEDED8(IDirect3DDevice8_CreateVertexShader(dev, kDeclGreen, kVsC4, &vs_green, 0));
  CHECK_SUCCEEDED8(IDirect3DDevice8_CreatePixelShader(dev, kPsV0, &ps));

  if (vs_red && vs_green && ps) {
    CHECK_SUCCEEDED8(IDirect3DDevice8_SetRenderState(dev, D3DRS_CULLMODE, D3DCULL_NONE));
    CHECK_SUCCEEDED8(IDirect3DDevice8_SetRenderState(dev, D3DRS_ZENABLE, FALSE));
    CHECK_SUCCEEDED8(IDirect3DDevice8_SetRenderState(dev, D3DRS_LIGHTING, FALSE));
    CHECK_SUCCEEDED8(IDirect3DDevice8_SetPixelShader(dev, ps));

    /* Bind vs_red -> red */
    CHECK_SUCCEEDED8(IDirect3DDevice8_SetVertexShader(dev, vs_red));
    float c4[4] = {0};
    CHECK_SUCCEEDED8(IDirect3DDevice8_GetVertexShaderConstant(dev, 4, c4, 1));
    CHECK_TRUE8(c4[0] == 1.0f && c4[1] == 0.0f && c4[2] == 0.0f && c4[3] == 1.0f);
    CHECK_SUCCEEDED8(IDirect3DDevice8_Clear(dev, 0, NULL, D3DCLEAR_TARGET, 0xFF000000u, 1.0f, 0));
    CHECK_SUCCEEDED8(IDirect3DDevice8_BeginScene(dev));
    CHECK_SUCCEEDED8(
        IDirect3DDevice8_DrawPrimitiveUP(dev, D3DPT_TRIANGLELIST, 1, kVerts, sizeof(kVerts[0])));
    CHECK_SUCCEEDED8(IDirect3DDevice8_EndScene(dev));
    DWORD px = 0;
    CHECK_TRUE8(read_backbuffer_pixel8(dev, 64, 64, 32, 32, &px));
    CHECK_TRUE8(px_r(px) > 0xC0u && px_g(px) < 0x40u && px_b(px) < 0x40u);

    /* Overwrite c4 with blue -> blue */
    const float blue[4] = {0.0f, 0.0f, 1.0f, 1.0f};
    CHECK_SUCCEEDED8(IDirect3DDevice8_SetVertexShaderConstant(dev, 4, blue, 1));
    CHECK_SUCCEEDED8(IDirect3DDevice8_Clear(dev, 0, NULL, D3DCLEAR_TARGET, 0xFF000000u, 1.0f, 0));
    CHECK_SUCCEEDED8(IDirect3DDevice8_BeginScene(dev));
    CHECK_SUCCEEDED8(
        IDirect3DDevice8_DrawPrimitiveUP(dev, D3DPT_TRIANGLELIST, 1, kVerts, sizeof(kVerts[0])));
    CHECK_SUCCEEDED8(IDirect3DDevice8_EndScene(dev));
    px = 0;
    CHECK_TRUE8(read_backbuffer_pixel8(dev, 64, 64, 32, 32, &px));
    CHECK_TRUE8(px_b(px) > 0xC0u && px_r(px) < 0x40u && px_g(px) < 0x40u);

    /* Re-bind same active handle vs_red -> D3DVSD_CONST must re-patch c4 back to red */
    CHECK_SUCCEEDED8(IDirect3DDevice8_SetVertexShader(dev, vs_red));
    memset(c4, 0, sizeof(c4));
    CHECK_SUCCEEDED8(IDirect3DDevice8_GetVertexShaderConstant(dev, 4, c4, 1));
    CHECK_TRUE8(c4[0] == 1.0f && c4[1] == 0.0f && c4[2] == 0.0f && c4[3] == 1.0f);
    CHECK_SUCCEEDED8(IDirect3DDevice8_Clear(dev, 0, NULL, D3DCLEAR_TARGET, 0xFF000000u, 1.0f, 0));
    CHECK_SUCCEEDED8(IDirect3DDevice8_BeginScene(dev));
    CHECK_SUCCEEDED8(
        IDirect3DDevice8_DrawPrimitiveUP(dev, D3DPT_TRIANGLELIST, 1, kVerts, sizeof(kVerts[0])));
    CHECK_SUCCEEDED8(IDirect3DDevice8_EndScene(dev));
    px = 0;
    CHECK_TRUE8(read_backbuffer_pixel8(dev, 64, 64, 32, 32, &px));
    CHECK_TRUE8(px_r(px) > 0xC0u && px_g(px) < 0x40u && px_b(px) < 0x40u);

    /* Switch to vs_green -> green */
    CHECK_SUCCEEDED8(IDirect3DDevice8_SetVertexShader(dev, vs_green));
    CHECK_SUCCEEDED8(IDirect3DDevice8_Clear(dev, 0, NULL, D3DCLEAR_TARGET, 0xFF000000u, 1.0f, 0));
    CHECK_SUCCEEDED8(IDirect3DDevice8_BeginScene(dev));
    CHECK_SUCCEEDED8(
        IDirect3DDevice8_DrawPrimitiveUP(dev, D3DPT_TRIANGLELIST, 1, kVerts, sizeof(kVerts[0])));
    CHECK_SUCCEEDED8(IDirect3DDevice8_EndScene(dev));
    px = 0;
    CHECK_TRUE8(read_backbuffer_pixel8(dev, 64, 64, 32, 32, &px));
    CHECK_TRUE8(px_g(px) > 0xC0u && px_r(px) < 0x40u && px_b(px) < 0x40u);
  }

  if (vs_red) IDirect3DDevice8_DeleteVertexShader(dev, vs_red);
  if (vs_green) IDirect3DDevice8_DeleteVertexShader(dev, vs_green);
  if (ps) IDirect3DDevice8_DeletePixelShader(dev, ps);
  IDirect3DDevice8_Release(dev);
  DestroyWindow(hwnd);
}

/* ------------------------------------------------------------------------- */
/* 9. D3DFMT_R8G8B8 capability and 24-bpp image surface CopyRects contract   */
/* ------------------------------------------------------------------------- */
void test_d3d8_r8g8b8_format_contract(const struct d3d8_api* api) {
  HWND hwnd = create_d3d8_test_window(64, 64);
  CHECK_TRUE8(hwnd != NULL);
  if (!hwnd) return;

  IDirect3D8* d3d = NULL;
  IDirect3DDevice8* dev = create_d3d8_test_device(api, hwnd, 64, 64, &d3d);
  CHECK_TRUE8(dev != NULL && d3d != NULL);
  if (!dev || !d3d) {
    if (dev) IDirect3DDevice8_Release(dev);
    if (d3d) IDirect3D8_Release(d3d);
    DestroyWindow(hwnd);
    return;
  }

  D3DDISPLAYMODE dm;
  memset(&dm, 0, sizeof(dm));
  CHECK_SUCCEEDED8(IDirect3D8_GetAdapterDisplayMode(d3d, D3DADAPTER_DEFAULT, &dm));

  CHECK_HR8(IDirect3D8_CheckDeviceFormat(d3d, D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, dm.Format,
                                         D3DUSAGE_RENDERTARGET, D3DRTYPE_SURFACE, D3DFMT_R8G8B8),
            D3DERR_NOTAVAILABLE);

  HRESULT tex_hr = IDirect3D8_CheckDeviceFormat(d3d, D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, dm.Format,
                                                0, D3DRTYPE_TEXTURE, D3DFMT_R8G8B8);
  if (SUCCEEDED(tex_hr)) {
    IDirect3DTexture8* tex = NULL;
    CHECK_SUCCEEDED8(
        IDirect3DDevice8_CreateTexture(dev, 8, 8, 1, 0, D3DFMT_R8G8B8, D3DPOOL_MANAGED, &tex));
    if (tex) IDirect3DTexture8_Release(tex);
  } else {
    CHECK_HR8(tex_hr, D3DERR_NOTAVAILABLE);
  }

  IDirect3DSurface8* s1 = NULL;
  IDirect3DSurface8* s2 = NULL;
  CHECK_SUCCEEDED8(IDirect3DDevice8_CreateImageSurface(dev, 8, 8, D3DFMT_R8G8B8, &s1));
  CHECK_SUCCEEDED8(IDirect3DDevice8_CreateImageSurface(dev, 8, 8, D3DFMT_R8G8B8, &s2));
  if (s1 && s2) {
    D3DSURFACE_DESC d1;
    memset(&d1, 0, sizeof(d1));
    CHECK_SUCCEEDED8(IDirect3DSurface8_GetDesc(s1, &d1));
    CHECK_TRUE8(d1.Format == D3DFMT_R8G8B8 && d1.Size == 8u * 8u * 3u);

    D3DLOCKED_RECT lr;
    memset(&lr, 0, sizeof(lr));
    CHECK_SUCCEEDED8(IDirect3DSurface8_LockRect(s1, &lr, NULL, 0));
    if (lr.pBits) {
      for (UINT y = 0; y < 8; ++y) {
        memset((BYTE*)lr.pBits + (size_t)y * (size_t)lr.Pitch, 0, 8u * 3u);
      }
      for (UINT y = 2; y < 5; ++y) {
        BYTE* row = (BYTE*)lr.pBits + (size_t)y * (size_t)lr.Pitch;
        for (UINT x = 2; x < 5; ++x) {
          row[x * 3u + 0u] = 0x11u;
          row[x * 3u + 1u] = 0x22u;
          row[x * 3u + 2u] = 0x33u;
        }
      }
      CHECK_SUCCEEDED8(IDirect3DSurface8_UnlockRect(s1));
    }

    memset(&lr, 0, sizeof(lr));
    CHECK_SUCCEEDED8(IDirect3DSurface8_LockRect(s2, &lr, NULL, 0));
    if (lr.pBits) {
      for (UINT y = 0; y < 8; ++y) {
        memset((BYTE*)lr.pBits + (size_t)y * (size_t)lr.Pitch, 0, 8u * 3u);
      }
      CHECK_SUCCEEDED8(IDirect3DSurface8_UnlockRect(s2));
    }

    const RECT src_rect = {2, 2, 5, 5};
    const POINT dst_pt = {4, 4};
    CHECK_SUCCEEDED8(IDirect3DDevice8_CopyRects(dev, s1, &src_rect, 1, s2, &dst_pt));

    memset(&lr, 0, sizeof(lr));
    CHECK_SUCCEEDED8(IDirect3DSurface8_LockRect(s2, &lr, NULL, D3DLOCK_READONLY));
    if (lr.pBits) {
      const BYTE* p00 = (const BYTE*)lr.pBits;
      const BYTE* p55 = (const BYTE*)lr.pBits + 5u * (size_t)lr.Pitch + 5u * 3u;
      CHECK_TRUE8(p00[0] == 0x00u && p00[1] == 0x00u && p00[2] == 0x00u);
      CHECK_TRUE8(p55[0] == 0x11u && p55[1] == 0x22u && p55[2] == 0x33u);
      CHECK_SUCCEEDED8(IDirect3DSurface8_UnlockRect(s2));
    }
  }

  if (s1) IDirect3DSurface8_Release(s1);
  if (s2) IDirect3DSurface8_Release(s2);
  IDirect3DDevice8_Release(dev);
  IDirect3D8_Release(d3d);
  DestroyWindow(hwnd);
}
