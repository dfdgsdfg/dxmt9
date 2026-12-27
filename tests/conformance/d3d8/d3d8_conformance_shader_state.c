/*
 * Clean-room D3D8 shader handle, D3DVSD declaration, TSS/RS, and StateBlock tests.
 * Behavioral oracles: Wine dlls/d3d8/tests/{device,stateblock}.c.
 */

#include "d3d8_conformance_fixtures.h"

static const DWORD kVs11Pass[] = {
    0xFFFE0101u,                                 /* vs_1_1 */
    0x00000001u, 0xC00F0000u, 0x90E40000u,       /* mov oPos, v0 */
    0x00000001u, 0xD00F0000u, 0xA0E40000u,       /* mov oD0, c0 */
    0x0000FFFFu,                                 /* end */
};

static const DWORD kPs11Color[] = {
    0xFFFF0101u,                                 /* ps_1_1 */
    0x00000001u, 0x800F0000u, 0x90E40000u,       /* mov r0, v0 */
    0x0000FFFFu,                                 /* end */
};

static const DWORD kPs14Const[] = {
    0xFFFF0104u,                                 /* ps_1_4 */
    0x00000001u, 0x800F0000u, 0xA0E40000u,       /* mov r0, c0 */
    0x0000FFFFu,                                 /* end */
};

void test_d3d8_vertex_shader_decl_and_handles(const struct d3d8_api* api) {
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
      D3DVSD_NOP(),
      D3DVSD_REG(D3DVSDE_POSITION, D3DVSDT_FLOAT3),
      D3DVSD_SKIP(1),
      D3DVSD_CONST(0, 1),
      0x3F800000u, 0x00000000u, 0x00000000u, 0x3F800000u, /* c0 = (1, 0, 0, 1) */
      D3DVSD_END(),
  };

  DWORD handle = 0;
  HRESULT hr = IDirect3DDevice8_CreateVertexShader(dev, kDecl, kVs11Pass, &handle, 0);
  CHECK_SUCCEEDED8(hr);
  CHECK_TRUE8(handle != 0);
  CHECK_TRUE8((handle & D3DFVF_RESERVED0) != 0);

  if (SUCCEEDED(hr) && handle) {
    DWORD decl_size = 0;
    CHECK_SUCCEEDED8(IDirect3DDevice8_GetVertexShaderDeclaration(dev, handle, NULL, &decl_size));
    CHECK_TRUE8(decl_size == sizeof(kDecl));

    DWORD small_buf[1] = {0};
    DWORD small_size = 1;
    CHECK_HR8(IDirect3DDevice8_GetVertexShaderDeclaration(dev, handle, small_buf, &small_size),
              D3DERR_INVALIDCALL);
    CHECK_TRUE8(small_size == 1);

    DWORD decl_copy[ARRAY_SIZE(kDecl)];
    memset(decl_copy, 0, sizeof(decl_copy));
    decl_size = sizeof(decl_copy);
    CHECK_SUCCEEDED8(
        IDirect3DDevice8_GetVertexShaderDeclaration(dev, handle, decl_copy, &decl_size));
    CHECK_TRUE8(memcmp(decl_copy, kDecl, sizeof(kDecl)) == 0);

    DWORD fn_size = 0;
    CHECK_SUCCEEDED8(IDirect3DDevice8_GetVertexShaderFunction(dev, handle, NULL, &fn_size));
    CHECK_TRUE8(fn_size == sizeof(kVs11Pass));

    small_size = 1;
    CHECK_HR8(IDirect3DDevice8_GetVertexShaderFunction(dev, handle, small_buf, &small_size),
              D3DERR_INVALIDCALL);
    CHECK_TRUE8(small_size == 1);

    DWORD fn_copy[ARRAY_SIZE(kVs11Pass)];
    memset(fn_copy, 0, sizeof(fn_copy));
    fn_size = sizeof(fn_copy);
    CHECK_SUCCEEDED8(IDirect3DDevice8_GetVertexShaderFunction(dev, handle, fn_copy, &fn_size));
    CHECK_TRUE8(memcmp(fn_copy, kVs11Pass, sizeof(kVs11Pass)) == 0);

    CHECK_SUCCEEDED8(IDirect3DDevice8_SetVertexShader(dev, handle));
    DWORD active = 0;
    CHECK_SUCCEEDED8(IDirect3DDevice8_GetVertexShader(dev, &active));
    CHECK_TRUE8(active == handle);

    /* Switch to FVF (even DWORD, bit 0 == 0). */
    const DWORD fvf = D3DFVF_XYZ | D3DFVF_DIFFUSE;
    CHECK_TRUE8((fvf & D3DFVF_RESERVED0) == 0);
    CHECK_SUCCEEDED8(IDirect3DDevice8_SetVertexShader(dev, fvf));
    CHECK_SUCCEEDED8(IDirect3DDevice8_GetVertexShader(dev, &active));
    CHECK_TRUE8(active == fvf);

    /* Rebind handle and delete while active -> clears active binding. */
    CHECK_SUCCEEDED8(IDirect3DDevice8_SetVertexShader(dev, handle));
    CHECK_SUCCEEDED8(IDirect3DDevice8_DeleteVertexShader(dev, handle));
    CHECK_HR8(IDirect3DDevice8_DeleteVertexShader(dev, handle), D3DERR_INVALIDCALL);
    CHECK_HR8(IDirect3DDevice8_DeleteVertexShader(dev, fvf), D3DERR_INVALIDCALL);
  }

  /* Reject STREAM_TESS and reserved token type 6 (upstream WineD3D baseline ignores both). */
  static const DWORD kBadTess[] = {D3DVSD_STREAM_TESS(), D3DVSD_END()};
  static const DWORD kBadReserved[] = {(6u << 29), D3DVSD_END()};
  DWORD bad_handle = 0;
  CHECK_HR8(IDirect3DDevice8_CreateVertexShader(dev, kBadTess, NULL, &bad_handle, 0),
            D3DERR_INVALIDCALL);
  CHECK_HR8(IDirect3DDevice8_CreateVertexShader(dev, kBadReserved, NULL, &bad_handle, 0),
            D3DERR_INVALIDCALL);

  IDirect3DDevice8_Release(dev);
  DestroyWindow(hwnd);
}

void test_d3d8_pixel_shader_handles_and_constants(const struct d3d8_api* api) {
  HWND hwnd = create_d3d8_test_window(64, 64);
  CHECK_TRUE8(hwnd != NULL);
  if (!hwnd) return;
  IDirect3DDevice8* dev = create_d3d8_test_device(api, hwnd, 64, 64, NULL);
  CHECK_TRUE8(dev != NULL);
  if (!dev) {
    DestroyWindow(hwnd);
    return;
  }

  DWORD ps11 = 0;
  DWORD ps14 = 0;
  CHECK_SUCCEEDED8(IDirect3DDevice8_CreatePixelShader(dev, kPs11Color, &ps11));
  CHECK_SUCCEEDED8(IDirect3DDevice8_CreatePixelShader(dev, kPs14Const, &ps14));
  CHECK_TRUE8(ps11 != 0 && ps14 != 0 && ps11 != ps14);

  if (ps11) {
    DWORD sz = 0;
    CHECK_SUCCEEDED8(IDirect3DDevice8_GetPixelShaderFunction(dev, ps11, NULL, &sz));
    CHECK_TRUE8(sz == sizeof(kPs11Color));
    DWORD small_buf[1] = {0};
    DWORD small_size = 1;
    CHECK_HR8(IDirect3DDevice8_GetPixelShaderFunction(dev, ps11, small_buf, &small_size),
              D3DERR_INVALIDCALL);
    CHECK_TRUE8(small_size == 1);
    DWORD ps_copy[ARRAY_SIZE(kPs11Color)];
    memset(ps_copy, 0, sizeof(ps_copy));
    sz = sizeof(ps_copy);
    CHECK_SUCCEEDED8(IDirect3DDevice8_GetPixelShaderFunction(dev, ps11, ps_copy, &sz));
    CHECK_TRUE8(memcmp(ps_copy, kPs11Color, sizeof(kPs11Color)) == 0);
    CHECK_SUCCEEDED8(IDirect3DDevice8_SetPixelShader(dev, ps11));
    DWORD active = 0;
    CHECK_SUCCEEDED8(IDirect3DDevice8_GetPixelShader(dev, &active));
    CHECK_TRUE8(active == ps11);
    CHECK_SUCCEEDED8(IDirect3DDevice8_SetPixelShader(dev, 0));
    CHECK_SUCCEEDED8(IDirect3DDevice8_GetPixelShader(dev, &active));
    CHECK_TRUE8(active == 0);
    CHECK_SUCCEEDED8(IDirect3DDevice8_DeletePixelShader(dev, ps11));
    CHECK_HR8(IDirect3DDevice8_DeletePixelShader(dev, ps11), D3DERR_INVALIDCALL);
  }
  if (ps14) {
    CHECK_SUCCEEDED8(IDirect3DDevice8_DeletePixelShader(dev, ps14));
  }

  const float vs_in[4] = {0.25f, 0.5f, 0.75f, 1.0f};
  float vs_out[4] = {0};
  CHECK_SUCCEEDED8(IDirect3DDevice8_SetVertexShaderConstant(dev, 2, vs_in, 1));
  CHECK_SUCCEEDED8(IDirect3DDevice8_GetVertexShaderConstant(dev, 2, vs_out, 1));
  CHECK_TRUE8(vs_out[0] == vs_in[0] && vs_out[1] == vs_in[1] && vs_out[2] == vs_in[2] &&
              vs_out[3] == vs_in[3]);

  const float ps_in[4] = {0.125f, 0.375f, 0.625f, 0.875f};
  float ps_out[4] = {0};
  CHECK_SUCCEEDED8(IDirect3DDevice8_SetPixelShaderConstant(dev, 1, ps_in, 1));
  CHECK_SUCCEEDED8(IDirect3DDevice8_GetPixelShaderConstant(dev, 1, ps_out, 1));
  CHECK_TRUE8(ps_out[0] == ps_in[0] && ps_out[1] == ps_in[1] && ps_out[2] == ps_in[2] &&
              ps_out[3] == ps_in[3]);

  IDirect3DDevice8_Release(dev);
  DestroyWindow(hwnd);
}

void test_d3d8_tss_sampler_and_render_states(const struct d3d8_api* api) {
  HWND hwnd = create_d3d8_test_window(64, 64);
  CHECK_TRUE8(hwnd != NULL);
  if (!hwnd) return;
  IDirect3DDevice8* dev = create_d3d8_test_device(api, hwnd, 64, 64, NULL);
  CHECK_TRUE8(dev != NULL);
  if (!dev) {
    DestroyWindow(hwnd);
    return;
  }

  static const struct {
    D3DTEXTURESTAGESTATETYPE type;
    DWORD value;
  } kMovedTss[] = {
      {D3DTSS_ADDRESSU, D3DTADDRESS_CLAMP},
      {D3DTSS_ADDRESSV, D3DTADDRESS_MIRROR},
      {D3DTSS_BORDERCOLOR, 0x11223344u},
      {D3DTSS_MAGFILTER, D3DTEXF_LINEAR},
      {D3DTSS_MINFILTER, D3DTEXF_LINEAR},
      {D3DTSS_MIPFILTER, D3DTEXF_POINT},
      {D3DTSS_MIPMAPLODBIAS, 0x3F000000u},
      {D3DTSS_MAXMIPLEVEL, 2u},
      {D3DTSS_MAXANISOTROPY, 1u},
      {D3DTSS_ADDRESSW, D3DTADDRESS_CLAMP},
  };
  for (size_t i = 0; i < ARRAY_SIZE(kMovedTss); ++i) {
    DWORD got = 0;
    CHECK_SUCCEEDED8(IDirect3DDevice8_SetTextureStageState(dev, 0, kMovedTss[i].type,
                                                           kMovedTss[i].value));
    CHECK_SUCCEEDED8(IDirect3DDevice8_GetTextureStageState(dev, 0, kMovedTss[i].type, &got));
    CHECK_TRUE8(got == kMovedTss[i].value);
  }

  DWORD v = 0;
  CHECK_SUCCEEDED8(IDirect3DDevice8_SetRenderState(dev, D3DRS_ZBIAS, 4));
  CHECK_SUCCEEDED8(IDirect3DDevice8_GetRenderState(dev, D3DRS_ZBIAS, &v));
  CHECK_TRUE8(v == 4);

  CHECK_SUCCEEDED8(IDirect3DDevice8_SetRenderState(dev, D3DRS_SOFTWAREVERTEXPROCESSING, TRUE));
  CHECK_SUCCEEDED8(IDirect3DDevice8_GetRenderState(dev, D3DRS_SOFTWAREVERTEXPROCESSING, &v));
  CHECK_TRUE8(v == TRUE);

  const float segs = 2.0f;
  DWORD segs_bits = 0;
  memcpy(&segs_bits, &segs, sizeof(segs_bits));
  CHECK_SUCCEEDED8(IDirect3DDevice8_SetRenderState(dev, D3DRS_PATCHSEGMENTS, segs_bits));
  CHECK_SUCCEEDED8(IDirect3DDevice8_GetRenderState(dev, D3DRS_PATCHSEGMENTS, &v));
  CHECK_TRUE8(v == segs_bits);

  CHECK_SUCCEEDED8(IDirect3DDevice8_SetRenderState(dev, D3DRS_LINEPATTERN, 0x000100FFu));
  CHECK_SUCCEEDED8(IDirect3DDevice8_GetRenderState(dev, D3DRS_LINEPATTERN, &v));
  CHECK_TRUE8(v == 0x000100FFu);

  CHECK_SUCCEEDED8(IDirect3DDevice8_SetRenderState(dev, D3DRS_ZVISIBLE, 0));
  CHECK_SUCCEEDED8(IDirect3DDevice8_GetRenderState(dev, D3DRS_ZVISIBLE, &v));
  CHECK_TRUE8(v == 0);

  /* Upstream WineD3D writes ANTIALIASEDLINEENABLE on Set but reads rs[EDGEANTIALIAS] on Get. */
  CHECK_SUCCEEDED8(IDirect3DDevice8_SetRenderState(dev, D3DRS_EDGEANTIALIAS, TRUE));
  CHECK_SUCCEEDED8(IDirect3DDevice8_GetRenderState(dev, D3DRS_EDGEANTIALIAS, &v));
  CHECK_TRUE8(v == TRUE);

  IDirect3DDevice8_Release(dev);
  DestroyWindow(hwnd);
}

void test_d3d8_stateblock_tokens_and_shadows(const struct d3d8_api* api) {
  HWND hwnd = create_d3d8_test_window(64, 64);
  CHECK_TRUE8(hwnd != NULL);
  if (!hwnd) return;
  IDirect3DDevice8* dev = create_d3d8_test_device(api, hwnd, 64, 64, NULL);
  CHECK_TRUE8(dev != NULL);
  if (!dev) {
    DestroyWindow(hwnd);
    return;
  }

  IDirect3DIndexBuffer8* ib = NULL;
  CHECK_SUCCEEDED8(
      IDirect3DDevice8_CreateIndexBuffer(dev, 64, 0, D3DFMT_INDEX16, D3DPOOL_MANAGED, &ib));
  if (!ib) {
    IDirect3DDevice8_Release(dev);
    DestroyWindow(hwnd);
    return;
  }

  CHECK_SUCCEEDED8(IDirect3DDevice8_SetIndices(dev, ib, 3));
  CHECK_SUCCEEDED8(IDirect3DDevice8_SetVertexShader(dev, D3DFVF_XYZ | D3DFVF_DIFFUSE));
  CHECK_SUCCEEDED8(IDirect3DDevice8_SetRenderState(dev, D3DRS_ZBIAS, 5));
  CHECK_SUCCEEDED8(IDirect3DDevice8_SetTextureStageState(dev, 0, D3DTSS_ADDRESSU,
                                                         D3DTADDRESS_CLAMP));

  DWORD sb_all = 0;
  CHECK_SUCCEEDED8(IDirect3DDevice8_CreateStateBlock(dev, D3DSBT_ALL, &sb_all));
  CHECK_TRUE8(sb_all != 0);

  CHECK_SUCCEEDED8(IDirect3DDevice8_SetIndices(dev, ib, 9));
  CHECK_SUCCEEDED8(IDirect3DDevice8_SetVertexShader(dev, D3DFVF_XYZ));
  CHECK_SUCCEEDED8(IDirect3DDevice8_SetRenderState(dev, D3DRS_ZBIAS, 1));
  CHECK_SUCCEEDED8(IDirect3DDevice8_SetTextureStageState(dev, 0, D3DTSS_ADDRESSU,
                                                         D3DTADDRESS_WRAP));

  CHECK_SUCCEEDED8(IDirect3DDevice8_ApplyStateBlock(dev, sb_all));
  IDirect3DIndexBuffer8* got_ib = NULL;
  UINT got_base = 0;
  DWORD got_vs = 0;
  DWORD got_zbias = 0;
  DWORD got_addr = 0;
  CHECK_SUCCEEDED8(IDirect3DDevice8_GetIndices(dev, &got_ib, &got_base));
  if (got_ib) IDirect3DIndexBuffer8_Release(got_ib);
  CHECK_TRUE8(got_base == 3);
  CHECK_SUCCEEDED8(IDirect3DDevice8_GetVertexShader(dev, &got_vs));
  CHECK_TRUE8(got_vs == (D3DFVF_XYZ | D3DFVF_DIFFUSE));
  CHECK_SUCCEEDED8(IDirect3DDevice8_GetRenderState(dev, D3DRS_ZBIAS, &got_zbias));
  CHECK_TRUE8(got_zbias == 5);
  CHECK_SUCCEEDED8(IDirect3DDevice8_GetTextureStageState(dev, 0, D3DTSS_ADDRESSU, &got_addr));
  CHECK_TRUE8(got_addr == D3DTADDRESS_CLAMP);

  CHECK_SUCCEEDED8(IDirect3DDevice8_SetRenderState(dev, D3DRS_ZBIAS, 7));
  CHECK_SUCCEEDED8(IDirect3DDevice8_CaptureStateBlock(dev, sb_all));
  CHECK_SUCCEEDED8(IDirect3DDevice8_SetRenderState(dev, D3DRS_ZBIAS, 0));
  CHECK_SUCCEEDED8(IDirect3DDevice8_ApplyStateBlock(dev, sb_all));
  CHECK_SUCCEEDED8(IDirect3DDevice8_GetRenderState(dev, D3DRS_ZBIAS, &got_zbias));
  CHECK_TRUE8(got_zbias == 7);

  CHECK_SUCCEEDED8(IDirect3DDevice8_DeleteStateBlock(dev, sb_all));
  CHECK_HR8(IDirect3DDevice8_DeleteStateBlock(dev, sb_all), D3DERR_INVALIDCALL);

  DWORD sb_rec = 0;
  CHECK_SUCCEEDED8(IDirect3DDevice8_BeginStateBlock(dev));
  CHECK_SUCCEEDED8(IDirect3DDevice8_SetRenderState(dev, D3DRS_ZBIAS, 12));
  CHECK_SUCCEEDED8(IDirect3DDevice8_EndStateBlock(dev, &sb_rec));
  CHECK_TRUE8(sb_rec != 0);
  CHECK_SUCCEEDED8(IDirect3DDevice8_SetRenderState(dev, D3DRS_ZBIAS, 2));
  CHECK_SUCCEEDED8(IDirect3DDevice8_ApplyStateBlock(dev, sb_rec));
  CHECK_SUCCEEDED8(IDirect3DDevice8_GetRenderState(dev, D3DRS_ZBIAS, &got_zbias));
  CHECK_TRUE8(got_zbias == 12);
  CHECK_SUCCEEDED8(IDirect3DDevice8_DeleteStateBlock(dev, sb_rec));

  IDirect3DIndexBuffer8_Release(ib);
  IDirect3DDevice8_Release(dev);
  DestroyWindow(hwnd);
}
