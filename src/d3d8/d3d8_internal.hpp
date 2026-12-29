#pragma once

#include "d3d8_com_include.hpp"
#include "d3d8_wrapper_cache.hpp"
#include "dxmt9/thread_ownership.hpp"
#include "pe/abi/d3d9_pe_internal_fast_iface.hpp"

#include <array>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <optional>
#include <vector>

namespace dxmt9::d3d8 {

namespace d3d9 = ::d3d9;

class D3D8Factory;
class D3D8Device;
class D3D8Surface;
class D3D8Volume;
class D3D8SwapChain;
class D3D8Texture;
class D3D8CubeTexture;
class D3D8VolumeTexture;
class D3D8VertexBuffer;
class D3D8IndexBuffer;

// ============================================================================
// Factory (IDirect3D8)
// ============================================================================

class D3D8Factory final : public IDirect3D8 {
public:
  explicit D3D8Factory(d3d9::IDirect3D9* inner);
  ~D3D8Factory();

  D3D8Factory(const D3D8Factory&) = delete;
  D3D8Factory& operator=(const D3D8Factory&) = delete;

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) noexcept override;
  ULONG STDMETHODCALLTYPE AddRef() noexcept override;
  ULONG STDMETHODCALLTYPE Release() noexcept override;

  HRESULT STDMETHODCALLTYPE RegisterSoftwareDevice(void* pInitFn) noexcept override;
  UINT STDMETHODCALLTYPE GetAdapterCount() noexcept override;
  HRESULT STDMETHODCALLTYPE GetAdapterIdentifier(UINT adapter, DWORD flags,
                                                 D3DADAPTER_IDENTIFIER8* pId) noexcept override;
  UINT STDMETHODCALLTYPE GetAdapterModeCount(UINT adapter) noexcept override;
  HRESULT STDMETHODCALLTYPE EnumAdapterModes(UINT adapter, UINT mode,
                                             D3DDISPLAYMODE* pMode) noexcept override;
  HRESULT STDMETHODCALLTYPE GetAdapterDisplayMode(UINT adapter,
                                                  D3DDISPLAYMODE* pMode) noexcept override;
  HRESULT STDMETHODCALLTYPE CheckDeviceType(UINT adapter, D3DDEVTYPE devType, D3DFORMAT dispFmt,
                                            D3DFORMAT bbFmt, WINBOOL windowed) noexcept override;
  HRESULT STDMETHODCALLTYPE CheckDeviceFormat(UINT adapter, D3DDEVTYPE devType,
                                              D3DFORMAT adapterFmt, DWORD usage,
                                              D3DRESOURCETYPE rtype,
                                              D3DFORMAT checkFmt) noexcept override;
  HRESULT STDMETHODCALLTYPE
  CheckDeviceMultiSampleType(UINT adapter, D3DDEVTYPE devType, D3DFORMAT surfFmt, WINBOOL windowed,
                             D3DMULTISAMPLE_TYPE msType) noexcept override;
  HRESULT STDMETHODCALLTYPE CheckDepthStencilMatch(UINT adapter, D3DDEVTYPE devType,
                                                   D3DFORMAT adapterFmt, D3DFORMAT rtFmt,
                                                   D3DFORMAT dsFmt) noexcept override;
  HRESULT STDMETHODCALLTYPE GetDeviceCaps(UINT adapter, D3DDEVTYPE devType,
                                          D3DCAPS8* pCaps) noexcept override;
  HMONITOR STDMETHODCALLTYPE GetAdapterMonitor(UINT adapter) noexcept override;
  HRESULT STDMETHODCALLTYPE CreateDevice(UINT adapter, D3DDEVTYPE devType, HWND hFocusWnd,
                                         DWORD behaviorFlags, D3DPRESENT_PARAMETERS* pPP,
                                         IDirect3DDevice8** ppDev) noexcept override;

private:
  const std::vector<D3DDISPLAYMODE>& getAdapterModes(UINT adapter) const;

  std::atomic<ULONG> refCount_{1u};
  d3d9::IDirect3D9* d3d9_ = nullptr;
  mutable std::mutex modesMutex_{};
  mutable std::vector<std::vector<D3DDISPLAYMODE>> adapterModes_{};
};

// ============================================================================
// Device (IDirect3DDevice8)
// ============================================================================

class D3d8StateLockGuard final {
public:
  D3d8StateLockGuard(std::mutex& mutex, bool required,
                     const dxmt9::core::ThreadOwnershipToken& owner) noexcept
      : mutex_(mutex), required_(required) {
    (void)owner;
    DXMT9_ASSERT_OWNED_BY_OR_LOCKED(owner, required_);
    if (required_) mutex_.lock();
  }
  ~D3d8StateLockGuard() noexcept {
    if (required_) mutex_.unlock();
  }
  D3d8StateLockGuard(const D3d8StateLockGuard&) = delete;
  D3d8StateLockGuard& operator=(const D3d8StateLockGuard&) = delete;

private:
  std::mutex& mutex_;
  bool required_;
};

struct PreconvertedConstPatch {
  std::uint32_t address = 0u;
  std::uint32_t count = 0u;
  std::vector<float> floats;
};

struct VsEntry {
  d3d9::IDirect3DVertexDeclaration9* decl9 = nullptr;
  d3d9::IDirect3DVertexShader9* vs9 = nullptr;
  std::vector<DWORD> rawDecl;
  std::vector<DWORD> rawFunc;
  std::vector<PreconvertedConstPatch> consts;
};

struct PsEntry {
  d3d9::IDirect3DPixelShader9* ps9 = nullptr;
  std::vector<DWORD> rawFunc;
};

struct StateBlockEntry {
  d3d9::IDirect3DStateBlock9* sb9 = nullptr;
  D3d8StateBlockMask mask{};
  D3d8ShadowState snapshot{};
};

class D3D8Device : public IDirect3DDevice8 {
public:
  D3D8Device(D3D8Factory* factory, d3d9::IDirect3DDevice9* inner, DWORD behaviorFlags);
  ~D3D8Device();

  D3D8Device(const D3D8Device&) = delete;
  D3D8Device& operator=(const D3D8Device&) = delete;

  D3D8WrapperCache& wrapperCache() noexcept { return wrapperCache_; }
  d3d9::IDirect3DDevice9* inner9() const noexcept { return dev9_; }

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) noexcept override;
  ULONG STDMETHODCALLTYPE AddRef() noexcept override;
  ULONG STDMETHODCALLTYPE Release() noexcept override;

  HRESULT STDMETHODCALLTYPE TestCooperativeLevel() noexcept override;
  UINT STDMETHODCALLTYPE GetAvailableTextureMem() noexcept override;
  HRESULT STDMETHODCALLTYPE ResourceManagerDiscardBytes(DWORD bytes) noexcept override;
  HRESULT STDMETHODCALLTYPE GetDirect3D(IDirect3D8** ppD3D8) noexcept override;
  HRESULT STDMETHODCALLTYPE GetDeviceCaps(D3DCAPS8* pCaps) noexcept override;
  HRESULT STDMETHODCALLTYPE GetDisplayMode(D3DDISPLAYMODE* pMode) noexcept override;
  HRESULT STDMETHODCALLTYPE
  GetCreationParameters(D3DDEVICE_CREATION_PARAMETERS* pParams) noexcept override;
  HRESULT STDMETHODCALLTYPE SetCursorProperties(UINT xHot, UINT yHot,
                                                IDirect3DSurface8* pCursorBitmap) noexcept override;
  void STDMETHODCALLTYPE SetCursorPosition(UINT xScreen, UINT yScreen,
                                           DWORD flags) noexcept override;
  WINBOOL STDMETHODCALLTYPE ShowCursor(WINBOOL bShow) noexcept override;
  HRESULT STDMETHODCALLTYPE CreateAdditionalSwapChain(D3DPRESENT_PARAMETERS* pPP,
                                                      IDirect3DSwapChain8** ppSC) noexcept override;
  HRESULT STDMETHODCALLTYPE Reset(D3DPRESENT_PARAMETERS* pPP) noexcept override;
  HRESULT STDMETHODCALLTYPE Present(const RECT* pSrc, const RECT* pDst, HWND hWnd,
                                    const RGNDATA* pDirty) noexcept override;
  HRESULT STDMETHODCALLTYPE GetBackBuffer(UINT backBuffer, D3DBACKBUFFER_TYPE type,
                                          IDirect3DSurface8** ppBackBuffer) noexcept override;
  HRESULT STDMETHODCALLTYPE GetRasterStatus(D3DRASTER_STATUS* pStatus) noexcept override;
  void STDMETHODCALLTYPE SetGammaRamp(DWORD flags, const D3DGAMMARAMP* pRamp) noexcept override;
  void STDMETHODCALLTYPE GetGammaRamp(D3DGAMMARAMP* pRamp) noexcept override;
  HRESULT STDMETHODCALLTYPE CreateTexture(UINT width, UINT height, UINT levels, DWORD usage,
                                          D3DFORMAT fmt, D3DPOOL pool,
                                          IDirect3DTexture8** ppTex) noexcept override;
  HRESULT STDMETHODCALLTYPE CreateVolumeTexture(UINT width, UINT height, UINT depth, UINT levels,
                                                DWORD usage, D3DFORMAT fmt, D3DPOOL pool,
                                                IDirect3DVolumeTexture8** ppTex) noexcept override;
  HRESULT STDMETHODCALLTYPE CreateCubeTexture(UINT edgeLen, UINT levels, DWORD usage, D3DFORMAT fmt,
                                              D3DPOOL pool,
                                              IDirect3DCubeTexture8** ppTex) noexcept override;
  HRESULT STDMETHODCALLTYPE CreateVertexBuffer(UINT len, DWORD usage, DWORD fvf, D3DPOOL pool,
                                               IDirect3DVertexBuffer8** ppVB) noexcept override;
  HRESULT STDMETHODCALLTYPE CreateIndexBuffer(UINT len, DWORD usage, D3DFORMAT fmt, D3DPOOL pool,
                                              IDirect3DIndexBuffer8** ppIB) noexcept override;
  HRESULT STDMETHODCALLTYPE CreateRenderTarget(UINT width, UINT height, D3DFORMAT fmt,
                                               D3DMULTISAMPLE_TYPE ms, WINBOOL lockable,
                                               IDirect3DSurface8** ppSurf) noexcept override;
  HRESULT STDMETHODCALLTYPE CreateDepthStencilSurface(UINT width, UINT height, D3DFORMAT fmt,
                                                      D3DMULTISAMPLE_TYPE ms,
                                                      IDirect3DSurface8** ppSurf) noexcept override;
  HRESULT STDMETHODCALLTYPE CreateImageSurface(UINT width, UINT height, D3DFORMAT fmt,
                                               IDirect3DSurface8** ppSurf) noexcept override;
  HRESULT STDMETHODCALLTYPE CopyRects(IDirect3DSurface8* pSrc, const RECT* pSrcRects, UINT cRects,
                                      IDirect3DSurface8* pDst,
                                      const POINT* pDstPts) noexcept override;
  HRESULT STDMETHODCALLTYPE UpdateTexture(IDirect3DBaseTexture8* pSrc,
                                          IDirect3DBaseTexture8* pDst) noexcept override;
  HRESULT STDMETHODCALLTYPE GetFrontBuffer(IDirect3DSurface8* pDst) noexcept override;
  HRESULT STDMETHODCALLTYPE SetRenderTarget(IDirect3DSurface8* pRT,
                                            IDirect3DSurface8* pDS) noexcept override;
  HRESULT STDMETHODCALLTYPE GetRenderTarget(IDirect3DSurface8** ppRT) noexcept override;
  HRESULT STDMETHODCALLTYPE GetDepthStencilSurface(IDirect3DSurface8** ppDS) noexcept override;
  HRESULT STDMETHODCALLTYPE BeginScene() noexcept override;
  HRESULT STDMETHODCALLTYPE EndScene() noexcept override;
  HRESULT STDMETHODCALLTYPE Clear(DWORD count, const D3DRECT* pRects, DWORD flags, D3DCOLOR color,
                                  float z, DWORD stencil) noexcept override;
  HRESULT STDMETHODCALLTYPE SetTransform(D3DTRANSFORMSTATETYPE state,
                                         const D3DMATRIX* pMatrix) noexcept override;
  HRESULT STDMETHODCALLTYPE GetTransform(D3DTRANSFORMSTATETYPE state,
                                         D3DMATRIX* pMatrix) noexcept override;
  HRESULT STDMETHODCALLTYPE MultiplyTransform(D3DTRANSFORMSTATETYPE state,
                                              const D3DMATRIX* pMatrix) noexcept override;
  HRESULT STDMETHODCALLTYPE SetViewport(const D3DVIEWPORT8* pVP) noexcept override;
  HRESULT STDMETHODCALLTYPE GetViewport(D3DVIEWPORT8* pVP) noexcept override;
  HRESULT STDMETHODCALLTYPE SetMaterial(const D3DMATERIAL8* pMat) noexcept override;
  HRESULT STDMETHODCALLTYPE GetMaterial(D3DMATERIAL8* pMat) noexcept override;
  HRESULT STDMETHODCALLTYPE SetLight(DWORD index, const D3DLIGHT8* pLight) noexcept override;
  HRESULT STDMETHODCALLTYPE GetLight(DWORD index, D3DLIGHT8* pLight) noexcept override;
  HRESULT STDMETHODCALLTYPE LightEnable(DWORD index, WINBOOL enable) noexcept override;
  HRESULT STDMETHODCALLTYPE GetLightEnable(DWORD index, WINBOOL* pEnable) noexcept override;
  HRESULT STDMETHODCALLTYPE SetClipPlane(DWORD index, const float* pPlane) noexcept override;
  HRESULT STDMETHODCALLTYPE GetClipPlane(DWORD index, float* pPlane) noexcept override;
  HRESULT STDMETHODCALLTYPE SetRenderState(D3DRENDERSTATETYPE state, DWORD value) noexcept override;
  HRESULT STDMETHODCALLTYPE GetRenderState(D3DRENDERSTATETYPE state,
                                           DWORD* pValue) noexcept override;
  HRESULT STDMETHODCALLTYPE BeginStateBlock() noexcept override;
  HRESULT STDMETHODCALLTYPE EndStateBlock(DWORD* pToken) noexcept override;
  HRESULT STDMETHODCALLTYPE ApplyStateBlock(DWORD token) noexcept override;
  HRESULT STDMETHODCALLTYPE CaptureStateBlock(DWORD token) noexcept override;
  HRESULT STDMETHODCALLTYPE DeleteStateBlock(DWORD token) noexcept override;
  HRESULT STDMETHODCALLTYPE CreateStateBlock(D3DSTATEBLOCKTYPE type,
                                             DWORD* pToken) noexcept override;
  HRESULT STDMETHODCALLTYPE SetClipStatus(const D3DCLIPSTATUS8* pCS) noexcept override;
  HRESULT STDMETHODCALLTYPE GetClipStatus(D3DCLIPSTATUS8* pCS) noexcept override;
  HRESULT STDMETHODCALLTYPE GetTexture(DWORD stage,
                                       IDirect3DBaseTexture8** ppTex) noexcept override;
  HRESULT STDMETHODCALLTYPE SetTexture(DWORD stage, IDirect3DBaseTexture8* pTex) noexcept override;
  HRESULT STDMETHODCALLTYPE GetTextureStageState(DWORD stage, D3DTEXTURESTAGESTATETYPE type,
                                                 DWORD* pValue) noexcept override;
  HRESULT STDMETHODCALLTYPE SetTextureStageState(DWORD stage, D3DTEXTURESTAGESTATETYPE type,
                                                 DWORD value) noexcept override;
  HRESULT STDMETHODCALLTYPE ValidateDevice(DWORD* pNumPasses) noexcept override;
  HRESULT STDMETHODCALLTYPE GetInfo(DWORD devInfoID, void* pStruct, DWORD size) noexcept override;
  HRESULT STDMETHODCALLTYPE SetPaletteEntries(UINT paletteIdx,
                                              const PALETTEENTRY* pEntries) noexcept override;
  HRESULT STDMETHODCALLTYPE GetPaletteEntries(UINT paletteIdx,
                                              PALETTEENTRY* pEntries) noexcept override;
  HRESULT STDMETHODCALLTYPE SetCurrentTexturePalette(UINT paletteIdx) noexcept override;
  HRESULT STDMETHODCALLTYPE GetCurrentTexturePalette(UINT* pPaletteIdx) noexcept override;
  HRESULT STDMETHODCALLTYPE DrawPrimitive(D3DPRIMITIVETYPE primType, UINT startVtx,
                                          UINT primCount) noexcept override;
  HRESULT STDMETHODCALLTYPE DrawIndexedPrimitive(D3DPRIMITIVETYPE primType, UINT minIndex,
                                                 UINT numVerts, UINT startIndex,
                                                 UINT primCount) noexcept override;
  HRESULT STDMETHODCALLTYPE DrawPrimitiveUP(D3DPRIMITIVETYPE primType, UINT primCount,
                                            const void* pData, UINT stride) noexcept override;
  HRESULT STDMETHODCALLTYPE DrawIndexedPrimitiveUP(D3DPRIMITIVETYPE primType, UINT minVtxIdx,
                                                   UINT vtxCount, UINT primCount,
                                                   const void* pIdxData, D3DFORMAT idxFmt,
                                                   const void* pVtxData,
                                                   UINT stride) noexcept override;
  HRESULT STDMETHODCALLTYPE ProcessVertices(UINT srcStart, UINT dstIdx, UINT vtxCount,
                                            IDirect3DVertexBuffer8* pDstBuf,
                                            DWORD flags) noexcept override;
  HRESULT STDMETHODCALLTYPE CreateVertexShader(const DWORD* pDecl, const DWORD* pFunc,
                                               DWORD* pHandle, DWORD usage) noexcept override;
  HRESULT STDMETHODCALLTYPE SetVertexShader(DWORD handle) noexcept override;
  HRESULT STDMETHODCALLTYPE GetVertexShader(DWORD* pHandle) noexcept override;
  HRESULT STDMETHODCALLTYPE DeleteVertexShader(DWORD handle) noexcept override;
  HRESULT STDMETHODCALLTYPE SetVertexShaderConstant(DWORD reg, const void* pData,
                                                    DWORD count) noexcept override;
  HRESULT STDMETHODCALLTYPE GetVertexShaderConstant(DWORD reg, void* pData,
                                                    DWORD count) noexcept override;
  HRESULT STDMETHODCALLTYPE GetVertexShaderDeclaration(DWORD handle, void* pData,
                                                       DWORD* pSize) noexcept override;
  HRESULT STDMETHODCALLTYPE GetVertexShaderFunction(DWORD handle, void* pData,
                                                    DWORD* pSize) noexcept override;
  HRESULT STDMETHODCALLTYPE SetStreamSource(UINT stream, IDirect3DVertexBuffer8* pVB,
                                            UINT stride) noexcept override;
  HRESULT STDMETHODCALLTYPE GetStreamSource(UINT stream, IDirect3DVertexBuffer8** ppVB,
                                            UINT* pStride) noexcept override;
  HRESULT STDMETHODCALLTYPE SetIndices(IDirect3DIndexBuffer8* pIB,
                                       UINT baseVtxIdx) noexcept override;
  HRESULT STDMETHODCALLTYPE GetIndices(IDirect3DIndexBuffer8** ppIB,
                                       UINT* pBaseVtxIdx) noexcept override;
  HRESULT STDMETHODCALLTYPE CreatePixelShader(const DWORD* pFunc, DWORD* pHandle) noexcept override;
  HRESULT STDMETHODCALLTYPE SetPixelShader(DWORD handle) noexcept override;
  HRESULT STDMETHODCALLTYPE GetPixelShader(DWORD* pHandle) noexcept override;
  HRESULT STDMETHODCALLTYPE DeletePixelShader(DWORD handle) noexcept override;
  HRESULT STDMETHODCALLTYPE SetPixelShaderConstant(DWORD reg, const void* pData,
                                                   DWORD count) noexcept override;
  HRESULT STDMETHODCALLTYPE GetPixelShaderConstant(DWORD reg, void* pData,
                                                   DWORD count) noexcept override;
  HRESULT STDMETHODCALLTYPE GetPixelShaderFunction(DWORD handle, void* pData,
                                                   DWORD* pSize) noexcept override;
  HRESULT STDMETHODCALLTYPE DrawRectPatch(UINT handle, const float* pSegs,
                                          const D3DRECTPATCH_INFO* pInfo) noexcept override;
  HRESULT STDMETHODCALLTYPE DrawTriPatch(UINT handle, const float* pSegs,
                                         const D3DTRIPATCH_INFO* pInfo) noexcept override;
  HRESULT STDMETHODCALLTYPE DeletePatch(UINT handle) noexcept override;

protected:
  VsEntry* findVsEntry(DWORD handle) noexcept;
  const VsEntry* findVsEntry(DWORD handle) const noexcept;
  PsEntry* findPsEntry(DWORD handle) noexcept;
  const PsEntry* findPsEntry(DWORD handle) const noexcept;
  StateBlockEntry* findSbEntry(DWORD token) noexcept;
  const StateBlockEntry* findSbEntry(DWORD token) const noexcept;
  void applyShadowDelta(const D3d8StateBlockMask& mask, const D3d8ShadowState& snap);
  void captureShadowDelta(const D3d8StateBlockMask& mask, D3d8ShadowState& outSnap) const;
  [[gnu::cold]] [[gnu::noinline]] void replayConstPatches(
      const std::vector<PreconvertedConstPatch>& consts) noexcept;
  [[gnu::cold]] [[gnu::noinline]] HRESULT setRenderStateSpecialSlow(D3DRENDERSTATETYPE state,
                                                                    DWORD value) noexcept;
  [[gnu::cold]] [[gnu::noinline]] HRESULT getRenderStateSpecialSlow(D3DRENDERSTATETYPE state,
                                                                    DWORD* pValue) noexcept;
  [[gnu::cold]] [[gnu::noinline]] HRESULT setRenderStateSpecialStSlow(D3DRENDERSTATETYPE state,
                                                                      DWORD value) noexcept;
  [[gnu::cold]] [[gnu::noinline]] HRESULT getRenderStateSpecialStSlow(D3DRENDERSTATETYPE state,
                                                                      DWORD* pValue) noexcept;
  [[gnu::cold]] [[gnu::noinline]] HRESULT drawIndexedPrimitiveMtSlow(D3DPRIMITIVETYPE primType,
                                                                     UINT minIndex, UINT numVerts,
                                                                     UINT startIndex,
                                                                     UINT primCount) noexcept;
  [[gnu::cold]] [[gnu::noinline]] HRESULT setIndicesMtSlow(IDirect3DIndexBuffer8* pIB,
                                                           UINT baseVtxIdx) noexcept;
  [[gnu::cold]] [[gnu::noinline]] HRESULT setVertexShaderMtSlow(DWORD handle) noexcept;
  [[gnu::cold]] [[gnu::noinline]] HRESULT getVertexShaderMtSlow(DWORD* pHandle) noexcept;
  [[gnu::cold]] [[gnu::noinline]] HRESULT setPixelShaderMtSlow(DWORD handle) noexcept;
  [[gnu::cold]] [[gnu::noinline]] HRESULT getPixelShaderMtSlow(DWORD* pHandle) noexcept;
  [[gnu::cold]] [[gnu::noinline]] HRESULT beginStateBlockMtSlow() noexcept;
  [[gnu::cold]] [[gnu::noinline]] HRESULT endStateBlockMtSlow(DWORD* pToken) noexcept;
  [[gnu::cold]] [[gnu::noinline]] HRESULT createStateBlockMtSlow(D3DSTATEBLOCKTYPE type,
                                                                 DWORD* pToken) noexcept;
  [[gnu::cold]] [[gnu::noinline]] HRESULT deleteStateBlockMtSlow(DWORD token) noexcept;
  [[gnu::cold]] [[gnu::noinline]] HRESULT applyStateBlockMtSlow(DWORD token) noexcept;
  [[gnu::cold]] [[gnu::noinline]] HRESULT captureStateBlockMtSlow(DWORD token) noexcept;
  void assertStateThreadConfined() const noexcept {
    DXMT9_ASSERT_OWNED_BY_OR_LOCKED(stateOwnership_, stateLockRequired_);
  }
  void releasePinnedSurfaces() noexcept;

  std::atomic<ULONG> refCount_{1u};
  D3D8Factory* factory_ = nullptr;
  d3d9::IDirect3DDevice9* dev9_ = nullptr;
  dxmt9::d3d9::pe::IDxmt9InternalD3D9Device* fast9_ = nullptr;
  DWORD behaviorFlags_ = 0u;
  bool stateLockRequired_ = false;
  bool vsShadowSynced_ = false;
  bool psShadowSynced_ = false;
  bool rtChangedSinceReset_ = false;
  bool dsChangedSinceReset_ = false;
  [[no_unique_address]] dxmt9::core::ThreadOwnershipToken stateOwnership_{};

  D3D8WrapperCache wrapperCache_{};
  std::vector<D3D8Surface*> pinnedSurfaces_{};
  std::mutex stateMutex_{};
  D3d8ShadowState shadow_{};
  bool recordingStateBlock_ = false;
  D3d8StateBlockMask recordingMask_{};
  D3d8ShadowState recordingValues_{};

  std::uint32_t nextVsSlot_ = 0u;
  std::uint32_t nextPsToken_ = 1u;
  std::uint32_t nextSbToken_ = 1u;
  std::vector<std::optional<VsEntry>> vsTable_{};
  std::vector<std::optional<PsEntry>> psTable_{};
  std::vector<std::optional<StateBlockEntry>> sbTable_{};
};

D3D8Device* createD3D8Device(D3D8Factory* factory, d3d9::IDirect3DDevice9* inner,
                             DWORD behaviorFlags) noexcept;

// ============================================================================
// Canonical Wrapper Cache Helpers (`d3d8_resources.cpp`)
// ============================================================================

IDirect3DSurface8* wrapSurface(D3D8Device* device, d3d9::IDirect3DSurface9* inner9);
IDirect3DSurface8* wrapPinnedSurface(D3D8Device* device, std::vector<D3D8Surface*>& pinList,
                                     d3d9::IDirect3DSurface9* inner9);
void releasePinnedSurfaceList(D3D8Device* device, std::vector<D3D8Surface*>& pinList) noexcept;
IDirect3DSurface8* wrapTextureSubSurface(D3D8Device* device, IDirect3DBaseTexture8* parentTex8,
                                         std::vector<D3D8Surface*>& ownedLevels,
                                         d3d9::IDirect3DSurface9* inner9);
void releaseTextureSubSurfaces(D3D8Device* device, std::vector<D3D8Surface*>& ownedLevels) noexcept;
IDirect3DVolume8* wrapVolume(D3D8Device* device, d3d9::IDirect3DVolume9* inner9);
IDirect3DVolume8* wrapTextureSubVolume(D3D8Device* device, IDirect3DBaseTexture8* parentTex8,
                                       std::vector<D3D8Volume*>& ownedLevels,
                                       d3d9::IDirect3DVolume9* inner9);
void releaseTextureSubVolumes(D3D8Device* device, std::vector<D3D8Volume*>& ownedLevels) noexcept;
IDirect3DTexture8* wrapTexture(D3D8Device* device, d3d9::IDirect3DTexture9* inner9);
IDirect3DCubeTexture8* wrapCubeTexture(D3D8Device* device, d3d9::IDirect3DCubeTexture9* inner9);
IDirect3DVolumeTexture8* wrapVolumeTexture(D3D8Device* device,
                                           d3d9::IDirect3DVolumeTexture9* inner9);
IDirect3DBaseTexture8* wrapBaseTexture(D3D8Device* device, d3d9::IDirect3DBaseTexture9* inner9);
IDirect3DVertexBuffer8* wrapVertexBuffer(D3D8Device* device, d3d9::IDirect3DVertexBuffer9* inner9);
IDirect3DIndexBuffer8* wrapIndexBuffer(D3D8Device* device, d3d9::IDirect3DIndexBuffer9* inner9);
IDirect3DSurface8* adoptSurface(D3D8Device* device, d3d9::IDirect3DSurface9* inner9);
IDirect3DTexture8* adoptTexture(D3D8Device* device, d3d9::IDirect3DTexture9* inner9);
IDirect3DCubeTexture8* adoptCubeTexture(D3D8Device* device, d3d9::IDirect3DCubeTexture9* inner9);
IDirect3DVolumeTexture8* adoptVolumeTexture(D3D8Device* device,
                                            d3d9::IDirect3DVolumeTexture9* inner9);
IDirect3DVertexBuffer8* adoptVertexBuffer(D3D8Device* device, d3d9::IDirect3DVertexBuffer9* inner9);
IDirect3DIndexBuffer8* adoptIndexBuffer(D3D8Device* device, d3d9::IDirect3DIndexBuffer9* inner9);

IDirect3DSwapChain8* createSwapChainWrapper(D3D8Device* device, d3d9::IDirect3DSwapChain9* inner9);

d3d9::IDirect3DSurface9* unwrapSurface(IDirect3DSurface8* surf8);
d3d9::IDirect3DBaseTexture9* unwrapBaseTexture(IDirect3DBaseTexture8* tex8);
d3d9::IDirect3DVertexBuffer9* unwrapVertexBuffer(IDirect3DVertexBuffer8* vb8);
d3d9::IDirect3DIndexBuffer9* unwrapIndexBuffer(IDirect3DIndexBuffer8* ib8);

}  // namespace dxmt9::d3d8
