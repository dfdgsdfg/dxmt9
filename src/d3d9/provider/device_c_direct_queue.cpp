#include "device_c_direct_queue.hpp"
#include "device_c_direct_wire_ingress.hpp"
#include "dxmt9/metal/dxmt9_device.hpp"
#include "../dxmt9/resources/dxmt9_mutation_offload_predicates.hpp"
#include "../dxmt9/metal/dxmt9_query_policy.hpp"

namespace dxmt9::d3d9 {
namespace {
constexpr std::uint32_t kD3DPoolDefault = 0;
constexpr std::uint32_t kD3DPoolManaged = 1;
constexpr std::uint32_t kD3DUsageDynamic = 0x00000200u;
constexpr std::uint32_t kD3DLockReadOnly = 0x00000010u;
constexpr std::uint32_t kD3DLockNoOverwrite = 0x00001000u;
constexpr std::uint32_t kD3DLockDiscard = 0x00002000u;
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

}  // namespace

bool drainDirectQueue(D9CDevice* device) {
  if (!device) return true;
  if (ingestPendingSharedCommandSlots(device, true) != core::D3D_OK) {
    return false;
  }
  const auto upper = device->dev().upperDevice();
  return upper && upper->directEncodeQueue() && upper->drainDirectEncodeQueue();
}

bool directQueueTerminal(D9CDevice* device) noexcept {
  if (!device) return false;
  const auto upper = device->dev().upperDevice();
  if (!upper || !upper->directEncodeQueue()) return true;
  return upper->directEncodeQueue()->isStoppedOrFailStoppedFast();
}

bool drainDirectQueueForBufferLock(D9CBuffer* b, std::uint32_t lockFlags) {
  if (!b || !b->device) return true;
  if (ingestPendingSharedCommandSlots(b->device, true) != core::D3D_OK) return false;
  if (directQueueTerminal(b->device)) return false;
  const auto upper = b->obj ? b->obj->backend() : nullptr;
  if ((lockFlags & kD3DLockReadOnly) != 0u ||
      (b->desc.pool == kD3DPoolDefault && (lockFlags & kD3DLockNoOverwrite) != 0u) ||
      (b->desc.pool == kD3DPoolDefault && (b->desc.usage & kD3DUsageDynamic) != 0u &&
       (lockFlags & kD3DLockDiscard) != 0u && upper && upper->dynamicBufferRenameEnabled()) ||
      (b->desc.pool == kD3DPoolManaged && b->obj && upper &&
       upper->bufferHasVersionedBacking(b->obj->handle())))
    return true;
  return drainDirectQueue(b->device);
}

bool drainDirectQueueForBufferUnlock(D9CBuffer* b) {
  if (!b || !b->device) return true;
  if (ingestPendingSharedCommandSlots(b->device, true) != core::D3D_OK) {
    b->mutationOffloadPlanned = false;
    return false;
  }
  if (directQueueTerminal(b->device)) {
    b->mutationOffloadPlanned = false;
    return false;
  }
  const auto upper = b->obj ? b->obj->backend() : nullptr;
  b->mutationOffloadPlanned = upper && b->lastLockSucceeded && b->obj->locked() &&
                              resources::mutation_offload::admitsManagedMutationOffload(
                                  true, true, b->desc.pool, b->lastLockFlags,
                                  upper->bufferHasVersionedBacking(b->obj->handle()));
  if (b->mutationOffloadPlanned) return true;
  if (b->lastLockSucceeded &&
      (b->lastLockReadOnly ||
       (b->desc.pool == kD3DPoolDefault && (b->lastLockFlags & kD3DLockNoOverwrite) != 0u) ||
       (b->desc.pool == kD3DPoolDefault && (b->desc.usage & kD3DUsageDynamic) != 0u &&
        (b->lastLockFlags & kD3DLockDiscard) != 0u && upper &&
        upper->dynamicBufferRenameEnabled())))
    return true;
  // Managed NOOVERWRITE must serialize with earlier offloaded mutations.
  return drainDirectQueue(b->device);
}

bool drainDirectQueueForTextureLock(D9CTexture* texture, std::uint32_t) {
  if (!texture || !texture->device) return true;
  if (ingestPendingSharedCommandSlots(texture->device, true) != core::D3D_OK) return false;
  if (directQueueTerminal(texture->device)) return false;
  if (!texture->obj) return true;
  const auto& desc = texture->obj->desc();
  if ((desc.usage & (core::UsageRenderTarget | core::UsageDepthStencil)) != 0u) {
    return drainDirectQueue(texture->device);
  }
  return true;
}

bool drainDirectQueueForTextureUnlock(D9CTexture* texture, std::uint32_t level) {
  if (!texture || !texture->device) return true;
  if (ingestPendingSharedCommandSlots(texture->device, true) != core::D3D_OK) return false;
  if (directQueueTerminal(texture->device)) return false;
  if (!texture->obj) return true;
  if (texture->isLevelReadOnlyLocked(level)) {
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
  return upper->waitForTextureGpuIdle(texture->obj->handle());
}

bool drainDirectQueueForSurfaceLock(D9CSurface* surface, std::uint32_t) {
  if (!surface || !surface->device) return true;
  if (ingestPendingSharedCommandSlots(surface->device, true) != core::D3D_OK) return false;
  if (directQueueTerminal(surface->device)) return false;
  if (!surface->obj) return true;
  const auto& desc = surface->obj->desc();
  if (desc.renderTarget || desc.depthStencil ||
      (desc.usage & (core::UsageRenderTarget | core::UsageDepthStencil)) != 0u) {
    return drainDirectQueue(surface->device);
  }
  return true;
}

bool drainDirectQueueForSurfaceUnlock(D9CSurface* surface) {
  if (!surface || !surface->device) return true;
  if (ingestPendingSharedCommandSlots(surface->device, true) != core::D3D_OK) return false;
  if (directQueueTerminal(surface->device)) return false;
  if (!surface->obj) return true;
  if (surface->ownerTex) {
    if (surface->ownerTex->isLevelReadOnlyLocked(surface->ownerLevel)) {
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
  return upper->waitForSurfaceGpuIdle(surface->obj->handle(), surface->ownerTex->obj
                                                                  ? surface->ownerTex->obj->handle()
                                                                  : core::TextureHandle{});
}

DirectMutationResult enqueueDirectManagedMutation(D9CBuffer* b) {
  if (!b || !b->obj || !b->device) return DirectMutationResult::NotAdmitted;
  const auto upper = b->obj->backend();
  if (!upper || !upper->directEncodeQueue()) return DirectMutationResult::NotAdmitted;
  struct MutationOwner {
    std::shared_ptr<core::Buffer> buffer;
    resources::ManagedBufferMutationLease lease;
    std::size_t offset = 0;
  };
  try {
    auto owner = std::make_unique<MutationOwner>();
    owner->buffer = b->obj;
    const auto bytes = b->obj->bytes();
    const auto offset = std::min<std::size_t>(b->obj->lockedOffset(), bytes.size());
    const auto length = std::min<std::size_t>(b->obj->lockedSize(), bytes.size() - offset);
    if (!length || length > direct_wire::DirectEncodeQueue::kDefaultMaxBytes)
      return DirectMutationResult::NotAdmitted;
    owner->offset = offset;
    direct_wire::DirectManagedMutationTask task;
    task.buffer = b->obj->handle();
    task.offset = offset;
    task.size = length;
    task.stagedBytes.resize(length);
    std::memcpy(task.stagedBytes.data(), bytes.data() + offset, length);
    task.applyCtx = owner.get();
    task.applyFn = [](void* ctx, const direct_wire::DirectManagedMutationTask& direct) noexcept {
      auto* mutation = static_cast<MutationOwner*>(ctx);
      const auto runtime = mutation->buffer->backend();
      return runtime && runtime
                            ->applyManagedBufferMutation(
                                mutation->buffer->handle(), mutation->lease, mutation->offset,
                                std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(
                                                                  direct.stagedBytes.data()),
                                                              direct.stagedBytes.size()))
                            .applied;
    };
    owner->lease = upper->rotateManagedBufferForMutation(b->obj->handle());
    if (!owner->lease.valid) return DirectMutationResult::RejectedPreEffect;
    task.residencyLease = direct_wire::DirectWireOwner(
        owner.release(), [](void* ctx) noexcept { delete static_cast<MutationOwner*>(ctx); });
    if (!upper->directEncodeQueue()->enqueueManagedMutation(std::move(task), true)) {
      upper->directEncodeQueue()->enterFailStop();
      return DirectMutationResult::NotAdmitted;
    }
    return DirectMutationResult::Committed;
  } catch (...) {
    return DirectMutationResult::RejectedPreEffect;
  }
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
  if (ingestPendingSharedCommandSlots(query->device, true) != core::D3D_OK) {
    return core::D3DERR_DEVICELOST;
  }
  if (directQueueTerminal(query->device)) {
    return core::D3DERR_DEVICELOST;
  }
  const auto fallbackGetData = [&]() -> std::int32_t {
    if (!query->device->iface) {
      return core::D3DERR_INVALIDCALL;
    }
    return query->device->iface->GetQueryData(query->obj, data, size, flags);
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

}  // namespace dxmt9::d3d9
