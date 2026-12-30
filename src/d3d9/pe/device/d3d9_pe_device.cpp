/* src/d3d9/pe/d3d9_pe_device.cpp — PE-side IDirect3DDevice9Ex ABI owner.
 * QueryInterface deliberately anchors the vtable here alongside the hot
 * state/draw/present definitions. */

// @formal-binding: domain=pe lean=Dxmt9Semantics.PeSyncDispatchSemantics tla=formal/tla/pe/PeDualVtableDispatch.tla
// @formal-binding: domain=pe lean=Dxmt9Semantics.PeEffectPlaneSemantics tla=formal/tla/pe/PeNonVolatilePlaneBoundary.tla
#include "pe/device/d3d9_pe_device_impl.hpp"
#include "pe/device/d3d9_pe_device_swvp_templates.hpp"
#include "pe/recorder/d3d9_pe_append_preparation.hpp"
#include "pe/abi/d3d9_pe_internal_fast_iface.hpp"
#include "pe/abi/d3d9_pe_nv_plane.hpp"
#include "pe/recorder/d3d9_pe_sparse_iteration.hpp"
#include "pe/state/d3d9_pe_default_state.hpp"
#include "pe/abi/d3d9_pe_volatile_section.hpp"
#include "wire/generated/d3d9_format_layout_tables.generated.hpp"
#include "wire/generated/d3d9_resource_copy_tables.generated.hpp"

// F-REC-1.5: Pure 0-lock state fast-set helpers (`eff ⊑ RingPayload`) placed in
// `.textnv` so high-frequency SetRenderState / SetTextureStageState /
// SetSamplerState / SetTransform calls skip FEX software-TSO barriers.
DXMT9_PE_EFFECT_RING_PAYLOAD_BEGIN
namespace {

[[gnu::noinline]] SplitStateFastSetStatus setRenderStateFastNv(PeHotStateShadow& peState,
                                                               RenderStateSlot key,
                                                               DWORD value) noexcept {
  return peState.transition().trySetRenderStateFast(key, value, D9C_DRAW_PACKET_MAX_RENDER_STATES);
}

[[gnu::noinline]] SplitStateFastSetStatus setTextureStageStateFastNv(PeHotStateShadow& peState,
                                                                     TextureStageIndex stage,
                                                                     TextureStageStateType type,
                                                                     DWORD value) noexcept {
  return peState.transition().trySetTextureStageStateFast(stage, type, value,
                                                          D9C_DRAW_PACKET_MAX_TSS);
}

[[gnu::noinline]] SplitStateFastSetStatus setSamplerStateFastNv(PeHotStateShadow& peState,
                                                                SamplerIndex sampler,
                                                                SamplerStateType type,
                                                                DWORD value) noexcept {
  return peState.transition().trySetSamplerStateFast(sampler, type, value,
                                                     D9C_DRAW_PACKET_MAX_SAMPLER);
}

[[gnu::noinline]] SplitStateFastSetStatus setTransformFastNv(PeHotStateShadow& peState,
                                                             TransformState key,
                                                             const D9CMatrix& wireM) noexcept {
  D9CMatrix liveValue{};
  const bool liveContains = peState.transformShadowTyped().get(key, liveValue);
  if (liveContains && std::memcmp(&liveValue, &wireM, sizeof(D9CMatrix)) == 0) {
    return SplitStateFastSetStatus::Unchanged;
  }
  if (!peState.pendingTransformsTyped().contains(key) &&
      peState.pendingTransformsTyped().size() >= D9C_DRAW_PACKET_MAX_TRANSFORMS) {
    return SplitStateFastSetStatus::NeedBarrier;
  }
  peState.transition().setTransform(key, wireM);
  return SplitStateFastSetStatus::Applied;
}

}  // namespace
DXMT9_PE_EFFECT_RING_PAYLOAD_END

// QueryInterface is the key function, so the retained inline hot entries
// (including D3D9DeviceImpl::Present) and the vtable are emitted by this TU.

#if defined(_WIN64)
static_assert(sizeof(D3D9DeviceImpl) ==
              19680 + sizeof(dxmt9::d3d9::pe::PeRecorderChunkTransaction));
// Canonical artifact pins consumed by audit_d3d9_pe_abi_codegen.py. Keep the
// expanded values beside the ownership-relative expression above so a change
// to the transaction owner requires both PE ABI surfaces to be reviewed.
static_assert(sizeof(D3D9DeviceImpl) == 19840);
static_assert(alignof(D3D9DeviceImpl) == 8);
#elif defined(_WIN32)
static_assert(sizeof(D3D9DeviceImpl) ==
              18688 + sizeof(dxmt9::d3d9::pe::PeRecorderChunkTransaction));
// No serialized or COM-vtable layout is affected.
static_assert(sizeof(D3D9DeviceImpl) == 18792);
static_assert(alignof(D3D9DeviceImpl) == 8);
#endif

namespace {
constexpr std::size_t kStableGenerateMipmapsCadenceBytes = 24u;
}

// Performance-critical state/draw definitions remain in this original device
// compiler unit. This preserves the baseline inlining and emission decisions
// for the hot COM surface and appendRecord specializations.

HRESULT D3D9DeviceImpl::setRenderStateCore(D3DRENDERSTATETYPE state, DWORD value) noexcept {
  using namespace dxmt9::d3d9::pe;
  dxmt9DeviceDebugLog("device_set_render_state device=%p state=%u value=0x%x", this,
                      (unsigned)state, (unsigned)value);
  // R-FORMAT-11 — RESZ MSAA depth-resolve trigger. The exact sentinel
  // write SetRenderState(D3DRS_POINTSIZE, 0x7FA05000) is a *command*,
  // not a point size: resolve the bound multisampled depth source
  // (the bound depth-stencil surface) into the bound INTZ depth
  // texture (stage 0). Intercept BEFORE any point-size shadow/record
  // so the sentinel never reaches the normal render-state path; a
  // non-sentinel D3DRS_POINTSIZE falls through and keeps its ordinary
  // point-size meaning. (A sentinel arriving during state-block
  // recording is likewise a command, not recordable state.)
  if (__builtin_expect(state == D3DRS_POINTSIZE && value == kReszDepthResolveSentinel, 0)) {
    return requestReszDepthResolve();
  }
  const DWORD stateKey = static_cast<DWORD>(state);
  const RenderStateSlot renderKey = renderStateSlotKey(stateKey);
  if (__builtin_expect(!recorderState_.stateBlockTransaction.isRecording(), 1)) {
    const auto status = recorderState_.peState.transition().trySetRenderStateFast(
        renderKey, value, D9C_DRAW_PACKET_MAX_RENDER_STATES);
    if (__builtin_expect(status != SplitStateFastSetStatus::NeedBarrier, 1)) {
      return S_OK;
    }
    const HRESULT barrierHr = chunkBarrierFlush();
    if (FAILED(barrierHr)) return barrierHr;
    recorderState_.peState.transition().setRenderState(renderKey, value);
    return S_OK;
  }
  std::uint32_t liveValue = 0u;
  const bool liveContains =
      recorderState_.peState.renderStateShadowTyped().get(renderKey, liveValue);
  const StateWritePlan plan = planRecorderStateWrite(StateWriteFacts{
      .phase = RecorderPhase::Recording,
      .origin = WriteOrigin::ExplicitSet,
      .liveContains = liveContains,
      .liveEquals = liveContains && liveValue == value,
      .pendingContains = recorderState_.peState.pendingRenderStatesTyped().contains(renderKey),
  });
  if (plan.kind() == StateWriteKind::NoOp || plan.kind() == StateWriteKind::RetainPending) {
    return S_OK;
  }
  if (plan.writePending() &&
      !recorderState_.peState.pendingRenderStatesTyped().contains(renderKey) &&
      recorderState_.peState.pendingRenderStatesTyped().size() >=
          D9C_DRAW_PACKET_MAX_RENDER_STATES) {
    const HRESULT barrierHr = chunkBarrierFlush();
    if (FAILED(barrierHr)) return barrierHr;
  }
  DXMT9_ASSERT(!plan.directOrderedCall());
  if (plan.writeRecorded()) {
    recorderState_.stateBlockTransaction.withRecordingWriter(
        [&](auto& writer) noexcept { writer.renderStates().set(renderKey, value); });
  }
  if (plan.writeLive() && plan.writePending()) {
    recorderState_.peState.transition().setRenderState(renderKey, value);
  } else if (plan.writeLive()) {
    recorderState_.peState.maintenance().renderStateShadowTyped().set(renderKey, value);
  } else if (plan.writePending()) {
    recorderState_.peState.maintenance().pendingRenderStatesTyped().set(renderKey, value);
  }
  return S_OK;
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::SetRenderState(D3DRENDERSTATETYPE state,
                                                         DWORD value) noexcept {
  assertRecorderThreadConfined();
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  if (__builtin_expect(recorderState_.stateBlockTransaction.isIdle(), 1)) {
    using namespace dxmt9::d3d9::pe;
    dxmt9DeviceDebugLog("device_set_render_state device=%p state=%u value=0x%x", this,
                        (unsigned)state, (unsigned)value);
    if (__builtin_expect(state == D3DRS_POINTSIZE && value == kReszDepthResolveSentinel, 0)) {
      return requestReszDepthResolve();
    }
    const RenderStateSlot renderKey = renderStateSlotKey(static_cast<DWORD>(state));
    const auto status = setRenderStateFastNv(recorderState_.peState, renderKey, value);
    if (__builtin_expect(status != SplitStateFastSetStatus::NeedBarrier, 1)) {
      return S_OK;
    }
    const HRESULT barrierHr = chunkBarrierFlush();
    if (FAILED(barrierHr)) return barrierHr;
    recorderState_.peState.transition().setRenderState(renderKey, value);
    return S_OK;
  }
  if (!recorderState_.stateBlockTransaction.writeAllowed()) {
    return D3DERR_DEVICELOST;
  }
  return setRenderStateCore(state, value);
}

bool D3D9DeviceImpl::isValidTextureStageStateType(D3DTEXTURESTAGESTATETYPE type) noexcept {
  const uint32_t t = static_cast<uint32_t>(type);
  if (__builtin_expect(t == 32u, 0)) return true;
  if (__builtin_expect(t == 0u || t > 31u, 0)) return false;
  // Valid D3DTSS_* IDs in d3d9types.h within [1..32] (pure 32-bit mask).
  constexpr uint32_t kValid = (0x7FFu << 1u) |  // 1..11
                              (0x7u << 22u) |   // 22..24
                              (0x7u << 26u);    // 26..28
  return (kValid & (1u << t)) != 0u;
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::SetTextureStageState(DWORD stage,
                                                               D3DTEXTURESTAGESTATETYPE type,
                                                               DWORD value) noexcept {
  assertRecorderThreadConfined();
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  const bool isIdlePhase = recorderState_.stateBlockTransaction.isIdle();
  if (__builtin_expect(!isIdlePhase && !recorderState_.stateBlockTransaction.writeAllowed(), 0)) {
    return D3DERR_DEVICELOST;
  }
  using namespace dxmt9::d3d9::pe;
  dxmt9DeviceDebugLog("device_set_texture_stage_state device=%p stage=%u type=%u value=0x%x", this,
                      (unsigned)stage, (unsigned)type, (unsigned)value);
  if (stage >= kFragmentBlendStageCount) return D3DERR_INVALIDCALL;
  if (!isValidTextureStageStateType(type)) return D3DERR_INVALIDCALL;
  const TextureStageIndex stageKey = textureStageIndexKey(stage);
  const TextureStageStateType typeKey = textureStageStateTypeKey(static_cast<uint32_t>(type));
  if (__builtin_expect(isIdlePhase || !recorderState_.stateBlockTransaction.isRecording(), 1)) {
    const auto status =
        setTextureStageStateFastNv(recorderState_.peState, stageKey, typeKey, value);
    if (__builtin_expect(status != SplitStateFastSetStatus::NeedBarrier, 1)) {
      return S_OK;
    }
    const HRESULT barrierHr = chunkBarrierFlush();
    if (FAILED(barrierHr)) return barrierHr;
    recorderState_.peState.transition().setTextureStageState(stageKey, typeKey, value);
    return S_OK;
  }
  return setTextureStageStateRecordingLocked(stageKey, typeKey, value);
}

[[gnu::cold]] [[gnu::noinline]] HRESULT D3D9DeviceImpl::setTextureStageStateRecordingLocked(
    TextureStageIndex stageKey, TextureStageStateType typeKey, DWORD value) noexcept {
  using namespace dxmt9::d3d9::pe;
  std::uint32_t liveValue = 0u;
  const bool liveContains =
      recorderState_.peState.tssShadowTyped().get(stageKey, typeKey, liveValue);
  const StateWritePlan plan = planRecorderStateWrite(StateWriteFacts{
      .phase = RecorderPhase::Recording,
      .origin = WriteOrigin::ExplicitSet,
      .liveContains = liveContains,
      .liveEquals = liveContains && liveValue == value,
      .pendingContains = recorderState_.peState.pendingTssTyped().contains(stageKey, typeKey),
  });
  if (plan.kind() == StateWriteKind::NoOp || plan.kind() == StateWriteKind::RetainPending) {
    return S_OK;
  }
  if (plan.writePending() &&
      !recorderState_.peState.pendingTssTyped().contains(stageKey, typeKey) &&
      recorderState_.peState.pendingTssTyped().size() >= D9C_DRAW_PACKET_MAX_TSS) {
    const HRESULT barrierHr = chunkBarrierFlush();
    if (FAILED(barrierHr)) return barrierHr;
  }
  DXMT9_ASSERT(!plan.directOrderedCall());
  if (plan.writeRecorded()) {
    recorderState_.stateBlockTransaction.withRecordingWriter(
        [&](auto& writer) noexcept { writer.textureStageStates().set(stageKey, typeKey, value); });
  }
  if (plan.writeLive() && plan.writePending()) {
    recorderState_.peState.transition().setTextureStageState(stageKey, typeKey, value);
  } else if (plan.writeLive()) {
    recorderState_.peState.maintenance().tssShadowTyped().set(stageKey, typeKey, value);
  } else if (plan.writePending()) {
    recorderState_.peState.maintenance().pendingTssTyped().set(stageKey, typeKey, value);
  }
  return S_OK;
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::SetSamplerState(DWORD sampler, D3DSAMPLERSTATETYPE type,
                                                          DWORD value) noexcept {
  assertRecorderThreadConfined();
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  const bool isIdlePhase = recorderState_.stateBlockTransaction.isIdle();
  if (__builtin_expect(!isIdlePhase && !recorderState_.stateBlockTransaction.writeAllowed(), 0)) {
    return D3DERR_DEVICELOST;
  }
  using namespace dxmt9::d3d9::pe;
  dxmt9DeviceDebugLog("device_set_sampler_state device=%p sampler=%u type=%u value=0x%x", this,
                      (unsigned)sampler, (unsigned)type, (unsigned)value);
  if (sampler == D3DDMAPSAMPLER) {
    return S_OK;
  }
  SamplerIndex samplerIndexKeyVal{};
  if (!samplerIndexKey(sampler, samplerIndexKeyVal)) {
    return D3DERR_INVALIDCALL;
  }
  SamplerStateType stateTypeKeyVal{};
  if (!samplerStateTypeKey(static_cast<uint32_t>(type), stateTypeKeyVal)) {
    return S_OK;
  }
  if (__builtin_expect(isIdlePhase || !recorderState_.stateBlockTransaction.isRecording(), 1)) {
    const auto status =
        setSamplerStateFastNv(recorderState_.peState, samplerIndexKeyVal, stateTypeKeyVal, value);
    if (__builtin_expect(status != SplitStateFastSetStatus::NeedBarrier, 1)) {
      return S_OK;
    }
    const HRESULT barrierHr = chunkBarrierFlush();
    if (FAILED(barrierHr)) return barrierHr;
    recorderState_.peState.transition().setSamplerState(samplerIndexKeyVal, stateTypeKeyVal, value);
    return S_OK;
  }
  return setSamplerStateRecordingLocked(samplerIndexKeyVal, stateTypeKeyVal, value);
}

[[gnu::cold]] [[gnu::noinline]] HRESULT D3D9DeviceImpl::setSamplerStateRecordingLocked(
    SamplerIndex samplerIndexKeyVal, SamplerStateType stateTypeKeyVal, DWORD value) noexcept {
  using namespace dxmt9::d3d9::pe;
  std::uint32_t liveValue = 0u;
  const bool liveContains = recorderState_.peState.samplerStateShadowTyped().get(
      samplerIndexKeyVal, stateTypeKeyVal, liveValue);
  const StateWritePlan plan = planRecorderStateWrite(StateWriteFacts{
      .phase = RecorderPhase::Recording,
      .origin = WriteOrigin::ExplicitSet,
      .liveContains = liveContains,
      .liveEquals = liveContains && liveValue == value,
      .pendingContains = recorderState_.peState.pendingSamplerStatesTyped().contains(
          samplerIndexKeyVal, stateTypeKeyVal),
  });
  if (plan.kind() == StateWriteKind::NoOp || plan.kind() == StateWriteKind::RetainPending) {
    return S_OK;
  }
  if (plan.writePending() &&
      !recorderState_.peState.pendingSamplerStatesTyped().contains(samplerIndexKeyVal,
                                                                   stateTypeKeyVal) &&
      recorderState_.peState.pendingSamplerStatesTyped().size() >= D9C_DRAW_PACKET_MAX_SAMPLER) {
    const HRESULT barrierHr = chunkBarrierFlush();
    if (FAILED(barrierHr)) return barrierHr;
  }
  DXMT9_ASSERT(!plan.directOrderedCall());
  if (plan.writeRecorded()) {
    recorderState_.stateBlockTransaction.withRecordingWriter([&](auto& writer) noexcept {
      writer.samplerStates().set(samplerIndexKeyVal, stateTypeKeyVal, value);
    });
  }
  if (plan.writeLive() && plan.writePending()) {
    recorderState_.peState.transition().setSamplerState(samplerIndexKeyVal, stateTypeKeyVal, value);
  } else if (plan.writeLive()) {
    recorderState_.peState.maintenance().samplerStateShadowTyped().set(samplerIndexKeyVal,
                                                                       stateTypeKeyVal, value);
  } else if (plan.writePending()) {
    recorderState_.peState.maintenance().pendingSamplerStatesTyped().set(samplerIndexKeyVal,
                                                                         stateTypeKeyVal, value);
  }
  return S_OK;
}

bool D3D9DeviceImpl::fragmentTextureStageSlot(DWORD stage, uint32_t& slot) noexcept {
  if (stage < kFragmentTextureStageCount) {
    slot = static_cast<uint32_t>(stage);
    return true;
  }
  return vertexTextureSamplerSlot(stage, slot);
}

HRESULT D3D9DeviceImpl::generateBoundAutogenMipmaps() noexcept {
  if (!D3D9PeAnyAutogenTextureCreated()) return S_OK;
  const auto boundMask = boundAutogenTextureSlots_.mask();
  if (boundMask == 0u) return S_OK;
  std::array<IDirect3DBaseTexture9*, D9C_DRAW_PACKET_MAX_TEXTURES> pending{};
  std::array<D9CTexture*, D9C_DRAW_PACKET_MAX_TEXTURES> raw{};
  std::array<dxmt9::d3d9::pe::TextureRef, D9C_DRAW_PACKET_MAX_TEXTURES> wire{};
  std::size_t count = 0u;
  dxmt9::d3d9::pe::forEachSetBitAscending(boundMask, [&](std::uint32_t slot) noexcept {
    auto* texture = textures_[slot];
    D9CTexture* candidate = nullptr;
    if (!D3D9PeGetDirtyAutogenTexture(texture, &candidate)) return true;
    bool duplicate = false;
    for (std::size_t index = 0u; index < count; ++index) {
      if (raw[index] == candidate) {
        duplicate = true;
        break;
      }
    }
    if (!duplicate) {
      pending[count] = texture;
      raw[count] = candidate;
      wire[count] = recorderState_.peBindingView.textures[slot];
      ++count;
    }
    return true;
  });
  if (count == 0u) return S_OK;

  for (std::size_t index = 0u; index < count; ++index) {
    if (!raw[index] || !wire[index].valid()) return D3DERR_INVALIDCALL;
  }
  for (std::size_t index = 0u; index < count; ++index) {
    const auto textureWire = wire[index];
    armSemanticRecord(dxmt9::d3d9::pe::PeSemanticProducerKind::GenerateMipmaps,
                      D9C_COMMAND_RECORD_GENERATE_MIPMAPS,
                      dxmt9::d3d9::pe::PeSemanticRecordInput{.texture0 = textureWire});
    const HRESULT hr =
        appendRecord(D9C_COMMAND_RECORD_GENERATE_MIPMAPS, kStableGenerateMipmapsCadenceBytes);
    if (FAILED(hr)) return hr;
    // Accepted record identity is retained by the chunk and ordered before
    // the draw. Any later replay/Metal failure poisons the containing
    // submission; it cannot expose this optimistic Clean state to another
    // successful sampling draw.
    D3D9PeSetAutogenTextureClean(pending[index]);
  }
  return S_OK;
}

void D3D9DeviceImpl::markBoundRenderTargetsAutogenDirty() noexcept {
  if (boundAutogenRtMask_ == 0u || !D3D9PeAnyAutogenTextureCreated()) return;
  for (std::uint32_t slot = 0u; slot < 4u; ++slot) {
    if ((boundAutogenRtMask_ & (1u << slot)) != 0u) {
      D3D9PeMarkSurfaceAutogenDirty(rtSlots_[slot]);
    }
  }
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::SetTexture(DWORD stage,
                                                     IDirect3DBaseTexture9* pTex) noexcept {
  assertRecorderThreadConfined();
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  const bool isIdlePhase = recorderState_.stateBlockTransaction.isIdle();
  if (__builtin_expect(!isIdlePhase && !recorderState_.stateBlockTransaction.writeAllowed(), 0)) {
    return D3DERR_DEVICELOST;
  }
  dxmt9DeviceDebugLog("device_set_texture device=%p stage=%u tex=%p", this, (unsigned)stage, pTex);
  if (stage == D3DDMAPSAMPLER) {
    return S_OK;
  }
  uint32_t textureSlot = 0;
  if (!fragmentTextureStageSlot(stage, textureSlot)) return D3DERR_INVALIDCALL;
  if (__builtin_expect(isIdlePhase, 1)) {
    if (textures_[textureSlot] == pTex) {
      return S_OK;
    }
    if (auto* const hdr = dxmt9::d3d9::pe::tryFastValidateHotTexture(
            pTex, static_cast<IDirect3DDevice9*>(this))) {
      recorderState_.peState.transition().bindTexture(textureSlot, [&]() noexcept {
        bool prevTrusted = false;
        if (semanticRecorderState_) {
          const std::uint32_t bit = 1u << textureSlot;
          prevTrusted = (semanticRecorderState_->fastTextureSlotMask & bit) != 0u;
          semanticRecorderState_->fastTextureSlotMask |= bit;
        }
        dxmt9::d3d9::pe::swapHotTextureRefTrusted(textures_[textureSlot], pTex, hdr, prevTrusted,
                                                  D3D9PeAcquirePrivateTexture,
                                                  D3D9PeReleasePrivateTexture);
        recorderState_.peBindingView.textures[textureSlot] =
            hdr->wireAs<D9C_CHUNK_HANDLE_KIND_TEXTURE>();
        boundAutogenTextureSlots_.publish(textureSlot, hdr->autogenMip());
        if (__builtin_expect(currentPaletteSet_, 0)) {
          applyCurrentPaletteToTexture(textures_[textureSlot]);
        }
      });
      return S_OK;
    }
  }
  return setTextureSlowLocked(textureSlot, pTex);
}

[[gnu::cold]] [[gnu::noinline]] HRESULT D3D9DeviceImpl::setTextureSlowLocked(
    std::uint32_t textureSlot, IDirect3DBaseTexture9* pTex) noexcept {
  D3D9PeValidatedTexture validatedTexture{};
  const HRESULT membershipHr =
      D3D9PeValidateTexture(pTex, static_cast<IDirect3DDevice9*>(this), &validatedTexture);
  if (FAILED(membershipHr)) return membershipHr;
  if (recorderState_.stateBlockTransaction.isRecording()) {
    recorderState_.stateBlockTransaction.withRecordingWriter([&](auto& writer) noexcept {
      setRecordedRef(writer.textures(),
                     stateBlockFixedSlotKey<StateBlockApplyPhysicalStore::textures>(textureSlot),
                     validatedTexture);
    });
    return S_OK;
  }
  if (textures_[textureSlot] == pTex) {
    return S_OK;
  }
  recorderState_.peState.transition().bindTexture(textureSlot, [&]() noexcept {
    assignTextureSlotOwned(textureSlot, pTex);
    recorderState_.peBindingView.textures[textureSlot] = validatedTexture.wire();
    boundAutogenTextureSlots_.publish(textureSlot,
                                      D3D9PeValidatedTextureAutogenEnabled(validatedTexture));
    if (__builtin_expect(currentPaletteSet_, 0)) {
      applyCurrentPaletteToTexture(textures_[textureSlot]);
    }
  });
  return S_OK;
}

[[gnu::cold]] [[gnu::noinline]] HRESULT D3D9DeviceImpl::setStreamSourceSlowLocked(
    UINT stream, IDirect3DVertexBuffer9* pBuf, UINT offset, UINT stride) noexcept {
  D3D9PeValidatedVertexBuffer validatedBuffer{};
  const HRESULT membershipHr =
      D3D9PeValidateVertexBuffer(pBuf, static_cast<IDirect3DDevice9*>(this), &validatedBuffer);
  if (FAILED(membershipHr)) return membershipHr;
  // Wine d3d9 deactivate-stream idiom: SetStreamSource(NULL, 0, 0)
  // detaches the buffer while preserving the previously cached
  // offset/stride for the stream slot — verified in
  // test_stream_source_null_layout_policy at line ~2375 where
  // (vb, 4, 32) followed by (NULL, 0, 0) yields a Get of
  // (NULL, 4, 32). Other null calls (NULL with non-zero offset
  // or non-zero stride) flow through the regular store-as-given
  // path.
  if (pBuf == nullptr && offset == 0 && stride == 0) {
    if (recorderState_.stateBlockTransaction.isRecording()) {
      StateBlockStreamSourceValue value{};
      value.buffer = {};
      value.offset = recorderState_.peBindingView.streams[stream].offset;
      value.stride = recorderState_.peBindingView.streams[stream].stride;
      const auto recordedStream =
          stateBlockFixedSlotKey<StateBlockApplyPhysicalStore::streamSources>(stream);
      recorderState_.stateBlockTransaction.withRecordingWriter([&](auto& writer) noexcept {
        setRecordedStreamRef(writer.streamSources(), recordedStream, validatedBuffer);
        writer.streamSources().set(recordedStream, value);
      });
      return S_OK;
    }
    if (streamSrc_[stream] == nullptr) {
      return S_OK;
    }
    recorderState_.peState.transition().bindStream(stream, [&]() noexcept {
      assignStreamSlotOwned(stream, nullptr);
      recorderState_.peBindingView.streams[stream].buffer = {};
      if (semanticRecorderState_) {
        semanticRecorderState_->nonNullStreamMask &= ~(1u << stream);
        semanticRecorderState_->chunkRetainedStreamMask &= ~(1u << stream);
      }
    });
    return S_OK;
  }
  if (recorderState_.stateBlockTransaction.isRecording()) {
    StateBlockStreamSourceValue value{
        .buffer =
            StateBlockBufferRefFactory::fromValidated(validatedBuffer.stateBlockBufferCapability()),
        .offset = offset,
        .stride = stride,
    };
    const auto recordedStream =
        stateBlockFixedSlotKey<StateBlockApplyPhysicalStore::streamSources>(stream);
    StateBlockStreamSourceValue prior{};
    recorderState_.stateBlockTransaction.withRecordingWriter([&](auto& writer) noexcept {
      setRecordedStreamRef(writer.streamSources(), recordedStream, validatedBuffer);
      (void)writer.streamSources().get(recordedStream, prior);
      value.buffer = prior.buffer;
      writer.streamSources().set(recordedStream, value);
    });
    return S_OK;
  }
  if (shadowedStreamSourceEquals(stream, pBuf, offset, stride)) {
    return S_OK;
  }
  recorderState_.peState.transition().bindStream(stream, [&]() noexcept {
    assignStreamSlotOwned(stream, pBuf);
    const auto wire = validatedBuffer.wire();
    recorderState_.peBindingView.streams[stream] = {
        .buffer = wire,
        .offset = offset,
        .stride = stride,
    };
    if (semanticRecorderState_) {
      if (wire.object != nullptr) {
        semanticRecorderState_->nonNullStreamMask |= 1u << stream;
      } else {
        semanticRecorderState_->nonNullStreamMask &= ~(1u << stream);
      }
      semanticRecorderState_->chunkRetainedStreamMask &= ~(1u << stream);
    }
  });
  return S_OK;
}

HRESULT D3D9DeviceImpl::setFvfLocked(DWORD fvf) noexcept {
  if (!recorderState_.stateBlockTransaction.writeAllowed()) {
    return D3DERR_DEVICELOST;
  }
  dxmt9DeviceDebugLog("device_set_fvf device=%p fvf=0x%x", this, (unsigned)fvf);
  if (recorderState_.stateBlockTransaction.isRecording()) {
    recorderState_.stateBlockTransaction.withRecordingWriter(
        [&](auto& writer) noexcept { writer.selectFvf(fvf, d3d9PeReleaseStateBlockRef); });
    return S_OK;
  }
  if (fvf_ == fvf && vdecl_ != nullptr) {
    return S_OK;
  }
  IDirect3DVertexDeclaration9* implicitDecl = nullptr;
  const HRESULT resolveHr = resolveImplicitDeclForFvf(fvf, &implicitDecl);
  if (FAILED(resolveHr)) return resolveHr;
  D3D9PeValidatedDeclaration validatedDeclaration{};
  const HRESULT membershipHr = D3D9PeValidateVertexDecl(
      implicitDecl, static_cast<IDirect3DDevice9*>(this), &validatedDeclaration);
  if (FAILED(membershipHr)) return membershipHr;
  recorderState_.peState.transition().bindVertexInput([&]() noexcept {
    fvf_ = fvf;
    assignSingleSlotOwned(dxmt9::d3d9::pe::PeStBindingPinCache::kSingleVdecl, vdecl_, implicitDecl);
    recorderState_.peBindingView.fvf = fvf;
    recorderState_.peBindingView.vdecl = validatedDeclaration.wire();
  });
  return S_OK;
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::SetFVF(DWORD fvf) noexcept {
  assertRecorderThreadConfined();
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  return setFvfLocked(fvf);
}

__attribute__((always_inline)) HRESULT
D3D9DeviceImpl::setVertexDeclarationLocked(IDirect3DVertexDeclaration9* pVD) noexcept {
  const bool isIdlePhase = recorderState_.stateBlockTransaction.isIdle();
  if (__builtin_expect(!isIdlePhase && !recorderState_.stateBlockTransaction.writeAllowed(), 0)) {
    return D3DERR_DEVICELOST;
  }
  dxmt9DeviceDebugLog("device_set_vertex_declaration device=%p decl=%p", this, pVD);
  if (__builtin_expect(isIdlePhase, 1)) {
    if (vdecl_ == pVD && fvf_ == 0u) {
      return S_OK;
    }
    if (auto* const hdr = dxmt9::d3d9::pe::tryFastValidateHotChild(
            pVD, dxmt9::d3d9::pe::peVertexDeclVtable, static_cast<IDirect3DDevice9*>(this),
            D9C_CHUNK_HANDLE_KIND_VERTEX_DECL)) {
      if (vdecl_ == pVD) return S_OK;
      recorderState_.peState.transition().bindVertexInput([&]() noexcept {
        bool prevTrusted = false;
        if (semanticRecorderState_) {
          prevTrusted = (semanticRecorderState_->fastSingleSlotMask &
                         PeProductionSemanticRecorderState::kFastSingleSlotVdecl) != 0u;
          semanticRecorderState_->fastSingleSlotMask |=
              PeProductionSemanticRecorderState::kFastSingleSlotVdecl;
        }
        dxmt9::d3d9::pe::swapHotChildRefTrusted(
            vdecl_, pVD, hdr, prevTrusted, dxmt9::d3d9::pe::peVertexDeclVtable,
            D3D9PeAcquirePrivateVertexDecl, D3D9PeReleasePrivateVertexDecl);
        fvf_ = 0u;
        recorderState_.peBindingView.vdecl = hdr->wireAs<D9C_CHUNK_HANDLE_KIND_VERTEX_DECL>();
        recorderState_.peBindingView.fvf = 0u;
      });
      return S_OK;
    }
  }
  return setVertexDeclarationSlowLocked(pVD);
}

HRESULT STDMETHODCALLTYPE
D3D9DeviceImpl::SetVertexDeclaration(IDirect3DVertexDeclaration9* pVD) noexcept {
  assertRecorderThreadConfined();
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  return setVertexDeclarationLocked(pVD);
}

[[gnu::cold]] [[gnu::noinline]] HRESULT D3D9DeviceImpl::setVertexDeclarationSlowLocked(
    IDirect3DVertexDeclaration9* pVD) noexcept {
  D3D9PeValidatedDeclaration validatedDeclaration{};
  const HRESULT membershipHr =
      D3D9PeValidateVertexDecl(pVD, static_cast<IDirect3DDevice9*>(this), &validatedDeclaration);
  if (FAILED(membershipHr)) return membershipHr;
  if (recorderState_.stateBlockTransaction.isRecording()) {
    recorderState_.stateBlockTransaction.withRecordingWriter([&](auto& writer) noexcept {
      writer.selectVertexDeclaration();
      setRecordedRef(writer.vertexDeclaration(),
                     stateBlockFixedSlotKey<StateBlockApplyPhysicalStore::vertexDeclaration>(0u),
                     validatedDeclaration);
    });
    return S_OK;
  }
  if (vdecl_ == pVD) return S_OK;
  recorderState_.peState.transition().bindVertexInput([&]() noexcept {
    assignSingleSlotOwned(dxmt9::d3d9::pe::PeStBindingPinCache::kSingleVdecl, vdecl_, pVD);
    fvf_ = 0;
    recorderState_.peBindingView.vdecl = validatedDeclaration.wire();
    recorderState_.peBindingView.fvf = 0u;
  });
  return S_OK;
}

__attribute__((always_inline)) HRESULT
D3D9DeviceImpl::setVertexShaderLocked(IDirect3DVertexShader9* pVS) noexcept {
  const bool isIdlePhase = recorderState_.stateBlockTransaction.isIdle();
  if (__builtin_expect(!isIdlePhase && !recorderState_.stateBlockTransaction.writeAllowed(), 0)) {
    return D3DERR_DEVICELOST;
  }
  dxmt9DeviceDebugLog("device_set_vertex_shader device=%p shader=%p", this, pVS);
  if (__builtin_expect(isIdlePhase, 1)) {
    if (vs_ == pVS) {
      return S_OK;
    }
    if (auto* const hdr = dxmt9::d3d9::pe::tryFastValidateHotChild(
            pVS, dxmt9::d3d9::pe::peVertexShaderVtable, static_cast<IDirect3DDevice9*>(this),
            D9C_CHUNK_HANDLE_KIND_SHADER)) {
      recorderState_.peState.transition().bindVertexShader([&]() noexcept {
        bool prevTrusted = false;
        if (semanticRecorderState_) {
          prevTrusted = (semanticRecorderState_->fastSingleSlotMask &
                         PeProductionSemanticRecorderState::kFastSingleSlotVs) != 0u;
          semanticRecorderState_->fastSingleSlotMask |=
              PeProductionSemanticRecorderState::kFastSingleSlotVs;
          semanticRecorderState_->boundVs =
              static_cast<const dxmt9::d3d9::pe::PeHotShaderHeader*>(hdr)->constMeta;
        }
        dxmt9::d3d9::pe::swapHotChildRefTrusted(
            vs_, pVS, hdr, prevTrusted, dxmt9::d3d9::pe::peVertexShaderVtable,
            D3D9PeAcquirePrivateVertexShader, D3D9PeReleasePrivateVertexShader);
        recorderState_.peBindingView.vs = hdr->wireAs<D9C_CHUNK_HANDLE_KIND_SHADER>();
      });
      return S_OK;
    }
  }
  return setVertexShaderSlowLocked(pVS);
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::SetVertexShader(IDirect3DVertexShader9* pVS) noexcept {
  assertRecorderThreadConfined();
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  return setVertexShaderLocked(pVS);
}

[[gnu::cold]] [[gnu::noinline]] HRESULT D3D9DeviceImpl::setVertexShaderSlowLocked(
    IDirect3DVertexShader9* pVS) noexcept {
  D3D9PeValidatedVertexShader validatedShader{};
  const HRESULT membershipHr =
      D3D9PeValidateVertexShader(pVS, static_cast<IDirect3DDevice9*>(this), &validatedShader);
  if (FAILED(membershipHr)) return membershipHr;
  if (recorderState_.stateBlockTransaction.isRecording()) {
    recorderState_.stateBlockTransaction.withRecordingWriter([&](auto& writer) noexcept {
      setRecordedRef(writer.vertexShader(),
                     stateBlockFixedSlotKey<StateBlockApplyPhysicalStore::vertexShader>(0u),
                     validatedShader);
    });
    return S_OK;
  }
  if (vs_ == pVS) return S_OK;
  recorderState_.peState.transition().bindVertexShader([&]() noexcept {
    assignSingleSlotOwned(dxmt9::d3d9::pe::PeStBindingPinCache::kSingleVs, vs_, pVS);
    recorderState_.peBindingView.vs = validatedShader.wire();
    if (semanticRecorderState_) {
      semanticRecorderState_->boundVs = D3D9PeGetVertexShaderConstMeta(pVS);
    }
  });
  return S_OK;
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::SetVertexShaderConstantF(UINT start, const float* pData,
                                                                   UINT count) noexcept {
  assertRecorderThreadConfined();
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  return applyConstStateWriteValidated<sizeof(float) * 4u, kVsConstFMax>(
      recorderState_.peConsts.vsConstF, &PeStateBlockConstRecorded::vsConstF, start, count, pData);
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::SetVertexShaderConstantI(UINT start, const INT* pData,
                                                                   UINT count) noexcept {
  assertRecorderThreadConfined();
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  return applyConstStateWriteValidated<sizeof(int32_t) * 4u, kVsConstIMax>(
      recorderState_.peConsts.vsConstI, &PeStateBlockConstRecorded::vsConstI, start, count, pData);
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::SetVertexShaderConstantB(UINT start, const BOOL* pData,
                                                                   UINT count) noexcept {
  assertRecorderThreadConfined();
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  return applyConstStateWriteValidated<sizeof(uint32_t), kVsConstBMax>(
      recorderState_.peConsts.vsConstB, &PeStateBlockConstRecorded::vsConstB, start, count, pData);
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::SetStreamSourceFreq(UINT stream, UINT freq) noexcept {
  assertRecorderThreadConfined();
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  const bool isIdlePhase = recorderState_.stateBlockTransaction.isIdle();
  if (__builtin_expect(!isIdlePhase && !recorderState_.stateBlockTransaction.writeAllowed(), 0)) {
    return D3DERR_DEVICELOST;
  }
  dxmt9DeviceDebugLog("device_set_stream_source_freq device=%p stream=%u freq=0x%x", this, stream,
                      (unsigned)freq);
  if (stream >= 16) return D3DERR_INVALIDCALL;
  const UINT kIndexedData = 0x40000000u;
  const UINT kInstanceData = 0x80000000u;
  const bool indexedFlag = (freq & kIndexedData) != 0;
  const bool instanceFlag = (freq & kInstanceData) != 0;
  if (indexedFlag && instanceFlag) return D3DERR_INVALIDCALL;
  if (stream == 0 && instanceFlag) return D3DERR_INVALIDCALL;
  if (!indexedFlag && !instanceFlag && (freq & ~(kIndexedData | kInstanceData)) == 0) {
    return D3DERR_INVALIDCALL;
  }
  if (__builtin_expect(!isIdlePhase && recorderState_.stateBlockTransaction.isRecording(), 0)) {
    recorderState_.stateBlockTransaction.withRecordingWriter([&](auto& writer) noexcept {
      writer.streamFrequencies().set(
          stateBlockFixedSlotKey<StateBlockApplyPhysicalStore::streamFrequencies>(stream), freq);
    });
    return S_OK;
  }
  if (recorderState_.peBindingView.streamFrequencies[stream] == freq) {
    return S_OK;
  }
  recorderState_.peState.transition().bindStream(
      stream, [&]() noexcept { recorderState_.peBindingView.streamFrequencies[stream] = freq; });
  return S_OK;
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::SetIndices(IDirect3DIndexBuffer9* pIBuf) noexcept {
  assertRecorderThreadConfined();
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  const bool isIdlePhase = recorderState_.stateBlockTransaction.isIdle();
  if (__builtin_expect(!isIdlePhase && !recorderState_.stateBlockTransaction.writeAllowed(), 0)) {
    return D3DERR_DEVICELOST;
  }
  dxmt9DeviceDebugLog("device_set_indices device=%p ib=%p", this, pIBuf);
  if (__builtin_expect(isIdlePhase, 1)) {
    if (indexBuf_ == pIBuf) {
      return S_OK;
    }
    if (auto* const hdr = dxmt9::d3d9::pe::tryFastValidateHotChild(
            pIBuf, dxmt9::d3d9::pe::peIndexBufferVtable, static_cast<IDirect3DDevice9*>(this),
            D9C_CHUNK_HANDLE_KIND_BUFFER)) {
      recorderState_.peState.transition().bindIndexBuffer([&]() noexcept {
        bool prevTrusted = false;
        if (semanticRecorderState_) {
          prevTrusted = (semanticRecorderState_->fastSingleSlotMask &
                         PeProductionSemanticRecorderState::kFastSingleSlotIb) != 0u;
          semanticRecorderState_->fastSingleSlotMask |=
              PeProductionSemanticRecorderState::kFastSingleSlotIb;
          semanticRecorderState_->chunkRetainedIndexBuffer = false;
        }
        dxmt9::d3d9::pe::swapHotChildRefTrusted(
            indexBuf_, pIBuf, hdr, prevTrusted, dxmt9::d3d9::pe::peIndexBufferVtable,
            D3D9PeAcquirePrivateIndexBuffer, D3D9PeReleasePrivateIndexBuffer);
        recorderState_.peBindingView.indexBuffer = hdr->wireAs<D9C_CHUNK_HANDLE_KIND_BUFFER>();
      });
      return S_OK;
    }
  }
  return setIndicesSlowLocked(pIBuf);
}

[[gnu::cold]] [[gnu::noinline]] HRESULT D3D9DeviceImpl::setIndicesSlowLocked(
    IDirect3DIndexBuffer9* pIBuf) noexcept {
  D3D9PeValidatedIndexBuffer validatedBuffer{};
  const HRESULT membershipHr =
      D3D9PeValidateIndexBuffer(pIBuf, static_cast<IDirect3DDevice9*>(this), &validatedBuffer);
  if (FAILED(membershipHr)) return membershipHr;
  if (recorderState_.stateBlockTransaction.isRecording()) {
    recorderState_.stateBlockTransaction.withRecordingWriter([&](auto& writer) noexcept {
      setRecordedRef(writer.indexBuffer(),
                     stateBlockFixedSlotKey<StateBlockApplyPhysicalStore::indexBuffer>(0u),
                     validatedBuffer);
    });
    return S_OK;
  }
  if (indexBuf_ == pIBuf) return S_OK;
  recorderState_.peState.transition().bindIndexBuffer([&]() noexcept {
    assignSingleSlotOwned(dxmt9::d3d9::pe::PeStBindingPinCache::kSingleIb, indexBuf_, pIBuf);
    recorderState_.peBindingView.indexBuffer = validatedBuffer.wire();
    if (semanticRecorderState_) {
      semanticRecorderState_->chunkRetainedIndexBuffer = false;
    }
  });
  return S_OK;
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::SetPixelShader(IDirect3DPixelShader9* pPS) noexcept {
  assertRecorderThreadConfined();
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  const bool isIdlePhase = recorderState_.stateBlockTransaction.isIdle();
  if (__builtin_expect(!isIdlePhase && !recorderState_.stateBlockTransaction.writeAllowed(), 0)) {
    return D3DERR_DEVICELOST;
  }
  dxmt9DeviceDebugLog("device_set_pixel_shader device=%p shader=%p", this, pPS);
  if (__builtin_expect(isIdlePhase, 1)) {
    if (ps_ == pPS) {
      return S_OK;
    }
    if (auto* const hdr = dxmt9::d3d9::pe::tryFastValidateHotChild(
            pPS, dxmt9::d3d9::pe::pePixelShaderVtable, static_cast<IDirect3DDevice9*>(this),
            D9C_CHUNK_HANDLE_KIND_SHADER)) {
      recorderState_.peState.transition().bindPixelShader([&]() noexcept {
        bool prevTrusted = false;
        if (semanticRecorderState_) {
          prevTrusted = (semanticRecorderState_->fastSingleSlotMask &
                         PeProductionSemanticRecorderState::kFastSingleSlotPs) != 0u;
          semanticRecorderState_->fastSingleSlotMask |=
              PeProductionSemanticRecorderState::kFastSingleSlotPs;
          semanticRecorderState_->boundPs =
              static_cast<const dxmt9::d3d9::pe::PeHotShaderHeader*>(hdr)->constMeta;
        }
        dxmt9::d3d9::pe::swapHotChildRefTrusted(
            ps_, pPS, hdr, prevTrusted, dxmt9::d3d9::pe::pePixelShaderVtable,
            D3D9PeAcquirePrivatePixelShader, D3D9PeReleasePrivatePixelShader);
        recorderState_.peBindingView.ps = hdr->wireAs<D9C_CHUNK_HANDLE_KIND_SHADER>();
      });
      return S_OK;
    }
  }
  return setPixelShaderSlowLocked(pPS);
}

[[gnu::cold]] [[gnu::noinline]] HRESULT D3D9DeviceImpl::setPixelShaderSlowLocked(
    IDirect3DPixelShader9* pPS) noexcept {
  D3D9PeValidatedPixelShader validatedShader{};
  const HRESULT membershipHr =
      D3D9PeValidatePixelShader(pPS, static_cast<IDirect3DDevice9*>(this), &validatedShader);
  if (FAILED(membershipHr)) return membershipHr;
  if (recorderState_.stateBlockTransaction.isRecording()) {
    recorderState_.stateBlockTransaction.withRecordingWriter([&](auto& writer) noexcept {
      setRecordedRef(writer.pixelShader(),
                     stateBlockFixedSlotKey<StateBlockApplyPhysicalStore::pixelShader>(0u),
                     validatedShader);
    });
    return S_OK;
  }
  if (ps_ == pPS) return S_OK;
  recorderState_.peState.transition().bindPixelShader([&]() noexcept {
    assignSingleSlotOwned(dxmt9::d3d9::pe::PeStBindingPinCache::kSinglePs, ps_, pPS);
    recorderState_.peBindingView.ps = validatedShader.wire();
    if (semanticRecorderState_) {
      semanticRecorderState_->boundPs = D3D9PeGetPixelShaderConstMeta(pPS);
    }
  });
  return S_OK;
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::SetPixelShaderConstantF(UINT start, const float* pData,
                                                                  UINT count) noexcept {
  assertRecorderThreadConfined();
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  return applyConstStateWriteValidated<sizeof(float) * 4u, kPsConstFMax>(
      recorderState_.peConsts.psConstF, &PeStateBlockConstRecorded::psConstF, start, count, pData);
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::SetPixelShaderConstantI(UINT start, const INT* pData,
                                                                  UINT count) noexcept {
  assertRecorderThreadConfined();
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  return applyConstStateWriteValidated<sizeof(int32_t) * 4u, kPsConstIMax>(
      recorderState_.peConsts.psConstI, &PeStateBlockConstRecorded::psConstI, start, count, pData);
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::SetPixelShaderConstantB(UINT start, const BOOL* pData,
                                                                  UINT count) noexcept {
  assertRecorderThreadConfined();
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  return applyConstStateWriteValidated<sizeof(uint32_t), kPsConstBMax>(
      recorderState_.peConsts.psConstB, &PeStateBlockConstRecorded::psConstB, start, count, pData);
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::BeginScene() noexcept {
  assertRecorderThreadConfined();
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  const auto phase = currentDevicePhase();
  // F-CORE-2.2: closed BeginScene/EndScene toggle gated by device health.
  const auto step = dxmt9::d3d9::generated::stepSceneToggle(extended_, phase, inScene_, true);
  inScene_ = step.inScene;
  if (step.outcome == dxmt9::d3d9::generated::LifecycleOutcome::DeviceLost) {
    return D3DERR_DEVICELOST;
  }
  if (step.outcome == dxmt9::d3d9::generated::LifecycleOutcome::InvalidCall) {
    dxmt9DeviceDebugLog("device_begin_scene pe_local invalidcall device=%p", this);
    return D3DERR_INVALIDCALL;
  }
  dxmt9DeviceDebugLog("device_begin_scene pe_local device=%p -> S_OK", this);
  return S_OK;
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::EndScene() noexcept {
  assertRecorderThreadConfined();
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  const auto phase = currentDevicePhase();
  // F-CORE-2.2: closed BeginScene/EndScene toggle gated by device health.
  const auto step = dxmt9::d3d9::generated::stepSceneToggle(extended_, phase, inScene_, false);
  inScene_ = step.inScene;
  if (step.outcome == dxmt9::d3d9::generated::LifecycleOutcome::DeviceLost) {
    return D3DERR_DEVICELOST;
  }
  if (step.outcome == dxmt9::d3d9::generated::LifecycleOutcome::InvalidCall) {
    dxmt9DeviceDebugLog("device_end_scene pe_local invalidcall device=%p", this);
    return D3DERR_INVALIDCALL;
  }
  dxmt9DeviceDebugLog("device_end_scene pe_local device=%p -> S_OK", this);
  return S_OK;
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::Clear(DWORD count, const D3DRECT* pRects, DWORD flags,
                                                D3DCOLOR color, float z, DWORD stencil) noexcept {
  assertRecorderThreadConfined();
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  if (deviceNotReset_) return D3DERR_DEVICELOST;
  if (count == 0 && pRects != nullptr) {
    return D3D_OK;
  }
  if (count > 0 && pRects == nullptr) {
    count = 0;
  }
  const bool clearDepthOrStencil = (flags & (D3DCLEAR_ZBUFFER | D3DCLEAR_STENCIL)) != 0u;
  IDirect3DSurface9* activeDsForClear = dsSurfaceExplicit_ ? dsSurface_ : nullptr;
  if (clearDepthOrStencil && !dsSurfaceExplicit_) {
    if (semanticRecorderState_ && semanticRecorderState_->implicitDepthStencilAbsent) {
      return D3DERR_INVALIDCALL;
    }
    if (!semanticRecorderState_ || !semanticRecorderState_->implicitDepthStencilSurface) {
      D9CWireObjectIdentity wireId{};
      D9CSurface* s = dxmt9c_device_get_depth_stencil(dev_, &wireId);
      if (!s) {
        if (semanticRecorderState_) {
          semanticRecorderState_->implicitDepthStencilAbsent = true;
        }
        return D3DERR_INVALIDCALL;
      }
      if (semanticRecorderState_) {
        if (IDirect3DSurface9* cached =
                CreatePeSurface(s, this, static_cast<IDirect3DDevice9*>(this),
                                surfaceTextureContext(), false, nullptr, 0, nullptr, &wireId)) {
          D3D9PeBackBufferCacheCredit::acquire(cached);
          semanticRecorderState_->implicitDepthStencilSurface = cached;
          cached->Release();
        } else {
          dxmt9c_surface_release(s);
        }
      } else {
        dxmt9c_surface_release(s);
      }
    }
    if (semanticRecorderState_) {
      activeDsForClear = semanticRecorderState_->implicitDepthStencilSurface;
    }
  } else if (clearDepthOrStencil && dsSurfaceExplicit_ && !dsSurface_) {
    return D3DERR_INVALIDCALL;
  }
  if ((flags & D3DCLEAR_STENCIL) != 0u && activeDsForClear) {
    D9CSurfaceDesc dsDesc{};
    bool haveDsDesc = D3D9PeGetCachedSurfaceDesc(activeDsForClear, &dsDesc);
    if (!haveDsDesc) {
      D3DSURFACE_DESC sd{};
      if (SUCCEEDED(activeDsForClear->GetDesc(&sd))) {
        dsDesc.format = static_cast<std::uint32_t>(sd.Format);
        haveDsDesc = true;
      }
    }
    if (haveDsDesc) {
      if (!dxmt9::d3d9::generated::hasStencilD3dFormat(dsDesc.format)) {
        return D3DERR_INVALIDCALL;
      }
    }
  }
  dxmt9DeviceDebugLog("device_clear device=%p count=%u flags=0x%x color=0x%08x z=%f stencil=%u",
                      this, (unsigned)count, (unsigned)flags, (unsigned)color, z,
                      (unsigned)stencil);
  const HRESULT barrierHr = chunkBarrierFlush();
  if (FAILED(barrierHr)) return barrierHr;

  const std::uint64_t rectBytes64 = static_cast<std::uint64_t>(count) * sizeof(D9CRect);
  if (rectBytes64 > std::numeric_limits<std::uint32_t>::max() - kStableClearCadenceBytes) {
    return D3DERR_INVALIDCALL;
  }
  const std::uint32_t rectBytes = static_cast<std::uint32_t>(rectBytes64);
  const D9CCommandChunkWireClear clearWire{
      .flags = (uint32_t)flags,
      .colorARGB = (uint32_t)color,
      .z = z,
      .stencil = (uint32_t)stencil,
      .rectCount = count,
      .rectOffset = sizeof(D9CCommandChunkWireClear),
  };
  const std::span<const D9CRect> rects(reinterpret_cast<const D9CRect*>(pRects),
                                       pRects ? static_cast<std::size_t>(count) : 0u);
  armSemanticRecord(
      dxmt9::d3d9::pe::PeSemanticProducerKind::Clear, D9C_COMMAND_RECORD_CLEAR,
      dxmt9::d3d9::pe::PeSemanticRecordInput{.clear = clearWire, .clearRects = rects});
  const HRESULT hr = appendRecord(D9C_COMMAND_RECORD_CLEAR, kStableClearCadenceBytes + rectBytes);
  if (SUCCEEDED(hr) && (flags & D3DCLEAR_TARGET) != 0u)
    markBoundRenderTargetsAutogenDirtyIfNeeded();
  return hr;
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::DrawPrimitive(D3DPRIMITIVETYPE type, UINT startVertex,
                                                        UINT count) noexcept {
  return drawPrimitiveCore(type, startVertex, count);
}

[[gnu::cold]] [[gnu::noinline]] HRESULT D3D9DeviceImpl::drawPrimitiveSlowLocked(
    D3DPRIMITIVETYPE type, UINT startVertex, UINT count) noexcept {
  // T2 device-lost gate.
  if (deviceNotReset_) return D3DERR_DEVICELOST;
  dxmt9DeviceDebugLog("device_draw_primitive device=%p type=%u startVertex=%u count=%u", this,
                      (unsigned)type, startVertex, count);
  if (recorderState_.peState.pendingRenderStatesTyped().size() >
      D9C_DRAW_PACKET_MAX_RENDER_STATES) {
    const HRESULT barrierHr = chunkBarrierFlush();
    if (FAILED(barrierHr)) return barrierHr;
  }
  if (!softwareVertexProcessing_) {
    const HRESULT mipHr = ensureBoundAutogenMipmapsGenerated();
    if (FAILED(mipHr)) return mipHr;
    const HRESULT hr = appendDrawPrimitiveRecord(type, startVertex, count);
    if (SUCCEEDED(hr)) {
      markBoundRenderTargetsAutogenDirtyIfNeeded();
    }
    return hr;
  }
  SoftwareFfpDrawData swvpDraw{};
  HRESULT hr = prepareSoftwareDrawCandidate([&] {
    HRESULT candidateHr = trySoftwareFfpDrawPrimitive(type, startVertex, count, swvpDraw);
    if (candidateHr == S_FALSE) {
      candidateHr = trySoftwareProgrammableDrawPrimitive(type, startVertex, count, swvpDraw);
    }
    if (candidateHr == S_OK) {
      candidateHr = filterSoftwareDrawOutsideClipPrimitives(swvpDraw);
    }
    return candidateHr;
  });
  if (SUCCEEDED(hr)) {
    const HRESULT mipHr = ensureBoundAutogenMipmapsGenerated();
    if (FAILED(mipHr)) return mipHr;
  }
  bool appendedDraw = false;
  if (hr == S_OK) {
    dxmt9DeviceDebugLog(
        "device_draw_primitive swvp_fallback device=%p fvf=0x%x stride=%u bytes=%zu", this,
        (unsigned)swvpDraw.fvf, swvpDraw.stride, swvpDraw.vertices.size());
    const UINT swvpPrimitiveCount = swvpDraw.primitiveCount ? swvpDraw.primitiveCount : count;
    if (swvpPrimitiveCount != 0u && !swvpDraw.vertices.empty()) {
      hr = appendDrawPrimitiveUPRecordWithFvf(swvpDraw.primitiveType, swvpPrimitiveCount,
                                              swvpDraw.vertices.data(), swvpDraw.stride, true,
                                              swvpDraw.fvf, swvpDraw.bypassVertexShader);
      appendedDraw = SUCCEEDED(hr);
    }
  } else if (hr == S_FALSE) {
    hr = appendDrawPrimitiveRecord(type, startVertex, count);
    appendedDraw = SUCCEEDED(hr);
  }
  if (SUCCEEDED(hr) && appendedDraw) {
    markBoundRenderTargetsAutogenDirtyIfNeeded();
    if (!swvpDraw.vertices.empty()) {
      clearPendingHotState();
      recorderState_.peState.maintenance().pendingFvf() = true;
      recorderState_.peState.maintenance().pendingVdecl() = true;
      if (swvpDraw.bypassVertexShader) recorderState_.peState.maintenance().pendingVs() = true;
    }
  }
  return hr;
}

[[gnu::cold]] [[gnu::noinline]] HRESULT D3D9DeviceImpl::drawIndexedPrimitiveSlowLocked(
    D3DPRIMITIVETYPE type, INT baseVertex, UINT minVertex, UINT numVertices, UINT startIndex,
    UINT count) noexcept {
  if (deviceNotReset_) return D3DERR_DEVICELOST;
  dxmt9DeviceDebugLog(
      "device_draw_indexed_primitive device=%p type=%u base=%d min=%u num=%u startIndex=%u "
      "count=%u",
      this, (unsigned)type, baseVertex, minVertex, numVertices, startIndex, count);
  if (recorderState_.peState.pendingRenderStatesTyped().size() >
      D9C_DRAW_PACKET_MAX_RENDER_STATES) {
    const HRESULT barrierHr = chunkBarrierFlush();
    if (FAILED(barrierHr)) return barrierHr;
  }
  if (!softwareVertexProcessing_) {
    const HRESULT mipHr = ensureBoundAutogenMipmapsGenerated();
    if (FAILED(mipHr)) return mipHr;
    const HRESULT hr = appendDrawIndexedPrimitiveRecord(type, baseVertex, minVertex, numVertices,
                                                        startIndex, count);
    if (SUCCEEDED(hr)) {
      markBoundRenderTargetsAutogenDirtyIfNeeded();
    }
    return hr;
  }
  SoftwareFfpDrawData swvpDraw{};
  std::vector<std::uint8_t> swvpIndices{};
  D3DFORMAT swvpIndexFormat = D3DFMT_UNKNOWN;
  HRESULT hr = prepareSoftwareDrawCandidate([&] {
    HRESULT candidateHr =
        trySoftwareFfpDrawIndexedPrimitive(type, baseVertex, minVertex, numVertices, startIndex,
                                           count, swvpDraw, swvpIndices, swvpIndexFormat);
    if (candidateHr == S_FALSE) {
      candidateHr = trySoftwareProgrammableDrawIndexedPrimitive(
          type, baseVertex, minVertex, numVertices, startIndex, count, swvpDraw, swvpIndices,
          swvpIndexFormat);
    }
    if (candidateHr == S_OK) {
      candidateHr =
          filterSoftwareIndexedDrawOutsideClipPrimitives(swvpDraw, swvpIndices, swvpIndexFormat);
    }
    return candidateHr;
  });
  if (SUCCEEDED(hr)) {
    const HRESULT mipHr = ensureBoundAutogenMipmapsGenerated();
    if (FAILED(mipHr)) return mipHr;
  }
  bool appendedDraw = false;
  if (hr == S_OK) {
    dxmt9DeviceDebugLog(
        "device_draw_indexed_primitive swvp_fallback device=%p fvf=0x%x stride=%u "
        "vertexBytes=%zu indexBytes=%zu",
        this, (unsigned)swvpDraw.fvf, swvpDraw.stride, swvpDraw.vertices.size(),
        swvpIndices.size());
    const UINT swvpNumVertices = swvpDraw.stride
                                     ? static_cast<UINT>(swvpDraw.vertices.size() / swvpDraw.stride)
                                     : numVertices;
    const UINT swvpPrimitiveCount = swvpDraw.primitiveCount ? swvpDraw.primitiveCount : count;
    if (swvpPrimitiveCount != 0u && !swvpDraw.vertices.empty() && !swvpIndices.empty()) {
      hr = appendDrawIndexedPrimitiveUPRecordWithFvf(
          swvpDraw.primitiveType, 0, swvpNumVertices, swvpPrimitiveCount, swvpIndices.data(),
          swvpIndexFormat, swvpDraw.vertices.data(), swvpDraw.stride, true, swvpDraw.fvf,
          swvpDraw.bypassVertexShader);
      appendedDraw = SUCCEEDED(hr);
    }
  } else if (hr == S_FALSE) {
    hr = appendDrawIndexedPrimitiveRecord(type, baseVertex, minVertex, numVertices, startIndex,
                                          count);
    appendedDraw = SUCCEEDED(hr);
  }
  if (SUCCEEDED(hr) && appendedDraw) {
    markBoundRenderTargetsAutogenDirtyIfNeeded();
    if (!swvpDraw.vertices.empty()) {
      clearPendingHotState();
      recorderState_.peState.maintenance().pendingFvf() = true;
      recorderState_.peState.maintenance().pendingVdecl() = true;
      recorderState_.peState.maintenance().pendingIb() = indexBuf_ != nullptr;
      if (swvpDraw.bypassVertexShader) recorderState_.peState.maintenance().pendingVs() = true;
    }
  }
  return hr;
}

// Only the public UP entry points perform this implicit live-state transition.
// A regular draw lowered to UP for software processing keeps its app bindings.
// Do not route through public setters, which would record a StateBlock entry
// and preserve the old stream layout on a null binding.
void D3D9DeviceImpl::resetUpBindingsLocked(bool indexed) noexcept {
  const std::uint8_t upKindOrd = indexed ? 1u : 0u;
  auto& stream = recorderState_.peBindingView.streams[0];
  if (dxmt9::d3d9::generated::upPostDrawClearsStream0(upKindOrd, /*admitted=*/true) &&
      (streamSrc_[0] || stream.offset || stream.stride)) {
    recorderState_.peState.transition().bindStream(0u, [&]() noexcept {
      assignStreamSlotOwned(0u, nullptr);
      stream = {};
      if (semanticRecorderState_) {
        semanticRecorderState_->nonNullStreamMask &= ~1u;
        semanticRecorderState_->chunkRetainedStreamMask &= ~1u;
      }
    });
  }
  if (dxmt9::d3d9::generated::upPostDrawClearsIndexBuffer(upKindOrd, /*admitted=*/true) &&
      indexBuf_) {
    recorderState_.peState.transition().bindIndexBuffer([&]() noexcept {
      assignSingleSlotOwned(dxmt9::d3d9::pe::PeStBindingPinCache::kSingleIb, indexBuf_,
                            static_cast<IDirect3DIndexBuffer9*>(nullptr));
      recorderState_.peBindingView.indexBuffer = {};
      if (semanticRecorderState_) semanticRecorderState_->chunkRetainedIndexBuffer = false;
    });
  }
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::DrawPrimitiveUP(D3DPRIMITIVETYPE type, UINT count,
                                                          const void* pData, UINT stride) noexcept {
  assertRecorderThreadConfined();
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  if (__builtin_expect(
          !deviceNotReset_ && !softwareVertexProcessing_ && !dxmt9DeviceDebugLogEnabled(), 1)) {
    if (__builtin_expect(recorderState_.peState.pendingRenderStatesTyped().size() >
                             D9C_DRAW_PACKET_MAX_RENDER_STATES,
                         0)) {
      const HRESULT barrierHr = chunkBarrierFlush();
      if (FAILED(barrierHr)) return barrierHr;
    }
    const HRESULT mipHr = ensureBoundAutogenMipmapsGenerated();
    if (__builtin_expect(FAILED(mipHr), 0)) return mipHr;
    const HRESULT hr = appendDrawPrimitiveUPRecord(type, count, pData, stride);
    if (__builtin_expect(SUCCEEDED(hr), 1)) {
      resetUpBindingsLocked(false);
      markBoundRenderTargetsAutogenDirtyIfNeeded();
    }
    return hr;
  }
  return drawPrimitiveUpSlowLocked(type, count, pData, stride);
}

[[gnu::cold]] [[gnu::noinline]] HRESULT D3D9DeviceImpl::drawPrimitiveUpSlowLocked(
    D3DPRIMITIVETYPE type, UINT count, const void* pData, UINT stride) noexcept {
  if (deviceNotReset_) return D3DERR_DEVICELOST;
  dxmt9DeviceDebugLog("device_draw_primitive_up device=%p type=%u count=%u data=%p stride=%u", this,
                      (unsigned)type, count, pData, stride);
  if (recorderState_.peState.pendingRenderStatesTyped().size() >
      D9C_DRAW_PACKET_MAX_RENDER_STATES) {
    const HRESULT barrierHr = chunkBarrierFlush();
    if (FAILED(barrierHr)) return barrierHr;
  }
  if (!softwareVertexProcessing_) {
    const HRESULT mipHr = ensureBoundAutogenMipmapsGenerated();
    if (FAILED(mipHr)) return mipHr;
    const HRESULT hr = appendDrawPrimitiveUPRecord(type, count, pData, stride);
    if (SUCCEEDED(hr)) {
      resetUpBindingsLocked(false);
      markBoundRenderTargetsAutogenDirtyIfNeeded();
    }
    return hr;
  }
  SoftwareFfpDrawData swvpDraw{};
  HRESULT hr = prepareSoftwareDrawCandidate([&] {
    HRESULT candidateHr = trySoftwareFfpDrawPrimitiveUP(type, count, pData, stride, swvpDraw);
    if (candidateHr == S_FALSE) {
      candidateHr = trySoftwareProgrammableDrawPrimitiveUP(type, count, pData, stride, swvpDraw);
    }
    if (candidateHr == S_OK) {
      candidateHr = filterSoftwareDrawOutsideClipPrimitives(swvpDraw);
    }
    return candidateHr;
  });
  if (SUCCEEDED(hr)) {
    const HRESULT mipHr = ensureBoundAutogenMipmapsGenerated();
    if (FAILED(mipHr)) return mipHr;
  }
  bool appendedDraw = false;
  if (hr == S_OK) {
    dxmt9DeviceDebugLog(
        "device_draw_primitive_up swvp_fallback device=%p fvf=0x%x stride=%u bytes=%zu", this,
        (unsigned)swvpDraw.fvf, swvpDraw.stride, swvpDraw.vertices.size());
    const UINT swvpPrimitiveCount = swvpDraw.primitiveCount ? swvpDraw.primitiveCount : count;
    if (swvpPrimitiveCount != 0u && !swvpDraw.vertices.empty()) {
      hr = appendDrawPrimitiveUPRecordWithFvf(swvpDraw.primitiveType, swvpPrimitiveCount,
                                              swvpDraw.vertices.data(), swvpDraw.stride, true,
                                              swvpDraw.fvf, swvpDraw.bypassVertexShader);
      appendedDraw = SUCCEEDED(hr);
    }
  } else if (hr == S_FALSE) {
    hr = appendDrawPrimitiveUPRecord(type, count, pData, stride);
    appendedDraw = SUCCEEDED(hr);
  }
  if (SUCCEEDED(hr) && appendedDraw) {
    markBoundRenderTargetsAutogenDirtyIfNeeded();
    if (!swvpDraw.vertices.empty()) {
      clearPendingHotState();
      recorderState_.peState.maintenance().pendingFvf() = true;
      recorderState_.peState.maintenance().pendingVdecl() = true;
      if (swvpDraw.bypassVertexShader) recorderState_.peState.maintenance().pendingVs() = true;
    }
  }
  if (SUCCEEDED(hr)) resetUpBindingsLocked(false);
  return hr;
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::DrawIndexedPrimitiveUP(
    D3DPRIMITIVETYPE type, UINT minVertex, UINT numVertices, UINT count, const void* pIdxData,
    D3DFORMAT idxFmt, const void* pVtxData, UINT stride) noexcept {
  assertRecorderThreadConfined();
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  if (__builtin_expect(
          !deviceNotReset_ && !softwareVertexProcessing_ && !dxmt9DeviceDebugLogEnabled(), 1)) {
    if (__builtin_expect(recorderState_.peState.pendingRenderStatesTyped().size() >
                             D9C_DRAW_PACKET_MAX_RENDER_STATES,
                         0)) {
      const HRESULT barrierHr = chunkBarrierFlush();
      if (FAILED(barrierHr)) return barrierHr;
    }
    const HRESULT mipHr = ensureBoundAutogenMipmapsGenerated();
    if (__builtin_expect(FAILED(mipHr), 0)) return mipHr;
    const HRESULT hr = appendDrawIndexedPrimitiveUPRecord(type, minVertex, numVertices, count,
                                                          pIdxData, idxFmt, pVtxData, stride);
    if (__builtin_expect(SUCCEEDED(hr), 1)) {
      resetUpBindingsLocked(true);
      markBoundRenderTargetsAutogenDirtyIfNeeded();
    }
    return hr;
  }
  return drawIndexedPrimitiveUpSlowLocked(type, minVertex, numVertices, count, pIdxData, idxFmt,
                                          pVtxData, stride);
}

[[gnu::cold]] [[gnu::noinline]] HRESULT D3D9DeviceImpl::drawIndexedPrimitiveUpSlowLocked(
    D3DPRIMITIVETYPE type, UINT minVertex, UINT numVertices, UINT count, const void* pIdxData,
    D3DFORMAT idxFmt, const void* pVtxData, UINT stride) noexcept {
  if (deviceNotReset_) return D3DERR_DEVICELOST;
  if (!pIdxData || !pVtxData || stride == 0u || numVertices == 0u) return D3DERR_INVALIDCALL;
  dxmt9DeviceDebugLog(
      "device_draw_indexed_primitive_up device=%p type=%u min=%u num=%u count=%u idx=%p "
      "idxFmt=%u vtx=%p stride=%u",
      this, (unsigned)type, minVertex, numVertices, count, pIdxData, (unsigned)idxFmt, pVtxData,
      stride);
  if (recorderState_.peState.pendingRenderStatesTyped().size() >
      D9C_DRAW_PACKET_MAX_RENDER_STATES) {
    const HRESULT barrierHr = chunkBarrierFlush();
    if (FAILED(barrierHr)) return barrierHr;
  }
  if (!softwareVertexProcessing_) {
    const HRESULT mipHr = ensureBoundAutogenMipmapsGenerated();
    if (FAILED(mipHr)) return mipHr;
    const HRESULT hr = appendDrawIndexedPrimitiveUPRecord(type, minVertex, numVertices, count,
                                                          pIdxData, idxFmt, pVtxData, stride);
    if (SUCCEEDED(hr)) {
      resetUpBindingsLocked(true);
      markBoundRenderTargetsAutogenDirtyIfNeeded();
    }
    return hr;
  }
  SoftwareFfpDrawData swvpDraw{};
  std::vector<std::uint8_t> swvpIndices{};
  D3DFORMAT swvpIndexFormat = idxFmt;
  bool useSwvpIndices = false;
  HRESULT hr = prepareSoftwareDrawCandidate([&] {
    HRESULT candidateHr = trySoftwareFfpDrawIndexedPrimitiveUP(type, minVertex, numVertices, count,
                                                               pVtxData, stride, swvpDraw);
    if (candidateHr == S_FALSE) {
      candidateHr = trySoftwareProgrammableDrawIndexedPrimitiveUP(
          type, minVertex, numVertices, count, pVtxData, stride, swvpDraw);
    }
    if (candidateHr == S_OK && renderStateValue(D3DRS_CLIPPING) != FALSE) {
      if (idxFmt != D3DFMT_INDEX16 && idxFmt != D3DFMT_INDEX32) {
        return D3DERR_INVALIDCALL;
      }
      const UINT indexSize = idxFmt == D3DFMT_INDEX32 ? 4u : 2u;
      std::uint32_t indexBytes = 0;
      if (!checkedByteCount(checkedPrimitiveVertexCountOpt(type, count), indexSize, indexBytes) ||
          (indexBytes != 0u && !pIdxData)) {
        return D3DERR_INVALIDCALL;
      }
      const auto preparation = dxmt9::d3d9::pe::prepareSwvpIndices(
          swvpIndices, pIdxData, indexBytes, [&](auto& candidate) {
            candidateHr = filterSoftwareIndexedDrawOutsideClipPrimitives(swvpDraw, candidate,
                                                                         swvpIndexFormat);
            return SUCCEEDED(candidateHr);
          });
      if (preparation == dxmt9::d3d9::pe::PublicAllocationResult::OutOfMemory) {
        return E_OUTOFMEMORY;
      }
      if (preparation == dxmt9::d3d9::pe::PublicAllocationResult::Rejected &&
          SUCCEEDED(candidateHr)) {
        return D3DERR_INVALIDCALL;
      }
      useSwvpIndices = preparation == dxmt9::d3d9::pe::PublicAllocationResult::Completed;
    }
    return candidateHr;
  });
  if (SUCCEEDED(hr)) {
    const HRESULT mipHr = ensureBoundAutogenMipmapsGenerated();
    if (FAILED(mipHr)) return mipHr;
  }
  bool appendedDraw = false;
  if (hr == S_OK) {
    dxmt9DeviceDebugLog(
        "device_draw_indexed_primitive_up swvp_fallback device=%p fvf=0x%x stride=%u bytes=%zu",
        this, (unsigned)swvpDraw.fvf, swvpDraw.stride, swvpDraw.vertices.size());
    const UINT swvpPrimitiveCount = swvpDraw.primitiveCount ? swvpDraw.primitiveCount : count;
    const void* indexData = useSwvpIndices ? swvpIndices.data() : pIdxData;
    const D3DFORMAT indexFormat = useSwvpIndices ? swvpIndexFormat : idxFmt;
    const UINT swvpMinVertex = useSwvpIndices ? 0u : minVertex;
    const UINT swvpNumVertices = useSwvpIndices && swvpDraw.stride != 0u
                                     ? static_cast<UINT>(swvpDraw.vertices.size() / swvpDraw.stride)
                                     : numVertices;
    if (swvpPrimitiveCount != 0u && !swvpDraw.vertices.empty() && indexData) {
      hr = appendDrawIndexedPrimitiveUPRecordWithFvf(
          swvpDraw.primitiveType, swvpMinVertex, swvpNumVertices, swvpPrimitiveCount, indexData,
          indexFormat, swvpDraw.vertices.data(), swvpDraw.stride, true, swvpDraw.fvf,
          swvpDraw.bypassVertexShader);
      appendedDraw = SUCCEEDED(hr);
    }
  } else if (hr == S_FALSE) {
    hr = appendDrawIndexedPrimitiveUPRecord(type, minVertex, numVertices, count, pIdxData, idxFmt,
                                            pVtxData, stride);
    appendedDraw = SUCCEEDED(hr);
  }
  if (SUCCEEDED(hr) && appendedDraw) {
    markBoundRenderTargetsAutogenDirtyIfNeeded();
    if (!swvpDraw.vertices.empty()) {
      clearPendingHotState();
      recorderState_.peState.maintenance().pendingFvf() = true;
      recorderState_.peState.maintenance().pendingVdecl() = true;
      if (swvpDraw.bypassVertexShader) recorderState_.peState.maintenance().pendingVs() = true;
    }
  }
  if (SUCCEEDED(hr)) resetUpBindingsLocked(true);
  return hr;
}

HRESULT D3D9DeviceImpl::presentRecordedChunkLocked(const RECT* src, const RECT* dst, HWND wnd,
                                                   const RGNDATA* dirty, DWORD flags,
                                                   IDirect3DSurface9* explicitSource) noexcept {
  if (deviceNotReset_) {
    return D3DERR_DEVICELOST;
  }
  const HWND activeFocusHwnd =
      implicitWsiBinding_.hwnd
          ? reinterpret_cast<HWND>(static_cast<std::uintptr_t>(implicitWsiBinding_.hwnd))
          : creationWindow_;
  if (deferredWsiPending_) {
    const HWND targetHwnd = activeFocusHwnd ? activeFocusHwnd : wnd;
    D3D9PeWsiBinding candidate = dxmt9PeAcquireWsiBinding(targetHwnd);
    if (!dxmt9::wsi::validAdoptionCandidate(candidate) ||
        FAILED(dxmt9PeAdoptDeviceWsiBinding(dev_, candidate))) {
      dxmt9PeReleaseWsiBindingAfterQuiescence(candidate);
      return D3DERR_NOTAVAILABLE;
    }
    implicitWsiBinding_ = std::move(candidate);
    deferredWsiPending_ = false;
  }
  const auto& rtCfg = dxmt9::util::runtimeConfig();
  if ((rtCfg.handleAltTab || rtCfg.deviceLossOnFocusLoss) && !windowedShadow_ && activeFocusHwnd) {
    HWND fg = GetForegroundWindow();
    if (IsIconic(activeFocusHwnd) ||
        (fg != nullptr && fg != activeFocusHwnd && !IsChild(activeFocusHwnd, fg))) {
      if (!extended_ && rtCfg.deviceLossOnFocusLoss) {
        deviceNotReset_ = true;
        return D3DERR_DEVICELOST;
      }
      return extended_ ? S_PRESENT_OCCLUDED : S_OK;
    }
  }
  dxmt9DeviceDebugLog("device_present device=%p wnd=%p src=%s dst=%s dirty=%p flags=0x%x", this,
                      wnd, src ? "<custom>" : "<full>", dst ? "<custom>" : "<full>", dirty,
                      static_cast<unsigned>(flags));
  D9CRect cs{}, cd{};
  if (src) cs = toR(*src);
  if (dst) cd = toR(*dst);
  if (!dev_) {
    const HRESULT flushHr = flushPeRecorder(PeRecorderFlushReason::Present);
    if (FAILED(flushHr)) return flushHr;
    return hr32(dxmt9c_device_present(dev_, src ? &cs : nullptr, dst ? &cd : nullptr,
                                      (uint64_t)(uintptr_t)wnd, dirty, flags));
  }
  const HRESULT barrierHr = chunkBarrierFlush();
  if (FAILED(barrierHr)) {
    return barrierHr;
  }
  IDirect3DSurface9* presentSource = nullptr;
  D3D9PeValidatedSurface validatedPresentSource{};
  if (explicitSource) {
    presentSource = explicitSource;
    presentSource->AddRef();
    const HRESULT presentValidationHr = D3D9PeValidateSurface(
        presentSource, static_cast<IDirect3DDevice9*>(this), &validatedPresentSource);
    if (FAILED(presentValidationHr) || !validatedPresentSource.wire().valid()) {
      presentSource->Release();
      return D3DERR_INVALIDCALL;
    }
  } else if (cachedPresentSource0_.publicIdentity() && cachedPresentSource0_.wire().valid()) {
    presentSource = cachedPresentSource0_.publicIdentity();
    presentSource->AddRef();
    validatedPresentSource = cachedPresentSource0_;
  } else {
    const HRESULT presentSourceHr = GetBackBuffer(0u, 0u, D3DBACKBUFFER_TYPE_MONO, &presentSource);
    if (FAILED(presentSourceHr) || !presentSource) {
      return FAILED(presentSourceHr) ? presentSourceHr : D3DERR_INVALIDCALL;
    }
    const HRESULT presentValidationHr = D3D9PeValidateSurface(
        presentSource, static_cast<IDirect3DDevice9*>(this), &validatedPresentSource);
    if (FAILED(presentValidationHr) || !validatedPresentSource.wire().valid()) {
      presentSource->Release();
      return D3DERR_INVALIDCALL;
    }
    cachedPresentSource0_ = validatedPresentSource;
  }
  const auto presentSourceWire = validatedPresentSource.wire();
  const dxmt9::d3d9::pe::PePresentBatch presentBatch{
      .command = D9CCommandChunkWirePresent{.hwnd = (uint64_t)(uintptr_t)wnd,
                                            .flags = flags,
                                            .hasSrc = src ? 1u : 0u,
                                            .hasDst = dst ? 1u : 0u,
                                            .sourceHandleIndex = 0u,
                                            .src = src ? cs : D9CRect{},
                                            .dst = dst ? cd : D9CRect{}},
      .source = presentSourceWire,
  };
  armSemanticRecord(dxmt9::d3d9::pe::PeSemanticProducerKind::Present, D9C_COMMAND_RECORD_PRESENT,
                    dxmt9::d3d9::pe::PeSemanticRecordInput{.present = presentBatch.command,
                                                           .surface0 = presentBatch.source});
  const HRESULT appendHr = appendRecord(D9C_COMMAND_RECORD_PRESENT, kStablePresentCadenceBytes);
  presentSource->Release();
  if (FAILED(appendHr)) {
    return appendHr;
  }
  const HRESULT flushHr = flushPendingCommandChunk(PeRecorderFlushReason::Present);
  if (SUCCEEDED(flushHr) && !explicitSource) {
    recordPrimaryPresentStats();
  }
  return flushHr;
}

void D3D9DeviceImpl::releaseStBindingPinEntry(dxmt9::d3d9::pe::PeStBindingPinKind kind,
                                              void* comPtr,
                                              dxmt9::d3d9::pe::PeHotChildHeader* hdr) noexcept {
  if (!comPtr) return;
  if (hdr && hdr->tryReleasePrivateNonTerminal()) {
    return;
  }
  switch (kind) {
    case dxmt9::d3d9::pe::PeStBindingPinKind::Texture:
      D3D9PeReleasePrivateTexture(static_cast<IDirect3DBaseTexture9*>(comPtr));
      break;
    case dxmt9::d3d9::pe::PeStBindingPinKind::VertexBuffer:
      D3D9PeReleasePrivateVertexBuffer(static_cast<IDirect3DVertexBuffer9*>(comPtr));
      break;
    case dxmt9::d3d9::pe::PeStBindingPinKind::IndexBuffer:
      D3D9PeReleasePrivateIndexBuffer(static_cast<IDirect3DIndexBuffer9*>(comPtr));
      break;
    case dxmt9::d3d9::pe::PeStBindingPinKind::VertexShader:
      D3D9PeReleasePrivateVertexShader(static_cast<IDirect3DVertexShader9*>(comPtr));
      break;
    case dxmt9::d3d9::pe::PeStBindingPinKind::PixelShader:
      D3D9PeReleasePrivatePixelShader(static_cast<IDirect3DPixelShader9*>(comPtr));
      break;
    case dxmt9::d3d9::pe::PeStBindingPinKind::VertexDecl:
      D3D9PeReleasePrivateVertexDecl(static_cast<IDirect3DVertexDeclaration9*>(comPtr));
      break;
  }
}

void D3D9DeviceImpl::endStBindingPinEpoch() noexcept {
  if (!semanticRecorderState_ || recorderState_.recorderLockRequired) return;
  semanticRecorderState_->stBindingPins.endEpoch(
      [&](auto&& touch) noexcept { forEachLiveBorrowedHeader(touch); }, releaseStBindingPinEntry);
}

void D3D9DeviceImpl::evictUnboundStBindingPins() noexcept {
  if (!semanticRecorderState_ || recorderState_.recorderLockRequired) return;
  semanticRecorderState_->stBindingPins.evictUnbound(
      [&](auto&& touch) noexcept { forEachLiveBorrowedHeader(touch); }, releaseStBindingPinEntry);
}

void D3D9DeviceImpl::drainStBindingPins() noexcept {
  if (!semanticRecorderState_) return;
  semanticRecorderState_->stBindingPins.drainAll(releaseStBindingPinEntry);
}

void D3D9DeviceImpl::assignTextureSlotOwned(std::size_t slot,
                                            IDirect3DBaseTexture9* newVal) noexcept {
  IDirect3DBaseTexture9*& slotRef = textures_[slot];
  if (slotRef == newVal) return;
  if (newVal) d3d9PeAcquirePrivateRef(newVal);
  const bool wasBorrowed =
      semanticRecorderState_ && semanticRecorderState_->stBindingPins.takeTextureBorrowed(slot);
  clearFastTextureTrust(slot);
  IDirect3DBaseTexture9* const prev = slotRef;
  slotRef = newVal;
  if (!wasBorrowed && prev) d3d9PeReleasePrivateRef(prev);
}

void D3D9DeviceImpl::adoptTextureSlotOwned(std::size_t slot,
                                           IDirect3DBaseTexture9* ownedRef) noexcept {
  IDirect3DBaseTexture9*& slotRef = textures_[slot];
  if (slotRef == ownedRef) {
    if (ownedRef) d3d9PeReleasePrivateRef(ownedRef);
    return;
  }
  const bool wasBorrowed =
      semanticRecorderState_ && semanticRecorderState_->stBindingPins.takeTextureBorrowed(slot);
  clearFastTextureTrust(slot);
  IDirect3DBaseTexture9* const prev = slotRef;
  slotRef = ownedRef;
  if (!wasBorrowed && prev) d3d9PeReleasePrivateRef(prev);
}

void D3D9DeviceImpl::assignStreamSlotOwned(std::size_t slot,
                                           IDirect3DVertexBuffer9* newVal) noexcept {
  IDirect3DVertexBuffer9*& slotRef = streamSrc_[slot];
  if (slotRef == newVal) return;
  if (newVal) d3d9PeAcquirePrivateRef(newVal);
  const bool wasBorrowed =
      semanticRecorderState_ && semanticRecorderState_->stBindingPins.takeStreamBorrowed(slot);
  clearFastStreamTrust(slot);
  IDirect3DVertexBuffer9* const prev = slotRef;
  slotRef = newVal;
  if (!wasBorrowed && prev) d3d9PeReleasePrivateRef(prev);
}

void D3D9DeviceImpl::adoptStreamSlotOwned(std::size_t slot,
                                          IDirect3DVertexBuffer9* ownedRef) noexcept {
  IDirect3DVertexBuffer9*& slotRef = streamSrc_[slot];
  if (slotRef == ownedRef) {
    if (ownedRef) d3d9PeReleasePrivateRef(ownedRef);
    return;
  }
  const bool wasBorrowed =
      semanticRecorderState_ && semanticRecorderState_->stBindingPins.takeStreamBorrowed(slot);
  clearFastStreamTrust(slot);
  IDirect3DVertexBuffer9* const prev = slotRef;
  slotRef = ownedRef;
  if (!wasBorrowed && prev) d3d9PeReleasePrivateRef(prev);
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::PresentEx(const RECT* src, const RECT* dst, HWND wnd,
                                                    const RGNDATA* dirty, DWORD flags) noexcept {
  assertRecorderThreadConfined();
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  return presentRecordedChunkLocked(src, dst, wnd, dirty, flags);
}

void D3D9DeviceImpl::initGammaRampIdentity() noexcept {
  for (UINT i = 0; i < 256; ++i) {
    const WORD v = static_cast<WORD>(i << 8);
    gammaRamp_.red[i] = v;
    gammaRamp_.green[i] = v;
    gammaRamp_.blue[i] = v;
  }
}

StateBlockTextureRef D3D9DeviceImpl::stateBlockTextureRef(
    IDirect3DBaseTexture9* value) const noexcept {
  D3D9PeValidatedTexture validated{};
  if (FAILED(D3D9PeValidateTexture(value, static_cast<const IDirect3DDevice9*>(this), &validated)))
    return {};
  return StateBlockComRefFactory<StateBlockTextureTag>::fromValidated(
      validated.template stateBlockCapability<StateBlockTextureTag>());
}

StateBlockStreamSourceValue::BufferRef D3D9DeviceImpl::stateBlockBufferRef(
    IDirect3DVertexBuffer9* value) const noexcept {
  D3D9PeValidatedVertexBuffer validated{};
  if (FAILED(D3D9PeValidateVertexBuffer(value, static_cast<const IDirect3DDevice9*>(this),
                                        &validated)))
    return {};
  return StateBlockBufferRefFactory::fromValidated(validated.stateBlockBufferCapability());
}

StateBlockVertexShaderRef D3D9DeviceImpl::stateBlockVertexShaderRef(
    IDirect3DVertexShader9* value) const noexcept {
  D3D9PeValidatedVertexShader validated{};
  if (FAILED(D3D9PeValidateVertexShader(value, static_cast<const IDirect3DDevice9*>(this),
                                        &validated)))
    return {};
  return StateBlockComRefFactory<StateBlockVertexShaderTag>::fromValidated(
      validated.template stateBlockCapability<StateBlockVertexShaderTag>());
}

StateBlockPixelShaderRef D3D9DeviceImpl::stateBlockPixelShaderRef(
    IDirect3DPixelShader9* value) const noexcept {
  D3D9PeValidatedPixelShader validated{};
  if (FAILED(
          D3D9PeValidatePixelShader(value, static_cast<const IDirect3DDevice9*>(this), &validated)))
    return {};
  return StateBlockComRefFactory<StateBlockPixelShaderTag>::fromValidated(
      validated.template stateBlockCapability<StateBlockPixelShaderTag>());
}

StateBlockVertexDeclarationRef D3D9DeviceImpl::stateBlockVertexDeclarationRef(
    IDirect3DVertexDeclaration9* value) const noexcept {
  D3D9PeValidatedDeclaration validated{};
  if (FAILED(
          D3D9PeValidateVertexDecl(value, static_cast<const IDirect3DDevice9*>(this), &validated)))
    return {};
  return StateBlockComRefFactory<StateBlockVertexDeclarationTag>::fromValidated(
      validated.template stateBlockCapability<StateBlockVertexDeclarationTag>());
}

StateBlockIndexBufferRef D3D9DeviceImpl::stateBlockIndexBufferRef(
    IDirect3DIndexBuffer9* value) const noexcept {
  D3D9PeValidatedIndexBuffer validated{};
  if (FAILED(
          D3D9PeValidateIndexBuffer(value, static_cast<const IDirect3DDevice9*>(this), &validated)))
    return {};
  return StateBlockComRefFactory<StateBlockIndexBufferTag>::fromValidated(
      validated.template stateBlockCapability<StateBlockIndexBufferTag>());
}

StateBlockRenderTargetRef D3D9DeviceImpl::stateBlockSurfaceRef(
    IDirect3DSurface9* value) const noexcept {
  D3D9PeValidatedSurface validated{};
  if (FAILED(D3D9PeValidateSurface(value, static_cast<const IDirect3DDevice9*>(this), &validated)))
    return {};
  return StateBlockComRefFactory<StateBlockRenderTargetTag>::fromValidated(
      validated.template stateBlockCapability<StateBlockRenderTargetTag>());
}

StateBlockDepthStencilRef D3D9DeviceImpl::stateBlockDepthStencilRef(
    IDirect3DSurface9* value) const noexcept {
  D3D9PeValidatedSurface validated{};
  if (FAILED(D3D9PeValidateSurface(value, static_cast<const IDirect3DDevice9*>(this), &validated)))
    return {};
  return StateBlockComRefFactory<StateBlockDepthStencilTag>::fromValidated(
      validated.template stateBlockCapability<StateBlockDepthStencilTag>());
}

void D3D9DeviceImpl::discardPreparedStateBlockApply() noexcept {
  if (recorderState_.stateBlockTransaction.isApplyPrepared()) {
    recorderState_.stateBlockTransaction.failPreparedApply(d3d9PeReleaseStateBlockPrivateRef);
  } else {
    recorderState_.stateBlockTransaction.discardPrepared(d3d9PeReleaseStateBlockPrivateRef);
  }
}

dxmt9::d3d9::generated::DevicePhase D3D9DeviceImpl::currentDevicePhase() const noexcept {
  const auto* const sp =
      semanticRecorderState_ ? semanticRecorderState_->sharedQueueProgress : nullptr;
  const bool queueLost = sp != nullptr && dxmt9::d3d9::loadDeviceHealthWord(sp).failStopOrLost();
  const bool recorderPoisoned = recorderState_.chunkTransaction.poisoned() ||
                                recorderState_.stateBlockTransaction.isPoisoned();
  return dxmt9::d3d9::generated::deriveDevicePhase(extended_, deviceNotReset_, recorderPoisoned,
                                                   queueLost, /*coreLost=*/false);
}

__attribute__((noinline)) HRESULT D3D9DeviceImpl::failRecorder(HRESULT hr,
                                                               bool enterNotReset) noexcept {
  clearSemanticRecordInput();
  (void)recorderState_.chunkTransaction.poison();
  recorderState_.stateBlockTransaction.poison(d3d9PeReleaseStateBlockRef,
                                              d3d9PeReleaseStateBlockPrivateRef);
  if (enterNotReset && dxmt9::d3d9::generated::resetFailureEntersNotReset(extended_)) {
    deviceNotReset_ = true;
  }
  return hr;
}

void D3D9DeviceImpl::poisonStateBlockTransaction() noexcept {
  (void)failRecorder(D3DERR_DEVICELOST, /*enterNotReset=*/true);
}

void D3D9DeviceImpl::releaseRecordedStateBlockRefs() noexcept {
  recorderState_.stateBlockTransaction.abandonRecording(d3d9PeReleaseStateBlockRef);
}

D9CTexture* D3D9DeviceImpl::validatedRawTexture(IDirect3DBaseTexture9* texture) const noexcept {
  D3D9PeValidatedTexture validated{};
  return SUCCEEDED(
             D3D9PeValidateTexture(texture, static_cast<const IDirect3DDevice9*>(this), &validated))
             ? validated.raw()
             : nullptr;
}

D9CSurface* D3D9DeviceImpl::validatedRawSurface(IDirect3DSurface9* surface) const noexcept {
  D3D9PeValidatedSurface validated{};
  return SUCCEEDED(
             D3D9PeValidateSurface(surface, static_cast<const IDirect3DDevice9*>(this), &validated))
             ? validated.raw()
             : nullptr;
}

bool D3D9DeviceImpl::applyCurrentPaletteToTexture(IDirect3DBaseTexture9* texture) {
  if (!texture || !currentPaletteSet_) return false;
  const auto it = palettes_.find(currentPaletteIndex_);
  if (it == palettes_.end()) return false;
  D9CTexture* raw = validatedRawTexture(texture);
  if (!raw) return false;
  std::array<uint32_t, 256> argb{};
  for (UINT i = 0; i < 256; ++i) {
    const PALETTEENTRY& entry = it->second[i];
    argb[i] = (static_cast<uint32_t>(entry.peFlags) << 24) |
              (static_cast<uint32_t>(entry.peRed) << 16) |
              (static_cast<uint32_t>(entry.peGreen) << 8) | static_cast<uint32_t>(entry.peBlue);
  }
  return SUCCEEDED(
      hr32(dxmt9c_texture_set_palette(raw, argb.data(), static_cast<uint32_t>(argb.size()))));
}

void D3D9DeviceImpl::applyCurrentPaletteToBoundTextures() {
  for (auto* texture : textures_) {
    applyCurrentPaletteToTexture(texture);
  }
}

DWORD D3D9DeviceImpl::renderStateValue(D3DRENDERSTATETYPE state) const {
  uint32_t shadowValue = 0;
  if (recorderState_.peState.renderStateShadowTyped().get(
          renderStateSlotKey(static_cast<uint32_t>(state)), shadowValue)) {
    return shadowValue;
  }
  return dxmt9::d3d9::defaultRenderStateValue(
      static_cast<uint32_t>(state),
      semanticRecorderState_ && semanticRecorderState_->enableAutoDepthStencil);
}

D9CSwapChain* D3D9DeviceImpl::borrowSwapChainHandle(UINT index) {
  if (const auto it = swapchainHandles_.find(index); it != swapchainHandles_.end()) {
    return it->second;
  }
  D9CSwapChain* chain = dev_ ? dxmt9c_device_get_swap_chain(dev_, index) : nullptr;
  if (!chain) {
    return nullptr;
  }
  try {
    const auto [it, inserted] = swapchainHandles_.emplace(index, chain);
    if (!inserted) {
      dxmt9c_swapchain_release(chain);
      return it->second;
    }
  } catch (...) {
    dxmt9c_swapchain_release(chain);
    return nullptr;
  }
  return chain;
}

void D3D9DeviceImpl::releaseBoundSlots() {
  boundAutogenTextureSlots_.clear();
  for (std::size_t i = 0; i < D9C_DRAW_PACKET_MAX_TEXTURES; ++i)
    assignTextureSlotOwned(i, nullptr);
  assignSingleSlotOwned(dxmt9::d3d9::pe::PeStBindingPinCache::kSingleVs, vs_,
                        static_cast<IDirect3DVertexShader9*>(nullptr));
  assignSingleSlotOwned(dxmt9::d3d9::pe::PeStBindingPinCache::kSinglePs, ps_,
                        static_cast<IDirect3DPixelShader9*>(nullptr));
  for (std::size_t i = 0; i < 16u; ++i)
    assignStreamSlotOwned(i, nullptr);
  assignSingleSlotOwned(dxmt9::d3d9::pe::PeStBindingPinCache::kSingleIb, indexBuf_,
                        static_cast<IDirect3DIndexBuffer9*>(nullptr));
  assignSingleSlotOwned(dxmt9::d3d9::pe::PeStBindingPinCache::kSingleVdecl, vdecl_,
                        static_cast<IDirect3DVertexDeclaration9*>(nullptr));
  drainStBindingPins();
  clearAllFastSlotTrust();
  /* Drop the FVF→decl shadow cache. Each entry owns one private allocation ref
     * (never a public ref or device ref, preventing Device <-> Decl cycles). */
  for (auto& [fvf, decl] : fvfDeclCache_) {
    if (decl) D3D9PeReleasePrivateVertexDecl(decl);
  }
  fvfDeclCache_.clear();
  for (auto& rt : rtSlots_)
    setRef(rt, (IDirect3DSurface9*)nullptr);
  boundAutogenRtMask_ = 0u;
  for (auto& explicitRt : rtSlotExplicit_)
    explicitRt = false;
  setRef(dsSurface_, (IDirect3DSurface9*)nullptr);
  dsSurfaceExplicit_ = false;
}

void D3D9DeviceImpl::releaseImplicitCaches() {
  cachedBackBuffer0_ = nullptr;
  cachedPresentSource0_ = {};
  if (semanticRecorderState_) {
    if (IDirect3DSurface9* cachedDs = semanticRecorderState_->implicitDepthStencilSurface) {
      semanticRecorderState_->implicitDepthStencilSurface = nullptr;
      D3D9PeBackBufferCacheCredit::release(cachedDs);
    }
    semanticRecorderState_->implicitDepthStencilAbsent = false;
  }
  while (!swapchainWrappers_.empty()) {
    auto entry = swapchainWrappers_.extract(swapchainWrappers_.begin());
    D3D9PeSwapChainCacheCredit::release(entry.mapped());
  }
  for (auto& [idx, chain] : swapchainHandles_) {
    if (chain) dxmt9c_swapchain_release(chain);
  }
  swapchainHandles_.clear();
}

void D3D9DeviceImpl::invalidateImplicitCachesForReset(DWORD newFlags) {
  cachedBackBuffer0_ = nullptr;
  cachedPresentSource0_ = {};
  if (semanticRecorderState_) {
    if (IDirect3DSurface9* cachedDs = semanticRecorderState_->implicitDepthStencilSurface) {
      semanticRecorderState_->implicitDepthStencilSurface = nullptr;
      D3D9PeBackBufferCacheCredit::release(cachedDs);
    }
    semanticRecorderState_->implicitDepthStencilAbsent = false;
  }
  for (auto& [idx, wrapper] : swapchainWrappers_) {
    D3D9PeResetSwapChainWrapper(wrapper, newFlags);
  }
  for (auto& [idx, chain] : swapchainHandles_) {
    if (chain) dxmt9c_swapchain_release(chain);
  }
  swapchainHandles_.clear();
}

void D3D9DeviceImpl::releaseAllBound() {
  releaseBoundSlots();
  releaseImplicitCaches();
}

bool D3D9DeviceImpl::clearPeStateTracking() {
  clearSemanticRecordInput();
  if (semanticRecorderState_) {
    semanticRecorderState_->coldTransforms.clear();
    semanticRecorderState_->recordedColdTransforms.clear();
    semanticRecorderState_->recordedExtendedLights.clear();
    semanticRecorderState_->recordedExtendedLightEnables.clear();
  }
  (void)recorderState_.stateBlockTransaction.invalidateRecorderCapabilities();
  recorderState_.peState.maintenance().clearServerShadowTables();
  recorderState_.peState.consume().clearPendingHotState();
  recorderState_.peConsts.reset();
  recorderState_.peBindingView = {};
  recorderState_.stateBlockTransaction.clearRecordedCandidateForReset();
  if (!clearPendingCommandChunk(dxmt9::d3d9::pe::RecorderCommitEvent::DeviceReset)) {
    poisonStateBlockTransaction();
    return false;
  }
  submittedIndexBufferWireValue_ = 0;
  submittedIndexBufferKnown_ = false;
  if (semanticRecorderState_) {
    semanticRecorderState_->nonNullStreamMask = 0u;
    semanticRecorderState_->chunkRetainedStreamMask = 0u;
    semanticRecorderState_->chunkRetainedIndexBuffer = false;
    semanticRecorderState_->boundVs = dxmt9::d3d9::pe::PeShaderConstMeta::unused();
    semanticRecorderState_->boundPs = dxmt9::d3d9::pe::PeShaderConstMeta::unused();
    semanticRecorderState_->firstWriterAfterPresent = false;
    semanticRecorderState_->prefixCadence.reset();
  }
  fvf_ = 0;
  // D3D9 default stream-source frequency divider is 1 (not 0,
  // which encodes an invalid value -- a zero divider with no
  // INDEXED/INSTANCE flag is rejected at Set time). The binding-owner
  // reset above restores 1 and keeps Reset()-then-Get consistent with
  // test_stream_source_frequency_state.
  return true;
}

bool D3D9DeviceImpl::hasPendingHotState() const {
  return recorderState_.peState.hasPendingHotState();
}

void D3D9DeviceImpl::clearPendingHotState() {
  recorderState_.peState.consume().clearPendingHotState();
}

bool D3D9DeviceImpl::shadowedRenderStateEquals(DWORD state, DWORD value) const {
  return recorderState_.peState.renderStateEqualsTyped(renderStateSlotKey(state), value);
}

dxmt9::d3d9::pe::PeRtExplicitMask D3D9DeviceImpl::currentRtExplicitMask() const {
  dxmt9::d3d9::pe::PeRtExplicitMask explicitMask{};
  for (DWORD slot = 0; slot < 4; ++slot) {
    explicitMask[slot] = rtSlotExplicit_[slot];
  }
  return explicitMask;
}

dxmt9::d3d9::pe::PeChunkContext D3D9DeviceImpl::currentChunkContext() const {
  dxmt9::d3d9::pe::PeChunkContext chunk{};
  for (std::uint32_t slot = 0; slot < D9C_DRAW_PACKET_MAX_STREAMS; ++slot) {
    const auto* semanticOwner = semanticBatchOwner();
    const bool retained = semanticOwner && semanticOwner->referencesBuffer(
                                               recorderState_.peBindingView.streams[slot].buffer);
    if (retained) {
      chunk.retainedStreamMask |= 1u << slot;
    }
  }
  chunk.indexBufferKnown = submittedIndexBufferKnown_;
  chunk.submittedIndexBufferWire = submittedIndexBufferWireValue_;
  chunk.indexBufferRetained = semanticBatchOwner() && semanticBatchOwner()->referencesBuffer(
                                                          recorderState_.peBindingView.indexBuffer);
  return chunk;
}

bool D3D9DeviceImpl::buildSparseStateForRecord(const dxmt9::d3d9::pe::PeDrawParams& params,
                                               bool inlineConstDelta) {
  if (params.recordType == 0u) {
    return false;
  }
  return dxmt9::d3d9::pe::buildSparseState(
      recorderState_.peState, recorderState_.peConsts, recorderState_.peBindingView,
      recorderState_.peSparsePayloads, params, inlineConstDelta, recorderState_.sparseScratch(),
      recorderState_.peSparseHeader, recorderState_.peSparseState);
}

bool D3D9DeviceImpl::buildSparseStatePlanForRecord(
    const dxmt9::d3d9::pe::RecorderLockCapability& access,
    const dxmt9::d3d9::pe::PeDrawParams& params, bool inlineConstDelta) {
  if (!semanticRecorderState_) {
    return false;
  }
  auto& plan = semanticRecorderState_->stagedSparsePlan;
  if (params.recordType == 0u) {
    if (plan.prepared()) plan.invalidate();
    return false;
  }
  return dxmt9::d3d9::pe::buildSparseStatePlan(
      access, recorderState_.peState, recorderState_.peConsts, recorderState_.peBindingView,
      recorderState_.peSparsePayloads, params, inlineConstDelta, plan);
}

// checkedPrimitiveVertexCountOpt is defined inline in d3d9_pe_device_impl.hpp
// so ST Plane 1 (.textnv) draw validation stays inside .textnv (F-REC-1.9).

bool D3D9DeviceImpl::checkedByteCount(UINT count, UINT stride, std::uint32_t& bytes) {
  const auto value = static_cast<std::uint64_t>(count) * stride;
  if (value > 0xffffffffull) {
    return false;
  }
  bytes = static_cast<std::uint32_t>(value);
  return true;
}

bool D3D9DeviceImpl::checkedByteCount(std::optional<UINT> count, UINT stride,
                                      std::uint32_t& bytes) {
  if (!count.has_value()) {
    return false;
  }
  return checkedByteCount(*count, stride, bytes);
}

// appendDrawPrimitiveRecord and appendDrawIndexedPrimitiveRecord live in
// d3d9_pe_device_recorder.cpp alongside appendSemanticRecordPrepared and
// PeProductionSemanticBatchOwner so the fused/zero-delta draw path shares TU
// inlining without cross-TU call overhead.

bool D3D9DeviceImpl::pendingChunkReferencesBuffer(const dxmt9::d3d9::pe::BufferRef& buffer) const {
  if (!buffer.object) {
    return false;
  }
  const auto* const owner = semanticBatchOwner();
  return owner && owner->referencesBuffer(buffer);
}

namespace {
// F-REC-1.7 Plane 1 (.textnv, eff <= RingPayload): non-volatile argument
// validation, byte-count sizing, and wire-header/payload staging for DrawUP.
DXMT9_PE_NV_PLANE_BEGIN

[[nodiscard]] static inline bool checkedUpByteCountNv(std::optional<std::uint32_t> count,
                                                      std::uint32_t stride,
                                                      std::uint32_t& bytes) noexcept {
  if (!count) return false;
  const std::uint64_t total = static_cast<std::uint64_t>(*count) * stride;
  if (total > 0xffffffffull) return false;
  bytes = static_cast<std::uint32_t>(total);
  return true;
}

[[nodiscard]] DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR DXMT9_PE_NV_NOINLINE_ATTR
    dxmt9::d3d9::pe::PeNvDrawUpOutcome
    stageDrawPrimitiveUpHeaderNv(D3DPRIMITIVETYPE type, UINT count, const void* data, UINT stride,
                                 D9CCommandChunkWireDrawHeader& outHeader,
                                 dxmt9::d3d9::pe::PeDrawPayloads& outPayloads) noexcept {
  using Outcome = dxmt9::d3d9::pe::PeNvDrawUpOutcome;
  using Commit = dxmt9::d3d9::pe::PeNvDrawUpCommitIntent;
  using Fallback = dxmt9::d3d9::pe::PeNvDrawUpFallback;
  if (stride == 0u) {
    return Outcome::needsFallback(Fallback::InvalidArgs);
  }
  std::uint32_t vertexBytes = 0u;
  if (!checkedUpByteCountNv(dxmt9::d3d9::generated::checkedPrimitiveVertexCount(
                                static_cast<std::uint32_t>(type), count),
                            stride, vertexBytes) ||
      (vertexBytes != 0u && !data)) {
    return Outcome::needsFallback(Fallback::InvalidArgs);
  }
  outHeader = {};
  outHeader.primitiveType = static_cast<std::uint32_t>(type);
  outHeader.primitiveCount = count;
  outHeader.stride = stride;
  outPayloads = {
      .upVertex = std::span<const std::byte>(static_cast<const std::byte*>(data), vertexBytes),
  };
  return Outcome::needsCommit(Commit{
      .payloadBytes = vertexBytes,
      .requiresReleasePublish = true,
      .requiresFlushAfter = false,
  });
}

[[nodiscard]] DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR DXMT9_PE_NV_NOINLINE_ATTR
    dxmt9::d3d9::pe::PeNvDrawUpOutcome
    stageDrawIndexedPrimitiveUpHeaderNv(D3DPRIMITIVETYPE type, UINT minVertex, UINT numVertices,
                                        UINT count, const void* indexData, D3DFORMAT indexFormat,
                                        const void* vertexData, UINT stride,
                                        D9CCommandChunkWireDrawHeader& outHeader,
                                        dxmt9::d3d9::pe::PeDrawPayloads& outPayloads) noexcept {
  using Outcome = dxmt9::d3d9::pe::PeNvDrawUpOutcome;
  using Commit = dxmt9::d3d9::pe::PeNvDrawUpCommitIntent;
  using Fallback = dxmt9::d3d9::pe::PeNvDrawUpFallback;
  if (stride == 0u || numVertices == 0u || !indexData ||
      (indexFormat != D3DFMT_INDEX16 && indexFormat != D3DFMT_INDEX32) ||
      minVertex > 0xffffffffu - numVertices) {
    return Outcome::needsFallback(Fallback::InvalidArgs);
  }
  const UINT indexSize = indexFormat == D3DFMT_INDEX32 ? 4u : 2u;
  std::uint32_t indexBytes = 0u;
  std::uint32_t vertexBytes = 0u;
  if (!checkedUpByteCountNv(dxmt9::d3d9::generated::checkedPrimitiveVertexCount(
                                static_cast<std::uint32_t>(type), count),
                            indexSize, indexBytes) ||
      !checkedUpByteCountNv(minVertex + numVertices, stride, vertexBytes) ||
      (indexBytes != 0u && !indexData) || (vertexBytes != 0u && !vertexData)) {
    return Outcome::needsFallback(Fallback::InvalidArgs);
  }
  outHeader = {};
  outHeader.primitiveType = static_cast<std::uint32_t>(type);
  outHeader.minVertex = minVertex;
  outHeader.numVertices = numVertices;
  outHeader.primitiveCount = count;
  outHeader.stride = stride;
  outHeader.indexFormat = static_cast<std::uint32_t>(indexFormat);
  outPayloads = {
      .upIndex = std::span<const std::byte>(static_cast<const std::byte*>(indexData), indexBytes),
      .upVertex =
          std::span<const std::byte>(static_cast<const std::byte*>(vertexData), vertexBytes),
  };
  return Outcome::needsCommit(Commit{
      .payloadBytes = indexBytes + vertexBytes,
      .requiresReleasePublish = true,
      .requiresFlushAfter = false,
  });
}

DXMT9_PE_NV_PLANE_END
}  // namespace

HRESULT D3D9DeviceImpl::appendDrawPrimitiveUPRecord(D3DPRIMITIVETYPE type, UINT count,
                                                    const void* data, UINT stride) {
  D9CCommandChunkWireDrawHeader zeroDeltaHeader{};
  dxmt9::d3d9::pe::PeDrawPayloads payloads{};
  const auto nvOutcome =
      stageDrawPrimitiveUpHeaderNv(type, count, data, stride, zeroDeltaHeader, payloads);
  if (__builtin_expect(nvOutcome.isNeedsFallback(), 0)) {
    return D3DERR_INVALIDCALL;
  }
  const HRESULT fastHr =
      appendDrawRecordFast(dxmt9::d3d9::pe::PeSemanticProducerKind::DrawPrimitiveUp,
                           D9C_COMMAND_RECORD_DRAW_PRIMITIVE_UP,
                           kStableDrawPrimitiveUPCadenceBytes + nvOutcome.commit.payloadBytes,
                           zeroDeltaHeader, payloads);
  if (fastHr != S_FALSE) {
    return fastHr;
  }
  return appendDrawPrimitiveUPRecordWithFvf(type, count, data, stride, false, 0);
}

DXMT9_PE_SYNC_COLD_ATTR HRESULT D3D9DeviceImpl::appendDrawPrimitiveUPRecordWithFvf(
    D3DPRIMITIVETYPE type, UINT count, const void* data, UINT stride, bool overrideFvf,
    DWORD packetFvf, bool overrideVertexShaderNull) {
  assertRecorderThreadConfined();
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  const HRESULT queryHr = prepareQuerySubmissionForDrawLocked();
  if (FAILED(queryHr)) return queryHr;
  const HRESULT constHr = flushPendingConsts();
  if (FAILED(constHr)) return constHr;
  // Payload sizing moved AHEAD of the state build, because the producer
  // reads the payload spans while building. It is pure input validation --
  // type/count/stride/data only, nothing the state build produces -- and
  // consumes no pending state, so failing here instead of after the build
  // returns the same D3DERR_INVALIDCALL from the same inputs.
  if (stride == 0u) return D3DERR_INVALIDCALL;
  std::uint32_t vertexBytes = 0;
  if (!checkedByteCount(checkedPrimitiveVertexCountOpt(type, count), stride, vertexBytes) ||
      (vertexBytes != 0 && !data)) {
    return D3DERR_INVALIDCALL;
  }
  IDirect3DVertexDeclaration9* overrideDecl = nullptr;
  if (overrideFvf) {
    const HRESULT fvfHr = resolveImplicitDeclForFvf(packetFvf, &overrideDecl);
    if (FAILED(fvfHr)) return fvfHr;
  }
  const DWORD savedFvf = fvf_;
  IDirect3DVertexDeclaration9* savedVdecl = vdecl_;
  IDirect3DVertexShader9* savedVs = vs_;
  const auto savedBindingFvf = recorderState_.peBindingView.fvf;
  const auto savedBindingVdecl = recorderState_.peBindingView.vdecl;
  const auto savedBindingVs = recorderState_.peBindingView.vs;
  const bool savedPendingFvf = recorderState_.peState.pendingFvf();
  const bool savedPendingVdecl = recorderState_.peState.pendingVdecl();
  const bool savedPendingVs = recorderState_.peState.pendingVs();
  if (overrideFvf) {
    D3D9PeValidatedDeclaration validatedOverride{};
    const HRESULT validationHr = D3D9PeValidateVertexDecl(
        overrideDecl, static_cast<IDirect3DDevice9*>(this), &validatedOverride);
    if (FAILED(validationHr)) return validationHr;
    fvf_ = packetFvf;
    vdecl_ = overrideDecl;
    recorderState_.peBindingView.fvf = packetFvf;
    recorderState_.peBindingView.vdecl = validatedOverride.wire();
    recorderState_.peState.maintenance().pendingFvf() = true;
    recorderState_.peState.maintenance().pendingVdecl() = true;
  }
  if (overrideVertexShaderNull) {
    vs_ = nullptr;
    recorderState_.peBindingView.vs = {};
    recorderState_.peState.maintenance().pendingVs() = true;
  }
  // The override window has to cover the whole state build so the temporary
  // vertex-input and shader bindings are serialized into the draw packet.
  dxmt9::d3d9::pe::PeDrawParams params{};
  params.recordType = D9C_COMMAND_RECORD_DRAW_PRIMITIVE_UP;
  params.primitiveType = static_cast<std::uint32_t>(type);
  params.primitiveCount = count;
  params.stride = stride;
  const dxmt9::d3d9::pe::PeDrawPayloads payloads{
      .upVertex = std::span<const std::byte>(static_cast<const std::byte*>(data), vertexBytes),
  };
  // The SWVP override window is restored before append, so the mandatory
  // semantic owner must capture its payload and qualified bindings by value.
  recorderState_.peSparsePayloads = payloads;
  const bool built = buildSparseStateForRecord(params);
  if (overrideFvf) {
    fvf_ = savedFvf;
    vdecl_ = savedVdecl;
    recorderState_.peBindingView.fvf = savedBindingFvf;
    recorderState_.peBindingView.vdecl = savedBindingVdecl;
    recorderState_.peState.maintenance().pendingFvf() = savedPendingFvf;
    recorderState_.peState.maintenance().pendingVdecl() = savedPendingVdecl;
  }
  if (overrideVertexShaderNull) {
    vs_ = savedVs;
    recorderState_.peBindingView.vs = savedBindingVs;
    recorderState_.peState.maintenance().pendingVs() = savedPendingVs;
  }
  if (!built) {
    recorderState_.peSparsePayloads = dxmt9::d3d9::pe::PeDrawPayloads{};
    return D3DERR_INVALIDCALL;
  }
  armSemanticRecord(dxmt9::d3d9::pe::PeSemanticProducerKind::DrawPrimitiveUp,
                    D9C_COMMAND_RECORD_DRAW_PRIMITIVE_UP, recorderState_.peSparseHeader,
                    recorderState_.peSparseState);

  // The stable header+payload estimate keeps chunk seal cadence unchanged.
  // No chunk-context step:
  // a UP draw binds no app buffer, so there is nothing for the destination
  // chunk to have retained -- matching both legacy UP call sites, which ran
  // neither dependency checkpoint.
  const HRESULT hr = appendRecord(D9C_COMMAND_RECORD_DRAW_PRIMITIVE_UP,
                                  kStableDrawPrimitiveUPCadenceBytes + vertexBytes);
  recorderState_.peSparsePayloads = dxmt9::d3d9::pe::PeDrawPayloads{};
  return hr;
}

HRESULT D3D9DeviceImpl::appendDrawIndexedPrimitiveUPRecord(D3DPRIMITIVETYPE type, UINT minVertex,
                                                           UINT numVertices, UINT count,
                                                           const void* indexData,
                                                           D3DFORMAT indexFormat,
                                                           const void* vertexData, UINT stride) {
  D9CCommandChunkWireDrawHeader zeroDeltaHeader{};
  dxmt9::d3d9::pe::PeDrawPayloads payloads{};
  const auto nvOutcome = stageDrawIndexedPrimitiveUpHeaderNv(type, minVertex, numVertices, count,
                                                             indexData, indexFormat, vertexData,
                                                             stride, zeroDeltaHeader, payloads);
  if (__builtin_expect(nvOutcome.isNeedsFallback(), 0)) {
    return D3DERR_INVALIDCALL;
  }
  const HRESULT fastHr = appendDrawRecordFast(
      dxmt9::d3d9::pe::PeSemanticProducerKind::DrawIndexedPrimitiveUp,
      D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE_UP,
      kStableDrawIndexedPrimitiveUPCadenceBytes + nvOutcome.commit.payloadBytes, zeroDeltaHeader,
      payloads);
  if (fastHr != S_FALSE) {
    return fastHr;
  }
  return appendDrawIndexedPrimitiveUPRecordWithFvf(type, minVertex, numVertices, count, indexData,
                                                   indexFormat, vertexData, stride, false, 0);
}

DXMT9_PE_SYNC_COLD_ATTR HRESULT D3D9DeviceImpl::appendDrawIndexedPrimitiveUPRecordWithFvf(
    D3DPRIMITIVETYPE type, UINT minVertex, UINT numVertices, UINT count, const void* indexData,
    D3DFORMAT indexFormat, const void* vertexData, UINT stride, bool overrideFvf, DWORD packetFvf,
    bool overrideVertexShaderNull) {
  assertRecorderThreadConfined();
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  const HRESULT queryHr = prepareQuerySubmissionForDrawLocked();
  if (FAILED(queryHr)) return queryHr;
  const HRESULT constHr = flushPendingConsts();
  if (FAILED(constHr)) return constHr;
  // Payload sizing moved AHEAD of the state build; see the non-indexed UP
  // site for why that is behaviour-preserving.
  if (stride == 0u || numVertices == 0u || !indexData ||
      (indexFormat != D3DFMT_INDEX16 && indexFormat != D3DFMT_INDEX32)) {
    return D3DERR_INVALIDCALL;
  }
  const UINT indexSize = indexFormat == D3DFMT_INDEX32 ? 4u : 2u;
  std::uint32_t indexBytes = 0;
  std::uint32_t vertexBytes = 0;
  if (minVertex > 0xffffffffu - numVertices) {
    return D3DERR_INVALIDCALL;
  }
  if (!checkedByteCount(checkedPrimitiveVertexCountOpt(type, count), indexSize, indexBytes) ||
      !checkedByteCount(minVertex + numVertices, stride, vertexBytes) ||
      (indexBytes != 0 && !indexData) || (vertexBytes != 0 && !vertexData)) {
    return D3DERR_INVALIDCALL;
  }
  IDirect3DVertexDeclaration9* overrideDecl = nullptr;
  if (overrideFvf) {
    const HRESULT fvfHr = resolveImplicitDeclForFvf(packetFvf, &overrideDecl);
    if (FAILED(fvfHr)) return fvfHr;
  }
  const DWORD savedFvf = fvf_;
  IDirect3DVertexDeclaration9* savedVdecl = vdecl_;
  IDirect3DVertexShader9* savedVs = vs_;
  const auto savedBindingFvf = recorderState_.peBindingView.fvf;
  const auto savedBindingVdecl = recorderState_.peBindingView.vdecl;
  const auto savedBindingVs = recorderState_.peBindingView.vs;
  const bool savedPendingFvf = recorderState_.peState.pendingFvf();
  const bool savedPendingVdecl = recorderState_.peState.pendingVdecl();
  const bool savedPendingVs = recorderState_.peState.pendingVs();
  if (overrideFvf) {
    D3D9PeValidatedDeclaration validatedOverride{};
    const HRESULT validationHr = D3D9PeValidateVertexDecl(
        overrideDecl, static_cast<IDirect3DDevice9*>(this), &validatedOverride);
    if (FAILED(validationHr)) return validationHr;
    fvf_ = packetFvf;
    vdecl_ = overrideDecl;
    recorderState_.peBindingView.fvf = packetFvf;
    recorderState_.peBindingView.vdecl = validatedOverride.wire();
    recorderState_.peState.maintenance().pendingFvf() = true;
    recorderState_.peState.maintenance().pendingVdecl() = true;
  }
  if (overrideVertexShaderNull) {
    vs_ = nullptr;
    recorderState_.peBindingView.vs = {};
    recorderState_.peState.maintenance().pendingVs() = true;
  }
  dxmt9::d3d9::pe::PeDrawParams params{};
  params.recordType = D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE_UP;
  params.primitiveType = static_cast<std::uint32_t>(type);
  params.minVertex = minVertex;
  params.numVertices = numVertices;
  params.primitiveCount = count;
  params.stride = stride;
  params.indexFormat = static_cast<std::uint32_t>(indexFormat);
  const dxmt9::d3d9::pe::PeDrawPayloads payloads{
      .upIndex = std::span<const std::byte>(static_cast<const std::byte*>(indexData), indexBytes),
      .upVertex =
          std::span<const std::byte>(static_cast<const std::byte*>(vertexData), vertexBytes),
  };
  recorderState_.peSparsePayloads = payloads;
  const bool built = buildSparseStateForRecord(params);
  if (overrideFvf) {
    fvf_ = savedFvf;
    vdecl_ = savedVdecl;
    recorderState_.peBindingView.fvf = savedBindingFvf;
    recorderState_.peBindingView.vdecl = savedBindingVdecl;
    recorderState_.peState.maintenance().pendingFvf() = savedPendingFvf;
    recorderState_.peState.maintenance().pendingVdecl() = savedPendingVdecl;
  }
  if (overrideVertexShaderNull) {
    vs_ = savedVs;
    recorderState_.peBindingView.vs = savedBindingVs;
    recorderState_.peState.maintenance().pendingVs() = savedPendingVs;
  }
  if (!built) {
    recorderState_.peSparsePayloads = dxmt9::d3d9::pe::PeDrawPayloads{};
    return D3DERR_INVALIDCALL;
  }
  armSemanticRecord(dxmt9::d3d9::pe::PeSemanticProducerKind::DrawIndexedPrimitiveUp,
                    D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE_UP, recorderState_.peSparseHeader,
                    recorderState_.peSparseState);

  // No chunk-context step and, critically, no index-buffer section: an
  // indexed UP draw carries its indices inline and binds no index buffer.
  // dxmt9_pe_producer.cpp's indexedDraw predicate excludes _UP for exactly
  // this reason.
  const HRESULT hr =
      appendRecord(D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE_UP,
                   kStableDrawIndexedPrimitiveUPCadenceBytes + indexBytes + vertexBytes);
  recorderState_.peSparsePayloads = dxmt9::d3d9::pe::PeDrawPayloads{};
  return hr;
}

void D3D9DeviceImpl::LockRecorderForChild() noexcept {
  if (recorderState_.recorderLockRequired) recorderState_.recorderMutex.lock();
}

void D3D9DeviceImpl::UnlockRecorderForChild() noexcept {
  if (recorderState_.recorderLockRequired) recorderState_.recorderMutex.unlock();
}

bool D3D9DeviceImpl::IsStateBlockRecorderPoisonedForChild() const noexcept {
  return recorderState_.stateBlockTransaction.isPoisoned();
}

void D3D9DeviceImpl::DiscardPreparedStateBlockApplyForChild() noexcept {
  discardPreparedStateBlockApply();
}

void D3D9DeviceImpl::PoisonStateBlockRecorderForChild() noexcept {
  poisonStateBlockTransaction();
}

HRESULT D3D9DeviceImpl::FlushPeRecorderForBufferHazardForChild(
    const dxmt9::d3d9::pe::BufferRef& buffer) noexcept {
  if (!buffer.valid()) {
    return S_OK;
  }
  const auto* const owner = semanticBatchOwner();
  const bool referenced = owner && owner->referencesBuffer(buffer);
  if (!referenced) {
    return S_OK;
  }
  return flushPeRecorder(PeRecorderFlushReason::Child);
}

namespace {
template <typename Ref>
bool sameWireRef(const Ref& a, const Ref& b) noexcept {
  return a.valid() && b.valid() && a.object == b.object && a.identity.kind == b.identity.kind &&
         a.identity.generation == b.identity.generation &&
         a.identity.objectId == b.identity.objectId;
}
}  // namespace

HRESULT D3D9DeviceImpl::FlushPeRecorderForTextureHazardForChild(
    const dxmt9::d3d9::pe::TextureRef& texture) noexcept {
  if (!texture.valid()) {
    return S_OK;
  }
  const auto* const owner = semanticBatchOwner();
  if (!owner || owner->size() == 0u) {
    return S_OK;
  }
  bool hazard = owner->referencesTexture(texture) || owner->referencesSurfaceOwnerTexture(texture);
  if (!hazard) {
    for (const auto& bound : recorderState_.peBindingView.textures) {
      if (sameWireRef(bound, texture)) {
        hazard = true;
        break;
      }
    }
  }
  return hazard ? flushPeRecorder(PeRecorderFlushReason::Child) : S_OK;
}

HRESULT D3D9DeviceImpl::FlushPeRecorderForSurfaceHazardForChild(
    const dxmt9::d3d9::pe::SurfaceRef& surface,
    const dxmt9::d3d9::pe::TextureRef& ownerTexture) noexcept {
  if (!surface.valid() && !ownerTexture.valid()) {
    return S_OK;
  }
  const auto* const owner = semanticBatchOwner();
  if (!owner || owner->size() == 0u) {
    return S_OK;
  }
  bool hazard = (surface.valid() && owner->referencesSurface(surface)) ||
                (ownerTexture.valid() && owner->referencesTexture(ownerTexture));
  if (!hazard && surface.valid()) {
    if (sameWireRef(recorderState_.peBindingView.depthStencil, surface)) {
      hazard = true;
    }
    if (!hazard) {
      for (const auto& rt : recorderState_.peBindingView.renderTargets) {
        if (sameWireRef(rt, surface)) {
          hazard = true;
          break;
        }
      }
    }
  }
  if (!hazard && ownerTexture.valid()) {
    for (const auto& bound : recorderState_.peBindingView.textures) {
      if (sameWireRef(bound, ownerTexture)) {
        hazard = true;
        break;
      }
    }
  }
  return hazard ? flushPeRecorder(PeRecorderFlushReason::Child) : S_OK;
}

bool D3D9DeviceImpl::IsStateBlockRecordingForChild() const noexcept {
  return recorderState_.stateBlockTransaction.isRecording();
}

void D3D9DeviceImpl::InvalidateStateBlockShadowForChild() noexcept {
  recorderState_.peState.maintenance().clearServerShadowTables();
  clearPendingHotState();
}

void D3D9DeviceImpl::AddDefaultPoolResourceRefForChild() noexcept {
  defaultPoolResourceRefs_.fetch_add(1u, std::memory_order_acq_rel);
}

void D3D9DeviceImpl::ReleaseDefaultPoolResourceRefForChild() noexcept {
  uint32_t current = defaultPoolResourceRefs_.load(std::memory_order_acquire);
  while (current != 0u) {
    if (defaultPoolResourceRefs_.compare_exchange_weak(
            current, current - 1u, std::memory_order_acq_rel, std::memory_order_acquire)) {
      break;
    }
  }
}

void D3D9DeviceImpl::ReleaseVidmemBytesForChild(std::uint64_t bytes) noexcept {
  if (bytes == 0u) return;
  std::uint64_t current = vidmemBytesUsedShadow_.load(std::memory_order_relaxed);
  while (current != 0u) {
    const std::uint64_t next = current > bytes ? current - bytes : 0u;
    if (vidmemBytesUsedShadow_.compare_exchange_weak(current, next, std::memory_order_relaxed)) {
      break;
    }
  }
}

bool D3D9DeviceImpl::IsChunkRecorderEnabledForChild() const noexcept {
  return true;
}

bool D3D9DeviceImpl::PendingChunkReferencesQueryForChild(
    const dxmt9::d3d9::pe::QueryRef& query) noexcept {
  if (!query.valid()) {
    return false;
  }
  assertRecorderThreadConfined();
  // GetData holds the conditional child guard through its entire poll.
  const auto* const owner = semanticBatchOwner();
  if (__builtin_expect(!owner || !owner->hasQueryIssue(), 1)) {
    return false;
  }
  return owner->referencesQuery(query);
}

const D9CSharedQueueProgress* D3D9DeviceImpl::SharedQueueProgressForChild() const noexcept {
  return semanticRecorderState_ ? semanticRecorderState_->sharedQueueProgress : nullptr;
}

HRESULT D3D9DeviceImpl::AppendQueryIssueForChild(std::uint32_t flags,
                                                 const dxmt9::d3d9::pe::QueryRef& query,
                                                 bool occlusion) noexcept {
  assertRecorderThreadConfined();
  // Issue holds the conditional child guard through hint selection.
  armSemanticRecord(
      dxmt9::d3d9::pe::PeSemanticProducerKind::QueryIssue, D9C_COMMAND_RECORD_QUERY_ISSUE,
      dxmt9::d3d9::pe::PeSemanticRecordInput{
          .queryIssue =
              D9CCommandChunkWireQueryIssue{.queryHandleIndex = D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX,
                                            .flags = flags},
          .query = query});
  const HRESULT result =
      appendRecord(D9C_COMMAND_RECORD_QUERY_ISSUE, kStableQueryIssueCadenceBytes);
  if (SUCCEEDED(result) && occlusion && (flags & (D3DISSUE_BEGIN | D3DISSUE_END)) != 0u &&
      semanticRecorderState_) {
    semanticRecorderState_->occlusionHintBudget.onOcclusionBoundary((flags & D3DISSUE_BEGIN) != 0u);
  }
  return result;
}

bool D3D9DeviceImpl::commandChunkReady() const noexcept {
  return dev_ != nullptr && semanticRecorderState_ && semanticBatchOwner() &&
         semanticBatchOwner()->constructionSucceeded();
}

D3D9PeStateBlockContext* D3D9DeviceImpl::stateBlockContext() noexcept {
  return &stateBlockContext_;
}

D3D9PeBufferContext* D3D9DeviceImpl::bufferContext() noexcept {
  return &bufferContext_;
}

D3D9PeSurfaceTextureContext* D3D9DeviceImpl::surfaceTextureContext() noexcept {
  return &surfaceTextureContext_;
}

D3D9PeQueryContext* D3D9DeviceImpl::queryContext() noexcept {
  return &queryContext_;
}

D3D9PePresentationContext* D3D9DeviceImpl::presentationContext() noexcept {
  return &presentationContext_;
}

D3D9PeShaderDeclarationContext* D3D9DeviceImpl::shaderDeclarationContext() noexcept {
  return &shaderDeclarationContext_;
}

HRESULT D3D9DeviceImpl::setRenderTargetLocked(DWORD idx, IDirect3DSurface9* pSurf) noexcept {
  const bool isIdlePhase = recorderState_.stateBlockTransaction.isIdle();
  if (__builtin_expect(!isIdlePhase && !recorderState_.stateBlockTransaction.writeAllowed(), 0)) {
    return D3DERR_DEVICELOST;
  }
  dxmt9DeviceDebugLog("device_set_render_target device=%p idx=%u surf=%p", this, (unsigned)idx,
                      pSurf);
  if (!dxmt9::d3d9::generated::validateRenderTargetBind(idx, pSurf != nullptr, D3DPOOL_DEFAULT,
                                                        D3DUSAGE_RENDERTARGET)) {
    return D3DERR_INVALIDCALL;
  }
  if (__builtin_expect(isIdlePhase && idx > 0u && rtSlotExplicit_[idx] && rtSlots_[idx] == pSurf,
                       0)) {
    return S_OK;
  }
  D3D9PeValidatedSurface validatedSurface{};
  const HRESULT membershipHr =
      D3D9PeValidateSurface(pSurf, static_cast<IDirect3DDevice9*>(this), &validatedSurface);
  if (FAILED(membershipHr)) return membershipHr;
  D9CSurfaceDesc primaryDesc{};
  if (pSurf) {
    if (!D3D9PeGetCachedSurfaceDesc(pSurf, &primaryDesc)) {
      D3DSURFACE_DESC comDesc{};
      const HRESULT descHr = pSurf->GetDesc(&comDesc);
      if (FAILED(descHr)) return descHr;
      primaryDesc.pool = static_cast<std::uint32_t>(comDesc.Pool);
      primaryDesc.usage = static_cast<std::uint32_t>(comDesc.Usage);
      primaryDesc.width = comDesc.Width;
      primaryDesc.height = comDesc.Height;
    }
    // Backed by Lean 4 SSOT `validateRenderTargetBind` (F-CORE-1.5): intentionally
    // independent of the currently-bound DS MultiSampleType so MSAA <-> non-MSAA
    // RT+DS switching never deadlocks.
    if (!dxmt9::d3d9::generated::validateRenderTargetBind(idx, true, primaryDesc.pool,
                                                          primaryDesc.usage)) {
      return D3DERR_INVALIDCALL;
    }
  }
  if (recorderState_.stateBlockTransaction.isRecording()) {
    recorderState_.stateBlockTransaction.withRecordingWriter([&](auto& writer) noexcept {
      setRecordedRef(writer.renderTargets(),
                     stateBlockFixedSlotKey<StateBlockApplyPhysicalStore::renderTargets>(idx),
                     validatedSurface);
    });
    return S_OK;
  }
  if (idx == 0) {
    cachedBackBuffer0_ = nullptr;
  }
  const bool wasExplicit = rtSlotExplicit_[idx];
  const bool valueChanged = rtSlots_[idx] != pSurf;
  if (valueChanged || !wasExplicit) {
    recorderState_.peState.transition().bindRenderTarget(idx, [&]() noexcept {
      rtSlotExplicit_[idx] = true;
      if (valueChanged) {
        setRef(rtSlots_[idx], pSurf);
        updateBoundAutogenRtSlot(idx, pSurf);
      }
      recorderState_.peBindingView.renderTargets[idx] = validatedSurface.wire();
      recorderState_.peBindingView.rtExplicitMask = currentRtExplicitMask();
    });
    if (pSurf) {
      IDirect3DBaseTexture9* borrowedTex = nullptr;
      if (D3D9PeTryGetSurfaceTextureContainerBorrowed(pSurf, &borrowedTex)) {
        if (borrowedTex) {
          D3D9PeValidatedTexture validatedTex{};
          if (SUCCEEDED(D3D9PeValidateTexture(borrowedTex, static_cast<IDirect3DDevice9*>(this),
                                              &validatedTex))) {
            if (auto* owner = semanticBatchOwner()) {
              owner->noteSurfaceOwnerTexture(validatedTex.wire());
            }
          }
        }
      } else {
        IUnknown* container = nullptr;
        if (SUCCEEDED(pSurf->GetContainer(IID_IDirect3DBaseTexture9,
                                          reinterpret_cast<void**>(&container))) &&
            container) {
          D3D9PeValidatedTexture validatedTex{};
          if (SUCCEEDED(D3D9PeValidateTexture(static_cast<IDirect3DBaseTexture9*>(container),
                                              static_cast<IDirect3DDevice9*>(this),
                                              &validatedTex))) {
            if (auto* owner = semanticBatchOwner()) {
              owner->noteSurfaceOwnerTexture(validatedTex.wire());
            }
          }
          container->Release();
        }
      }
    }
  } else {
    rtSlotExplicit_[idx] = true;
  }
  if (idx == 0 && pSurf) {
    const uint32_t w = std::max<uint32_t>(1u, primaryDesc.width);
    const uint32_t h = std::max<uint32_t>(1u, primaryDesc.height);
    recorderState_.peState.transition().setViewport(D9CViewport{0, 0, w, h, 0.0f, 1.0f});
    recorderState_.peState.transition().setScissor(
        D9CRect{0, 0, static_cast<int32_t>(w), static_cast<int32_t>(h)});
  }
  return S_OK;
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::SetRenderTarget(DWORD idx,
                                                          IDirect3DSurface9* pSurf) noexcept {
  assertRecorderThreadConfined();
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  return setRenderTargetLocked(idx, pSurf);
}

HRESULT D3D9DeviceImpl::setDepthStencilSurfaceLocked(IDirect3DSurface9* pSurf) noexcept {
  if (!recorderState_.stateBlockTransaction.writeAllowed()) {
    return D3DERR_DEVICELOST;
  }
  dxmt9DeviceDebugLog("device_set_depth_stencil device=%p surf=%p", this, pSurf);
  if (!recorderState_.stateBlockTransaction.isRecording() && dsSurfaceExplicit_ &&
      dsSurface_ == pSurf) {
    return S_OK;
  }
  D3D9PeValidatedSurface validatedSurface{};
  const HRESULT membershipHr =
      D3D9PeValidateSurface(pSurf, static_cast<IDirect3DDevice9*>(this), &validatedSurface);
  if (FAILED(membershipHr)) return membershipHr;
  if (pSurf) {
    D9CSurface* dsRaw = validatedSurface.raw();
    D9CSurfaceDesc dsDesc{};
    const bool haveDsDesc = D3D9PeGetCachedSurfaceDesc(pSurf, &dsDesc) ||
                            (dsRaw && SUCCEEDED(hr32(dxmt9c_surface_get_desc(dsRaw, &dsDesc))));
    if (haveDsDesc) {
      // Backed by Lean 4 SSOT `validateDepthStencilBind` (F-CORE-1.5):
      // intentionally independent of the currently-bound RT0 MultiSampleType.
      if (!dxmt9::d3d9::generated::validateDepthStencilBind(true, dsDesc.pool, dsDesc.usage)) {
        return D3DERR_INVALIDCALL;
      }
    }
  }
  if (recorderState_.stateBlockTransaction.isRecording()) {
    recorderState_.stateBlockTransaction.withRecordingWriter([&](auto& writer) noexcept {
      setRecordedRef(writer.depthStencil(),
                     stateBlockFixedSlotKey<StateBlockApplyPhysicalStore::depthStencil>(0u),
                     validatedSurface);
    });
    return S_OK;
  }
  const bool wasExplicit = dsSurfaceExplicit_;
  const bool valueChanged = dsSurface_ != pSurf;
  if (valueChanged || !wasExplicit) {
    recorderState_.peState.transition().bindDepthStencil([&]() noexcept {
      dsSurfaceExplicit_ = true;
      if (valueChanged) setRef(dsSurface_, pSurf);
      recorderState_.peBindingView.depthStencil = validatedSurface.wire();
    });
    if (pSurf) {
      IDirect3DBaseTexture9* borrowedTex = nullptr;
      if (D3D9PeTryGetSurfaceTextureContainerBorrowed(pSurf, &borrowedTex)) {
        if (borrowedTex) {
          D3D9PeValidatedTexture validatedTex{};
          if (SUCCEEDED(D3D9PeValidateTexture(borrowedTex, static_cast<IDirect3DDevice9*>(this),
                                              &validatedTex))) {
            if (auto* owner = semanticBatchOwner()) {
              owner->noteSurfaceOwnerTexture(validatedTex.wire());
            }
          }
        }
      } else {
        IUnknown* container = nullptr;
        if (SUCCEEDED(pSurf->GetContainer(IID_IDirect3DBaseTexture9,
                                          reinterpret_cast<void**>(&container))) &&
            container) {
          D3D9PeValidatedTexture validatedTex{};
          if (SUCCEEDED(D3D9PeValidateTexture(static_cast<IDirect3DBaseTexture9*>(container),
                                              static_cast<IDirect3DDevice9*>(this),
                                              &validatedTex))) {
            if (auto* owner = semanticBatchOwner()) {
              owner->noteSurfaceOwnerTexture(validatedTex.wire());
            }
          }
          container->Release();
        }
      }
    }
  } else {
    dsSurfaceExplicit_ = true;
  }
  return S_OK;
}

HRESULT STDMETHODCALLTYPE
D3D9DeviceImpl::SetDepthStencilSurface(IDirect3DSurface9* pSurf) noexcept {
  assertRecorderThreadConfined();
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  return setDepthStencilSurfaceLocked(pSurf);
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::SetTransform(D3DTRANSFORMSTATETYPE state,
                                                       const D3DMATRIX* pM) noexcept {
  assertRecorderThreadConfined();
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  if (!recorderState_.stateBlockTransaction.writeAllowed()) {
    return D3DERR_DEVICELOST;
  }
  if (!pM) return D3DERR_INVALIDCALL;
  dxmt9DeviceDebugLog(
      "device_set_transform device=%p state=%u "
      "m=[[%g,%g,%g,%g],[%g,%g,%g,%g],[%g,%g,%g,%g],[%g,%g,%g,%g]]",
      this, (unsigned)state, pM->m[0][0], pM->m[0][1], pM->m[0][2], pM->m[0][3], pM->m[1][0],
      pM->m[1][1], pM->m[1][2], pM->m[1][3], pM->m[2][0], pM->m[2][1], pM->m[2][2], pM->m[2][3],
      pM->m[3][0], pM->m[3][1], pM->m[3][2], pM->m[3][3]);
  const D9CMatrix& wireM = *reinterpret_cast<const D9CMatrix*>(pM);
  return setTransformNormalized(state, wireM, dxmt9::d3d9::pe::WriteOrigin::ExplicitSet);
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::MultiplyTransform(D3DTRANSFORMSTATETYPE state,
                                                            const D3DMATRIX* pM) noexcept {
  assertRecorderThreadConfined();
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  if (recorderState_.stateBlockTransaction.isPoisoned()) return D3DERR_DEVICELOST;
  if (!pM) return D3DERR_INVALIDCALL;
  dxmt9DeviceDebugLog("device_multiply_transform device=%p state=%u", this, (unsigned)state);
  D3DMATRIX cur{};
  GetTransform(state, &cur);
  D3DMATRIX result{};
  // R-VERIF-40.2: D3D9 MultiplyTransform left-multiplies M_new = pM * cur
  // so row-vector transform v * M_new = (v * pM) * cur.
  dxmt9::d3d9::generated::multiplyTransformRowMajor(&cur.m[0][0], &pM->m[0][0], &result.m[0][0]);
  const D9CMatrix& wireResult = *reinterpret_cast<const D9CMatrix*>(&result);
  return setTransformNormalized(state, wireResult,
                                dxmt9::d3d9::pe::WriteOrigin::PriorValueOperation);
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::SetViewport(const D3DVIEWPORT9* pVP) noexcept {
  assertRecorderThreadConfined();
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  if (!recorderState_.stateBlockTransaction.writeAllowed()) {
    return D3DERR_DEVICELOST;
  }
  if (!pVP) return D3DERR_INVALIDCALL;
  dxmt9DeviceDebugLog("device_set_viewport device=%p x=%u y=%u w=%u h=%u minZ=%f maxZ=%f", this,
                      pVP->X, pVP->Y, pVP->Width, pVP->Height, pVP->MinZ, pVP->MaxZ);
  D9CViewport vp{pVP->X, pVP->Y, pVP->Width, pVP->Height, pVP->MinZ, pVP->MaxZ};
  if (recorderState_.stateBlockTransaction.isRecording()) {
    recorderState_.stateBlockTransaction.withRecordingWriter([&](auto& writer) noexcept {
      writer.viewport().set(stateBlockFixedSlotKey<StateBlockApplyPhysicalStore::viewport>(0u), vp);
    });
    return S_OK;
  }
  const auto viewportPlan = dxmt9::d3d9::pe::planRecorderStateWrite({
      .phase = dxmt9::d3d9::pe::RecorderPhase::Live,
      .origin = dxmt9::d3d9::pe::WriteOrigin::ExplicitSet,
      .liveContains = true,
      .liveEquals = std::memcmp(&recorderState_.peState.viewportShadow(), &vp, sizeof(vp)) == 0,
      .pendingContains = recorderState_.peState.pendingViewport(),
  });
  if (!viewportPlan.valid()) return D3DERR_INVALIDCALL;
  if (!viewportPlan.writeLive()) {
    return S_OK;
  }
  recorderState_.peState.transition().setViewport(vp);
  return S_OK;
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::SetScissorRect(const RECT* pR) noexcept {
  assertRecorderThreadConfined();
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  if (!recorderState_.stateBlockTransaction.writeAllowed()) {
    return D3DERR_DEVICELOST;
  }
  if (!pR) return D3DERR_INVALIDCALL;
  dxmt9DeviceDebugLog("device_set_scissor_rect device=%p rect=%ld,%ld-%ld,%ld", this,
                      (long)pR->left, (long)pR->top, (long)pR->right, (long)pR->bottom);
  D9CRect cr = toR(*pR);
  if (recorderState_.stateBlockTransaction.isRecording()) {
    recorderState_.stateBlockTransaction.withRecordingWriter([&](auto& writer) noexcept {
      writer.scissor().set(stateBlockFixedSlotKey<StateBlockApplyPhysicalStore::scissor>(0u), cr);
    });
    return S_OK;
  }
  const auto scissorPlan = dxmt9::d3d9::pe::planRecorderStateWrite({
      .phase = dxmt9::d3d9::pe::RecorderPhase::Live,
      .origin = dxmt9::d3d9::pe::WriteOrigin::ExplicitSet,
      .liveContains = true,
      .liveEquals = std::memcmp(&recorderState_.peState.scissorShadow(), &cr, sizeof(cr)) == 0,
      .pendingContains = recorderState_.peState.pendingScissor(),
  });
  if (!scissorPlan.valid()) return D3DERR_INVALIDCALL;
  if (!scissorPlan.writeLive()) {
    return S_OK;
  }
  recorderState_.peState.transition().setScissor(cr);
  return S_OK;
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::SetMaterial(const D3DMATERIAL9* pM) noexcept {
  assertRecorderThreadConfined();
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  if (!recorderState_.stateBlockTransaction.writeAllowed()) {
    return D3DERR_DEVICELOST;
  }
  if (!pM) return D3DERR_INVALIDCALL;
  dxmt9DeviceDebugLog("device_set_material device=%p", this);
  if (recorderState_.stateBlockTransaction.isRecording()) {
    recorderState_.stateBlockTransaction.withRecordingWriter([&](auto& writer) noexcept {
      writer.material().set(stateBlockFixedSlotKey<StateBlockApplyPhysicalStore::material>(0u),
                            *reinterpret_cast<const D9CMaterial*>(pM));
    });
    return S_OK;
  }
  const auto materialPlan = dxmt9::d3d9::pe::planRecorderStateWrite({
      .phase = dxmt9::d3d9::pe::RecorderPhase::Live,
      .origin = dxmt9::d3d9::pe::WriteOrigin::ExplicitSet,
      .liveContains = true,
      .liveEquals =
          std::memcmp(&recorderState_.peState.materialShadow(), pM, sizeof(D9CMaterial)) == 0,
      .pendingContains = recorderState_.peState.pendingMaterial(),
  });
  if (!materialPlan.valid()) return D3DERR_INVALIDCALL;
  if (!materialPlan.writeLive()) {
    return S_OK;
  }
  recorderState_.peState.transition().setMaterial(*reinterpret_cast<const D9CMaterial*>(pM));
  return S_OK;
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::SetLight(DWORD idx, const D3DLIGHT9* pL) noexcept {
  assertRecorderThreadConfined();
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  if (!recorderState_.stateBlockTransaction.writeAllowed()) {
    return D3DERR_DEVICELOST;
  }
  if (!pL) return D3DERR_INVALIDCALL;
  if (pL->Type < D3DLIGHT_POINT || pL->Type > D3DLIGHT_DIRECTIONAL) {
    return D3DERR_INVALIDCALL;
  }
  dxmt9DeviceDebugLog("device_set_light device=%p idx=%u type=%u", this, (unsigned)idx,
                      (unsigned)pL->Type);
  D9CLight cl{};
  cl.type = (uint32_t)pL->Type;
  memcpy(&cl.diffuse, &pL->Diffuse, sizeof(D9CColorRGBA));
  memcpy(&cl.specular, &pL->Specular, sizeof(D9CColorRGBA));
  memcpy(&cl.ambient, &pL->Ambient, sizeof(D9CColorRGBA));
  cl.position[0] = pL->Position.x;
  cl.position[1] = pL->Position.y;
  cl.position[2] = pL->Position.z;
  cl.direction[0] = pL->Direction.x;
  cl.direction[1] = pL->Direction.y;
  cl.direction[2] = pL->Direction.z;
  cl.range = pL->Range;
  cl.falloff = pL->Falloff;
  cl.attenuation0 = pL->Attenuation0;
  cl.attenuation1 = pL->Attenuation1;
  cl.attenuation2 = pL->Attenuation2;
  cl.theta = pL->Theta;
  cl.phi = pL->Phi;
  if (recorderState_.stateBlockTransaction.isRecording()) {
    if (idx < D9C_DRAW_PACKET_MAX_LIGHTS) {
      recorderState_.stateBlockTransaction.withRecordingWriter([&](auto& writer) noexcept {
        writer.lights().set(stateBlockFixedSlotKey<StateBlockApplyPhysicalStore::lights>(idx), cl);
      });
    } else if (semanticRecorderState_) {
      semanticRecorderState_->recordedExtendedLights[static_cast<std::uint32_t>(idx)] = cl;
    }
    return S_OK;
  }
  const auto res = semanticRecorderState_->lightBank_.setLight(static_cast<std::uint32_t>(idx), cl);
  if (res.hwDirty) {
    recorderState_.peState.transition().setLight(res.hwSlot, cl);
  }
  return S_OK;
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::LightEnable(DWORD idx, BOOL en) noexcept {
  assertRecorderThreadConfined();
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  if (!recorderState_.stateBlockTransaction.writeAllowed()) {
    return D3DERR_DEVICELOST;
  }
  dxmt9DeviceDebugLog("device_light_enable device=%p idx=%u enable=%u", this, (unsigned)idx,
                      (unsigned)en);
  if (recorderState_.stateBlockTransaction.isRecording()) {
    if (idx < D9C_DRAW_PACKET_MAX_LIGHTS) {
      recorderState_.stateBlockTransaction.withRecordingWriter([&](auto& writer) noexcept {
        writer.lightEnables().set(
            stateBlockFixedSlotKey<StateBlockApplyPhysicalStore::lightEnables>(idx), en ? 1u : 0u);
      });
    } else if (semanticRecorderState_) {
      semanticRecorderState_->recordedExtendedLightEnables[static_cast<std::uint32_t>(idx)] =
          en ? 1u : 0u;
    }
    return S_OK;
  }
  const auto res =
      semanticRecorderState_->lightBank_.setLightEnable(static_cast<std::uint32_t>(idx), en != 0);
  switch (res.op) {
    case dxmt9::d3d9::pe::PeLightBank::LightEnableOp::BindSlot:
      recorderState_.peState.transition().setLight(res.hwSlot, res.light);
      recorderState_.peState.transition().setLightEnable(res.hwSlot, true);
      break;
    case dxmt9::d3d9::pe::PeLightBank::LightEnableOp::UnbindSlot:
      recorderState_.peState.transition().setLightEnable(res.hwSlot, false);
      break;
    case dxmt9::d3d9::pe::PeLightBank::LightEnableOp::Noop:
      break;
  }
  return S_OK;
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::SetClipPlane(DWORD idx, const float* pPlane) noexcept {
  assertRecorderThreadConfined();
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  if (!recorderState_.stateBlockTransaction.writeAllowed()) {
    return D3DERR_DEVICELOST;
  }
  dxmt9DeviceDebugLog("device_set_clip_plane device=%p idx=%u plane=%p", this, (unsigned)idx,
                      pPlane);
  if (!pPlane) return D3DERR_INVALIDCALL;
  if (idx >= 6) return D3DERR_INVALIDCALL;
  if (recorderState_.stateBlockTransaction.isRecording()) {
    std::array<float, 4> plane{};
    std::memcpy(plane.data(), pPlane, sizeof(plane));
    recorderState_.stateBlockTransaction.withRecordingWriter([&](auto& writer) noexcept {
      writer.clipPlanes().set(stateBlockFixedSlotKey<StateBlockApplyPhysicalStore::clipPlanes>(idx),
                              plane);
    });
    return S_OK;
  }
  const std::size_t off = static_cast<std::size_t>(idx) * 4u;
  if ((recorderState_.peState.pendingClipPlaneMask() & (1u << idx)) == 0 &&
      std::memcmp(&recorderState_.peState.clipPlaneShadow()[off], pPlane, sizeof(float) * 4) == 0) {
    return S_OK;
  }
  recorderState_.peState.transition().setClipPlane(idx, pPlane);
  return S_OK;
}

HRESULT D3D9DeviceImpl::requestReszDepthResolve() noexcept {
  assertRecorderThreadConfined();
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  D9CSurface* const depthSrcRaw = validatedRawSurface(dsSurface_);
  D9CTexture* const intzDstRaw = validatedRawTexture(textures_[0]);
  dxmt9DeviceDebugLog("device_resz_depth_resolve device=%p depth_src=%p intz_dst=%p", this,
                      static_cast<void*>(depthSrcRaw), static_cast<void*>(intzDstRaw));
  if (!depthSrcRaw || !intzDstRaw) {
    return S_OK;
  }
  const HRESULT barrierHr = chunkBarrierFlush();
  if (FAILED(barrierHr)) return barrierHr;
  armSemanticRecord(
      dxmt9::d3d9::pe::PeSemanticProducerKind::ReszDepthResolve,
      D9C_COMMAND_RECORD_RESZ_DEPTH_RESOLVE,
      dxmt9::d3d9::pe::PeSemanticRecordInput{.surface0 = recorderState_.peBindingView.depthStencil,
                                             .texture0 = recorderState_.peBindingView.textures[0]});
  const HRESULT appendHr =
      appendRecord(D9C_COMMAND_RECORD_RESZ_DEPTH_RESOLVE, kStableReszDepthResolveCadenceBytes);
  if (FAILED(appendHr)) return appendHr;
  return S_OK;
}

HRESULT D3D9DeviceImpl::setTransformNormalized(D3DTRANSFORMSTATETYPE state, const D9CMatrix& wireM,
                                               dxmt9::d3d9::pe::WriteOrigin origin) noexcept {
  using namespace dxmt9::d3d9::pe;
  const std::uint32_t stateKey = static_cast<std::uint32_t>(state);
  std::uint32_t transformSlotIndex = 0u;
  if (!FixedTransformTable::slotForState(stateKey, transformSlotIndex)) {
    if (semanticRecorderState_) {
      if (recorderState_.stateBlockTransaction.isRecording() &&
          origin != WriteOrigin::PriorValueOperation) {
        semanticRecorderState_->recordedColdTransforms[stateKey] = wireM;
      } else {
        semanticRecorderState_->coldTransforms[stateKey] = wireM;
      }
    }
    return S_OK;
  }

  const TransformState key = transformStateKey(stateKey);
  if (__builtin_expect(recorderState_.stateBlockTransaction.isIdle(), 1)) {
    const auto status = setTransformFastNv(recorderState_.peState, key, wireM);
    if (__builtin_expect(status != SplitStateFastSetStatus::NeedBarrier, 1)) {
      return S_OK;
    }
    const HRESULT barrierHr = chunkBarrierFlush();
    if (FAILED(barrierHr)) return barrierHr;
    recorderState_.peState.transition().setTransform(key, wireM);
    return S_OK;
  }
  D9CMatrix liveValue{};
  const bool liveContains = recorderState_.peState.transformShadowTyped().get(key, liveValue);
  const bool liveEquals = liveContains && matrixEquals(liveValue, wireM);
  const StateWritePlan plan = planRecorderStateWrite(StateWriteFacts{
      .phase = recorderState_.stateBlockTransaction.isRecording() ? RecorderPhase::Recording
                                                                  : RecorderPhase::Live,
      .origin = origin,
      .liveContains = liveContains,
      .liveEquals = liveEquals,
      .pendingContains = recorderState_.peState.pendingTransformsTyped().contains(key),
  });

  if (plan.kind() == StateWriteKind::NoOp || plan.kind() == StateWriteKind::RetainPending) {
    return S_OK;
  }
  if (plan.writePending() && !recorderState_.peState.pendingTransformsTyped().contains(key) &&
      recorderState_.peState.pendingTransformsTyped().size() >= D9C_DRAW_PACKET_MAX_TRANSFORMS) {
    const HRESULT barrierHr = chunkBarrierFlush();
    if (FAILED(barrierHr)) return barrierHr;
  }

  if (plan.directOrderedCall()) {
    // A47: MultiplyTransform during StateBlock recording updates live + pending
    // state directly (matching Wine) without touching the recorded snapshot.
    if (!recorderState_.peState.pendingTransformsTyped().contains(key) &&
        recorderState_.peState.pendingTransformsTyped().size() >= D9C_DRAW_PACKET_MAX_TRANSFORMS) {
      const HRESULT barrierHr = chunkBarrierFlush();
      if (FAILED(barrierHr)) return barrierHr;
    }
    recorderState_.peState.transition().setTransform(key, wireM);
    return S_OK;
  }
  if (plan.writeRecorded()) {
    recorderState_.stateBlockTransaction.withRecordingWriter(
        [&](auto& writer) noexcept { writer.transforms().set(key, wireM); });
  }
  if (plan.writeLive() && plan.writePending()) {
    recorderState_.peState.transition().setTransform(key, wireM);
  } else if (plan.writeLive()) {
    recorderState_.peState.maintenance().transformShadowTyped().set(key, wireM);
  } else if (plan.writePending()) {
    recorderState_.peState.maintenance().pendingTransformsTyped().set(key, wireM);
  }
  return S_OK;
}

DXMT9_PE_SYNC_COLD_ATTR HRESULT
D3D9DeviceImpl::bindHotTexturePinMissSync(std::uint32_t textureSlot, IDirect3DBaseTexture9* pTex,
                                          dxmt9::d3d9::pe::PeHotChildHeader* hdr) noexcept {
  auto* const sr = semanticRecorderState_.get();
  if (!sr || !hdr ||
      !sr->stBindingPins.pinIfNeeded(
          dxmt9::d3d9::pe::PeStBindingPinKind::Texture, pTex, hdr,
          [&](auto&& touch) noexcept { forEachLiveBorrowedHeader(touch); },
          releaseStBindingPinEntry)) {
    return setTextureSlowLocked(textureSlot, pTex);
  }
  recorderState_.peState.transition().bindTexture(textureSlot, [&]() noexcept {
    const std::uint32_t bit = std::uint32_t{1u} << textureSlot;
    const bool wasBorrowed = (sr->stBindingPins.borrowedTextureMask & bit) != 0u;
    sr->stBindingPins.borrowedTextureMask |= bit;
    sr->fastTextureSlotMask |= bit;
    IDirect3DBaseTexture9* const prev = textures_[textureSlot];
    textures_[textureSlot] = pTex;
    if (!wasBorrowed && prev) D3D9PeReleasePrivateTexture(prev);
    recorderState_.peBindingView.textures[textureSlot] =
        hdr->wireAs<D9C_CHUNK_HANDLE_KIND_TEXTURE>();
    boundAutogenTextureSlots_.publish(textureSlot, hdr->autogenMip());
    if (__builtin_expect(currentPaletteSet_, 0)) {
      applyCurrentPaletteToTexture(pTex);
    }
  });
  return S_OK;
}

DXMT9_PE_SYNC_COLD_ATTR HRESULT D3D9DeviceImpl::bindHotStreamPinMissSync(
    UINT stream, IDirect3DVertexBuffer9* pBuf, UINT offset, UINT stride,
    dxmt9::d3d9::pe::PeHotChildHeader* hdr) noexcept {
  auto* const sr = semanticRecorderState_.get();
  if (!sr || !hdr ||
      !sr->stBindingPins.pinIfNeeded(
          dxmt9::d3d9::pe::PeStBindingPinKind::VertexBuffer, pBuf, hdr,
          [&](auto&& touch) noexcept { forEachLiveBorrowedHeader(touch); },
          releaseStBindingPinEntry)) {
    return setStreamSourceSlowLocked(stream, pBuf, offset, stride);
  }
  recorderState_.peState.transition().bindStream(stream, [&]() noexcept {
    const auto bit = static_cast<std::uint16_t>(1u << stream);
    const bool wasBorrowed = (sr->stBindingPins.borrowedStreamMask & bit) != 0u;
    sr->stBindingPins.borrowedStreamMask |= bit;
    sr->fastStreamSlotMask |= bit;
    sr->nonNullStreamMask |= bit;
    sr->chunkRetainedStreamMask &= static_cast<std::uint16_t>(~bit);
    IDirect3DVertexBuffer9* const prev = streamSrc_[stream];
    streamSrc_[stream] = pBuf;
    if (!wasBorrowed && prev) D3D9PeReleasePrivateVertexBuffer(prev);
    auto& binding = recorderState_.peBindingView.streams[stream];
    binding.buffer = hdr->wireAs<D9C_CHUNK_HANDLE_KIND_BUFFER>();
    binding.offset = offset;
    binding.stride = stride;
  });
  return S_OK;
}

DXMT9_PE_SYNC_COLD_ATTR HRESULT D3D9DeviceImpl::bindHotIndicesPinMissSync(
    IDirect3DIndexBuffer9* pIBuf, dxmt9::d3d9::pe::PeHotChildHeader* hdr) noexcept {
  auto* const sr = semanticRecorderState_.get();
  if (!sr || !hdr ||
      !sr->stBindingPins.pinIfNeeded(
          dxmt9::d3d9::pe::PeStBindingPinKind::IndexBuffer, pIBuf, hdr,
          [&](auto&& touch) noexcept { forEachLiveBorrowedHeader(touch); },
          releaseStBindingPinEntry)) {
    return setIndicesSlowLocked(pIBuf);
  }
  constexpr std::uint8_t kBit = dxmt9::d3d9::pe::PeStBindingPinCache::kSingleIb;
  recorderState_.peState.transition().bindIndexBuffer([&]() noexcept {
    const bool wasBorrowed = (sr->stBindingPins.borrowedSingleMask & kBit) != 0u;
    sr->stBindingPins.borrowedSingleMask |= kBit;
    sr->fastSingleSlotMask |= PeProductionSemanticRecorderState::kFastSingleSlotIb;
    sr->chunkRetainedIndexBuffer = false;
    IDirect3DIndexBuffer9* const prev = indexBuf_;
    indexBuf_ = pIBuf;
    if (!wasBorrowed && prev) D3D9PeReleasePrivateIndexBuffer(prev);
    recorderState_.peBindingView.indexBuffer = hdr->wireAs<D9C_CHUNK_HANDLE_KIND_BUFFER>();
  });
  return S_OK;
}

DXMT9_PE_SYNC_COLD_ATTR HRESULT D3D9DeviceImpl::bindHotVertexShaderPinMissSync(
    IDirect3DVertexShader9* pVS, dxmt9::d3d9::pe::PeHotChildHeader* hdr) noexcept {
  auto* const sr = semanticRecorderState_.get();
  if (!sr || !hdr ||
      !sr->stBindingPins.pinIfNeeded(
          dxmt9::d3d9::pe::PeStBindingPinKind::VertexShader, pVS, hdr,
          [&](auto&& touch) noexcept { forEachLiveBorrowedHeader(touch); },
          releaseStBindingPinEntry)) {
    return setVertexShaderSlowLocked(pVS);
  }
  constexpr std::uint8_t kBit = dxmt9::d3d9::pe::PeStBindingPinCache::kSingleVs;
  recorderState_.peState.transition().bindVertexShader([&]() noexcept {
    const bool wasBorrowed = (sr->stBindingPins.borrowedSingleMask & kBit) != 0u;
    sr->stBindingPins.borrowedSingleMask |= kBit;
    sr->fastSingleSlotMask |= PeProductionSemanticRecorderState::kFastSingleSlotVs;
    sr->boundVs = static_cast<const dxmt9::d3d9::pe::PeHotShaderHeader*>(hdr)->constMeta;
    IDirect3DVertexShader9* const prev = vs_;
    vs_ = pVS;
    if (!wasBorrowed && prev) D3D9PeReleasePrivateVertexShader(prev);
    recorderState_.peBindingView.vs = hdr->wireAs<D9C_CHUNK_HANDLE_KIND_SHADER>();
  });
  return S_OK;
}

DXMT9_PE_SYNC_COLD_ATTR HRESULT D3D9DeviceImpl::bindHotPixelShaderPinMissSync(
    IDirect3DPixelShader9* pPS, dxmt9::d3d9::pe::PeHotChildHeader* hdr) noexcept {
  auto* const sr = semanticRecorderState_.get();
  if (!sr || !hdr ||
      !sr->stBindingPins.pinIfNeeded(
          dxmt9::d3d9::pe::PeStBindingPinKind::PixelShader, pPS, hdr,
          [&](auto&& touch) noexcept { forEachLiveBorrowedHeader(touch); },
          releaseStBindingPinEntry)) {
    return setPixelShaderSlowLocked(pPS);
  }
  constexpr std::uint8_t kBit = dxmt9::d3d9::pe::PeStBindingPinCache::kSinglePs;
  recorderState_.peState.transition().bindPixelShader([&]() noexcept {
    const bool wasBorrowed = (sr->stBindingPins.borrowedSingleMask & kBit) != 0u;
    sr->stBindingPins.borrowedSingleMask |= kBit;
    sr->fastSingleSlotMask |= PeProductionSemanticRecorderState::kFastSingleSlotPs;
    sr->boundPs = static_cast<const dxmt9::d3d9::pe::PeHotShaderHeader*>(hdr)->constMeta;
    IDirect3DPixelShader9* const prev = ps_;
    ps_ = pPS;
    if (!wasBorrowed && prev) D3D9PeReleasePrivatePixelShader(prev);
    recorderState_.peBindingView.ps = hdr->wireAs<D9C_CHUNK_HANDLE_KIND_SHADER>();
  });
  return S_OK;
}

DXMT9_PE_SYNC_COLD_ATTR HRESULT D3D9DeviceImpl::bindHotVertexDeclPinMissSync(
    IDirect3DVertexDeclaration9* pVD, dxmt9::d3d9::pe::PeHotChildHeader* hdr) noexcept {
  auto* const sr = semanticRecorderState_.get();
  if (!sr || !hdr ||
      !sr->stBindingPins.pinIfNeeded(
          dxmt9::d3d9::pe::PeStBindingPinKind::VertexDecl, pVD, hdr,
          [&](auto&& touch) noexcept { forEachLiveBorrowedHeader(touch); },
          releaseStBindingPinEntry)) {
    return setVertexDeclarationSlowLocked(pVD);
  }
  constexpr std::uint8_t kBit = dxmt9::d3d9::pe::PeStBindingPinCache::kSingleVdecl;
  recorderState_.peState.transition().bindVertexInput([&]() noexcept {
    const bool wasBorrowed = (sr->stBindingPins.borrowedSingleMask & kBit) != 0u;
    sr->stBindingPins.borrowedSingleMask |= kBit;
    sr->fastSingleSlotMask |= PeProductionSemanticRecorderState::kFastSingleSlotVdecl;
    IDirect3DVertexDeclaration9* const prev = vdecl_;
    vdecl_ = pVD;
    fvf_ = 0u;
    if (!wasBorrowed && prev) D3D9PeReleasePrivateVertexDecl(prev);
    recorderState_.peBindingView.vdecl = hdr->wireAs<D9C_CHUNK_HANDLE_KIND_VERTEX_DECL>();
    recorderState_.peBindingView.fvf = 0u;
  });
  return S_OK;
}

DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR HRESULT
D3D9DeviceImpl::setVertexShaderStNv(IDirect3DVertexShader9* pVS) noexcept {
  const bool isIdlePhase = recorderState_.stateBlockTransaction.isIdle();
  if (__builtin_expect(!isIdlePhase && !recorderState_.stateBlockTransaction.writeAllowed(), 0)) {
    return D3DERR_DEVICELOST;
  }
  if (__builtin_expect(isIdlePhase, 1)) {
    if (vs_ == pVS) {
      return S_OK;
    }
    auto* const sr = semanticRecorderState_.get();
    constexpr std::uint8_t kBit = dxmt9::d3d9::pe::PeStBindingPinCache::kSingleVs;
    if (pVS == nullptr) {
      if (__builtin_expect(sr != nullptr && sr->stBindingPins.isSingleBorrowed(kBit), 1)) {
        recorderState_.peState.transition().bindVertexShader([&]() noexcept {
          sr->stBindingPins.borrowedSingleMask &= static_cast<std::uint8_t>(~kBit);
          sr->fastSingleSlotMask &=
              static_cast<std::uint8_t>(~PeProductionSemanticRecorderState::kFastSingleSlotVs);
          sr->boundVs = dxmt9::d3d9::pe::PeShaderConstMeta::unused();
          vs_ = nullptr;
          recorderState_.peBindingView.vs = {};
        });
        return S_OK;
      }
    } else if (auto* const hdr = dxmt9::d3d9::pe::tryFastValidateHotChild(
                   pVS, dxmt9::d3d9::pe::peVertexShaderVtable, static_cast<IDirect3DDevice9*>(this),
                   D9C_CHUNK_HANDLE_KIND_SHADER)) {
      if (__builtin_expect(sr != nullptr && hdr->stPinEpoch != 0u &&
                               (vs_ == nullptr || sr->stBindingPins.isSingleBorrowed(kBit)),
                           1)) {
        recorderState_.peState.transition().bindVertexShader([&]() noexcept {
          hdr->stPinEpoch = sr->stBindingPins.currentEpoch();
          sr->stBindingPins.borrowedSingleMask |= kBit;
          sr->fastSingleSlotMask |= PeProductionSemanticRecorderState::kFastSingleSlotVs;
          sr->boundVs = static_cast<const dxmt9::d3d9::pe::PeHotShaderHeader*>(hdr)->constMeta;
          vs_ = pVS;
          recorderState_.peBindingView.vs = hdr->wireAs<D9C_CHUNK_HANDLE_KIND_SHADER>();
        });
        return S_OK;
      }
      return bindHotVertexShaderPinMissSync(pVS, hdr);
    }
  }
  return setVertexShaderSlowLocked(pVS);
}

DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR HRESULT
D3D9DeviceImpl::setVertexDeclarationStNv(IDirect3DVertexDeclaration9* pVD) noexcept {
  const bool isIdlePhase = recorderState_.stateBlockTransaction.isIdle();
  if (__builtin_expect(!isIdlePhase && !recorderState_.stateBlockTransaction.writeAllowed(), 0)) {
    return D3DERR_DEVICELOST;
  }
  if (__builtin_expect(isIdlePhase, 1)) {
    if (vdecl_ == pVD && fvf_ == 0u) {
      return S_OK;
    }
    auto* const sr = semanticRecorderState_.get();
    constexpr std::uint8_t kBit = dxmt9::d3d9::pe::PeStBindingPinCache::kSingleVdecl;
    if (pVD == nullptr) {
      if (__builtin_expect(sr != nullptr && sr->stBindingPins.isSingleBorrowed(kBit), 1)) {
        recorderState_.peState.transition().bindVertexInput([&]() noexcept {
          sr->stBindingPins.borrowedSingleMask &= static_cast<std::uint8_t>(~kBit);
          sr->fastSingleSlotMask &=
              static_cast<std::uint8_t>(~PeProductionSemanticRecorderState::kFastSingleSlotVdecl);
          vdecl_ = nullptr;
          fvf_ = 0u;
          recorderState_.peBindingView.vdecl = {};
          recorderState_.peBindingView.fvf = 0u;
        });
        return S_OK;
      }
    } else if (auto* const hdr = dxmt9::d3d9::pe::tryFastValidateHotChild(
                   pVD, dxmt9::d3d9::pe::peVertexDeclVtable, static_cast<IDirect3DDevice9*>(this),
                   D9C_CHUNK_HANDLE_KIND_VERTEX_DECL)) {
      if (vdecl_ == pVD) return S_OK;
      if (__builtin_expect(sr != nullptr && hdr->stPinEpoch != 0u &&
                               (vdecl_ == nullptr || sr->stBindingPins.isSingleBorrowed(kBit)),
                           1)) {
        recorderState_.peState.transition().bindVertexInput([&]() noexcept {
          hdr->stPinEpoch = sr->stBindingPins.currentEpoch();
          sr->stBindingPins.borrowedSingleMask |= kBit;
          sr->fastSingleSlotMask |= PeProductionSemanticRecorderState::kFastSingleSlotVdecl;
          vdecl_ = pVD;
          fvf_ = 0u;
          recorderState_.peBindingView.vdecl = hdr->wireAs<D9C_CHUNK_HANDLE_KIND_VERTEX_DECL>();
          recorderState_.peBindingView.fvf = 0u;
        });
        return S_OK;
      }
      return bindHotVertexDeclPinMissSync(pVD, hdr);
    }
  }
  return setVertexDeclarationSlowLocked(pVD);
}

#include <new>

class Dxmt9InternalD3D9DeviceStTearOff final : public dxmt9::d3d9::pe::IDxmt9InternalD3D9Device {
public:
  explicit Dxmt9InternalD3D9DeviceStTearOff(D3D9DeviceImpl* device) noexcept : device_(device) {
    device_->AddRef();
  }
  ~Dxmt9InternalD3D9DeviceStTearOff() {
    if (device_) device_->Release();
  }

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) noexcept override {
    if (!ppv) return E_POINTER;
    if (IsEqualGUID(riid, IID_IUnknown) ||
        IsEqualGUID(riid, dxmt9::d3d9::pe::kIidDxmt9InternalD3D9Device)) {
      *ppv = static_cast<dxmt9::d3d9::pe::IDxmt9InternalD3D9Device*>(this);
      AddRef();
      return S_OK;
    }
    return device_->QueryInterface(riid, ppv);
  }
  ULONG STDMETHODCALLTYPE AddRef() noexcept override {
    return refs_.fetch_add(1u, std::memory_order_relaxed) + 1u;
  }
  ULONG STDMETHODCALLTYPE Release() noexcept override {
    const ULONG next = refs_.fetch_sub(1u, std::memory_order_acq_rel) - 1u;
    if (next == 0u) delete this;
    return next;
  }

  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR HRESULT STDMETHODCALLTYPE
  SetFvfAndClearVertexShader(DWORD fvf) noexcept override {
    device_->assertRecorderThreadConfined();
    if (__builtin_expect(device_->recorderState_.stateBlockTransaction.isIdle() &&
                             device_->fvf_ == fvf && device_->vdecl_ != nullptr,
                         0)) {
      return device_->setVertexShaderStNv(nullptr);
    }
    const HRESULT hr = device_->setFvfLocked(fvf);
    if (FAILED(hr)) return hr;
    return device_->setVertexShaderStNv(nullptr);
  }
  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR HRESULT STDMETHODCALLTYPE
  SetVertexDeclAndShader(void* pVD, void* pVS) noexcept override {
    device_->assertRecorderThreadConfined();
    const HRESULT hr =
        device_->setVertexDeclarationStNv(static_cast<IDirect3DVertexDeclaration9*>(pVD));
    if (FAILED(hr)) return hr;
    return device_->setVertexShaderStNv(static_cast<IDirect3DVertexShader9*>(pVS));
  }
  HRESULT STDMETHODCALLTYPE SetRenderTarget0AndDepthStencil(void* pRT, BOOL setRt,
                                                            void* pDS) noexcept override {
    device_->assertRecorderThreadConfined();
    if (setRt) {
      const HRESULT hr = device_->setRenderTargetLocked(0u, static_cast<IDirect3DSurface9*>(pRT));
      if (FAILED(hr)) return hr;
    }
    return device_->setDepthStencilSurfaceLocked(static_cast<IDirect3DSurface9*>(pDS));
  }

private:
  std::atomic<ULONG> refs_{1u};
  D3D9DeviceImpl* device_ = nullptr;
};

class Dxmt9InternalD3D9DeviceMtTearOff final : public dxmt9::d3d9::pe::IDxmt9InternalD3D9Device {
public:
  explicit Dxmt9InternalD3D9DeviceMtTearOff(D3D9DeviceImpl* device) noexcept : device_(device) {
    device_->AddRef();
  }
  ~Dxmt9InternalD3D9DeviceMtTearOff() {
    if (device_) device_->Release();
  }

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) noexcept override {
    if (!ppv) return E_POINTER;
    if (IsEqualGUID(riid, IID_IUnknown) ||
        IsEqualGUID(riid, dxmt9::d3d9::pe::kIidDxmt9InternalD3D9Device)) {
      *ppv = static_cast<dxmt9::d3d9::pe::IDxmt9InternalD3D9Device*>(this);
      AddRef();
      return S_OK;
    }
    return device_->QueryInterface(riid, ppv);
  }
  ULONG STDMETHODCALLTYPE AddRef() noexcept override {
    return refs_.fetch_add(1u, std::memory_order_relaxed) + 1u;
  }
  ULONG STDMETHODCALLTYPE Release() noexcept override {
    const ULONG next = refs_.fetch_sub(1u, std::memory_order_acq_rel) - 1u;
    if (next == 0u) delete this;
    return next;
  }

  HRESULT STDMETHODCALLTYPE SetFvfAndClearVertexShader(DWORD fvf) noexcept override {
    device_->assertRecorderThreadConfined();
    PeRecorderGuard recorderLock(device_->recorderState_.recorderMutex,
                                 device_->recorderState_.recorderLockRequired);
    const HRESULT hr = device_->setFvfLocked(fvf);
    if (FAILED(hr)) return hr;
    return device_->setVertexShaderLocked(nullptr);
  }
  HRESULT STDMETHODCALLTYPE SetVertexDeclAndShader(void* pVD, void* pVS) noexcept override {
    device_->assertRecorderThreadConfined();
    PeRecorderGuard recorderLock(device_->recorderState_.recorderMutex,
                                 device_->recorderState_.recorderLockRequired);
    const HRESULT hr =
        device_->setVertexDeclarationLocked(static_cast<IDirect3DVertexDeclaration9*>(pVD));
    if (FAILED(hr)) return hr;
    return device_->setVertexShaderLocked(static_cast<IDirect3DVertexShader9*>(pVS));
  }
  HRESULT STDMETHODCALLTYPE SetRenderTarget0AndDepthStencil(void* pRT, BOOL setRt,
                                                            void* pDS) noexcept override {
    device_->assertRecorderThreadConfined();
    PeRecorderGuard recorderLock(device_->recorderState_.recorderMutex,
                                 device_->recorderState_.recorderLockRequired);
    if (setRt) {
      const HRESULT hr = device_->setRenderTargetLocked(0u, static_cast<IDirect3DSurface9*>(pRT));
      if (FAILED(hr)) return hr;
    }
    return device_->setDepthStencilSurfaceLocked(static_cast<IDirect3DSurface9*>(pDS));
  }

private:
  std::atomic<ULONG> refs_{1u};
  D3D9DeviceImpl* device_ = nullptr;
};

// =========================================================================
// F-REC-1.6: Construction-time immutable single-threaded D3D9 device vtable.
// Zero PeRecorderGuard / zero recorderLockRequired branch on hot COM entries.
// Non-atomic pure/shadow/draw entries live directly in .textnv; lock-bearing
// child-ref setters live in .text with zero recorder guard.
// =========================================================================

class D3D9DeviceStImpl final : public D3D9DeviceImpl {
public:
  using D3D9DeviceImpl::D3D9DeviceImpl;

  ULONG STDMETHODCALLTYPE Release() noexcept override {
    const ULONG r = refs_.fetch_sub(1, std::memory_order_acq_rel) - 1;
    if (!r) delete this;
    return r;
  }

  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR HRESULT STDMETHODCALLTYPE
  SetRenderState(D3DRENDERSTATETYPE state, DWORD value) noexcept override {
    assertRecorderThreadConfined();
    if (__builtin_expect(recorderState_.stateBlockTransaction.isIdle(), 1)) {
      using namespace dxmt9::d3d9::pe;
      dxmt9DeviceDebugLog("device_set_render_state device=%p state=%u value=0x%x", this,
                          (unsigned)state, (unsigned)value);
      if (__builtin_expect(state == D3DRS_POINTSIZE && value == kReszDepthResolveSentinel, 0)) {
        return requestReszDepthResolve();
      }
      const RenderStateSlot renderKey = renderStateSlotKey(static_cast<DWORD>(state));
      const auto status = setRenderStateFastNv(recorderState_.peState, renderKey, value);
      if (__builtin_expect(status != SplitStateFastSetStatus::NeedBarrier, 1)) {
        return S_OK;
      }
      const HRESULT barrierHr = chunkBarrierFlush();
      if (FAILED(barrierHr)) return barrierHr;
      recorderState_.peState.transition().setRenderState(renderKey, value);
      return S_OK;
    }
    if (!recorderState_.stateBlockTransaction.writeAllowed()) {
      return D3DERR_DEVICELOST;
    }
    return setRenderStateCore(state, value);
  }

  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR HRESULT STDMETHODCALLTYPE
  SetTextureStageState(DWORD stage, D3DTEXTURESTAGESTATETYPE type, DWORD value) noexcept override {
    assertRecorderThreadConfined();
    const bool isIdlePhase = recorderState_.stateBlockTransaction.isIdle();
    if (__builtin_expect(!isIdlePhase && !recorderState_.stateBlockTransaction.writeAllowed(), 0)) {
      return D3DERR_DEVICELOST;
    }
    using namespace dxmt9::d3d9::pe;
    dxmt9DeviceDebugLog("device_set_texture_stage_state device=%p stage=%u type=%u value=0x%x",
                        this, (unsigned)stage, (unsigned)type, (unsigned)value);
    if (stage >= kFragmentBlendStageCount) return D3DERR_INVALIDCALL;
    if (!isValidTextureStageStateType(type)) return D3DERR_INVALIDCALL;
    const TextureStageIndex stageKey = textureStageIndexKey(stage);
    const TextureStageStateType typeKey = textureStageStateTypeKey(static_cast<uint32_t>(type));
    if (__builtin_expect(isIdlePhase || !recorderState_.stateBlockTransaction.isRecording(), 1)) {
      const auto status =
          setTextureStageStateFastNv(recorderState_.peState, stageKey, typeKey, value);
      if (__builtin_expect(status != SplitStateFastSetStatus::NeedBarrier, 1)) {
        return S_OK;
      }
      const HRESULT barrierHr = chunkBarrierFlush();
      if (FAILED(barrierHr)) return barrierHr;
      recorderState_.peState.transition().setTextureStageState(stageKey, typeKey, value);
      return S_OK;
    }
    return setTextureStageStateRecordingLocked(stageKey, typeKey, value);
  }

  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR HRESULT STDMETHODCALLTYPE
  SetSamplerState(DWORD sampler, D3DSAMPLERSTATETYPE type, DWORD value) noexcept override {
    assertRecorderThreadConfined();
    const bool isIdlePhase = recorderState_.stateBlockTransaction.isIdle();
    if (__builtin_expect(!isIdlePhase && !recorderState_.stateBlockTransaction.writeAllowed(), 0)) {
      return D3DERR_DEVICELOST;
    }
    using namespace dxmt9::d3d9::pe;
    dxmt9DeviceDebugLog("device_set_sampler_state device=%p sampler=%u type=%u value=0x%x", this,
                        (unsigned)sampler, (unsigned)type, (unsigned)value);
    if (sampler == D3DDMAPSAMPLER) {
      return S_OK;
    }
    SamplerIndex samplerIndexKeyVal{};
    if (!samplerIndexKey(sampler, samplerIndexKeyVal)) {
      return D3DERR_INVALIDCALL;
    }
    SamplerStateType stateTypeKeyVal{};
    if (!samplerStateTypeKey(static_cast<uint32_t>(type), stateTypeKeyVal)) {
      return S_OK;
    }
    if (__builtin_expect(isIdlePhase || !recorderState_.stateBlockTransaction.isRecording(), 1)) {
      const auto status =
          setSamplerStateFastNv(recorderState_.peState, samplerIndexKeyVal, stateTypeKeyVal, value);
      if (__builtin_expect(status != SplitStateFastSetStatus::NeedBarrier, 1)) {
        return S_OK;
      }
      const HRESULT barrierHr = chunkBarrierFlush();
      if (FAILED(barrierHr)) return barrierHr;
      recorderState_.peState.transition().setSamplerState(samplerIndexKeyVal, stateTypeKeyVal,
                                                          value);
      return S_OK;
    }
    return setSamplerStateRecordingLocked(samplerIndexKeyVal, stateTypeKeyVal, value);
  }

  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR HRESULT STDMETHODCALLTYPE
  SetTransform(D3DTRANSFORMSTATETYPE state, const D3DMATRIX* pM) noexcept override {
    assertRecorderThreadConfined();
    if (!recorderState_.stateBlockTransaction.writeAllowed()) {
      return D3DERR_DEVICELOST;
    }
    if (!pM) return D3DERR_INVALIDCALL;
    const D9CMatrix& wireM = *reinterpret_cast<const D9CMatrix*>(pM);
    return setTransformNormalized(state, wireM, dxmt9::d3d9::pe::WriteOrigin::ExplicitSet);
  }

  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR HRESULT STDMETHODCALLTYPE
  SetVertexShaderConstantF(UINT start, const float* pData, UINT count) noexcept override {
    assertRecorderThreadConfined();
    return applyConstStateWriteValidated<sizeof(float) * 4u, kVsConstFMax>(
        recorderState_.peConsts.vsConstF, &PeStateBlockConstRecorded::vsConstF, start, count,
        pData);
  }

  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR HRESULT STDMETHODCALLTYPE
  SetVertexShaderConstantI(UINT start, const INT* pData, UINT count) noexcept override {
    assertRecorderThreadConfined();
    return applyConstStateWriteValidated<sizeof(int32_t) * 4u, kVsConstIMax>(
        recorderState_.peConsts.vsConstI, &PeStateBlockConstRecorded::vsConstI, start, count,
        pData);
  }

  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR HRESULT STDMETHODCALLTYPE
  SetVertexShaderConstantB(UINT start, const BOOL* pData, UINT count) noexcept override {
    assertRecorderThreadConfined();
    return applyConstStateWriteValidated<sizeof(uint32_t), kVsConstBMax>(
        recorderState_.peConsts.vsConstB, &PeStateBlockConstRecorded::vsConstB, start, count,
        pData);
  }

  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR HRESULT STDMETHODCALLTYPE
  SetPixelShaderConstantF(UINT start, const float* pData, UINT count) noexcept override {
    assertRecorderThreadConfined();
    return applyConstStateWriteValidated<sizeof(float) * 4u, kPsConstFMax>(
        recorderState_.peConsts.psConstF, &PeStateBlockConstRecorded::psConstF, start, count,
        pData);
  }

  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR HRESULT STDMETHODCALLTYPE
  SetPixelShaderConstantI(UINT start, const INT* pData, UINT count) noexcept override {
    assertRecorderThreadConfined();
    return applyConstStateWriteValidated<sizeof(int32_t) * 4u, kPsConstIMax>(
        recorderState_.peConsts.psConstI, &PeStateBlockConstRecorded::psConstI, start, count,
        pData);
  }

  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR HRESULT STDMETHODCALLTYPE
  SetPixelShaderConstantB(UINT start, const BOOL* pData, UINT count) noexcept override {
    assertRecorderThreadConfined();
    return applyConstStateWriteValidated<sizeof(uint32_t), kPsConstBMax>(
        recorderState_.peConsts.psConstB, &PeStateBlockConstRecorded::psConstB, start, count,
        pData);
  }

  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR HRESULT STDMETHODCALLTYPE
  SetViewport(const D3DVIEWPORT9* pVP) noexcept override {
    assertRecorderThreadConfined();
    if (!recorderState_.stateBlockTransaction.writeAllowed()) {
      return D3DERR_DEVICELOST;
    }
    if (!pVP) return D3DERR_INVALIDCALL;
    D9CViewport vp{pVP->X, pVP->Y, pVP->Width, pVP->Height, pVP->MinZ, pVP->MaxZ};
    if (recorderState_.stateBlockTransaction.isRecording()) {
      recorderState_.stateBlockTransaction.withRecordingWriter([&](auto& writer) noexcept {
        writer.viewport().set(stateBlockFixedSlotKey<StateBlockApplyPhysicalStore::viewport>(0u),
                              vp);
      });
      return S_OK;
    }
    const auto viewportPlan = dxmt9::d3d9::pe::planRecorderStateWrite({
        .phase = dxmt9::d3d9::pe::RecorderPhase::Live,
        .origin = dxmt9::d3d9::pe::WriteOrigin::ExplicitSet,
        .liveContains = true,
        .liveEquals = std::memcmp(&recorderState_.peState.viewportShadow(), &vp, sizeof(vp)) == 0,
        .pendingContains = recorderState_.peState.pendingViewport(),
    });
    if (!viewportPlan.valid()) return D3DERR_INVALIDCALL;
    if (!viewportPlan.writeLive()) {
      return S_OK;
    }
    recorderState_.peState.transition().setViewport(vp);
    return S_OK;
  }

  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR HRESULT STDMETHODCALLTYPE
  SetScissorRect(const RECT* pR) noexcept override {
    assertRecorderThreadConfined();
    if (!recorderState_.stateBlockTransaction.writeAllowed()) {
      return D3DERR_DEVICELOST;
    }
    if (!pR) return D3DERR_INVALIDCALL;
    D9CRect cr = toR(*pR);
    if (recorderState_.stateBlockTransaction.isRecording()) {
      recorderState_.stateBlockTransaction.withRecordingWriter([&](auto& writer) noexcept {
        writer.scissor().set(stateBlockFixedSlotKey<StateBlockApplyPhysicalStore::scissor>(0u), cr);
      });
      return S_OK;
    }
    const auto scissorPlan = dxmt9::d3d9::pe::planRecorderStateWrite({
        .phase = dxmt9::d3d9::pe::RecorderPhase::Live,
        .origin = dxmt9::d3d9::pe::WriteOrigin::ExplicitSet,
        .liveContains = true,
        .liveEquals = std::memcmp(&recorderState_.peState.scissorShadow(), &cr, sizeof(cr)) == 0,
        .pendingContains = recorderState_.peState.pendingScissor(),
    });
    if (!scissorPlan.valid()) return D3DERR_INVALIDCALL;
    if (!scissorPlan.writeLive()) {
      return S_OK;
    }
    recorderState_.peState.transition().setScissor(cr);
    return S_OK;
  }

  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR HRESULT STDMETHODCALLTYPE BeginScene() noexcept override {
    assertRecorderThreadConfined();
    const auto phase = currentDevicePhase();
    const auto step = dxmt9::d3d9::generated::stepSceneToggle(extended_, phase, inScene_, true);
    inScene_ = step.inScene;
    if (step.outcome == dxmt9::d3d9::generated::LifecycleOutcome::DeviceLost) {
      return D3DERR_DEVICELOST;
    }
    if (step.outcome == dxmt9::d3d9::generated::LifecycleOutcome::InvalidCall) {
      return D3DERR_INVALIDCALL;
    }
    return S_OK;
  }

  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR HRESULT STDMETHODCALLTYPE EndScene() noexcept override {
    assertRecorderThreadConfined();
    const auto phase = currentDevicePhase();
    const auto step = dxmt9::d3d9::generated::stepSceneToggle(extended_, phase, inScene_, false);
    inScene_ = step.inScene;
    if (step.outcome == dxmt9::d3d9::generated::LifecycleOutcome::DeviceLost) {
      return D3DERR_DEVICELOST;
    }
    if (step.outcome == dxmt9::d3d9::generated::LifecycleOutcome::InvalidCall) {
      return D3DERR_INVALIDCALL;
    }
    return S_OK;
  }

  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR HRESULT STDMETHODCALLTYPE
  DrawPrimitive(D3DPRIMITIVETYPE type, UINT startVertex, UINT count) noexcept override {
    assertRecorderThreadConfined();
    if (__builtin_expect(
            !deviceNotReset_ && !softwareVertexProcessing_ && !dxmt9DeviceDebugLogEnabled(), 1)) {
      if (__builtin_expect(recorderState_.peState.pendingRenderStatesTyped().size() >
                               D9C_DRAW_PACKET_MAX_RENDER_STATES,
                           0)) {
        const HRESULT barrierHr = chunkBarrierFlush();
        if (FAILED(barrierHr)) return barrierHr;
      }
      const HRESULT mipHr = ensureBoundAutogenMipmapsGenerated();
      if (__builtin_expect(FAILED(mipHr), 0)) return mipHr;
      if (__builtin_expect(!checkedPrimitiveVertexCountOpt(type, count), 0)) {
        return D3DERR_INVALIDCALL;
      }
      D9CCommandChunkWireDrawHeader zeroDeltaHeader{};
      zeroDeltaHeader.primitiveType = static_cast<std::uint32_t>(type);
      zeroDeltaHeader.startVertex = startVertex;
      zeroDeltaHeader.primitiveCount = count;
      const auto nvOutcome =
          tryAppendDrawInChunkFastNv(dxmt9::d3d9::pe::PeSemanticProducerKind::DrawPrimitive,
                                     D9C_COMMAND_RECORD_DRAW_PRIMITIVE, zeroDeltaHeader);
      if (__builtin_expect(nvOutcome.isCommittedLocal(), 1)) {
        markBoundRenderTargetsAutogenDirtyIfNeeded();
        return S_OK;
      }
      const HRESULT hr = appendDrawRecordFast(
          dxmt9::d3d9::pe::PeSemanticProducerKind::DrawPrimitive, D9C_COMMAND_RECORD_DRAW_PRIMITIVE,
          kStableDrawPrimitiveCadenceBytes, zeroDeltaHeader);
      if (__builtin_expect(SUCCEEDED(hr), 1)) {
        markBoundRenderTargetsAutogenDirtyIfNeeded();
      }
      return hr;
    }
    return drawPrimitiveSlowLocked(type, startVertex, count);
  }

  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR HRESULT STDMETHODCALLTYPE
  DrawIndexedPrimitive(D3DPRIMITIVETYPE type, INT baseVertex, UINT minVertex, UINT numVertices,
                       UINT startIndex, UINT count) noexcept override {
    assertRecorderThreadConfined();
    if (__builtin_expect(
            !deviceNotReset_ && !softwareVertexProcessing_ && !dxmt9DeviceDebugLogEnabled(), 1)) {
      if (__builtin_expect(recorderState_.peState.pendingRenderStatesTyped().size() >
                               D9C_DRAW_PACKET_MAX_RENDER_STATES,
                           0)) {
        const HRESULT barrierHr = chunkBarrierFlush();
        if (FAILED(barrierHr)) return barrierHr;
      }
      const HRESULT mipHr = ensureBoundAutogenMipmapsGenerated();
      if (__builtin_expect(FAILED(mipHr), 0)) return mipHr;
      if (__builtin_expect(!checkedPrimitiveVertexCountOpt(type, count), 0)) {
        return D3DERR_INVALIDCALL;
      }
      D9CCommandChunkWireDrawHeader zeroDeltaHeader{};
      zeroDeltaHeader.primitiveType = static_cast<std::uint32_t>(type);
      zeroDeltaHeader.baseVertex = baseVertex;
      zeroDeltaHeader.minVertex = minVertex;
      zeroDeltaHeader.numVertices = numVertices;
      zeroDeltaHeader.startIndex = startIndex;
      zeroDeltaHeader.primitiveCount = count;
      const auto nvOutcome =
          tryAppendDrawInChunkFastNv(dxmt9::d3d9::pe::PeSemanticProducerKind::DrawIndexedPrimitive,
                                     D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE, zeroDeltaHeader);
      if (__builtin_expect(nvOutcome.isCommittedLocal(), 1)) {
        markBoundRenderTargetsAutogenDirtyIfNeeded();
        return S_OK;
      }
      const HRESULT hr =
          appendDrawRecordFast(dxmt9::d3d9::pe::PeSemanticProducerKind::DrawIndexedPrimitive,
                               D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE,
                               kStableDrawIndexedPrimitiveCadenceBytes, zeroDeltaHeader);
      if (__builtin_expect(SUCCEEDED(hr), 1)) {
        markBoundRenderTargetsAutogenDirtyIfNeeded();
      }
      return hr;
    }
    return drawIndexedPrimitiveSlowLocked(type, baseVertex, minVertex, numVertices, startIndex,
                                          count);
  }

  // Calls resetUpBindingsLocked (DualComLifetime atomic release), so kept in
  // .text with zero recorder guard.
  HRESULT STDMETHODCALLTYPE DrawPrimitiveUP(D3DPRIMITIVETYPE type, UINT count, const void* pData,
                                            UINT stride) noexcept override {
    assertRecorderThreadConfined();
    if (__builtin_expect(
            !deviceNotReset_ && !softwareVertexProcessing_ && !dxmt9DeviceDebugLogEnabled(), 1)) {
      if (__builtin_expect(recorderState_.peState.pendingRenderStatesTyped().size() >
                               D9C_DRAW_PACKET_MAX_RENDER_STATES,
                           0)) {
        const HRESULT barrierHr = chunkBarrierFlush();
        if (FAILED(barrierHr)) return barrierHr;
      }
      const HRESULT mipHr = ensureBoundAutogenMipmapsGenerated();
      if (__builtin_expect(FAILED(mipHr), 0)) return mipHr;
      const HRESULT hr = appendDrawPrimitiveUPRecord(type, count, pData, stride);
      if (__builtin_expect(SUCCEEDED(hr), 1)) {
        resetUpBindingsLocked(false);
        markBoundRenderTargetsAutogenDirtyIfNeeded();
      }
      return hr;
    }
    return drawPrimitiveUpSlowLocked(type, count, pData, stride);
  }

  // Calls resetUpBindingsLocked (DualComLifetime atomic release), so kept in
  // .text with zero recorder guard.
  HRESULT STDMETHODCALLTYPE DrawIndexedPrimitiveUP(D3DPRIMITIVETYPE type, UINT minVertex,
                                                   UINT numVertices, UINT count,
                                                   const void* pIdxData, D3DFORMAT idxFmt,
                                                   const void* pVtxData,
                                                   UINT stride) noexcept override {
    assertRecorderThreadConfined();
    if (__builtin_expect(
            !deviceNotReset_ && !softwareVertexProcessing_ && !dxmt9DeviceDebugLogEnabled(), 1)) {
      if (__builtin_expect(recorderState_.peState.pendingRenderStatesTyped().size() >
                               D9C_DRAW_PACKET_MAX_RENDER_STATES,
                           0)) {
        const HRESULT barrierHr = chunkBarrierFlush();
        if (FAILED(barrierHr)) return barrierHr;
      }
      const HRESULT mipHr = ensureBoundAutogenMipmapsGenerated();
      if (__builtin_expect(FAILED(mipHr), 0)) return mipHr;
      const HRESULT hr = appendDrawIndexedPrimitiveUPRecord(type, minVertex, numVertices, count,
                                                            pIdxData, idxFmt, pVtxData, stride);
      if (__builtin_expect(SUCCEEDED(hr), 1)) {
        resetUpBindingsLocked(true);
        markBoundRenderTargetsAutogenDirtyIfNeeded();
      }
      return hr;
    }
    return drawIndexedPrimitiveUpSlowLocked(type, minVertex, numVertices, count, pIdxData, idxFmt,
                                            pVtxData, stride);
  }

  // F-REC-1.8 Plane 1 (.textnv, zero atomics on warm pin hits & borrowed null unbinds).
  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR HRESULT STDMETHODCALLTYPE
  SetTexture(DWORD stage, IDirect3DBaseTexture9* pTex) noexcept override {
    assertRecorderThreadConfined();
    const bool isIdlePhase = recorderState_.stateBlockTransaction.isIdle();
    if (__builtin_expect(!isIdlePhase && !recorderState_.stateBlockTransaction.writeAllowed(), 0)) {
      return D3DERR_DEVICELOST;
    }
    if (stage == D3DDMAPSAMPLER) {
      return S_OK;
    }
    uint32_t textureSlot = 0;
    if (!fragmentTextureStageSlot(stage, textureSlot)) return D3DERR_INVALIDCALL;
    if (__builtin_expect(isIdlePhase, 1)) {
      if (textures_[textureSlot] == pTex) {
        return S_OK;
      }
      auto* const sr = semanticRecorderState_.get();
      if (pTex == nullptr) {
        if (__builtin_expect(sr != nullptr && sr->stBindingPins.isTextureBorrowed(textureSlot),
                             1)) {
          recorderState_.peState.transition().bindTexture(textureSlot, [&]() noexcept {
            const std::uint32_t bit = std::uint32_t{1u} << textureSlot;
            sr->stBindingPins.borrowedTextureMask &= ~bit;
            sr->fastTextureSlotMask &= ~bit;
            textures_[textureSlot] = nullptr;
            recorderState_.peBindingView.textures[textureSlot] = {};
            boundAutogenTextureSlots_.publish(textureSlot, false);
          });
          return S_OK;
        }
      } else if (auto* const hdr = dxmt9::d3d9::pe::tryFastValidateHotTexture(
                     pTex, static_cast<IDirect3DDevice9*>(this))) {
        if (__builtin_expect(sr != nullptr && hdr->stPinEpoch != 0u && !currentPaletteSet_ &&
                                 (textures_[textureSlot] == nullptr ||
                                  sr->stBindingPins.isTextureBorrowed(textureSlot)),
                             1)) {
          recorderState_.peState.transition().bindTexture(textureSlot, [&]() noexcept {
            const std::uint32_t bit = std::uint32_t{1u} << textureSlot;
            hdr->stPinEpoch = sr->stBindingPins.currentEpoch();
            sr->stBindingPins.borrowedTextureMask |= bit;
            sr->fastTextureSlotMask |= bit;
            textures_[textureSlot] = pTex;
            recorderState_.peBindingView.textures[textureSlot] =
                hdr->wireAs<D9C_CHUNK_HANDLE_KIND_TEXTURE>();
            boundAutogenTextureSlots_.publish(textureSlot, hdr->autogenMip());
          });
          return S_OK;
        }
        return bindHotTexturePinMissSync(textureSlot, pTex, hdr);
      }
    }
    return setTextureSlowLocked(textureSlot, pTex);
  }

  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR HRESULT STDMETHODCALLTYPE SetStreamSource(
      UINT stream, IDirect3DVertexBuffer9* pBuf, UINT offset, UINT stride) noexcept override {
    assertRecorderThreadConfined();
    const bool isIdlePhase = recorderState_.stateBlockTransaction.isIdle();
    if (__builtin_expect(!isIdlePhase && !recorderState_.stateBlockTransaction.writeAllowed(), 0)) {
      return D3DERR_DEVICELOST;
    }
    if (__builtin_expect(stream >= 16u, 0)) return D3DERR_INVALIDCALL;
    if (__builtin_expect(isIdlePhase, 1)) {
      auto& binding = recorderState_.peBindingView.streams[stream];
      if (streamSrc_[stream] == pBuf) {
        if (pBuf == nullptr) {
          if ((offset == 0u && stride == 0u) ||
              (binding.offset == offset && binding.stride == stride)) {
            return S_OK;
          }
        } else {
          if (binding.offset != offset || binding.stride != stride) {
            recorderState_.peState.transition().bindStream(stream, [&]() noexcept {
              binding.offset = offset;
              binding.stride = stride;
            });
          }
          return S_OK;
        }
      } else if (pBuf == nullptr && offset == 0u && stride == 0u) {
        auto* const sr = semanticRecorderState_.get();
        if (__builtin_expect(sr != nullptr && sr->stBindingPins.isStreamBorrowed(stream), 1)) {
          recorderState_.peState.transition().bindStream(stream, [&]() noexcept {
            const auto bit = static_cast<std::uint16_t>(1u << stream);
            sr->stBindingPins.borrowedStreamMask &= static_cast<std::uint16_t>(~bit);
            sr->fastStreamSlotMask &= static_cast<std::uint16_t>(~bit);
            sr->nonNullStreamMask &= static_cast<std::uint16_t>(~bit);
            sr->chunkRetainedStreamMask &= static_cast<std::uint16_t>(~bit);
            streamSrc_[stream] = nullptr;
            binding.buffer = {};
          });
          return S_OK;
        }
      } else if (auto* const hdr = dxmt9::d3d9::pe::tryFastValidateHotChild(
                     pBuf, dxmt9::d3d9::pe::peVertexBufferVtable,
                     static_cast<IDirect3DDevice9*>(this), D9C_CHUNK_HANDLE_KIND_BUFFER)) {
        auto* const sr = semanticRecorderState_.get();
        if (__builtin_expect(
                sr != nullptr && hdr->stPinEpoch != 0u &&
                    (streamSrc_[stream] == nullptr || sr->stBindingPins.isStreamBorrowed(stream)),
                1)) {
          recorderState_.peState.transition().bindStream(stream, [&]() noexcept {
            const auto bit = static_cast<std::uint16_t>(1u << stream);
            hdr->stPinEpoch = sr->stBindingPins.currentEpoch();
            sr->stBindingPins.borrowedStreamMask |= bit;
            sr->fastStreamSlotMask |= bit;
            sr->nonNullStreamMask |= bit;
            sr->chunkRetainedStreamMask &= static_cast<std::uint16_t>(~bit);
            streamSrc_[stream] = pBuf;
            binding.buffer = hdr->wireAs<D9C_CHUNK_HANDLE_KIND_BUFFER>();
            binding.offset = offset;
            binding.stride = stride;
          });
          return S_OK;
        }
        return bindHotStreamPinMissSync(stream, pBuf, offset, stride, hdr);
      }
    }
    return setStreamSourceSlowLocked(stream, pBuf, offset, stride);
  }

  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR HRESULT STDMETHODCALLTYPE
  SetIndices(IDirect3DIndexBuffer9* pIBuf) noexcept override {
    assertRecorderThreadConfined();
    const bool isIdlePhase = recorderState_.stateBlockTransaction.isIdle();
    if (__builtin_expect(!isIdlePhase && !recorderState_.stateBlockTransaction.writeAllowed(), 0)) {
      return D3DERR_DEVICELOST;
    }
    if (__builtin_expect(isIdlePhase, 1)) {
      if (indexBuf_ == pIBuf) {
        return S_OK;
      }
      auto* const sr = semanticRecorderState_.get();
      constexpr std::uint8_t kBit = dxmt9::d3d9::pe::PeStBindingPinCache::kSingleIb;
      if (pIBuf == nullptr) {
        if (__builtin_expect(sr != nullptr && sr->stBindingPins.isSingleBorrowed(kBit), 1)) {
          recorderState_.peState.transition().bindIndexBuffer([&]() noexcept {
            sr->stBindingPins.borrowedSingleMask &= static_cast<std::uint8_t>(~kBit);
            sr->fastSingleSlotMask &=
                static_cast<std::uint8_t>(~PeProductionSemanticRecorderState::kFastSingleSlotIb);
            sr->chunkRetainedIndexBuffer = false;
            indexBuf_ = nullptr;
            recorderState_.peBindingView.indexBuffer = {};
          });
          return S_OK;
        }
      } else if (auto* const hdr = dxmt9::d3d9::pe::tryFastValidateHotChild(
                     pIBuf, dxmt9::d3d9::pe::peIndexBufferVtable,
                     static_cast<IDirect3DDevice9*>(this), D9C_CHUNK_HANDLE_KIND_BUFFER)) {
        if (__builtin_expect(sr != nullptr && hdr->stPinEpoch != 0u &&
                                 (indexBuf_ == nullptr || sr->stBindingPins.isSingleBorrowed(kBit)),
                             1)) {
          recorderState_.peState.transition().bindIndexBuffer([&]() noexcept {
            hdr->stPinEpoch = sr->stBindingPins.currentEpoch();
            sr->stBindingPins.borrowedSingleMask |= kBit;
            sr->fastSingleSlotMask |= PeProductionSemanticRecorderState::kFastSingleSlotIb;
            sr->chunkRetainedIndexBuffer = false;
            indexBuf_ = pIBuf;
            recorderState_.peBindingView.indexBuffer = hdr->wireAs<D9C_CHUNK_HANDLE_KIND_BUFFER>();
          });
          return S_OK;
        }
        return bindHotIndicesPinMissSync(pIBuf, hdr);
      }
    }
    return setIndicesSlowLocked(pIBuf);
  }

  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR HRESULT STDMETHODCALLTYPE
  SetVertexShader(IDirect3DVertexShader9* pVS) noexcept override {
    assertRecorderThreadConfined();
    return setVertexShaderStNv(pVS);
  }

  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR HRESULT STDMETHODCALLTYPE
  SetPixelShader(IDirect3DPixelShader9* pPS) noexcept override {
    assertRecorderThreadConfined();
    const bool isIdlePhase = recorderState_.stateBlockTransaction.isIdle();
    if (__builtin_expect(!isIdlePhase && !recorderState_.stateBlockTransaction.writeAllowed(), 0)) {
      return D3DERR_DEVICELOST;
    }
    if (__builtin_expect(isIdlePhase, 1)) {
      if (ps_ == pPS) {
        return S_OK;
      }
      auto* const sr = semanticRecorderState_.get();
      constexpr std::uint8_t kBit = dxmt9::d3d9::pe::PeStBindingPinCache::kSinglePs;
      if (pPS == nullptr) {
        if (__builtin_expect(sr != nullptr && sr->stBindingPins.isSingleBorrowed(kBit), 1)) {
          recorderState_.peState.transition().bindPixelShader([&]() noexcept {
            sr->stBindingPins.borrowedSingleMask &= static_cast<std::uint8_t>(~kBit);
            sr->fastSingleSlotMask &=
                static_cast<std::uint8_t>(~PeProductionSemanticRecorderState::kFastSingleSlotPs);
            sr->boundPs = dxmt9::d3d9::pe::PeShaderConstMeta::unused();
            ps_ = nullptr;
            recorderState_.peBindingView.ps = {};
          });
          return S_OK;
        }
      } else if (auto* const hdr = dxmt9::d3d9::pe::tryFastValidateHotChild(
                     pPS, dxmt9::d3d9::pe::pePixelShaderVtable,
                     static_cast<IDirect3DDevice9*>(this), D9C_CHUNK_HANDLE_KIND_SHADER)) {
        if (__builtin_expect(sr != nullptr && hdr->stPinEpoch != 0u &&
                                 (ps_ == nullptr || sr->stBindingPins.isSingleBorrowed(kBit)),
                             1)) {
          recorderState_.peState.transition().bindPixelShader([&]() noexcept {
            hdr->stPinEpoch = sr->stBindingPins.currentEpoch();
            sr->stBindingPins.borrowedSingleMask |= kBit;
            sr->fastSingleSlotMask |= PeProductionSemanticRecorderState::kFastSingleSlotPs;
            sr->boundPs = static_cast<const dxmt9::d3d9::pe::PeHotShaderHeader*>(hdr)->constMeta;
            ps_ = pPS;
            recorderState_.peBindingView.ps = hdr->wireAs<D9C_CHUNK_HANDLE_KIND_SHADER>();
          });
          return S_OK;
        }
        return bindHotPixelShaderPinMissSync(pPS, hdr);
      }
    }
    return setPixelShaderSlowLocked(pPS);
  }

  HRESULT STDMETHODCALLTYPE SetFVF(DWORD fvf) noexcept override {
    assertRecorderThreadConfined();
    return setFvfLocked(fvf);
  }

  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR HRESULT STDMETHODCALLTYPE
  SetVertexDeclaration(IDirect3DVertexDeclaration9* pVD) noexcept override {
    assertRecorderThreadConfined();
    return setVertexDeclarationStNv(pVD);
  }
};

static_assert(sizeof(D3D9DeviceStImpl) == sizeof(D3D9DeviceImpl));

/* =========================================================================
 * Key function -- QueryInterface is declaration-only in the class header so
 * this hot TU owns the device vtable. Keep its COM behavior unchanged.
 * ========================================================================= */

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::QueryInterface(REFIID riid, void** ppv) noexcept {
  if (!ppv) return E_POINTER;
  if (IsEqualGUID(riid, IID_IUnknown) || IsEqualGUID(riid, IID_IDirect3DDevice9)) {
    *ppv = static_cast<IDirect3DDevice9*>(this);
    dxmt9DeviceDebugLog("device_query_interface this=%p -> out=%p", this, *ppv);
    AddRef();
    return S_OK;
  }
  if (IsEqualGUID(riid, IID_IDirect3DDevice9Ex)) {
    if (!extended_) {
      *ppv = nullptr;
      return E_NOINTERFACE;
    }
    *ppv = static_cast<IDirect3DDevice9Ex*>(this);
    dxmt9DeviceDebugLog("device_query_interface_ex this=%p -> out=%p", this, *ppv);
    AddRef();
    return S_OK;
  }
  if (IsEqualGUID(riid, dxmt9::d3d9::pe::kIidDxmt9InternalD3D9Device)) {
    dxmt9::d3d9::pe::IDxmt9InternalD3D9Device* tearOff =
        recorderState_.recorderLockRequired
            ? static_cast<dxmt9::d3d9::pe::IDxmt9InternalD3D9Device*>(
                  new (std::nothrow) Dxmt9InternalD3D9DeviceMtTearOff(this))
            : static_cast<dxmt9::d3d9::pe::IDxmt9InternalD3D9Device*>(
                  new (std::nothrow) Dxmt9InternalD3D9DeviceStTearOff(this));
    if (!tearOff) {
      *ppv = nullptr;
      return E_OUTOFMEMORY;
    }
    *ppv = tearOff;
    return S_OK;
  }
  *ppv = nullptr;
  return E_NOINTERFACE;
}

HRESULT D3D9DeviceImpl::FlushPeRecorderForChild() noexcept {
  return flushPeRecorder(PeRecorderFlushReason::Child);
}

void D3D9DeviceImpl::takeImplicitWsiBinding(D3D9PeWsiBinding& binding) noexcept {
  implicitWsiBinding_ = std::move(binding);
}

/* =========================================================================
 * Factory function (called from factory.cpp)
 * ========================================================================= */

IDirect3DDevice9Ex* CreateDeviceImpl(D9CDevice* dev, IDirect3D9Ex* pFactory, UINT adapter,
                                     D3DDEVTYPE deviceType, DWORD behaviorFlags, HWND window,
                                     bool extended, DWORD implicitSwapchainFlags,
                                     D3D9PeWsiBinding wsiBinding, HRESULT* failureReason,
                                     bool deferWsi, bool windowed) noexcept {
  if (failureReason) *failureReason = D3DERR_NOTAVAILABLE;
  const bool lockRequired =
      dxmt9PeRecorderLockRequired(behaviorFlags, dxmt9PeForceRecorderLockEnabled());
  D3D9DeviceImpl* device = nullptr;
  try {
    if (lockRequired) {
      device = new (std::nothrow) D3D9DeviceImpl(dev, pFactory, adapter, deviceType, behaviorFlags,
                                                 window, extended, implicitSwapchainFlags);
    } else {
      device =
          new (std::nothrow) D3D9DeviceStImpl(dev, pFactory, adapter, deviceType, behaviorFlags,
                                              window, extended, implicitSwapchainFlags);
    }
  } catch (const std::bad_alloc&) {
    dxmt9PeFinalizeDeviceAndReleaseWsiBinding(dev, wsiBinding);
    if (dev) dxmt9c_device_release(dev);
    if (failureReason) *failureReason = E_OUTOFMEMORY;
    return nullptr;
  } catch (...) {
    dxmt9PeFinalizeDeviceAndReleaseWsiBinding(dev, wsiBinding);
    if (dev) dxmt9c_device_release(dev);
    if (failureReason) *failureReason = D3DERR_INVALIDCALL;
    return nullptr;
  }
  if (!device) {
    dxmt9PeFinalizeDeviceAndReleaseWsiBinding(dev, wsiBinding);
    if (dev) dxmt9c_device_release(dev);
    if (failureReason) *failureReason = E_OUTOFMEMORY;
    return nullptr;
  }
  const HWND targetHwnd =
      wsiBinding.hwnd ? reinterpret_cast<HWND>(static_cast<uintptr_t>(wsiBinding.hwnd)) : window;
  device->setDeferredWsiState(targetHwnd, deferWsi, windowed);
  device->takeImplicitWsiBinding(wsiBinding);
  if (!device->commandChunkReady()) {
    if (lockRequired) {
      device->D3D9DeviceImpl::~D3D9DeviceImpl();
      ::operator delete(device);
    } else {
      delete static_cast<D3D9DeviceStImpl*>(device);
    }
    return nullptr;
  }
  return device;
}
