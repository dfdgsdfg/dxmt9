/* src/d3d9/pe/d3d9_pe_device_com_queries.cpp — D3D9DeviceImpl getters/stateblock/shader cold COM methods. */

#include "pe/device/d3d9_pe_device_impl.hpp"
#include "pe/device/d3d9_pe_device_com_cold_helpers.hpp"
#include "pe/device/d3d9_pe_device_com_shader_validators.hpp"
#include "pe/state/d3d9_pe_default_state.hpp"
#include "pe/state/d3d9_pe_stateblock_fault.hpp"

#include <cstdlib>
#include <new>

using namespace dxmt9::d3d9::pe::device_cold;

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::GetRenderTarget(DWORD idx,
                                                          IDirect3DSurface9** ppS) noexcept {
  assertRecorderThreadConfined();
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  if (!ppS) return D3DERR_INVALIDCALL;
  dxmt9DeviceDebugLog("device_get_render_target device=%p idx=%u", this, (unsigned)idx);
  if (idx < 4 && rtSlotExplicit_[idx]) {
    if (!rtSlots_[idx]) {
      *ppS = nullptr;
      dxmt9DeviceDebugLog("device_get_render_target device=%p idx=%u -> explicit null", this,
                          (unsigned)idx);
      return D3DERR_NOTFOUND;
    }
    rtSlots_[idx]->AddRef();
    *ppS = rtSlots_[idx];
    dxmt9DeviceDebugLog("device_get_render_target device=%p idx=%u -> cached rt=%p", this,
                        (unsigned)idx, static_cast<void*>(*ppS));
    return S_OK;
  }
  if (idx == 0) {
    if (cachedBackBuffer0_) {
      cachedBackBuffer0_->AddRef();
      *ppS = cachedBackBuffer0_;
      dxmt9DeviceDebugLog("device_get_render_target device=%p idx=%u -> cached backbuffer=%p", this,
                          (unsigned)idx, static_cast<void*>(*ppS));
      return S_OK;
    }
    return GetBackBuffer(0u, 0u, D3DBACKBUFFER_TYPE_MONO, ppS);
  }
  *ppS = nullptr;
  dxmt9DeviceDebugLog("device_get_render_target device=%p idx=%u -> unbound", this, (unsigned)idx);
  return D3DERR_NOTFOUND;
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::GetDepthStencilSurface(IDirect3DSurface9** ppS) noexcept {
  assertRecorderThreadConfined();
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  if (!ppS) return D3DERR_INVALIDCALL;
  // Wine d3d9 contract: when there is no depth-stencil surface bound,
  // the return code is D3DERR_NOTFOUND (not S_FALSE) and *ppS is NULL.
  // visual_depth_buffer_reset_policy + visual_depth_stencil_init_policy.
  if (dsSurfaceExplicit_) {
    if (!dsSurface_) {
      *ppS = nullptr;
      return D3DERR_NOTFOUND;
    }
    dsSurface_->AddRef();
    *ppS = dsSurface_;
    dxmt9DeviceDebugLog("device_get_depth_stencil_surface device=%p -> cached surface=%p", this,
                        static_cast<void*>(*ppS));
    return S_OK;
  }
  if (semanticRecorderState_) {
    if (semanticRecorderState_->implicitDepthStencilSurface) {
      semanticRecorderState_->implicitDepthStencilSurface->AddRef();
      *ppS = semanticRecorderState_->implicitDepthStencilSurface;
      return S_OK;
    }
    if (semanticRecorderState_->implicitDepthStencilAbsent) {
      *ppS = nullptr;
      return D3DERR_NOTFOUND;
    }
  }
  D9CWireObjectIdentity wireId{};
  D9CSurface* s = dxmt9c_device_get_depth_stencil(dev_, &wireId);
  *ppS = s ? CreatePeSurface(s, this, static_cast<IDirect3DDevice9*>(this), surfaceTextureContext(),
                             false, nullptr, 0, nullptr, &wireId)
           : nullptr;
  if (s && !*ppS) {
    dxmt9c_surface_release(s);
    return E_OUTOFMEMORY;
  }
  if (semanticRecorderState_) {
    if (*ppS) {
      D3D9PeBackBufferCacheCredit::acquire(*ppS);
      semanticRecorderState_->implicitDepthStencilSurface = *ppS;
    } else {
      semanticRecorderState_->implicitDepthStencilAbsent = true;
    }
  }
  dxmt9DeviceDebugLog("device_get_depth_stencil_surface device=%p -> surface=%p", this,
                      ppS ? static_cast<void*>(*ppS) : nullptr);
  return s ? S_OK : D3DERR_NOTFOUND;
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::GetTransform(D3DTRANSFORMSTATETYPE state,
                                                       D3DMATRIX* pM) noexcept {
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  if (!pM) return D3DERR_INVALIDCALL;
  dxmt9DeviceDebugLog("device_get_transform device=%p state=%u", this, (unsigned)state);
  const uint32_t stateKey = static_cast<uint32_t>(state);
  D9CMatrix wireM{};
  if (recorderState_.peState.transformShadowTyped().get(transformStateKey(stateKey), wireM)) {
    std::memcpy(pM, &wireM, sizeof(wireM));
    return S_OK;
  }
  if (semanticRecorderState_) {
    if (const auto it = semanticRecorderState_->coldTransforms.find(stateKey);
        it != semanticRecorderState_->coldTransforms.end()) {
      std::memcpy(pM, &it->second, sizeof(D9CMatrix));
      return S_OK;
    }
  }
  const D9CMatrix id = identityTransformMatrix();
  std::memcpy(pM, &id, sizeof(id));
  return S_OK;
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::GetViewport(D3DVIEWPORT9* pVP) noexcept {
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  if (!pVP) return D3DERR_INVALIDCALL;
  const D9CViewport& vp = recorderState_.peState.viewportShadow();
  pVP->X = vp.x;
  pVP->Y = vp.y;
  pVP->Width = vp.width;
  pVP->Height = vp.height;
  pVP->MinZ = vp.minZ;
  pVP->MaxZ = vp.maxZ;
  dxmt9DeviceDebugLog("device_get_viewport device=%p -> x=%u y=%u w=%u h=%u minZ=%f maxZ=%f", this,
                      pVP->X, pVP->Y, pVP->Width, pVP->Height, pVP->MinZ, pVP->MaxZ);
  return S_OK;
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::GetScissorRect(RECT* pR) noexcept {
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  if (!pR) return D3DERR_INVALIDCALL;
  const D9CRect& cr = recorderState_.peState.scissorShadow();
  pR->left = cr.left;
  pR->top = cr.top;
  pR->right = cr.right;
  pR->bottom = cr.bottom;
  return S_OK;
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::GetMaterial(D3DMATERIAL9* pM) noexcept {
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  if (!pM) return D3DERR_INVALIDCALL;
  dxmt9DeviceDebugLog("device_get_material device=%p", this);
  // PE-shadow is the source of truth: SetMaterial only writes the
  // shadow, never the C-side state. Reading from C would return the
  // default-constructed value instead of the last Set value.
  std::memcpy(pM, &recorderState_.peState.materialShadow(), sizeof(D3DMATERIAL9));
  return S_OK;
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::GetLight(DWORD idx, D3DLIGHT9* pL) noexcept {
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  dxmt9DeviceDebugLog("device_get_light device=%p idx=%u", this, (unsigned)idx);
  if (!pL) return D3DERR_INVALIDCALL;
  D9CLight cl{};
  if (!semanticRecorderState_->lightBank_.getLight(static_cast<std::uint32_t>(idx), cl)) {
    return D3DERR_INVALIDCALL;
  }
  pL->Type = (D3DLIGHTTYPE)cl.type;
  std::memcpy(&pL->Diffuse, &cl.diffuse, sizeof(D3DCOLORVALUE));
  std::memcpy(&pL->Specular, &cl.specular, sizeof(D3DCOLORVALUE));
  std::memcpy(&pL->Ambient, &cl.ambient, sizeof(D3DCOLORVALUE));
  pL->Position.x = cl.position[0];
  pL->Position.y = cl.position[1];
  pL->Position.z = cl.position[2];
  pL->Direction.x = cl.direction[0];
  pL->Direction.y = cl.direction[1];
  pL->Direction.z = cl.direction[2];
  pL->Range = cl.range;
  pL->Falloff = cl.falloff;
  pL->Attenuation0 = cl.attenuation0;
  pL->Attenuation1 = cl.attenuation1;
  pL->Attenuation2 = cl.attenuation2;
  pL->Theta = cl.theta;
  pL->Phi = cl.phi;
  return S_OK;
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::GetLightEnable(DWORD idx, BOOL* pEn) noexcept {
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  dxmt9DeviceDebugLog("device_get_light_enable device=%p idx=%u", this, (unsigned)idx);
  if (!pEn) return D3DERR_INVALIDCALL;
  *pEn =
      semanticRecorderState_->lightBank_.isEnabled(static_cast<std::uint32_t>(idx)) ? TRUE : FALSE;
  return S_OK;
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::GetClipPlane(DWORD idx, float* pPlane) noexcept {
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  dxmt9DeviceDebugLog("device_get_clip_plane device=%p idx=%u", this, (unsigned)idx);
  if (!pPlane) return D3DERR_INVALIDCALL;
  if (idx >= 6) return D3DERR_INVALIDCALL;
  // Phase 12: PE shadow is the source of truth — SetClipPlane
  // writes into recorderState_.peState.clipPlaneShadow exclusively (the array
  // is zero-initialized by PeHotStateShadow default ctor, which
  // matches the D3D9 post-CreateDevice all-zero contract).
  const std::size_t off = static_cast<std::size_t>(idx) * 4u;
  std::memcpy(pPlane, &recorderState_.peState.clipPlaneShadow()[off], sizeof(float) * 4);
  return S_OK;
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::SetClipStatus(const D3DCLIPSTATUS9* p) noexcept {
  dxmt9DeviceDebugLog("device_set_clip_status device=%p", this);
  // gap_d3d9 B.8: dxmt9 does not track per-primitive clip status — no hardware
  // path exposes per-vertex clip-flag accumulation, exactly like wined3d's
  // storage-free stub. Reject null (the one real wined3d contract) and
  // otherwise accept without storing; echoing the seed back would be a
  // meaningless fake value, so GetClipStatus returns a defined default instead.
  if (!p) return D3DERR_INVALIDCALL;
  return S_OK;
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::GetClipStatus(D3DCLIPSTATUS9* p) noexcept {
  dxmt9DeviceDebugLog("device_get_clip_status device=%p", this);
  if (!p) return D3DERR_INVALIDCALL;
  // Defined "everything visible / nothing clipped" default rather than echoing
  // a meaningless seed (no real clip accumulation exists on the HW path) or
  // leaving the caller's buffer untouched.
  p->ClipUnion = 0u;
  p->ClipIntersection = 0xFFFFFFFFu;
  return S_OK;
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::GetRenderState(D3DRENDERSTATETYPE state,
                                                         DWORD* pValue) noexcept {
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  if (!pValue) return D3DERR_INVALIDCALL;
  uint32_t shadowValue = 0;
  if (recorderState_.peState.renderStateShadowTyped().get(
          renderStateSlotKey(static_cast<DWORD>(state)), shadowValue)) {
    *pValue = shadowValue;
    return S_OK;
  }
  *pValue = dxmt9::d3d9::defaultRenderStateValue(
      static_cast<uint32_t>(state),
      semanticRecorderState_ && semanticRecorderState_->enableAutoDepthStencil);
  return S_OK;
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::CreateStateBlock(D3DSTATEBLOCKTYPE type,
                                                           IDirect3DStateBlock9** ppSB) noexcept {
  assertRecorderThreadConfined();
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  if (!ppSB) return D3DERR_INVALIDCALL;
  if (recorderState_.stateBlockTransaction.isPoisoned()) return D3DERR_DEVICELOST;
  // D3D9 creation contract: a failed create must leave the out-pointer
  // NULL before the error HRESULT is returned.
  *ppSB = nullptr;
  if (!isValidD3DStateBlockType(type) || recorderState_.stateBlockTransaction.isRecording()) {
    return D3DERR_INVALIDCALL;
  }
  std::int32_t injectedHr = 0;
  if (dxmt9PeConsumeStateBlockFault(PeStateBlockFaultPoint::AllocPre, injectedHr)) {
    return hr32(injectedHr);
  }
  dxmt9DeviceDebugLog("device_create_state_block device=%p type=%u", this, (unsigned)type);
  *ppSB =
      CreatePeStateBlock(this, stateBlockContext(),
                         stateBlockCaptureDispositionFromType(static_cast<std::uint32_t>(type)));
  if (!*ppSB) return E_OUTOFMEMORY;
  return S_OK;
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::BeginStateBlock() noexcept {
  assertRecorderThreadConfined();
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  if (recorderState_.stateBlockTransaction.isPoisoned()) return D3DERR_DEVICELOST;
  if (recorderState_.stateBlockTransaction.isRecording()) {
    return D3DERR_INVALIDCALL;
  }
  dxmt9DeviceDebugLog("device_begin_state_block device=%p", this);
  if (!recorderState_.stateBlockTransaction.beginAccepted(d3d9PeReleaseStateBlockRef)) {
    // The recording epoch is monotonic and intentionally fails closed
    // on exhaustion; do not expose a Begin without a fresh capability witness.
    return D3DERR_DEVICELOST;
  }
  if (semanticRecorderState_) {
    semanticRecorderState_->recordedColdTransforms.clear();
    semanticRecorderState_->recordedExtendedLights.clear();
    semanticRecorderState_->recordedExtendedLightEnables.clear();
  }
  dxmt9DeviceDebugLog("device_begin_state_block -> hr=0x00000000");
  return S_OK;
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::EndStateBlock(IDirect3DStateBlock9** ppSB) noexcept {
  assertRecorderThreadConfined();
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  if (!ppSB) return D3DERR_INVALIDCALL;
  if (recorderState_.stateBlockTransaction.isPoisoned()) return D3DERR_DEVICELOST;
  // EndStateBlock without a matching BeginStateBlock returns INVALIDCALL
  // and MUST leave the out-pointer UNTOUCHED — the Wine d3d9 oracle checks
  // `stateblock == sentinel` here (begin_end_state_block_policy /
  // stateblock_invalid_type_recording_invalid_calls). So null the
  // out-pointer only once we are actually attempting the create.
  if (!recorderState_.stateBlockTransaction.isRecording()) {
    return D3DERR_INVALIDCALL;
  }
  *ppSB = nullptr;
  std::int32_t injectedHr = 0;
  if (dxmt9PeConsumeStateBlockFault(PeStateBlockFaultPoint::EndPre, injectedHr)) {
    recorderState_.stateBlockTransaction.endPreEffectFailed();
    return hr32(injectedHr);
  }
  if (dxmt9PeConsumeStateBlockFault(PeStateBlockFaultPoint::AllocPre, injectedHr)) {
    recorderState_.stateBlockTransaction.endPreEffectFailed();
    return hr32(injectedHr);
  }
  dxmt9DeviceDebugLog("device_end_state_block device=%p", this);
  if (dxmt9PeConsumeStateBlockFault(PeStateBlockFaultPoint::BridgePre, injectedHr)) {
    recorderState_.stateBlockTransaction.endPreEffectFailed();
    return hr32(injectedHr);
  }
  if (dxmt9PeConsumeStateBlockEnteredFault(PeStateBlockFaultPoint::EndEntered, injectedHr)) {
    recorderState_.stateBlockTransaction.failEnd(d3d9PeReleaseStateBlockRef);
    return hr32(injectedHr);
  }

  recorderState_.stateBlockTransaction.enterEndPublication();
  *ppSB = CreatePeStateBlock(this, stateBlockContext(), StateBlockCaptureDisposition::Explicit);
  if (!*ppSB) {
    DXMT9_ASSERT(peStateBlockEndTransition(PeStateBlockEndPhase::Wrapper, false) ==
                 PeStateBlockEndAction::Poison);
    // Wrapper publication failure is fail-stop rather than a retryable End.
    recorderState_.stateBlockTransaction.finishEndPublication(false, d3d9PeReleaseStateBlockRef);
    return E_OUTOFMEMORY;
  }
  // Clear only after the immutable child snapshot has been published.
  recorderState_.stateBlockTransaction.finishEndPublication(true, d3d9PeReleaseStateBlockRef);
  dxmt9DeviceDebugLog("device_end_state_block -> hr=0x00000000 out=%p", *ppSB);
  return S_OK;
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::GetTextureStageState(DWORD stage,
                                                               D3DTEXTURESTAGESTATETYPE type,
                                                               DWORD* pValue) noexcept {
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  if (!pValue) return D3DERR_INVALIDCALL;
  if (stage >= kFragmentBlendStageCount) return D3DERR_INVALIDCALL;
  if (!isValidTextureStageStateType(type)) return D3DERR_INVALIDCALL;
  const TextureStageIndex stageKey = textureStageIndexKey(stage);
  const TextureStageStateType typeKey = textureStageStateTypeKey(static_cast<uint32_t>(type));
  uint32_t shadowValue = 0;
  if (recorderState_.peState.tssShadowTyped().get(stageKey, typeKey, shadowValue)) {
    *pValue = shadowValue;
    return S_OK;
  }
  *pValue = dxmt9::d3d9::defaultTextureStageStateValue(rawSlot(stageKey), rawSlot(typeKey));
  return S_OK;
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::GetSamplerState(DWORD sampler, D3DSAMPLERSTATETYPE type,
                                                          DWORD* pValue) noexcept {
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  if (!pValue) return D3DERR_INVALIDCALL;
  SamplerIndex samplerIndexKeyVal{};
  if (!samplerIndexKey(sampler, samplerIndexKeyVal)) {
    *pValue = 0;
    return S_OK;
  }
  // Phase 34: serve from the PE-side shadow so a Set/Get round-trip
  // is observable without forcing a recorder flush. Mirrors the
  // GetTextureStageState pattern (see above): shadow first, fall
  // back to the core-side read for slots the app has never written
  // (those return the resetState() defaults).
  SamplerStateType stateTypeKeyVal{};
  if (samplerStateTypeKey(static_cast<uint32_t>(type), stateTypeKeyVal)) {
    uint32_t shadowValue = 0;
    if (recorderState_.peState.samplerStateShadowTyped().get(samplerIndexKeyVal, stateTypeKeyVal,
                                                             shadowValue)) {
      *pValue = shadowValue;
      return S_OK;
    }
  }
  *pValue = dxmt9::d3d9::defaultSamplerStateValue(rawSlot(samplerIndexKeyVal),
                                                  static_cast<uint32_t>(type));
  return S_OK;
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::ValidateDevice(DWORD* pPasses) noexcept {
  dxmt9DeviceDebugLog("device_validate_device device=%p", this);
  if (pPasses) *pPasses = 1;
  return S_OK;
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::SetPaletteEntries(UINT palette,
                                                            const PALETTEENTRY* entries) noexcept {
  assertRecorderThreadConfined();
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  dxmt9DeviceDebugLog("device_set_palette_entries device=%p palette=%u entries=%p", this, palette,
                      static_cast<const void*>(entries));
  if (!entries) return D3DERR_INVALIDCALL;
  // D3DPTEXTURECAPS_ALPHAPALETTE policy: when the cap is NOT set,
  // any entry with non-trivial alpha (peFlags != 0xff) is rejected
  // and the previous palette must be preserved.
  D9CCaps cc{};
  bool alphaPaletteCap = false;
  if (SUCCEEDED(hr32(dxmt9c_device_get_caps(dev_, &cc)))) {
    D3DCAPS9 dcaps{};
    FillD3DCaps9(cc, &dcaps);
    alphaPaletteCap = (dcaps.TextureCaps & D3DPTEXTURECAPS_ALPHAPALETTE) != 0;
  }
  if (!alphaPaletteCap) {
    for (UINT i = 0; i < 256; ++i) {
      if (entries[i].peFlags != 0xff) {
        return D3DERR_INVALIDCALL;
      }
    }
  }
  std::array<PALETTEENTRY, 256> candidate{};
  std::memcpy(candidate.data(), entries, sizeof(PALETTEENTRY) * candidate.size());
  const auto insertion = dxmt9::d3d9::pe::replacePalette(palettes_, palette, candidate);
  if (insertion != dxmt9::d3d9::pe::PublicAllocationResult::Completed) {
    return E_OUTOFMEMORY;
  }
  if (currentPaletteSet_ && currentPaletteIndex_ == palette) {
    const HRESULT flushHr = flushPeRecorder(PeRecorderFlushReason::Child);
    if (FAILED(flushHr)) return flushHr;
    applyCurrentPaletteToBoundTextures();
  }
  return S_OK;
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::GetPaletteEntries(UINT palette,
                                                            PALETTEENTRY* out) noexcept {
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  dxmt9DeviceDebugLog("device_get_palette_entries device=%p palette=%u out=%p", this, palette,
                      static_cast<void*>(out));
  if (!out) return D3DERR_INVALIDCALL;
  const auto it = palettes_.find(palette);
  if (it == palettes_.end()) return D3DERR_INVALIDCALL;
  std::memcpy(out, it->second.data(), sizeof(PALETTEENTRY) * 256);
  return S_OK;
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::SetCurrentTexturePalette(UINT palette) noexcept {
  assertRecorderThreadConfined();
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  dxmt9DeviceDebugLog("device_set_current_texture_palette device=%p palette=%u", this, palette);
  if (palettes_.find(palette) == palettes_.end()) {
    return D3DERR_INVALIDCALL;
  }
  currentPaletteIndex_ = palette;
  currentPaletteSet_ = true;
  const HRESULT flushHr = flushPeRecorder(PeRecorderFlushReason::Child);
  if (FAILED(flushHr)) return flushHr;
  applyCurrentPaletteToBoundTextures();
  return S_OK;
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::GetCurrentTexturePalette(UINT* p) noexcept {
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  dxmt9DeviceDebugLog("device_get_current_texture_palette device=%p out=%p", this,
                      static_cast<void*>(p));
  if (!p) return D3DERR_INVALIDCALL;
  if (!currentPaletteSet_) return D3DERR_INVALIDCALL;
  *p = currentPaletteIndex_;
  return S_OK;
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::SetSoftwareVertexProcessing(BOOL enable) noexcept {
  assertRecorderThreadConfined();
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  dxmt9DeviceDebugLog("device_set_software_vertex_processing device=%p enable=%u", this,
                      (unsigned)enable);
  softwareVertexProcessing_ = enable ? TRUE : FALSE;
  return S_OK;
}

BOOL STDMETHODCALLTYPE D3D9DeviceImpl::GetSoftwareVertexProcessing() noexcept {
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  dxmt9DeviceDebugLog("device_get_software_vertex_processing device=%p", this);
  return softwareVertexProcessing_;
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::SetNPatchMode(float segments) noexcept {
  assertRecorderThreadConfined();
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  dxmt9DeviceDebugLog("device_set_npatch_mode device=%p segments=%f", this, segments);
  // stub: Wine returns S_OK; N-Patch tessellation was removed in D3D10, legacy
  // apps tolerate a no-op.
  return S_OK;
}

float STDMETHODCALLTYPE D3D9DeviceImpl::GetNPatchMode() noexcept {
  // stub: Wine returns 0.0f; N-Patch tessellation removed in D3D10, legacy apps
  // tolerate a no-op.
  return 0.0f;
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::GetTexture(DWORD stage,
                                                     IDirect3DBaseTexture9** ppTex) noexcept {
  assertRecorderThreadConfined();
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  if (!ppTex) return D3DERR_INVALIDCALL;
  if (stage == D3DDMAPSAMPLER) {
    *ppTex = nullptr;
    return S_OK;
  }
  uint32_t textureSlot = 0;
  if (!fragmentTextureStageSlot(stage, textureSlot)) {
    // Wine leaves the caller's out-pointer untouched on
    // INVALIDCALL -- test_get_set_texture asserts the sentinel
    // value (0xdeadbeef) survives the failed call.
    return D3DERR_INVALIDCALL;
  }
  IDirect3DBaseTexture9* t = textures_[textureSlot];
  if (t) t->AddRef();
  *ppTex = t;
  dxmt9DeviceDebugLog("device_get_texture device=%p stage=%u -> tex=%p", this, (unsigned)stage,
                      static_cast<void*>(t));
  return S_OK;
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::GetFVF(DWORD* pFVF) noexcept {
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  if (!pFVF) return D3DERR_INVALIDCALL;
  *pFVF = fvf_;
  return S_OK;
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::CreateVertexDeclaration(
    const D3DVERTEXELEMENT9* pElems, IDirect3DVertexDeclaration9** ppVD) noexcept {
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  if (!ppVD) return D3DERR_INVALIDCALL;
  *ppVD = nullptr;
  /* Wine returns INVALIDCALL with *ppVD == NULL on bad input. */
  const HRESULT validationHr = validateVertexElements(pElems);
  if (FAILED(validationHr)) {
    *ppVD = nullptr;
    return validationHr;
  }
  /* count elements until D3DDECL_END() */
  size_t n = 0;
  while (pElems[n].Stream != 0xFF)
    ++n;
  ++n; /* include D3DDECL_END */
  if (n > MAXD3DDECLLENGTH + 1) {
    *ppVD = nullptr;
    return D3DERR_INVALIDCALL;
  }
  D9CVertexElement tmp[MAXD3DDECLLENGTH + 1]{};
  for (size_t i = 0; i < n; ++i) {
    tmp[i].stream = pElems[i].Stream;
    tmp[i].offset = pElems[i].Offset;
    tmp[i].type = pElems[i].Type;
    tmp[i].method = pElems[i].Method;
    tmp[i].usage = pElems[i].Usage;
    tmp[i].usageIndex = pElems[i].UsageIndex;
  }
  D9CWireObjectIdentity wireId{};
  D9CVertexDecl* d = dxmt9c_device_create_vertex_declaration(dev_, tmp, &wireId);
  if (!d) {
    *ppVD = nullptr;
    return D3DERR_INVALIDCALL;
  }
  *ppVD = CreatePeVertexDecl(d, this, shaderDeclarationContext(), &wireId);
  if (!*ppVD) {
    dxmt9c_vdecl_release(d);
    return E_OUTOFMEMORY;
  }
  D3D9PeValidatedDeclaration validatedDeclaration{};
  if (SUCCEEDED(D3D9PeValidateVertexDecl(*ppVD, static_cast<IDirect3DDevice9*>(this),
                                         &validatedDeclaration))) {
  }
  return S_OK;
}

HRESULT STDMETHODCALLTYPE
D3D9DeviceImpl::GetVertexDeclaration(IDirect3DVertexDeclaration9** ppVD) noexcept {
  assertRecorderThreadConfined();
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  if (!ppVD) return D3DERR_INVALIDCALL;
  if (vdecl_) vdecl_->AddRef();
  *ppVD = vdecl_;
  return S_OK;
}

HRESULT STDMETHODCALLTYPE
D3D9DeviceImpl::CreateVertexShader(const DWORD* pFn, IDirect3DVertexShader9** ppVS) noexcept {
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  if (!ppVS) return D3DERR_INVALIDCALL;
  /* D3D9 / Wine contract: unlike CreatePixelShader, CreateVertexShader must
   * leave *ppVS untouched on failure (relied on by apps such as The Witcher 2
   * whose shader wrapper falls through from CreatePixelShader into
   * CreateVertexShader using the same output pointer). */
  const HRESULT validationHr = validateShaderBytecodeForStage(pFn,
                                                              /*vertexStage=*/true);
  if (FAILED(validationHr)) {
    dxmt9DeviceDebugLog("device_create_vertex_shader rejected token0=0x%08x hr=0x%08x",
                        pFn ? static_cast<uint32_t>(pFn[0]) : 0u,
                        static_cast<uint32_t>(validationHr));
    return validationHr;
  }
  dxmt9DeviceDebugLog("device_create_vertex_shader device=%p code=%p", this, pFn);
  D9CWireObjectIdentity wireId{};
  D9CShader* s =
      dxmt9c_device_create_vertex_shader(dev_, reinterpret_cast<const uint32_t*>(pFn), &wireId);
  if (!s) {
    return D3DERR_INVALIDCALL;
  }
  const auto vsConstMeta = dxmt9::d3d9::pe::analyzeD3dbcConstMeta(
      reinterpret_cast<const uint32_t*>(pFn), /*isVertex=*/true);
  IDirect3DVertexShader9* created = CreatePeVertexShader(
      s, this, hashValidatedShaderBytecode(pFn), shaderDeclarationContext(), vsConstMeta, &wireId);
  if (!created) {
    dxmt9c_shader_release(s);
    return E_OUTOFMEMORY;
  }
  *ppVS = created;
  D3D9PeValidatedVertexShader validatedShader{};
  if (SUCCEEDED(D3D9PeValidateVertexShader(created, static_cast<IDirect3DDevice9*>(this),
                                           &validatedShader))) {
  }
  return S_OK;
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::GetVertexShader(IDirect3DVertexShader9** ppVS) noexcept {
  assertRecorderThreadConfined();
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  if (!ppVS) return D3DERR_INVALIDCALL;
  if (vs_) vs_->AddRef();
  *ppVS = vs_;
  return S_OK;
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::GetVertexShaderConstantF(UINT start, float* pData,
                                                                   UINT count) noexcept {
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  const HRESULT hr = validateConstRange(start, count, pData, kVsConstFMax);
  if (FAILED(hr)) return hr;
  readConstShadow(recorderState_.peConsts.vsConstF, start, pData, count, sizeof(float) * 4);
  return S_OK;
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::GetVertexShaderConstantI(UINT start, INT* pData,
                                                                   UINT count) noexcept {
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  const HRESULT hr = validateConstRange(start, count, pData, kVsConstIMax);
  if (FAILED(hr)) return hr;
  readConstShadow(recorderState_.peConsts.vsConstI, start, pData, count, sizeof(int32_t) * 4);
  return S_OK;
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::GetVertexShaderConstantB(UINT start, BOOL* pData,
                                                                   UINT count) noexcept {
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  const HRESULT hr = validateConstRange(start, count, pData, kVsConstBMax);
  if (FAILED(hr)) return hr;
  readConstShadow(recorderState_.peConsts.vsConstB, start, pData, count, sizeof(uint32_t));
  return S_OK;
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::GetStreamSource(UINT stream,
                                                          IDirect3DVertexBuffer9** ppBuf,
                                                          UINT* pOffset, UINT* pStride) noexcept {
  assertRecorderThreadConfined();
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  if (!ppBuf) return D3DERR_INVALIDCALL;
  if (stream >= 16) return D3DERR_INVALIDCALL;
  IDirect3DVertexBuffer9* b = streamSrc_[stream];
  if (b) b->AddRef();
  *ppBuf = b;
  if (pOffset) *pOffset = recorderState_.peBindingView.streams[stream].offset;
  if (pStride) *pStride = recorderState_.peBindingView.streams[stream].stride;
  return S_OK;
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::GetStreamSourceFreq(UINT stream, UINT* pFreq) noexcept {
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  if (!pFreq) return D3DERR_INVALIDCALL;
  if (stream >= 16) return D3DERR_INVALIDCALL;
  const UINT freq = recorderState_.peBindingView.streamFrequencies[stream];
  *pFreq = freq;
  dxmt9DeviceDebugLog("device_get_stream_source_freq device=%p stream=%u -> freq=0x%x", this,
                      stream, (unsigned)freq);
  return S_OK;
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::GetIndices(IDirect3DIndexBuffer9** ppIBuf) noexcept {
  assertRecorderThreadConfined();
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  if (!ppIBuf) return D3DERR_INVALIDCALL;
  if (indexBuf_) indexBuf_->AddRef();
  *ppIBuf = indexBuf_;
  return S_OK;
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::CreatePixelShader(const DWORD* pFn,
                                                            IDirect3DPixelShader9** ppPS) noexcept {
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  if (!ppPS) return D3DERR_INVALIDCALL;
  *ppPS = nullptr;
  const HRESULT validationHr = validateShaderBytecodeForStage(pFn,
                                                              /*vertexStage=*/false);
  if (FAILED(validationHr)) {
    dxmt9DeviceDebugLog("device_create_pixel_shader rejected token0=0x%08x hr=0x%08x",
                        pFn ? static_cast<uint32_t>(pFn[0]) : 0u,
                        static_cast<uint32_t>(validationHr));
    *ppPS = nullptr;
    return validationHr;
  }
  dxmt9DeviceDebugLog("device_create_pixel_shader device=%p code=%p", this, pFn);
  D9CWireObjectIdentity wireId{};
  D9CShader* s =
      dxmt9c_device_create_pixel_shader(dev_, reinterpret_cast<const uint32_t*>(pFn), &wireId);
  if (!s) {
    *ppPS = nullptr;
    return D3DERR_INVALIDCALL;
  }
  const auto psConstMeta = dxmt9::d3d9::pe::analyzeD3dbcConstMeta(
      reinterpret_cast<const uint32_t*>(pFn), /*isVertex=*/false);
  *ppPS = CreatePePixelShader(s, this, hashValidatedShaderBytecode(pFn), shaderDeclarationContext(),
                              psConstMeta, &wireId);
  if (!*ppPS) {
    dxmt9c_shader_release(s);
    return E_OUTOFMEMORY;
  }
  D3D9PeValidatedPixelShader validatedShader{};
  if (SUCCEEDED(D3D9PeValidatePixelShader(*ppPS, static_cast<IDirect3DDevice9*>(this),
                                          &validatedShader))) {
  }
  return S_OK;
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::GetPixelShader(IDirect3DPixelShader9** ppPS) noexcept {
  assertRecorderThreadConfined();
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  if (!ppPS) return D3DERR_INVALIDCALL;
  if (ps_) ps_->AddRef();
  *ppPS = ps_;
  return S_OK;
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::GetPixelShaderConstantF(UINT start, float* pData,
                                                                  UINT count) noexcept {
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  const HRESULT hr = validateConstRange(start, count, pData, kPsConstFMax);
  if (FAILED(hr)) return hr;
  readConstShadow(recorderState_.peConsts.psConstF, start, pData, count, sizeof(float) * 4);
  return S_OK;
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::GetPixelShaderConstantI(UINT start, INT* pData,
                                                                  UINT count) noexcept {
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  const HRESULT hr = validateConstRange(start, count, pData, kPsConstIMax);
  if (FAILED(hr)) return hr;
  readConstShadow(recorderState_.peConsts.psConstI, start, pData, count, sizeof(int32_t) * 4);
  return S_OK;
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::GetPixelShaderConstantB(UINT start, BOOL* pData,
                                                                  UINT count) noexcept {
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  const HRESULT hr = validateConstRange(start, count, pData, kPsConstBMax);
  if (FAILED(hr)) return hr;
  readConstShadow(recorderState_.peConsts.psConstB, start, pData, count, sizeof(uint32_t));
  return S_OK;
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::DrawRectPatch(UINT, const float*,
                                                        const D3DRECTPATCH_INFO*) noexcept {
  return D3DERR_INVALIDCALL;
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::DrawTriPatch(UINT, const float*,
                                                       const D3DTRIPATCH_INFO*) noexcept {
  return D3DERR_INVALIDCALL;
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::DeletePatch(UINT) noexcept {
  // stub: Wine returns S_OK; patch primitives unused on Metal.
  return S_OK;
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::CreateQuery(D3DQUERYTYPE type,
                                                      IDirect3DQuery9** ppQ) noexcept {
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  // Query-type support gate. Unsupported / out-of-range types return
  // D3DERR_NOTAVAILABLE and must leave *ppQ untouched (the oracle probes
  // with a 0xdeadbeef sentinel); the support-probe form
  // CreateQuery(type, NULL) likewise must not mutate *ppQ. No early
  // nulling here — the success path assigns, failure paths leave the
  // caller's pointer as-is.
  // peQueryDataSizeForType reports a non-zero size for exactly the
  // supported set {EVENT, OCCLUSION, TIMESTAMP, TIMESTAMPDISJOINT,
  // TIMESTAMPFREQ}; everything else (e.g. 0xdeadbeef) reports 0.
  // Oracle: test_query_get_data_size_policy, query_support_probe.
  const std::uint32_t queryDataSize = peQueryDataSizeForType(type);
  if (queryDataSize == 0u) return D3DERR_NOTAVAILABLE;
  D9CWireObjectIdentity wireId{};
  std::uint32_t sharedSlot = D9C_SHARED_QUERY_INVALID_SLOT;
  D9CQuery* q = dxmt9c_device_create_query(dev_, (uint32_t)type, &wireId, &sharedSlot);
  if (!q) return D3DERR_NOTAVAILABLE;
  if (!ppQ) {
    // Support-probe form: the type is supported, report S_OK but
    // create no object (caller passed a NULL out pointer).
    dxmt9c_query_release(q);
    return S_OK;
  }
  *ppQ = CreatePeQuery(q, this, queryContext(), type, queryDataSize, &wireId, sharedSlot);
  if (!*ppQ) {
    dxmt9c_query_release(q);
    return E_OUTOFMEMORY;
  }
  D3D9PeValidatedQuery validatedQuery{};
  if (SUCCEEDED(D3D9PeValidateQuery(*ppQ, static_cast<IDirect3DDevice9*>(this), &validatedQuery))) {
  }
  return S_OK;
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::SetConvolutionMonoKernel(UINT, UINT, float*,
                                                                   float*) noexcept {
  return E_NOTIMPL;
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::ComposeRects(IDirect3DSurface9*, IDirect3DSurface9*,
                                                       IDirect3DVertexBuffer9*, UINT,
                                                       IDirect3DVertexBuffer9*, D3DCOMPOSERECTSOP,
                                                       int, int) noexcept {
  return E_NOTIMPL;
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::GetGPUThreadPriority(INT* p) noexcept {
  // stub: Wine returns S_OK; GPU thread priority is not exposed by Metal.
  if (p) *p = 0;
  return S_OK;
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::SetGPUThreadPriority(INT) noexcept {
  // stub: Wine returns S_OK; GPU thread priority is not exposed by Metal.
  return S_OK;
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::WaitForVBlank(UINT sc) noexcept {
  assertRecorderThreadConfined();
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  const HRESULT hr = hr32(dxmt9c_device_wait_for_vblank(dev_, sc));
  return hr;
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::CheckResourceResidency(IDirect3DResource9**,
                                                                 UINT32) noexcept {
  // stub: Wine returns S_OK; unified memory on Apple Silicon — all resources
  // are resident.
  return S_OK;
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::SetMaximumFrameLatency(UINT maxLatency) noexcept {
  assertRecorderThreadConfined();
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  // Wine d3d9ex test_frame_latency (d3d9ex.c:4211-4222) + Lean 4 SSOT
  // `normalizeMaxFrameLatency` (R-VERIF-39.5): 0 resets to default (3),
  // 1..30 are accepted verbatim, and > 30 returns D3DERR_INVALIDCALL.
  const auto normalized = dxmt9::d3d9::generated::normalizeMaxFrameLatency(maxLatency);
  if (!normalized.has_value()) return D3DERR_INVALIDCALL;
  maxFrameLatencyShadow_ = *normalized;
  return hr32(dxmt9c_device_set_maximum_frame_latency(dev_, *normalized));
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::GetMaximumFrameLatency(UINT* p) noexcept {
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  if (!p) return D3DERR_INVALIDCALL;
  // PE-shadow: return value previously set or the default of 3.
  *p = maxFrameLatencyShadow_;
  return S_OK;
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::CheckDeviceState(HWND wnd) noexcept {
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  const auto phase = currentDevicePhase();
  if (phase != dxmt9::d3d9::generated::DevicePhase::Active) {
    const auto outcome = dxmt9::d3d9::generated::queryCheckDeviceState(phase, false);
    if (outcome == dxmt9::d3d9::generated::LifecycleOutcome::DeviceNotReset) {
      return D3DERR_DEVICENOTRESET;
    }
    return D3DERR_DEVICELOST;
  }
  return hr32(dxmt9c_device_check_device_state(dev_, (uint64_t)(uintptr_t)wnd));
}
