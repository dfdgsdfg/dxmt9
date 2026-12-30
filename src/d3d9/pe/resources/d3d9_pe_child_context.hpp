#pragma once

#include "pe/abi/d3d9_pe.hpp"
#include "pe/lifetime/d3d9_pe_wire_types.hpp"
#include "pe/state/d3d9_pe_state_shadow.hpp"

#include <cstddef>
#include <cstdint>
#include <span>
#include <type_traits>

class D3D9DeviceImpl;
class D3D9StateBlockShadow;

struct D3D9PeStateBlockContext {
  D3D9DeviceImpl* device = nullptr;
  HRESULT FlushPeRecorderForChild() noexcept;
  bool IsStateBlockRecordingForChild() const noexcept;
  bool RecorderLockRequiredForChild() const noexcept;
  void LockRecorderForChild() noexcept;
  void UnlockRecorderForChild() noexcept;
  bool IsStateBlockRecorderPoisonedForChild() const noexcept;
  bool IsChunkRecorderEnabledForChild() const noexcept;
  HRESULT EnsureStateBlockApplyCapacityForChild(const D3D9StateBlockShadow&) noexcept;
  HRESULT PrepareStateBlockApplyForChild(const D3D9StateBlockShadow&) noexcept;
  HRESULT CommitStateBlockApplyForChild(const D3D9StateBlockShadow&,
                                        StateBlockCaptureDisposition) noexcept;
  void DiscardPreparedStateBlockApplyForChild() noexcept;
  void PoisonStateBlockRecorderForChild() noexcept;
  HRESULT CaptureStateBlockShadowForChild(D3D9StateBlockShadow&,
                                          StateBlockCaptureDisposition) noexcept;
};

struct D3D9PeBufferContext {
  D3D9DeviceImpl* device = nullptr;
  bool RecorderLockRequiredForChild() const noexcept;
  void LockRecorderForChild() noexcept;
  void UnlockRecorderForChild() noexcept;
  HRESULT FlushPeRecorderForChild() noexcept;
  HRESULT FlushPeRecorderForBufferHazardForChild(const dxmt9::d3d9::pe::BufferRef&) noexcept;
  bool CanUseStagedDynamicUploadForChild(std::uint32_t size) noexcept;
  bool TryAcquireStagedDynamicForChild(const dxmt9::d3d9::pe::BufferRef& buffer,
                                       std::uint32_t dstOffset, std::uint32_t size, bool isDiscard,
                                       void** outPtr, std::uint32_t& outSrcOffset) noexcept;
  bool TryUploadStagedDynamicForChild(const dxmt9::d3d9::pe::BufferRef& buffer,
                                      std::uint32_t dstOffset, std::uint32_t size,
                                      const void* srcData, bool isDiscard) noexcept;
  HRESULT CommitStagedDynamicForChild(const dxmt9::d3d9::pe::BufferRef& buffer,
                                      std::uint32_t dstOffset, std::uint32_t srcOffset,
                                      std::uint32_t size, bool isDiscard) noexcept;
  void AbortStagedDynamicForChild() noexcept;
  bool QueryDirectRingCommandSeqsForChild(const dxmt9::d3d9::pe::BufferRef& buffer,
                                          std::uint64_t& outProducerSeq,
                                          std::uint64_t& outCompletedProducerSeq,
                                          bool& outOpenChunkReferencesBuffer,
                                          bool& outLastCommitUsedSharedRing) noexcept;
  HRESULT CommitDirectSlabSwitchForChild(const dxmt9::d3d9::pe::BufferRef& buffer,
                                         std::uint32_t slabIndex,
                                         std::uint64_t* outSwitchChunkSeq = nullptr) noexcept;
  HRESULT FlushStagedBufferUploadsIfPendingForChild() noexcept;
  void AddDefaultPoolResourceRefForChild() noexcept;
  void ReleaseDefaultPoolResourceRefForChild() noexcept;
  void ReleaseUnixHandleDeferredForChild(std::uint32_t kind, void* ptr) noexcept;
};

struct D3D9PeSurfaceTextureContext {
  D3D9DeviceImpl* device = nullptr;
  bool RecorderLockRequiredForChild() const noexcept;
  void LockRecorderForChild() noexcept;
  void UnlockRecorderForChild() noexcept;
  HRESULT FlushPeRecorderForChild() noexcept;
  HRESULT FlushPeRecorderForTextureHazardForChild(const dxmt9::d3d9::pe::TextureRef&) noexcept;
  HRESULT FlushPeRecorderForSurfaceHazardForChild(const dxmt9::d3d9::pe::SurfaceRef&,
                                                  const dxmt9::d3d9::pe::TextureRef&) noexcept;
  bool TryAcquirePeTextureUmaUploadForChild(std::uint32_t byteSize, void** outPtr,
                                            std::uint32_t& outRingOffset) noexcept;
  HRESULT CommitPeTextureUmaUploadForChild(const dxmt9::d3d9::pe::TextureRef& texture,
                                           std::uint32_t subresource, std::uint32_t width,
                                           std::uint32_t height, std::uint32_t rowPitch,
                                           std::uint32_t ringOffset,
                                           std::uint32_t byteSize) noexcept;
  void AbortPeTextureUmaUploadForChild() noexcept;
  std::uint64_t CurrentSharedCommandProducerSeqForChild() const noexcept;
  std::uint64_t CompletedSharedCommandSeqForChild() const noexcept;
  void AddDefaultPoolResourceRefForChild() noexcept;
  void ReleaseDefaultPoolResourceRefForChild() noexcept;
  void ReleaseVidmemBytesForChild(std::uint64_t bytes) noexcept;
  void ReleaseUnixHandleDeferredForChild(std::uint32_t kind, void* ptr) noexcept;
};

struct D3D9PeQueryContext {
  D3D9DeviceImpl* device = nullptr;
  bool RecorderLockRequiredForChild() const noexcept;
  void LockRecorderForChild() noexcept;
  void UnlockRecorderForChild() noexcept;
  HRESULT FlushPeRecorderForChild() noexcept;
  bool IsChunkRecorderEnabledForChild() const noexcept;
  bool PendingChunkReferencesQueryForChild(const dxmt9::d3d9::pe::QueryRef&) noexcept;
  const D9CSharedQueueProgress* SharedQueueProgressForChild() const noexcept;
  bool RequestSharedRingFlushForChild() noexcept;
  HRESULT TryHintOcclusionForChild(const dxmt9::d3d9::pe::QueryRef& query,
                                   std::uint32_t issueEpoch) noexcept;
  HRESULT AppendQueryIssueForChild(std::uint32_t, const dxmt9::d3d9::pe::QueryRef&,
                                   bool occlusion) noexcept;
  void ReleaseUnixHandleDeferredForChild(std::uint32_t kind, void* ptr) noexcept;
};

struct D3D9PePresentationContext {
  D3D9DeviceImpl* device = nullptr;
  HRESULT FlushPeRecorderForChild() noexcept;
  bool RecorderLockRequiredForChild() const noexcept;
  void LockRecorderForChild() noexcept;
  void UnlockRecorderForChild() noexcept;
  D3D9PeSurfaceTextureContext* surfaceTextureContextForChild() noexcept;
  HRESULT PresentPrimarySwapChainForChild(const RECT* src, const RECT* dst, HWND wnd,
                                          const RGNDATA* dirty, DWORD flags) noexcept;
  HRESULT PresentSwapChainForChild(IDirect3DSurface9* backBuffer, const RECT* src, const RECT* dst,
                                   HWND wnd, const RGNDATA* dirty, DWORD flags) noexcept;
  void QueryPrimaryPresentStatsForChild(UINT& countOut, LARGE_INTEGER& qpcOut) noexcept;
};

struct D3D9PeShaderDeclarationContext {
  D3D9DeviceImpl* device = nullptr;
  void ReleaseUnixHandleDeferredForChild(std::uint32_t kind, void* ptr) noexcept;
};

static_assert(std::is_standard_layout_v<D3D9PeStateBlockContext> &&
              sizeof(D3D9PeStateBlockContext) == sizeof(void*));
static_assert(std::is_standard_layout_v<D3D9PeBufferContext> &&
              sizeof(D3D9PeBufferContext) == sizeof(void*));
static_assert(std::is_standard_layout_v<D3D9PeSurfaceTextureContext> &&
              sizeof(D3D9PeSurfaceTextureContext) == sizeof(void*));
static_assert(std::is_standard_layout_v<D3D9PeQueryContext> &&
              sizeof(D3D9PeQueryContext) == sizeof(void*));
static_assert(std::is_standard_layout_v<D3D9PePresentationContext> &&
              sizeof(D3D9PePresentationContext) == sizeof(void*));
static_assert(std::is_standard_layout_v<D3D9PeShaderDeclarationContext> &&
              sizeof(D3D9PeShaderDeclarationContext) == sizeof(void*));
