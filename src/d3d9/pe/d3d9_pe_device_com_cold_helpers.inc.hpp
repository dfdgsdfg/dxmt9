inline bool isValidD3DStateBlockType(D3DSTATEBLOCKTYPE type) {
  return type == D3DSBT_ALL || type == D3DSBT_PIXELSTATE || type == D3DSBT_VERTEXSTATE;
}

inline bool isUnknownFormat(D3DFORMAT fmt) {
  return fmt == D3DFMT_UNKNOWN;
}

// D3D9 mip-chain policy shared by CreateTexture / CreateVolumeTexture /
// CreateCubeTexture (Wine dlls/d3d9/tests/device.c test_cube_textures,
// scaffold test_create_cube_texture_dim_policy in
// tests/conformance/d3d9/d3d9_conformance_resource.c): a 0 dimension is
// always invalid, and an explicit Levels beyond floor(log2(maxDimension))+1
// is D3DERR_INVALIDCALL. Levels == 0 means "full chain" and is always
// accepted. This has to be rejected here, before crossing the C bridge --
// the unix provider's resolveMipLevelCount()/fullMipLevelCount()
// (device_c_resources.cpp) pass an explicit Levels through unclamped, and an
// over-long count reaches MTLTextureDescriptor, which asserts instead of
// failing gracefully.
inline uint32_t peFullMipLevelCount(UINT maxDimension) {
  return dxmt9::d3d9::generated::fullMipLevelCount(maxDimension);
}

[[nodiscard]] inline HRESULT peTextureLevelCountHResult(UINT minDimension, UINT maxDimension,
                                                        UINT levels) {
  return dxmt9::d3d9::generated::validateTextureLevels(minDimension, maxDimension, levels)
             ? S_OK
             : D3DERR_INVALIDCALL;
}

[[nodiscard]] inline HRESULT peAutogenTextureCreationHResult(DWORD usage, D3DPOOL pool, UINT levels,
                                                             bool volumeTexture) {
  return dxmt9::d3d9::generated::validateAutogenTexture(
             static_cast<uint32_t>(usage), static_cast<uint32_t>(pool), levels, volumeTexture)
             ? S_OK
             : D3DERR_INVALIDCALL;
}

[[nodiscard]] inline HRESULT peResourcePoolUsageHResult(dxmt9::d3d9::generated::ResourceKind kind,
                                                        bool extended, D3DPOOL pool, DWORD usage) {
  return dxmt9::d3d9::generated::validateResourcePoolAndUsage(
             kind, extended, static_cast<uint32_t>(pool), static_cast<uint32_t>(usage))
             ? S_OK
             : D3DERR_INVALIDCALL;
}

[[nodiscard]] inline HRESULT resourceCreateStatusToHResult(
    dxmt9::d3d9::generated::ResourceCreateStatus status) noexcept {
  switch (status) {
    case dxmt9::d3d9::generated::ResourceCreateStatus::Ok:
      return S_OK;
    case dxmt9::d3d9::generated::ResourceCreateStatus::InvalidCall:
      return D3DERR_INVALIDCALL;
    case dxmt9::d3d9::generated::ResourceCreateStatus::NotImpl:
      return E_NOTIMPL;
    case dxmt9::d3d9::generated::ResourceCreateStatus::NotAvailable:
      return D3DERR_NOTAVAILABLE;
  }
  return D3DERR_INVALIDCALL;
}

// ── D3D9 present-parameter / Ex-mode / query validation ──────────────────
// Pure, PE-side validators that encode the Windows-runtime HRESULT
// contract for the device's swap-chain-shaped entry points (Reset,
// ResetEx, CreateAdditionalSwapChain) and IDirect3DQuery9::GetDataSize.
//
// Wine behavioral oracle (read, not modified):
//   * tests/conformance/d3d9/d3d9_conformance_swapchain.c:
//       test_present_parameter_validation, test_present_parameter_normalization
//   * tests/conformance/d3d9/d3d9_conformance_device.c:
//       test_ex_create_reset_mode_validation, test_query_get_data_size_policy
//   * tests/conformance/d3d9/d3d9_queries.cpp:
//       occlusion_query_public_sizes, timestamp_query_public_sizes
// (Wine commit 6e073d28dee3af7f4c965daec94644e0f9f92727.)
//
// The native value-level pin is
// tests/native/core/core_d3d9_device_validation_spec.cpp — keep the two
// in lockstep (d3d9_pe_device.cpp is a Windows-only TU, so the native
// spec mirrors these by value rather than instantiating the device).
//
// NOTE: CreateDevice-time validation lives in d3d9_pe_factory.cpp
// (validatePresentParametersD3D, parallel-owned). These device-side
// validators apply the identical present-parameter rule at the device's
// own re-configuration entry points without crossing the C bridge first.
inline bool isValidPresentationIntervalRaw(UINT interval) {
  return dxmt9::d3d9::generated::isValidPresentationIntervalRaw(interval);
}

[[nodiscard]] inline HRESULT pePresentParamsHResult(D3DSWAPEFFECT swapEffect, UINT backBufferCount,
                                                    UINT presentationInterval,
                                                    D3DMULTISAMPLE_TYPE multiSampleType,
                                                    UINT multiSampleQuality, bool extended) {
  const auto res = dxmt9::d3d9::generated::validatePresentParameters(
      static_cast<std::uint32_t>(swapEffect), backBufferCount, presentationInterval,
      static_cast<std::uint32_t>(multiSampleType), multiSampleQuality, extended);
  return res == dxmt9::d3d9::generated::PresentValidationResult::Ok ? D3D_OK : D3DERR_INVALIDCALL;
}

[[nodiscard]] inline HRESULT peResetExModeHResult(bool windowed, bool hasMode, UINT modeSize,
                                                  UINT modeW, UINT modeH, UINT ppW, UINT ppH) {
  return dxmt9::d3d9::generated::validateResetExMode(
             windowed, hasMode, modeSize, sizeof(D3DDISPLAYMODEEX), modeW, modeH, ppW, ppH)
             ? D3D_OK
             : D3DERR_INVALIDCALL;
}

[[nodiscard]] inline UINT peNormalizeBackBufferCount(UINT count) {
  return dxmt9::d3d9::generated::normalizeBackBufferCount(count);
}

// Mirror: core_d3d9_device_validation_spec.cpp::mirrorQueryDataSizeForType.
// Per-type IDirect3DQuery9::GetDataSize byte size (0 = unsupported type).
[[nodiscard]] inline DWORD peQueryDataSizeForType(D3DQUERYTYPE type) {
  switch (type) {
    case D3DQUERYTYPE_VCACHE:
      return sizeof(D3DDEVINFO_VCACHE);
    case D3DQUERYTYPE_EVENT:
      return sizeof(BOOL);
    case D3DQUERYTYPE_OCCLUSION:
      return sizeof(DWORD);
    case D3DQUERYTYPE_TIMESTAMP:
      return sizeof(UINT64);
    case D3DQUERYTYPE_TIMESTAMPDISJOINT:
      return sizeof(BOOL);
    case D3DQUERYTYPE_TIMESTAMPFREQ:
      return sizeof(UINT64);
    default:
      return 0u;
  }
}

// T4 (D3D9Ex shared-handle, SYSTEMMEM partial): for SYSTEMMEM textures
// the test_user_memory oracle (Wine d3d9ex tests) requires that
//   - 0 levels (auto-mip)            -> D3DERR_INVALIDCALL
//   - levels > 1                     -> D3DERR_INVALIDCALL
//   - SCRATCH pool                   -> D3DERR_INVALIDCALL
//   - SYSTEMMEM, levels == 1         -> S_OK; user pointer aliased
// allowSystemMemUserMemory is false for cube/volume textures since the
// partial scope only covers 2D textures and offscreen plain surfaces.
// The width/height == 1x1 narrowing for 2D textures is enforced at the
// call site (validate* doesn't see W/H).
//
// DEFAULT-pool shared-handle contract: Wine establishes that an Ex device
// proceeds rather than returning the old E_NOTIMPL placeholder. dxmt9 now
// forwards the in/out value to the unix provider: zero creates a process-local
// shared token, a known token opens the same Metal backing, and an unknown
// nonzero value retains Wine's permissive create behavior. Cross-process
// Win32-handle transport still requires IOSurface / MTLSharedTextureHandle.
[[nodiscard]] inline HRESULT validateSharedHandleForTexture(bool extended, HANDLE* sharedHandle,
                                                            D3DPOOL pool, UINT levels,
                                                            bool allowSystemMemUserMemory) {
  const auto kind = allowSystemMemUserMemory ? dxmt9::d3d9::generated::ResourceKind::Texture2D
                                             : dxmt9::d3d9::generated::ResourceKind::CubeTexture;
  return resourceCreateStatusToHResult(dxmt9::d3d9::generated::validateSharedHandle(
      kind, extended, sharedHandle != nullptr, static_cast<uint32_t>(pool), levels));
}

// VB/IB shared-handle contract (Wine d3d9 d3d9_device_CreateVertexBuffer /
// CreateIndexBuffer): non-extended -> E_NOTIMPL; extended + non-DEFAULT pool
// -> D3DERR_NOTAVAILABLE; extended + DEFAULT -> provider shared path.
[[nodiscard]] inline HRESULT validateSharedHandleForBuffer(bool extended, HANDLE* sharedHandle,
                                                           D3DPOOL pool) {
  return resourceCreateStatusToHResult(dxmt9::d3d9::generated::validateSharedHandle(
      dxmt9::d3d9::generated::ResourceKind::VertexBuffer, extended, sharedHandle != nullptr,
      static_cast<uint32_t>(pool), 1u));
}

// Offscreen plain surface shared-handle contract (Wine d3d9
// d3d9_device_CreateOffscreenPlainSurface):
//   - SYSTEMMEM -> S_OK; user pointer aliased
//   - SCRATCH   -> D3DERR_INVALIDCALL
//   - DEFAULT   -> provider shared path
[[nodiscard]] inline HRESULT validateSharedHandleForSurface(bool extended, HANDLE* sharedHandle,
                                                            D3DPOOL pool,
                                                            bool allowSystemMemUserMemory) {
  if (!allowSystemMemUserMemory && sharedHandle && extended && pool == D3DPOOL_SYSTEMMEM) {
    return D3DERR_INVALIDCALL;
  }
  return resourceCreateStatusToHResult(dxmt9::d3d9::generated::validateSharedHandle(
      dxmt9::d3d9::generated::ResourceKind::OffscreenPlainSurface, extended,
      sharedHandle != nullptr, static_cast<uint32_t>(pool), 1u));
}

// Render-target / depth-stencil surfaces are DEFAULT-pool only. Wine d3d9
// d3d9_device_CreateRenderTarget / CreateDepthStencilSurface: non-extended
// -> E_NOTIMPL; extended -> provider shared path.
[[nodiscard]] inline HRESULT validateSharedHandleForDefaultSurface(bool extended,
                                                                   HANDLE* sharedHandle) {
  return resourceCreateStatusToHResult(dxmt9::d3d9::generated::validateSharedHandle(
      dxmt9::d3d9::generated::ResourceKind::RenderTargetSurface, extended, sharedHandle != nullptr,
      0u, 1u));
}
