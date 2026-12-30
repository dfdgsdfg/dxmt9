#include "pe/device/d3d9_pe_device_impl.hpp"

HRESULT D3D9PeStateBlockContext::FlushPeRecorderForChild() noexcept {
  return device ? device->FlushPeRecorderForChild() : S_OK;
}
bool D3D9PeStateBlockContext::IsStateBlockRecordingForChild() const noexcept {
  return device && device->IsStateBlockRecordingForChild();
}
bool D3D9PeStateBlockContext::RecorderLockRequiredForChild() const noexcept {
  return device && device->recorderState_.recorderLockRequired;
}
void D3D9PeStateBlockContext::LockRecorderForChild() noexcept {
  if (device) device->LockRecorderForChild();
}
void D3D9PeStateBlockContext::UnlockRecorderForChild() noexcept {
  if (device) device->UnlockRecorderForChild();
}
bool D3D9PeStateBlockContext::IsStateBlockRecorderPoisonedForChild() const noexcept {
  return device && device->IsStateBlockRecorderPoisonedForChild();
}
bool D3D9PeStateBlockContext::IsChunkRecorderEnabledForChild() const noexcept {
  return device && device->IsChunkRecorderEnabledForChild();
}
HRESULT D3D9PeStateBlockContext::EnsureStateBlockApplyCapacityForChild(
    const D3D9StateBlockShadow& shadow) noexcept {
  return device ? device->EnsureStateBlockApplyCapacityForChild(shadow) : S_OK;
}
HRESULT D3D9PeStateBlockContext::PrepareStateBlockApplyForChild(
    const D3D9StateBlockShadow& shadow) noexcept {
  return device ? device->PrepareStateBlockApplyForChild(shadow) : E_FAIL;
}
HRESULT D3D9PeStateBlockContext::CommitStateBlockApplyForChild(
    const D3D9StateBlockShadow& shadow, StateBlockCaptureDisposition disposition) noexcept {
  return device ? device->CommitStateBlockApplyForChild(shadow, disposition) : S_OK;
}
void D3D9PeStateBlockContext::DiscardPreparedStateBlockApplyForChild() noexcept {
  if (device) device->DiscardPreparedStateBlockApplyForChild();
}
void D3D9PeStateBlockContext::PoisonStateBlockRecorderForChild() noexcept {
  if (device) device->PoisonStateBlockRecorderForChild();
}
HRESULT D3D9PeStateBlockContext::CaptureStateBlockShadowForChild(
    D3D9StateBlockShadow& out, StateBlockCaptureDisposition disposition) noexcept {
  return device ? device->CaptureStateBlockShadowForChild(out, disposition) : E_FAIL;
}

bool D3D9PeBufferContext::RecorderLockRequiredForChild() const noexcept {
  return device && device->recorderState_.recorderLockRequired;
}
void D3D9PeBufferContext::LockRecorderForChild() noexcept {
  if (device) device->LockRecorderForChild();
}
void D3D9PeBufferContext::UnlockRecorderForChild() noexcept {
  if (device) device->UnlockRecorderForChild();
}
HRESULT D3D9PeBufferContext::FlushPeRecorderForChild() noexcept {
  return device ? device->FlushPeRecorderForChild() : S_OK;
}

HRESULT D3D9PeBufferContext::FlushPeRecorderForBufferHazardForChild(
    const dxmt9::d3d9::pe::BufferRef& buffer) noexcept {
  return device ? device->FlushPeRecorderForBufferHazardForChild(buffer) : S_OK;
}
bool D3D9PeBufferContext::CanUseStagedDynamicUploadForChild(std::uint32_t size) noexcept {
  return device && device->CanUseStagedDynamicUploadForChild(size);
}
bool D3D9PeBufferContext::TryAcquireStagedDynamicForChild(const dxmt9::d3d9::pe::BufferRef& buffer,
                                                          std::uint32_t dstOffset,
                                                          std::uint32_t size, bool isDiscard,
                                                          void** outPtr,
                                                          std::uint32_t& outSrcOffset) noexcept {
  return device && device->TryAcquireStagedDynamicForChild(buffer, dstOffset, size, isDiscard,
                                                           outPtr, outSrcOffset);
}
bool D3D9PeBufferContext::TryUploadStagedDynamicForChild(const dxmt9::d3d9::pe::BufferRef& buffer,
                                                         std::uint32_t dstOffset,
                                                         std::uint32_t size, const void* srcData,
                                                         bool isDiscard) noexcept {
  return device &&
         device->TryUploadStagedDynamicForChild(buffer, dstOffset, size, srcData, isDiscard);
}
HRESULT D3D9PeBufferContext::CommitStagedDynamicForChild(const dxmt9::d3d9::pe::BufferRef& buffer,
                                                         std::uint32_t dstOffset,
                                                         std::uint32_t srcOffset,
                                                         std::uint32_t size,
                                                         bool isDiscard) noexcept {
  return device ? device->CommitStagedDynamicForChild(buffer, dstOffset, srcOffset, size, isDiscard)
                : D3DERR_DEVICELOST;
}
bool D3D9PeBufferContext::QueryDirectRingCommandSeqsForChild(
    const dxmt9::d3d9::pe::BufferRef& buffer,
    dxmt9::d3d9::pe::DirectRingClockSnapshot& outClock) noexcept {
  return device && device->QueryDirectRingCommandSeqsForChild(buffer, outClock);
}
HRESULT D3D9PeBufferContext::CommitDirectSlabSwitchForChild(
    const dxmt9::d3d9::pe::BufferRef& buffer, std::uint32_t slabIndex,
    std::uint64_t* outSwitchChunkSeq) noexcept {
  return device ? device->CommitDirectSlabSwitchForChild(buffer, slabIndex, outSwitchChunkSeq)
                : D3DERR_DEVICELOST;
}
HRESULT D3D9PeBufferContext::FlushStagedBufferUploadsIfPendingForChild() noexcept {
  return device ? device->FlushStagedBufferUploadsIfPendingForChild() : S_OK;
}
void D3D9PeBufferContext::AbortStagedDynamicForChild() noexcept {
  if (device) device->AbortPeTextureUmaUploadForChild();
}
void D3D9PeBufferContext::AddDefaultPoolResourceRefForChild() noexcept {
  if (device) device->AddDefaultPoolResourceRefForChild();
}
void D3D9PeBufferContext::ReleaseDefaultPoolResourceRefForChild() noexcept {
  if (device) device->ReleaseDefaultPoolResourceRefForChild();
}
void D3D9PeBufferContext::ReleaseUnixHandleDeferredForChild(std::uint32_t kind,
                                                            void* ptr) noexcept {
  if (device) {
    device->ReleaseUnixHandleDeferredForChild(kind, ptr);
  } else {
    peReleaseUnixHandleNow(kind, ptr);
  }
}

bool D3D9PeSurfaceTextureContext::RecorderLockRequiredForChild() const noexcept {
  return device && device->recorderState_.recorderLockRequired;
}
void D3D9PeSurfaceTextureContext::LockRecorderForChild() noexcept {
  if (device) device->LockRecorderForChild();
}
void D3D9PeSurfaceTextureContext::UnlockRecorderForChild() noexcept {
  if (device) device->UnlockRecorderForChild();
}
HRESULT D3D9PeSurfaceTextureContext::FlushPeRecorderForChild() noexcept {
  return device ? device->FlushPeRecorderForChild() : S_OK;
}
HRESULT D3D9PeSurfaceTextureContext::FlushPeRecorderForTextureHazardForChild(
    const dxmt9::d3d9::pe::TextureRef& texture) noexcept {
  return device ? device->FlushPeRecorderForTextureHazardForChild(texture) : S_OK;
}
HRESULT D3D9PeSurfaceTextureContext::FlushPeRecorderForSurfaceHazardForChild(
    const dxmt9::d3d9::pe::SurfaceRef& surface,
    const dxmt9::d3d9::pe::TextureRef& ownerTexture) noexcept {
  return device ? device->FlushPeRecorderForSurfaceHazardForChild(surface, ownerTexture) : S_OK;
}
bool D3D9PeSurfaceTextureContext::TryAcquirePeTextureUmaUploadForChild(
    std::uint32_t byteSize, void** outPtr, std::uint32_t& outRingOffset) noexcept {
  return device && device->TryAcquirePeTextureUmaUploadForChild(byteSize, outPtr, outRingOffset);
}
HRESULT D3D9PeSurfaceTextureContext::CommitPeTextureUmaUploadForChild(
    const dxmt9::d3d9::pe::TextureRef& texture, std::uint32_t subresource, std::uint32_t width,
    std::uint32_t height, std::uint32_t rowPitch, std::uint32_t ringOffset,
    std::uint32_t byteSize) noexcept {
  return device ? device->CommitPeTextureUmaUploadForChild(texture, subresource, width, height,
                                                           rowPitch, ringOffset, byteSize)
                : D3DERR_INVALIDCALL;
}
void D3D9PeSurfaceTextureContext::AbortPeTextureUmaUploadForChild() noexcept {
  if (device) device->AbortPeTextureUmaUploadForChild();
}
std::uint64_t D3D9PeSurfaceTextureContext::CurrentSharedCommandProducerSeqForChild()
    const noexcept {
  return device ? device->CurrentSharedCommandProducerSeqForChild() : 0u;
}
std::uint64_t D3D9PeSurfaceTextureContext::CompletedSharedCommandSeqForChild() const noexcept {
  return device ? device->CompletedSharedCommandSeqForChild() : 0u;
}

void D3D9PeSurfaceTextureContext::AddDefaultPoolResourceRefForChild() noexcept {
  if (device) device->AddDefaultPoolResourceRefForChild();
}
void D3D9PeSurfaceTextureContext::ReleaseDefaultPoolResourceRefForChild() noexcept {
  if (device) device->ReleaseDefaultPoolResourceRefForChild();
}
void D3D9PeSurfaceTextureContext::ReleaseVidmemBytesForChild(std::uint64_t bytes) noexcept {
  if (device) device->ReleaseVidmemBytesForChild(bytes);
}
void D3D9PeSurfaceTextureContext::ReleaseUnixHandleDeferredForChild(std::uint32_t kind,
                                                                    void* ptr) noexcept {
  if (device) {
    device->ReleaseUnixHandleDeferredForChild(kind, ptr);
  } else {
    peReleaseUnixHandleNow(kind, ptr);
  }
}

bool D3D9PeQueryContext::RecorderLockRequiredForChild() const noexcept {
  return device && device->recorderState_.recorderLockRequired;
}

void D3D9PeQueryContext::LockRecorderForChild() noexcept {
  if (device) device->LockRecorderForChild();
}

void D3D9PeQueryContext::UnlockRecorderForChild() noexcept {
  if (device) device->UnlockRecorderForChild();
}

HRESULT D3D9PeQueryContext::FlushPeRecorderForChild() noexcept {
  return device ? device->FlushPeRecorderForChild() : S_OK;
}

bool D3D9PeQueryContext::IsChunkRecorderEnabledForChild() const noexcept {
  return device && device->IsChunkRecorderEnabledForChild();
}

bool D3D9PeQueryContext::PendingChunkReferencesQueryForChild(
    const dxmt9::d3d9::pe::QueryRef& query) noexcept {
  return device && device->PendingChunkReferencesQueryForChild(query);
}

const D9CSharedQueueProgress* D3D9PeQueryContext::SharedQueueProgressForChild() const noexcept {
  return device ? device->SharedQueueProgressForChild() : nullptr;
}

bool D3D9PeQueryContext::RequestSharedRingFlushForChild() noexcept {
  return device && device->RequestSharedRingFlushForChild();
}

bool D3D9PeQueryContext::RequestSharedRingFlushForQueryForChild() noexcept {
  return device && device->RequestSharedRingFlushForQueryForChild();
}

HRESULT D3D9PeQueryContext::TryPrePublishPendingChunkForQueryForChild() noexcept {
  return device ? device->TryPrePublishPendingChunkForQueryForChild() : S_OK;
}

HRESULT D3D9PeQueryContext::TryHintOcclusionForChild(const dxmt9::d3d9::pe::QueryRef& query,
                                                     std::uint32_t issueEpoch) noexcept {
  return device ? device->TryHintOcclusionForChild(query, issueEpoch) : S_FALSE;
}

HRESULT D3D9PeQueryContext::AppendQueryIssueForChild(std::uint32_t flags,
                                                     const dxmt9::d3d9::pe::QueryRef& query,
                                                     bool occlusion) noexcept {
  return device ? device->AppendQueryIssueForChild(flags, query, occlusion) : E_FAIL;
}
void D3D9PeQueryContext::ReleaseUnixHandleDeferredForChild(std::uint32_t kind, void* ptr) noexcept {
  if (device) {
    device->ReleaseUnixHandleDeferredForChild(kind, ptr);
  } else {
    peReleaseUnixHandleNow(kind, ptr);
  }
}

HRESULT D3D9PePresentationContext::FlushPeRecorderForChild() noexcept {
  return device ? device->FlushPeRecorderForChild() : S_OK;
}
bool D3D9PePresentationContext::RecorderLockRequiredForChild() const noexcept {
  return device && device->recorderState_.recorderLockRequired;
}
void D3D9PePresentationContext::LockRecorderForChild() noexcept {
  if (device) device->LockRecorderForChild();
}
void D3D9PePresentationContext::UnlockRecorderForChild() noexcept {
  if (device) device->UnlockRecorderForChild();
}
D3D9PeSurfaceTextureContext* D3D9PePresentationContext::surfaceTextureContextForChild() noexcept {
  return device ? device->surfaceTextureContext() : nullptr;
}
HRESULT D3D9PePresentationContext::PresentPrimarySwapChainForChild(const RECT* src, const RECT* dst,
                                                                   HWND wnd, const RGNDATA* dirty,
                                                                   DWORD flags) noexcept {
  return device ? device->presentRecordedChunkLocked(src, dst, wnd, dirty, flags) : E_FAIL;
}
HRESULT D3D9PePresentationContext::PresentSwapChainForChild(IDirect3DSurface9* backBuffer,
                                                            const RECT* src, const RECT* dst,
                                                            HWND wnd, const RGNDATA* dirty,
                                                            DWORD flags) noexcept {
  return device ? device->presentRecordedChunkLocked(src, dst, wnd, dirty, flags, backBuffer)
                : E_FAIL;
}
void D3D9PePresentationContext::QueryPrimaryPresentStatsForChild(UINT& countOut,
                                                                 LARGE_INTEGER& qpcOut) noexcept {
  if (device) {
    device->queryPrimaryPresentStats(countOut, qpcOut);
  } else {
    countOut = 0u;
    qpcOut.QuadPart = 0;
  }
}

void D3D9PeShaderDeclarationContext::ReleaseUnixHandleDeferredForChild(std::uint32_t kind,
                                                                       void* ptr) noexcept {
  if (device) {
    device->ReleaseUnixHandleDeferredForChild(kind, ptr);
  } else {
    peReleaseUnixHandleNow(kind, ptr);
  }
}
