#include "device_c_direct_queue.hpp"
#include "device_c_direct_wire_ingress.hpp"
#include "wire/d3d9_lock_flags.hpp"
#include "metal/dxmt9_device.hpp"
#include "metal/dxmt9_query_policy.hpp"

namespace dxmt9::d3d9 {
namespace {
constexpr std::uint32_t kD3DPoolDefault = 0;
constexpr std::uint32_t kD3DPoolManaged = 1;
constexpr std::uint32_t kD3DUsageDynamic = 0x00000200u;

}  // namespace

bool textureEligibleForInlineUnlockStaging(const D9CTexture* tex, std::uint32_t level) noexcept {
  if (!tex || !tex->obj || !tex->device || !tex->device->directWireEnabled || tex->palettized ||
      tex->sharedOpened) {
    return false;
  }
  const auto& desc = tex->obj->desc();
  if ((desc.usage & (core::UsageRenderTarget | core::UsageDepthStencil)) != 0u) {
    return false;
  }
  const auto expectedBytes = tex->obj->levelExpectedByteSize(level);
  return expectedBytes > 0u && expectedBytes <= 16u * 1024u * 1024u;
}

bool drainDirectQueue(D9CDevice* device) {
  if (!device || !device->coreDev) return true;
  if (device->hasDirtyManagedPatches.load(std::memory_order_acquire)) {
    if (!flushDirtyManagedBufferPatches(device)) {
      return false;
    }
  }
  if (device->hasDrawTimeUploadBuffers.load(std::memory_order_acquire)) {
    if (!flushDrawTimeUploadBuffers(device)) {
      return false;
    }
  }
  if (waitForSharedCommandRingIngested(device) != core::D3D_OK) {
    return false;
  }
  const auto upper = device->dev().upperDevice();
  return upper && upper->directEncodeQueue() && upper->drainDirectEncodeQueue();
}

bool directQueueTerminal(D9CDevice* device) noexcept {
  if (!device || !device->coreDev) return false;
  const auto upper = device->dev().upperDevice();
  if (!upper || !upper->directEncodeQueue()) return true;
  return upper->directEncodeQueue()->isStoppedOrFailStoppedFast();
}

bool drainDirectQueueForBufferLock(D9CBuffer* b, std::uint32_t lockFlags) {
  if (!b || !b->device) return true;
  if (waitForSharedCommandRingIngested(b->device) != core::D3D_OK) return false;
  if (directQueueTerminal(b->device)) return false;
  const auto upper = b->obj ? b->obj->backend() : nullptr;
  const auto intent = classifyD3d9BufferLock(lockFlags);
  if (intent == BufferLockIntent::ReadOnly &&
      !(b->desc.pool == kD3DPoolDefault && (b->desc.usage & kD3DUsageDynamic) != 0u)) {
    return true;
  }
  if ((b->desc.pool == kD3DPoolDefault && intent == BufferLockIntent::NoOverwrite) ||
      (b->desc.pool == kD3DPoolDefault && (b->desc.usage & kD3DUsageDynamic) != 0u &&
       intent == BufferLockIntent::Discard && upper) ||
      (b->desc.pool == kD3DPoolManaged && b->obj && upper &&
       upper->bufferHasVersionedBacking(b->obj->handle())))
    return true;
  return drainDirectQueue(b->device);
}

bool drainDirectQueueForBufferUnlock(D9CBuffer* b) {
  if (!b || !b->device) return true;
  if (waitForSharedCommandRingIngested(b->device) != core::D3D_OK) {
    return false;
  }
  if (directQueueTerminal(b->device)) {
    return false;
  }
  if (b->directUmaManagedLock || b->drawTimeUploadLocked) {
    // Zero-copy UMA D3DPOOL_MANAGED lock already rotated away from any
    // in-flight backing at Lock time (or staged an ordered GPU partial patch),
    // and opt-in drawTimeUpload defers upload to submit time; Unlock needs no
    // synchronous queue drain.
    return true;
  }
  const auto upper = b->obj ? b->obj->backend() : nullptr;
  const auto intent = classifyD3d9BufferLock(b->lastLockFlags);
  if (b->lastLockSucceeded &&
      (b->lastLockReadOnly || intent == BufferLockIntent::ReadOnly ||
       (b->desc.pool == kD3DPoolDefault && intent == BufferLockIntent::NoOverwrite) ||
       (b->desc.pool == kD3DPoolDefault && (b->desc.usage & kD3DUsageDynamic) != 0u &&
        intent == BufferLockIntent::Discard && upper)))
    return true;
  return drainDirectQueue(b->device);
}

bool drainDirectQueueForTextureLock(D9CTexture* texture, std::uint32_t) {
  if (!texture || !texture->device) return true;
  // Wait for any asynchronously flushed SharedCommandRing slots (e.g. UMA upload
  // flushed via PeRecorderFlushReason::Child) BEFORE inspecting
  // `everAdmittedToDirectWire`, so the worker cannot concurrently call
  // `markExternalGpuUpload()->releaseHeap()` while LockRect runs (A7-P0-D1).
  if (waitForSharedCommandRingIngested(texture->device) != core::D3D_OK) return false;
  if (directQueueTerminal(texture->device)) return false;
  if (!texture->obj) return true;
  const auto& desc = texture->obj->desc();
  const bool isRtOrDs = (desc.usage & (core::UsageRenderTarget | core::UsageDepthStencil)) != 0u;
  if (!isRtOrDs && !texture->everAdmittedToDirectWire.load(std::memory_order_acquire)) {
    return true;
  }
  if (isRtOrDs) {
    return drainDirectQueue(texture->device);
  }
  return true;
}

bool drainDirectQueueForTextureUnlock(D9CTexture* texture, std::uint32_t level) {
  if (!texture || !texture->device) return true;
  if (waitForSharedCommandRingIngested(texture->device) != core::D3D_OK) return false;
  if (directQueueTerminal(texture->device)) return false;
  if (!texture->obj) return true;
  const auto pool = texture->obj->desc().pool;
  const bool cpuPoolMayWriteOnReadOnly =
      (pool == core::Pool::SystemMem || pool == core::Pool::Scratch);
  if (texture->isLevelReadOnlyLocked(level) && !cpuPoolMayWriteOnReadOnly) {
    return true;
  }
  if (!texture->everAdmittedToDirectWire.load(std::memory_order_acquire)) {
    return true;
  }
  const auto upper = texture->device->dev().upperDevice();
  if (!texture->device->directWireEnabled || !upper || !upper->directEncodeQueue()) {
    return drainDirectQueue(texture->device);
  }
  if (textureEligibleForInlineUnlockStaging(texture, level) &&
      !upper->directEncodeQueue()->isStoppedOrFailStoppedFast()) {
    return true;
  }
  if (texture->palettized || pool == core::Pool::SystemMem || pool == core::Pool::Scratch) {
    return drainDirectQueue(texture->device);
  }
  return upper->waitForTextureGpuIdle(texture->obj->handle());
}

bool drainDirectQueueForSurfaceLock(D9CSurface* surface, std::uint32_t) {
  if (!surface || !surface->device) return true;
  if (waitForSharedCommandRingIngested(surface->device) != core::D3D_OK) return false;
  if (directQueueTerminal(surface->device)) return false;
  if (!surface->obj) return true;
  const auto& desc = surface->obj->desc();
  if (desc.renderTarget || desc.depthStencil ||
      (desc.usage & (core::UsageRenderTarget | core::UsageDepthStencil)) != 0u ||
      (!surface->ownerTex && desc.pool == core::Pool::Default && desc.lockable)) {
    return drainDirectQueue(surface->device);
  }
  return true;
}

bool drainDirectQueueForSurfaceUnlock(D9CSurface* surface) {
  if (!surface || !surface->device) return true;
  if (waitForSharedCommandRingIngested(surface->device) != core::D3D_OK) return false;
  if (directQueueTerminal(surface->device)) return false;
  if (!surface->obj) return true;
  if (surface->ownerTex) {
    const auto pool =
        surface->ownerTex->obj ? surface->ownerTex->obj->desc().pool : core::Pool::Default;
    const bool cpuPoolMayWriteOnReadOnly =
        (pool == core::Pool::SystemMem || pool == core::Pool::Scratch);
    if (surface->ownerTex->isLevelReadOnlyLocked(surface->ownerLevel) &&
        !cpuPoolMayWriteOnReadOnly) {
      return true;
    }
  } else if (surface->readOnlyLocked) {
    return true;
  }
  if (!surface->ownerTex) {
    return true;
  }
  if (!surface->everAdmittedToDirectWire.load(std::memory_order_acquire) &&
      !surface->ownerTex->everAdmittedToDirectWire.load(std::memory_order_acquire)) {
    return true;
  }
  const auto upper = surface->device->dev().upperDevice();
  if (!surface->device->directWireEnabled || !upper || !upper->directEncodeQueue()) {
    return drainDirectQueue(surface->device);
  }
  const auto& sDesc = surface->obj->desc();
  if (!sDesc.renderTarget && !sDesc.depthStencil &&
      (sDesc.usage & (core::UsageRenderTarget | core::UsageDepthStencil)) == 0u &&
      textureEligibleForInlineUnlockStaging(surface->ownerTex, surface->ownerLevel) &&
      !upper->directEncodeQueue()->isStoppedOrFailStoppedFast()) {
    return true;
  }
  const auto ownerPool =
      surface->ownerTex->obj ? surface->ownerTex->obj->desc().pool : core::Pool::Default;
  if (surface->ownerTex->palettized || ownerPool == core::Pool::SystemMem ||
      ownerPool == core::Pool::Scratch) {
    return drainDirectQueue(surface->device);
  }
  return upper->waitForSurfaceGpuIdle(surface->obj->handle(), surface->ownerTex->obj
                                                                  ? surface->ownerTex->obj->handle()
                                                                  : core::TextureHandle{});
}

std::int32_t pollDirectWireQueryData(D9CQuery* query, void* data, std::uint32_t size,
                                     std::uint32_t flags) {
  return pollDirectWireQueryDataWithHint(query, data, size, flags, nullptr, nullptr, nullptr);
}

std::int32_t pollDirectWireQueryDataWithHint(D9CQuery* query, void* data, std::uint32_t size,
                                             std::uint32_t flags, std::uint64_t* outWaitTarget,
                                             std::uint32_t* outWaitKind, std::uint32_t* outEpoch) {
  if (outWaitTarget) *outWaitTarget = 0u;
  if (outWaitKind) *outWaitKind = 0u;
  if (outEpoch) *outEpoch = 0u;
  if (!query || !query->device || !query->obj || !query->pollState) {
    return core::D3DERR_INVALIDCALL;
  }
  if (waitForSharedCommandRingIngested(query->device) != core::D3D_OK) {
    return core::D3DERR_DEVICELOST;
  }
  if (directQueueTerminal(query->device)) {
    return core::D3DERR_DEVICELOST;
  }
  const auto fallbackGetData = [&]() -> std::int32_t {
    if (!query->device->coreDev) {
      return core::D3DERR_INVALIDCALL;
    }
    return query->device->dev().getQueryData(query->obj, data, size, flags);
  };
  const auto upper = query->device->dev().upperDevice();
  if (!query->device->directWireEnabled || !upper || !upper->directEncodeQueue()) {
    if (!drainDirectQueue(query->device)) {
      return core::D3DERR_DEVICELOST;
    }
    return fallbackGetData();
  }
  auto* const directQueue = upper->directEncodeQueue();
  const auto epochBefore = directQueue->sharedProgressEpochFast();
  if (!query->pollState->isConstant && query::asynchronousFencesEnabled()) {
    const auto encoded = query->pollState->encodedIssueCount.load(std::memory_order_acquire);
    const auto admitted = query->pollState->admittedIssueCount.load(std::memory_order_acquire);
    if (encoded < admitted) {
      if ((flags & core::QUERY_GETDATA_FLUSH) != 0u) {
        const auto targetSeq = query->pollState->admittedMaxSeq.load(std::memory_order_acquire);
        directQueue->requestFlushThroughSeq(targetSeq ? targetSeq
                                                      : directQueue->lastAdmittedSeqFast());
      }
      const auto maxOrd = query->pollState->admittedMaxOrdinal.load(std::memory_order_acquire);
      if (maxOrd != 0u && maxOrd > directQueue->encodedOrdinalFast()) {
        if (outWaitTarget) *outWaitTarget = maxOrd;
        if (outWaitKind) *outWaitKind = 1u;
        if (outEpoch) *outEpoch = epochBefore;
      }
      return core::S_FALSE;
    }
  }
  core::QueryPollSnapshot snapshot;
  bool issuePendingEncode = false;
  {
    std::lock_guard lock(query->pollState->mutex);
    snapshot = query->pollState->snapshot;
    issuePendingEncode = query->pollState->encodedIssueCount.load(std::memory_order_acquire) <
                         query->pollState->admittedIssueCount.load(std::memory_order_acquire);
  }
  if (snapshot.constant()) {
    return query->device->dev().pollQuerySnapshot(snapshot, data, size, flags);
  }
  if (issuePendingEncode) {
    if ((flags & core::QUERY_GETDATA_FLUSH) != 0u) {
      if (!query::asynchronousFencesEnabled()) {
        if (!drainDirectQueue(query->device)) {
          return core::D3DERR_DEVICELOST;
        }
        {
          std::lock_guard lock(query->pollState->mutex);
          snapshot = query->pollState->snapshot;
        }
        if (!snapshot.eligible) {
          return fallbackGetData();
        }
        return query->device->dev().pollQuerySnapshot(snapshot, data, size, flags);
      }
      const auto targetSeq = query->pollState->admittedMaxSeq.load(std::memory_order_acquire);
      directQueue->requestFlushThroughSeq(targetSeq ? targetSeq
                                                    : directQueue->lastAdmittedSeqFast());
    }
    if (query::asynchronousFencesEnabled()) {
      const auto maxOrd = query->pollState->admittedMaxOrdinal.load(std::memory_order_acquire);
      if (maxOrd != 0u && maxOrd > directQueue->encodedOrdinalFast()) {
        if (outWaitTarget) *outWaitTarget = maxOrd;
        if (outWaitKind) *outWaitKind = 1u;
        if (outEpoch) *outEpoch = epochBefore;
      }
    }
    return core::S_FALSE;
  }
  if (!snapshot.eligible) {
    if (!drainDirectQueue(query->device)) {
      return core::D3DERR_DEVICELOST;
    }
    return fallbackGetData();
  }
  const auto result = query->device->dev().pollQuerySnapshot(snapshot, data, size, flags);
  if (result == core::S_FALSE && !snapshot.active && snapshot.backendFence.valid()) {
    const auto targetSeq = snapshot.backendFence.snapshot().sequence;
    if (targetSeq != 0u) {
      if (outWaitTarget) *outWaitTarget = targetSeq;
      if (outWaitKind) *outWaitKind = 2u;
      if (outEpoch) *outEpoch = epochBefore;
    }
  }
  return result;
}

}  // namespace dxmt9::d3d9
