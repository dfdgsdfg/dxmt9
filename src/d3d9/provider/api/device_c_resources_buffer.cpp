#include "provider/ingress/device_c_provider.hpp"
#include "provider/ingress/device_c_direct_queue.hpp"
#include "provider/ingress/device_c_direct_wire_ingress.hpp"
#include "config/generated/dxmt9_config_policy_tables.generated.hpp"
#include "config/runtime_config.hpp"
#include "dxmt9/core_low4gb_backing.hpp"
#include "wire/generated/d3d9_lock_flags_tables.generated.hpp"
#include "resources/policy/dxmt9_buffer_rename_ring.hpp"
#include "perf/dxmt9_perf_counters.hpp"
#include "metal/runtime/dxmt9_device.hpp"
#include "log/log.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdarg>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <mutex>
#include <span>
#include <unordered_map>

#include "provider/api/device_c_resources_internal.hpp"

using namespace dxmt9::d3d9::devicec;

using resources_detail::allocateSharedHandleLocked;
using resources_detail::clearShadowLockState;
using resources_detail::expandP8SubresourceToBackend;

namespace {

// Ordered FIFO insertion stays on the caller path after pre-allocation in
// sealBufferDirtyRangesLocked (leaving unused helpers out of the TU for -Werror).

void removeBufferFromDirtyManagedListLocked(D9CDevice* device, D9CBuffer* buffer) noexcept
    DXMT9_REQUIRES(device->dirtyManagedPatchesMutex) {
  if (buffer->inDeviceDirtyManagedList) {
    auto& list = device->dirtyManagedPatchBuffers;
    list.erase(std::remove(list.begin(), list.end(), buffer), list.end());
    buffer->inDeviceDirtyManagedList = false;
  }
}

bool sealBufferDirtyRangesLocked(D9CDevice* device, D9CBuffer* buffer) noexcept
    DXMT9_REQUIRES(device->dirtyManagedPatchesMutex) {
  if (buffer->managedDirtyRanges.empty() || !buffer->obj) {
    removeBufferFromDirtyManagedListLocked(device, buffer);
    return true;
  }
  try {
    // Pre-allocate an empty deque slot before consuming managedDirtyRanges so
    // an OOM leaves the buffer's dirty ranges intact in dirtyManagedPatchBuffers.
    const std::uint64_t afterSeq = buffer->managedDirtyAfterProducerSeq;
    const auto obj = buffer->obj;
    auto& fifo = device->deferredManagedPatchFlushes;
    fifo.emplace_back();
    try {
      auto payload = buffer->managedDirtyRanges.takeCoalescedPayload();
      if (!payload) {
        fifo.pop_back();
        return false;
      }
      auto it = std::prev(fifo.end());
      while (it != fifo.begin() && std::prev(it)->afterProducerSeq > afterSeq) {
        auto prev = std::prev(it);
        *it = std::move(*prev);
        it = prev;
      }
      *it = D9CDevice::PendingManagedPatchFlush{
          .afterProducerSeq = afterSeq,
          .obj = obj,
          .payload = std::move(payload),
      };
      device->hasDirtyManagedPatches.store(true, std::memory_order_release);
      removeBufferFromDirtyManagedListLocked(device, buffer);
      return true;
    } catch (...) {
      fifo.pop_back();
      throw;
    }
  } catch (...) {
    return false;
  }
}

}  // namespace
using resources_detail::initPalettizedTexture;
using resources_detail::isDxmtSharedHandle;
using resources_detail::isPalettizedD3DFormat;
using resources_detail::kD3DFmtA8P8;
using resources_detail::kD3DFmtA8R8G8B8;
using resources_detail::kD3DFmtP8;
using resources_detail::kD3DLockDiscard;
using resources_detail::kD3DLockNoOverwrite;
using resources_detail::kD3DLockReadOnly;
using resources_detail::kD3DUsageAutoGenMipmap;
using resources_detail::lockFlagsToCore;
using resources_detail::mipDimension;
using resources_detail::palettizedTexelBytes;
using resources_detail::SharedBufferEntry;
using resources_detail::sharedBuffers;
using resources_detail::SharedBufferSignature;
using resources_detail::sharedResourceMutex;
using resources_detail::SharedSurfaceEntry;
using resources_detail::sharedSurfaces;
using resources_detail::SharedSurfaceSignature;
using resources_detail::SharedTextureEntry;
using resources_detail::sharedTextures;
using resources_detail::SharedTextureSignature;

namespace {

uint64_t bufferHandleValue(const D9CBuffer* buffer) {
  return buffer && buffer->obj ? buffer->obj->handle().value : 0ull;
}

}  // namespace

extern "C" D9CBuffer* dxmt9c_device_create_vertex_buffer_shared(
    D9CDevice* d, uint32_t len, uint32_t usage, uint32_t fvf, uint32_t pool, uint64_t* sharedHandle,
    D9CWireObjectIdentity* outIdentity) {
  if (sharedHandle && *sharedHandle != 0u) {
    DXMT9_DRAIN_OR_RETURN(d, "dxmt9c_device_create_vertex_buffer_shared");
  } else {
    DXMT9_TERMINAL_OR_RETURN(d);
  }
  dxmt9::core::BufferDesc desc{
      len, poolFromD3D(pool),
      static_cast<uint32_t>(usageFromD3D(usage) | dxmt9::core::UsageVertexBuffer)};
  const SharedBufferSignature sharedSignature{len, usage, fvf, pool, 1u};
  std::shared_ptr<dxmt9::core::Buffer> sharedSource;
  if (sharedHandle && *sharedHandle != 0u) {
    std::lock_guard lock(sharedResourceMutex());
    const auto entry = sharedBuffers().find(*sharedHandle);
    if (entry != sharedBuffers().end()) {
      if (entry->second.signature != sharedSignature) {
        return nullptr;
      }
      sharedSource = entry->second.resource;
    } else if (isDxmtSharedHandle(*sharedHandle)) {
      return nullptr;
    }
  }
  auto buf = sharedSource ? d->dev().openSharedBuffer(sharedSource) : d->dev().createBuffer(desc);
  if (!buf) {
    return nullptr;
  }
  auto* out = new D9CBuffer{buf, d};
  out->desc.size = len;
  out->desc.usage = usage;
  out->desc.pool = pool;
  out->desc.fvf = fvf;
  out->desc.format = 0;
  out->sharedOpened = static_cast<bool>(sharedSource);
  if (sharedHandle && *sharedHandle == 0u) {
    std::lock_guard lock(sharedResourceMutex());
    const uint64_t handle = allocateSharedHandleLocked();
    sharedBuffers().emplace(handle, SharedBufferEntry{sharedSignature, buf});
    *sharedHandle = handle;
  }
  if (outIdentity) *outIdentity = out->wireIdentity;
  return out;
}

extern "C" D9CBuffer* dxmt9c_device_create_index_buffer_shared(D9CDevice* d, uint32_t len,
                                                               uint32_t usage, uint32_t fmt,
                                                               uint32_t pool,
                                                               uint64_t* sharedHandle,
                                                               D9CWireObjectIdentity* outIdentity) {
  if (sharedHandle && *sharedHandle != 0u) {
    DXMT9_DRAIN_OR_RETURN(d, "dxmt9c_device_create_index_buffer_shared");
  } else {
    DXMT9_TERMINAL_OR_RETURN(d);
  }
  dxmt9::core::BufferDesc desc{
      len, poolFromD3D(pool),
      static_cast<uint32_t>(usageFromD3D(usage) | dxmt9::core::UsageIndexBuffer)};
  const SharedBufferSignature sharedSignature{len, usage, fmt, pool, 2u};
  std::shared_ptr<dxmt9::core::Buffer> sharedSource;
  if (sharedHandle && *sharedHandle != 0u) {
    std::lock_guard lock(sharedResourceMutex());
    const auto entry = sharedBuffers().find(*sharedHandle);
    if (entry != sharedBuffers().end()) {
      if (entry->second.signature != sharedSignature) {
        return nullptr;
      }
      sharedSource = entry->second.resource;
    } else if (isDxmtSharedHandle(*sharedHandle)) {
      return nullptr;
    }
  }
  auto buf = sharedSource ? d->dev().openSharedBuffer(sharedSource) : d->dev().createBuffer(desc);
  if (!buf) {
    return nullptr;
  }
  auto* out = new D9CBuffer{buf, d};
  out->desc.size = len;
  out->desc.usage = usage;
  out->desc.pool = pool;
  out->desc.fvf = 0;
  out->desc.format = fmt;
  if (d->directWireEnabled) {
    d->directIndexTypes.set(buf->handle().value, idxTypeFromD3D(fmt));
    d->directMetadataEpoch.fetch_add(1u, std::memory_order_release);
  }
  out->sharedOpened = static_cast<bool>(sharedSource);
  if (sharedHandle && *sharedHandle == 0u) {
    std::lock_guard lock(sharedResourceMutex());
    const uint64_t handle = allocateSharedHandleLocked();
    sharedBuffers().emplace(handle, SharedBufferEntry{sharedSignature, buf});
    *sharedHandle = handle;
  }
  if (outIdentity) *outIdentity = out->wireIdentity;
  return out;
}

extern "C" void dxmt9c_buffer_addref(D9CBuffer* b) {
  if (b) {
    b->refs.fetch_add(1);
  }
}

namespace {
std::atomic<std::size_t>& directDynamicRingVaBudgetUsed() noexcept {
  static std::atomic<std::size_t> used{0u};
  return used;
}
constexpr std::size_t kDirectDynamicRingVaBudgetMax =
    static_cast<std::size_t>(dxmt9::resources::kDirectRingGlobalVaBudgetBytes);
}  // namespace

extern "C" uint32_t dxmt9c_buffer_release(D9CBuffer* b) {
  if (!b) {
    return 0;
  }
  const uint32_t refs = b->refs.fetch_sub(1) - 1;
  if (refs == 0) {
    if (b->device) {
      std::lock_guard dirtyLock(b->device->dirtyManagedPatchesMutex);
      if (b->inDeviceDirtyManagedList) {
        auto& list = b->device->dirtyManagedPatchBuffers;
        list.erase(std::remove(list.begin(), list.end(), b), list.end());
        b->inDeviceDirtyManagedList = false;
        if (list.empty() && b->device->deferredManagedPatchFlushes.empty()) {
          b->device->hasDirtyManagedPatches.store(false, std::memory_order_release);
        }
      }
      b->managedDirtyRanges.clear();
      std::lock_guard dtuLock(b->device->drawTimeUploadMutex);
      if (b->inDeviceDrawTimeUploadList) {
        auto& list = b->device->drawTimeUploadBuffers;
        list.erase(std::remove(list.begin(), list.end(), b), list.end());
        b->inDeviceDrawTimeUploadList = false;
        if (list.empty()) {
          b->device->hasDrawTimeUploadBuffers.store(false, std::memory_order_release);
        }
      }
    }
    if (b->drawTimeUploadLow4) {
      releaseLow4GB(b->drawTimeUploadLow4);
      b->drawTimeUploadLow4 = {};
    }
    b->drawTimeUploadCpu.clear();
    b->drawTimeUploadLastUploaded.clear();
    b->drawTimeUploadPending = false;
    releaseShadowLock(b->wow64Lock);
    if (b->managedUmaRemap) {
      unmapLow4GBRemap(b->managedUmaRemap);
      b->managedUmaRemap = {};
    }
    if (b->managedPartialPatchLow4) {
      releaseLow4GB(b->managedPartialPatchLow4);
      b->managedPartialPatchLow4 = {};
    }
    b->managedPartialPatchHeap.clear();
    b->managedPartialPatchSrc = nullptr;
    b->managedPartialPatchBackingPtr = nullptr;
    b->managedPartialPatchHasPendingGpuPatches = false;
    b->lockMode = dxmt9::d3d9::generated::ProviderBufferLockMode::None;
    b->directUmaManagedBackingPtr = nullptr;
    for (std::uint32_t i = 0u; i < b->directRingSlabCount && i < D9C_BUFFER_DIRECT_RING_MAX_SLABS;
         ++i) {
      if (b->directRingRemaps[i]) {
        unmapLow4GBRemap(b->directRingRemaps[i]);
        b->directRingRemaps[i] = {};
      }
    }
    if (b->directRingReservedVaBytes != 0u) {
      directDynamicRingVaBudgetUsed().fetch_sub(b->directRingReservedVaBytes,
                                                std::memory_order_relaxed);
      b->directRingReservedVaBytes = 0u;
    }
    delete b;
  }
  return refs;
}

extern "C" int32_t dxmt9c_buffer_lock(D9CBuffer* b, uint32_t offset, uint32_t size, void** data,
                                      uint32_t flags) {
  const auto& rtCfg = dxmt9::util::runtimeConfig();
  flags = dxmt9::d3d9::normalizeD3d9LockFlags(flags);
  if (b && b->obj) {
    const auto& preDesc = b->obj->desc();
    flags = dxmt9::d3d9::sanitizeD3d9BufferLockFlags(
        flags, preDesc.pool == dxmt9::core::Pool::Default,
        (preDesc.usage & dxmt9::core::UsageDynamic) != 0u, rtCfg.allowDiscard);
  } else {
    flags = dxmt9::util::generated::effectiveBufferLockFlags(flags, rtCfg.allowDiscard);
  }
  bool deferRingIngest = false;
  std::uint64_t sampledRingProducerSeq = 0u;
  std::uint64_t sampledRingConsumerSeq = 0u;
  if (b && b->device && b->device->sharedCommandRing && b->device->sharedCommandRing->header) {
    const auto* ringHdr = b->device->sharedCommandRing->header;
    sampledRingProducerSeq = __atomic_load_n(&ringHdr->producerSeq, __ATOMIC_ACQUIRE);
    sampledRingConsumerSeq = __atomic_load_n(&ringHdr->consumerSeq, __ATOMIC_ACQUIRE);
  }
  const bool ringHasUnIngested = sampledRingConsumerSeq < sampledRingProducerSeq;
  if (b && b->obj) {
    const auto& preDesc = b->obj->desc();
    const bool isReadOnly = (flags & kD3DLockReadOnly) != 0u;
    const bool lockBoundsOk = offset <= preDesc.size && (rtCfg.ignoreLockBounds || size == 0u ||
                                                         size <= preDesc.size - offset);
    const std::uint32_t preActualSize =
        lockBoundsOk ? dxmt9::util::generated::effectiveBufferLockSize(preDesc.size, offset, size,
                                                                       rtCfg.ignoreLockBounds)
                     : 0u;
    const bool preDtuIsDynamic = (preDesc.usage & 0x00000200u) != 0u;
    const bool preDtuIsWriteOnly = (preDesc.usage & 0x00000008u) != 0u;
    const bool preNotDrawTimeUpload = !dxmt9::util::generated::usesDrawTimeUpload(
        rtCfg.drawTimeUpload, preDtuIsDynamic, preDtuIsWriteOnly, b->sharedOpened);
    deferRingIngest =
        ringHasUnIngested &&
        dxmt9::resources::canDeferManagedLockRingIngest(
            rtCfg.allowDirectBufferMapping, preDesc.pool == dxmt9::core::Pool::Managed,
            !b->sharedOpened, !b->obj->hasCpuStorage(), isReadOnly, preNotDrawTimeUpload,
            preDesc.size, preActualSize);
  }
  if (deferRingIngest) {
    if (__atomic_load_n(&b->device->sharedCommandRing->header->failStop, __ATOMIC_ACQUIRE) != 0u ||
        dxmt9::d3d9::directQueueTerminal(b->device)) {
      if (data) *data = nullptr;
      return dxmt9::core::D3DERR_DEVICELOST;
    }
  } else if (!dxmt9::d3d9::drainDirectQueueForBufferLock(b, flags)) {
    if (data) *data = nullptr;
    return dxmt9::core::D3DERR_DEVICELOST;
  }
  if (b) {
    b->lastLockSucceeded = false;
    b->lastLockReadOnly = false;
    b->lastLockOffset = 0;
    b->lastLockSize = 0;
    b->lastLockFlags = 0;
  }
  if (!data || !b || !b->obj) {
    return dxmt9::core::D3DERR_INVALIDCALL;
  }
  const auto& desc = b->obj->desc();
  if (offset > desc.size || (!rtCfg.ignoreLockBounds && size != 0u && size > desc.size - offset)) {
    return dxmt9::core::D3DERR_INVALIDCALL;
  }
  const uint32_t actualSize = dxmt9::util::generated::effectiveBufferLockSize(
      desc.size, offset, size, rtCfg.ignoreLockBounds);
  const uint64_t handle = bufferHandleValue(b);
  dxmt9DebugLog(
      "buffer_lock begin buffer=%p handle=0x%llx offset=%u size=%u actual_size=%u flags=0x%x "
      "desc_size=%u",
      static_cast<void*>(b), static_cast<unsigned long long>(handle), offset, size, actualSize,
      flags, desc.size);
  const bool perfEnabled = dxmt9::perf::enabled();
  const auto start =
      perfEnabled ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
  // Opt-in drawTimeUpload compatibility path (R-CORE-3.11): keep static
  // WRITEONLY non-shared buffers persistently mapped until release so titles
  // writing through the Lock pointer after Unlock (e.g. CS:GO, L4D) never hit
  // unmap/UAF faults and dirty writes are uploaded before draw/submit.
  const bool dtuIsDynamic = (b->desc.usage & 0x00000200u) != 0u;
  const bool dtuIsWriteOnly = (b->desc.usage & 0x00000008u) != 0u;
  if (dxmt9::util::generated::usesDrawTimeUpload(rtCfg.drawTimeUpload, dtuIsDynamic, dtuIsWriteOnly,
                                                 b->sharedOpened) &&
      desc.size > 0u) {
    std::uint8_t* backingPtr = nullptr;
    if (requiresWow64PointerShadow()) {
      if (!b->drawTimeUploadLow4 || b->drawTimeUploadLow4.size < desc.size) {
        if (b->drawTimeUploadLow4) {
          releaseLow4GB(b->drawTimeUploadLow4);
          b->drawTimeUploadLow4 = {};
        }
        b->drawTimeUploadLow4 = acquireLow4GB(desc.size);
        if (b->drawTimeUploadLow4.ptr != nullptr) {
          std::memset(b->drawTimeUploadLow4.ptr, 0, desc.size);
        }
      }
      backingPtr = static_cast<std::uint8_t*>(b->drawTimeUploadLow4.ptr);
    } else {
      if (b->drawTimeUploadCpu.size() < desc.size) {
        b->drawTimeUploadCpu.resize(desc.size, 0u);
      }
      backingPtr = b->drawTimeUploadCpu.data();
    }
    if (backingPtr != nullptr) {
      b->lockMode = dxmt9::d3d9::generated::ProviderBufferLockMode::DrawTimeUpload;
      *data = backingPtr + offset;
      b->lastLockReadOnly = (flags & kD3DLockReadOnly) != 0u;
      b->lastLockOffset = offset;
      b->lastLockSize = actualSize;
      b->lastLockFlags = flags;
      b->lastLockSucceeded = true;
      if (perfEnabled) {
        const auto elapsedNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
                                   std::chrono::steady_clock::now() - start)
                                   .count();
        dxmt9::perf::countD3D9BufferLock(static_cast<std::uint64_t>(elapsedNs), actualSize, 0u, 0u,
                                         flags, b->desc.usage,
                                         static_cast<std::uint32_t>(b->desc.pool),
                                         offset == 0u && actualSize == desc.size, false);
      }
      return dxmt9::core::D3D_OK;
    }
  }
  // Zero-copy UMA path for D3DPOOL_MANAGED buffers: map active StorageModeShared
  // MTLBuffer.contents directly (or transient low-4GB mach_vm_remap on WoW64)
  // with zero core::Buffer::storage_ allocation and zero lock/unlock memcpy.
  if (rtCfg.allowDirectBufferMapping && desc.pool == dxmt9::core::Pool::Managed &&
      !b->sharedOpened && !b->obj->hasCpuStorage() && actualSize > 0u) {
    if (const auto upper = b->obj->backend()) {
      const bool isReadOnly = (flags & kD3DLockReadOnly) != 0u;
      std::uint64_t lockProducerSeq = sampledRingProducerSeq;
      if (b->device && b->device->sharedCommandRing && b->device->sharedCommandRing->header) {
        lockProducerSeq =
            __atomic_load_n(&b->device->sharedCommandRing->header->producerSeq, __ATOMIC_ACQUIRE);
      }
      if (b->device) {
        bool needFlushStaged = false;
        {
          std::lock_guard dirtyLock(b->device->dirtyManagedPatchesMutex);
          if (!b->managedDirtyRanges.empty()) {
            const bool seqAdvanced = b->managedDirtyAfterProducerSeq < lockProducerSeq;
            const bool tooLargeForCoalesce =
                isReadOnly || seqAdvanced ||
                (b->managedDirtyRanges.totalBytes() + actualSize > desc.size / 4u) ||
                (b->managedDirtyRanges.spanCount() >=
                 dxmt9::resources::ManagedDirtyRangeMerger::kMaxSpans);
            if (deferRingIngest) {
              if (tooLargeForCoalesce) {
                if (!sealBufferDirtyRangesLocked(b->device, b)) {
                  return dxmt9::core::D3DERR_DEVICELOST;
                }
              }
            } else {
              needFlushStaged = tooLargeForCoalesce;
            }
          }
          if (!deferRingIngest && isReadOnly && !needFlushStaged) {
            for (const auto& pf : b->device->deferredManagedPatchFlushes) {
              if (pf.obj.get() == b->obj.get() && pf.payload) {
                needFlushStaged = true;
                break;
              }
            }
          }
        }
        if (needFlushStaged) {
          if (!dxmt9::d3d9::flushManagedBufferDirtyPatches(b)) {
            return dxmt9::core::D3DERR_DEVICELOST;
          }
        }
      }
      std::vector<std::shared_ptr<const dxmt9::resources::ManagedPendingPatchPayload>>
          localOrderedPayloads;
      auto snapshotOrderedPayloads = [&]() {
        localOrderedPayloads.clear();
        if (!b->device) return;
        std::lock_guard dirtyLock(b->device->dirtyManagedPatchesMutex);
        for (const auto& pf : b->device->deferredManagedPatchFlushes) {
          if (pf.obj.get() == b->obj.get() && pf.payload) {
            localOrderedPayloads.push_back(pf.payload);
          }
        }
      };
      snapshotOrderedPayloads();
      dxmt9::resources::DirectManagedUmaLockResult umaRes{};
      bool umaOk = upper->acquireDirectManagedUmaLock(
          b->obj->handle(), offset, actualSize, isReadOnly, umaRes,
          /*forceBusy=*/deferRingIngest, localOrderedPayloads);
      if (!umaOk && (umaRes.needsPendingPatchDrain || deferRingIngest) && b->device) {
        if (deferRingIngest) {
          if (!dxmt9::d3d9::drainDirectQueueForBufferLock(b, flags)) {
            return dxmt9::core::D3DERR_DEVICELOST;
          }
          deferRingIngest = false;
        }
        if (umaRes.needsPendingPatchDrain) {
          if (!dxmt9::d3d9::drainDirectQueue(b->device)) {
            return dxmt9::core::D3DERR_DEVICELOST;
          }
        }
        snapshotOrderedPayloads();
        umaRes = {};
        umaOk =
            upper->acquireDirectManagedUmaLock(b->obj->handle(), offset, actualSize, isReadOnly,
                                               umaRes, /*forceBusy=*/false, localOrderedPayloads);
      }
      if (umaOk && umaRes.ok && umaRes.contents != nullptr) {
        if (!umaRes.partialPatch && b->device) {
          bool hasStaged = false;
          {
            std::lock_guard dirtyLock(b->device->dirtyManagedPatchesMutex);
            hasStaged = !b->managedDirtyRanges.empty();
            if (!hasStaged) {
              for (const auto& pf : b->device->deferredManagedPatchFlushes) {
                if (pf.obj.get() == b->obj.get() && pf.payload) {
                  hasStaged = true;
                  break;
                }
              }
            }
          }
          if (hasStaged) {
            if (!dxmt9::d3d9::flushManagedBufferDirtyPatches(b) ||
                !dxmt9::d3d9::drainDirectQueue(b->device)) {
              return dxmt9::core::D3DERR_DEVICELOST;
            }
            snapshotOrderedPayloads();
            umaRes = {};
            umaOk = upper->acquireDirectManagedUmaLock(b->obj->handle(), offset, actualSize,
                                                       isReadOnly, umaRes, /*forceBusy=*/false,
                                                       localOrderedPayloads);
          }
        }
      }
      if (umaOk && umaRes.ok && umaRes.contents != nullptr) {
        if (umaRes.partialPatch) {
          void* patchPtr = nullptr;
          if (requiresWow64PointerShadow()) {
            if (!b->managedPartialPatchLow4 || b->managedPartialPatchLow4.size < actualSize) {
              if (b->managedPartialPatchLow4) {
                releaseLow4GB(b->managedPartialPatchLow4);
                b->managedPartialPatchLow4 = {};
              }
              b->managedPartialPatchLow4 = acquireLow4GB(actualSize);
            }
            patchPtr = b->managedPartialPatchLow4.ptr;
          } else {
            if (b->managedPartialPatchHeap.size() < actualSize) {
              b->managedPartialPatchHeap.resize(actualSize);
            }
            patchPtr = b->managedPartialPatchHeap.data();
          }
          if (patchPtr != nullptr) {
            // Preserve D3D9 Read-Modify-Write semantics without reading any byte
            // currently targeted by an in-flight GPU patch blit.
            const auto* backingBytes = static_cast<const std::uint8_t*>(umaRes.contents);
            if (b->device) {
              std::lock_guard dirtyLock(b->device->dirtyManagedPatchesMutex);
              dxmt9::resources::seedManagedLockRangeDataRaceFree(
                  offset, actualSize, static_cast<std::uint8_t*>(patchPtr), backingBytes, desc.size,
                  umaRes.overlappingPendingPatches, &b->managedDirtyRanges);
            } else {
              dxmt9::resources::seedManagedLockRangeDataRaceFree(
                  offset, actualSize, static_cast<std::uint8_t*>(patchPtr), backingBytes, desc.size,
                  umaRes.overlappingPendingPatches, nullptr);
            }
            b->managedPartialPatchSrc = static_cast<const std::uint8_t*>(patchPtr);
            b->managedPartialPatchBackingPtr = backingBytes;
            b->managedPartialPatchHasPendingGpuPatches =
                umaRes.hasAnyPendingPatches || deferRingIngest;
            b->directUmaManagedBackingPtr = backingBytes;
            b->lockMode = dxmt9::d3d9::generated::ProviderBufferLockMode::ManagedPartialPatch;
            *data = patchPtr;
            if (perfEnabled) {
              const auto elapsedNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
                                         std::chrono::steady_clock::now() - start)
                                         .count();
              dxmt9::perf::countD3D9BufferLock(static_cast<std::uint64_t>(elapsedNs), actualSize,
                                               0u, 0u, flags, b->desc.usage,
                                               static_cast<std::uint32_t>(b->desc.pool),
                                               offset == 0u && actualSize == desc.size, false);
            }
            b->lastLockReadOnly = false;
            b->lastLockOffset = offset;
            b->lastLockSize = actualSize;
            b->lastLockFlags = flags;
            b->lastLockSucceeded = true;
            return dxmt9::core::D3D_OK;
          }
        }
        if (!umaRes.partialPatch && umaRes.rotated && upper->shouldThrottleAllocations()) {
          upper->kickThrottleFlush();
        }
        void* mappedPtr = nullptr;
        const std::uint64_t rawAddr =
            static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(umaRes.contents));
        if (!requiresWow64PointerShadow() ||
            (rawAddr < 0x100000000ull && rawAddr + desc.size <= 0x100000000ull)) {
          mappedPtr = static_cast<std::uint8_t*>(umaRes.contents) + offset;
        } else {
          constexpr std::size_t kUmaPageBytes = 16384u;
          const std::size_t alignedLen =
              (static_cast<std::size_t>(desc.size) + kUmaPageBytes - 1u) & ~(kUmaPageBytes - 1u);
          if ((rawAddr & (kUmaPageBytes - 1u)) == 0u && umaRes.allocatedBytes >= alignedLen) {
            if (b->managedUmaRemap) {
              unmapLow4GBRemap(b->managedUmaRemap);
              b->managedUmaRemap = {};
            }
            b->managedUmaRemap = remapMemoryToLow4GB(umaRes.contents, alignedLen);
            if (b->managedUmaRemap) {
              mappedPtr = static_cast<std::uint8_t*>(b->managedUmaRemap.ptr) + offset;
            }
          } else {
            // Sub-page heap-backed MANAGED buffer under 32-bit WoW64: never
            // mach_vm_remap a shared MTLHeap page; bounce through a pooled
            // low-4GB slice without allocating core::Buffer::storage_.
            if (!b->wow64Lock.shadow || b->wow64Lock.shadow.size < actualSize) {
              releaseShadowLock(b->wow64Lock);
              b->wow64Lock.shadow = acquireLow4GB(actualSize);
            }
            if (b->wow64Lock.shadow) {
              void* nativeDst = static_cast<std::uint8_t*>(umaRes.contents) + offset;
              b->wow64Lock.nativePtr = nativeDst;
              b->wow64Lock.rowBytes = actualSize;
              b->wow64Lock.rows = 1u;
              b->wow64Lock.shadowOffset = 0u;
              b->wow64Lock.active = true;
              const bool unwrittenFullWrite =
                  !isReadOnly && !b->written && offset == 0u && actualSize == desc.size;
              if (!unwrittenFullWrite) {
                std::memcpy(b->wow64Lock.shadow.ptr, nativeDst, actualSize);
              }
              mappedPtr = b->wow64Lock.shadow.ptr;
            }
          }
        }
        if (mappedPtr != nullptr) {
          b->directUmaManagedBackingPtr = static_cast<const std::uint8_t*>(umaRes.contents);
          b->lockMode = dxmt9::d3d9::generated::ProviderBufferLockMode::DirectUmaManaged;
          *data = mappedPtr;
          if (perfEnabled) {
            const auto elapsedNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
                                       std::chrono::steady_clock::now() - start)
                                       .count();
            dxmt9::perf::countD3D9BufferLock(static_cast<std::uint64_t>(elapsedNs), actualSize, 0u,
                                             0u, flags, b->desc.usage,
                                             static_cast<std::uint32_t>(b->desc.pool),
                                             offset == 0u && actualSize == desc.size, false);
          }
          b->lastLockReadOnly = isReadOnly;
          b->lastLockOffset = offset;
          b->lastLockSize = actualSize;
          b->lastLockFlags = flags;
          b->lastLockSucceeded = true;
          return dxmt9::core::D3D_OK;
        }
        // Fallback to core::Buffer::storage_ when low-4GB remap cannot satisfy
        // this buffer: preserve previously written UMA contents first.
        if (b->written) {
          b->obj->seedStorageFromExternal(umaRes.contents, static_cast<std::size_t>(desc.size));
        }
      }
    }
  }
  if (deferRingIngest && !dxmt9::d3d9::drainDirectQueueForBufferLock(b, flags)) {
    if (data) *data = nullptr;
    return dxmt9::core::D3DERR_DEVICELOST;
  }
  if (desc.pool == dxmt9::core::Pool::Default && (desc.usage & dxmt9::core::UsageDynamic) != 0u &&
      (flags & kD3DLockDiscard) == 0u) {
    (void)b->obj->seedStorageFromActiveBacking();
  }
  auto lock = b->obj->lock(offset, actualSize, lockFlagsToCore(flags));
  *data = lock.data;
  bool shadowCopy = false;
  std::uint64_t shadowAllocNs = 0;
  std::uint64_t shadowCopyNs = 0;
  if (lock.data && requiresWow64PointerShadow() && !pointerRangeFits32Bit(lock.data, actualSize)) {
    const uint32_t desiredShadowSize =
        (desc.size > 0u && desc.size <= 64u * 1024u * 1024u) ? desc.size : actualSize;
    if (!b->wow64Lock.shadow || b->wow64Lock.shadow.size < desiredShadowSize) {
      if (!b->wow64Lock.shadow || b->wow64Lock.shadow.size < actualSize) {
        releaseShadowLock(b->wow64Lock);
        const auto allocStart = perfEnabled ? std::chrono::steady_clock::now()
                                            : std::chrono::steady_clock::time_point{};
        b->wow64Lock.shadow = acquireLow4GB(desiredShadowSize);
        if (!b->wow64Lock.shadow && desiredShadowSize != actualSize) {
          b->wow64Lock.shadow = acquireLow4GB(actualSize);
        }
        if (perfEnabled) {
          shadowAllocNs +=
              static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                             std::chrono::steady_clock::now() - allocStart)
                                             .count());
        }
      }
    }
    if (!b->wow64Lock.shadow) {
      dxmt9DebugLog("buffer_lock shadow alloc failed buffer=%p native=%p size=%u",
                    static_cast<void*>(b), lock.data, actualSize);
      b->obj->unlock();
      *data = nullptr;
      return dxmt9::core::D3DERR_INVALIDCALL;
    }
    const bool useOffsetShadow =
        b->wow64Lock.shadow.size >= static_cast<std::size_t>(offset) + actualSize;
    const std::size_t shadowOffset = useOffsetShadow ? static_cast<std::size_t>(offset) : 0u;
    void* const shadowDst = static_cast<std::uint8_t*>(b->wow64Lock.shadow.ptr) + shadowOffset;
    b->wow64Lock.nativePtr = lock.data;
    b->wow64Lock.rowBytes = actualSize;
    b->wow64Lock.rows = 1;
    b->wow64Lock.shadowOffset = shadowOffset;
    b->wow64Lock.active = true;
    const bool isDynamic = (b->desc.usage & 0x00000200u) != 0u;
    const bool isWriteOnly = (b->desc.usage & 0x00000008u) != 0u;
    const bool isDiscard = (flags & kD3DLockDiscard) != 0u;
    const bool isReadOnly = (flags & kD3DLockReadOnly) != 0u;
    const bool unwrittenFullWriteOnly = !isReadOnly && !isDynamic && isWriteOnly && !b->written &&
                                        !b->sharedOpened && offset == 0u && actualSize == desc.size;
    // C40: widened DYNAMIC|WRITEONLY NOOVERWRITE fallback locks must still
    // pre-copy existing bytes into the WoW64 shadow because Unlock writes back
    // the full widened span.
    const bool skipShadowPreCopy =
        unwrittenFullWriteOnly || (!isReadOnly && isDynamic && isDiscard);
    if (!skipShadowPreCopy) {
      const auto copyStart =
          perfEnabled ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
      std::memcpy(shadowDst, lock.data, actualSize);
      if (perfEnabled) {
        shadowCopyNs +=
            static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                           std::chrono::steady_clock::now() - copyStart)
                                           .count());
      }
    }
    shadowCopy = true;
    *data = shadowDst;
    dxmt9DebugLog("buffer_lock shadow buffer=%p native=%p shadow=%p size=%u", static_cast<void*>(b),
                  lock.data, *data, actualSize);
  }
  if (perfEnabled) {
    const auto elapsedNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
                               std::chrono::steady_clock::now() - start)
                               .count();
    dxmt9::perf::countD3D9BufferLock(static_cast<std::uint64_t>(elapsedNs), actualSize,
                                     shadowAllocNs, shadowCopyNs, flags, b->desc.usage,
                                     static_cast<std::uint32_t>(b->desc.pool),
                                     offset == 0u && actualSize == desc.size, shadowCopy);
  }
  dxmt9DebugLog("buffer_lock ok buffer=%p handle=0x%llx data=%p", static_cast<void*>(b),
                static_cast<unsigned long long>(handle), *data);
  b->lockMode = dxmt9::d3d9::generated::ProviderBufferLockMode::CoreBacked;
  b->lastLockReadOnly = (flags & kD3DLockReadOnly) != 0;
  b->lastLockOffset = offset;
  b->lastLockSize = actualSize;
  b->lastLockFlags = flags;
  b->lastLockSucceeded = true;
  return dxmt9::core::D3D_OK;
}

extern "C" int32_t dxmt9c_buffer_unlock(D9CBuffer* b) {
  if (!dxmt9::d3d9::drainDirectQueueForBufferUnlock(b)) {
    return dxmt9::core::D3DERR_DEVICELOST;
  }
  if (!b || !b->obj) {
    return dxmt9::core::D3DERR_INVALIDCALL;
  }
  const auto start = std::chrono::steady_clock::now();
  const bool shadowActive = b->wow64Lock.active;
  const bool wasReadOnly = b->lastLockReadOnly;
  switch (b->lockMode) {
    case dxmt9::d3d9::generated::ProviderBufferLockMode::DrawTimeUpload: {
      b->lockMode = dxmt9::d3d9::generated::ProviderBufferLockMode::None;
      if (!wasReadOnly) {
        b->written = true;
        b->drawTimeUploadPending = true;
        b->drawTimeUploadCleanSubmits = 0u;
        if (b->device) {
          std::lock_guard dtuLock(b->device->drawTimeUploadMutex);
          if (!b->inDeviceDrawTimeUploadList) {
            b->device->drawTimeUploadBuffers.push_back(b);
            b->inDeviceDrawTimeUploadList = true;
          }
          b->device->hasDrawTimeUploadBuffers.store(true, std::memory_order_release);
        } else if (const auto upper = b->obj->backend()) {
          const std::size_t sizeBytes = static_cast<std::size_t>(b->obj->desc().size);
          const auto* src = b->drawTimeUploadLow4.ptr
                                ? static_cast<const std::uint8_t*>(b->drawTimeUploadLow4.ptr)
                                : b->drawTimeUploadCpu.data();
          if (src != nullptr && sizeBytes != 0u) {
            upper->uploadBufferData(b->obj->handle(),
                                    std::span<const std::uint8_t>(src, sizeBytes));
          }
        }
      }
      b->lastLockReadOnly = false;
      b->lastLockOffset = 0;
      b->lastLockSize = 0;
      b->lastLockFlags = 0;
      b->lastLockSucceeded = false;
      const auto elapsedNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
                                 std::chrono::steady_clock::now() - start)
                                 .count();
      dxmt9::perf::countD3D9BufferUnlock(static_cast<std::uint64_t>(elapsedNs), 0u, 0u, 0u,
                                         !wasReadOnly, false);
      return dxmt9::core::D3D_OK;
    }
    case dxmt9::d3d9::generated::ProviderBufferLockMode::DirectUmaManaged:
    case dxmt9::d3d9::generated::ProviderBufferLockMode::ManagedPartialPatch: {
      const bool wasPartialPatch =
          b->lockMode == dxmt9::d3d9::generated::ProviderBufferLockMode::ManagedPartialPatch;
      bool patchOk = true;
      if (wasPartialPatch) {
        const std::uint8_t* patchSrc = b->managedPartialPatchSrc;
        b->managedPartialPatchSrc = nullptr;
        const std::uint8_t* backingPtr = b->managedPartialPatchBackingPtr;
        b->managedPartialPatchBackingPtr = nullptr;
        const bool hadPendingGpuPatches = b->managedPartialPatchHasPendingGpuPatches;
        b->managedPartialPatchHasPendingGpuPatches = false;
        if (patchSrc != nullptr && b->lastLockSize != 0u) {
          if (b->device) {
            // Stage and coalesce into this buffer's dirty-range list; the merged
            // spans upload as one batched GPU patch right before the next draw.
            // Never read `backingPtr` for gap-bridging while GPU blits are active.
            std::uint64_t unlockProducerSeq = 0u;
            std::uint64_t unlockConsumerSeq = 0u;
            if (b->device->sharedCommandRing && b->device->sharedCommandRing->header) {
              const auto* ringHdr = b->device->sharedCommandRing->header;
              unlockProducerSeq = __atomic_load_n(&ringHdr->producerSeq, __ATOMIC_ACQUIRE);
              unlockConsumerSeq = __atomic_load_n(&ringHdr->consumerSeq, __ATOMIC_ACQUIRE);
            }
            std::lock_guard dirtyLock(b->device->dirtyManagedPatchesMutex);
            bool sealOk = true;
            if (!b->managedDirtyRanges.empty() &&
                b->managedDirtyAfterProducerSeq != unlockProducerSeq) {
              sealOk = sealBufferDirtyRangesLocked(b->device, b);
            }
            if (!sealOk) {
              patchOk = false;
            } else {
              if (b->managedDirtyRanges.empty()) {
                b->managedDirtyAfterProducerSeq = unlockProducerSeq;
              }
              bool hasDeferredForBuffer = false;
              for (const auto& pf : b->device->deferredManagedPatchFlushes) {
                if (pf.obj.get() == b->obj.get() && pf.payload) {
                  hasDeferredForBuffer = true;
                  break;
                }
              }
              const bool forbidBackingRead = hadPendingGpuPatches || hasDeferredForBuffer ||
                                             (unlockConsumerSeq < unlockProducerSeq);
              b->managedDirtyRanges.addRange(
                  b->lastLockOffset, std::span<const std::uint8_t>(patchSrc, b->lastLockSize),
                  forbidBackingRead ? nullptr : backingPtr,
                  forbidBackingRead ? 0u : b->obj->desc().size);
              if (!b->inDeviceDirtyManagedList) {
                b->device->dirtyManagedPatchBuffers.push_back(b);
                b->inDeviceDirtyManagedList = true;
              }
              b->device->hasDirtyManagedPatches.store(true, std::memory_order_release);
              patchOk = true;
            }
          } else if (const auto upper = b->obj->backend()) {
            patchOk = upper->patchManagedBufferRangeGpu(
                b->obj->handle(), b->lastLockOffset,
                std::span<const std::uint8_t>(patchSrc, b->lastLockSize));
          } else {
            patchOk = false;
          }
        } else {
          patchOk = false;
        }
      }
      if (b->wow64Lock.active) {
        if (!wasReadOnly && b->wow64Lock.nativePtr && b->wow64Lock.shadow.ptr &&
            b->wow64Lock.rowBytes != 0u) {
          std::memcpy(
              b->wow64Lock.nativePtr,
              static_cast<const std::uint8_t*>(b->wow64Lock.shadow.ptr) + b->wow64Lock.shadowOffset,
              b->wow64Lock.rowBytes);
        }
        b->wow64Lock.shadowOffset = 0u;
        b->wow64Lock.active = false;
      }
      if (b->managedUmaRemap) {
        unmapLow4GBRemap(b->managedUmaRemap);
        b->managedUmaRemap = {};
      }
      b->lockMode = dxmt9::d3d9::generated::ProviderBufferLockMode::None;
      b->directUmaManagedBackingPtr = nullptr;
      if (!wasReadOnly) {
        b->written = true;
      }
      b->lastLockReadOnly = false;
      b->lastLockOffset = 0;
      b->lastLockSize = 0;
      b->lastLockFlags = 0;
      b->lastLockSucceeded = false;
      const auto elapsedNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
                                 std::chrono::steady_clock::now() - start)
                                 .count();
      dxmt9::perf::countD3D9BufferUnlock(static_cast<std::uint64_t>(elapsedNs), 0u, 0u, 0u,
                                         !wasReadOnly, false);
      return patchOk ? dxmt9::core::D3D_OK : dxmt9::core::D3DERR_DEVICELOST;
    }
    case dxmt9::d3d9::generated::ProviderBufferLockMode::None:
    case dxmt9::d3d9::generated::ProviderBufferLockMode::CoreBacked:
      break;
  }
  std::uint64_t writebackNs = 0;
  std::uint64_t writebackBytes = 0;
  std::uint64_t coreNs = 0;
  bool directRangeUnlocked = false;
  if (b->wow64Lock.active) {
    const auto* shadowSrc =
        static_cast<const std::uint8_t*>(b->wow64Lock.shadow.ptr) + b->wow64Lock.shadowOffset;
    if (!b->lastLockReadOnly) {
      if (b->obj->canDirectUnlockRange(b->wow64Lock.rowBytes)) {
        const auto coreStart = std::chrono::steady_clock::now();
        b->obj->unlockDirectRange(std::span<const std::uint8_t>(shadowSrc, b->wow64Lock.rowBytes));
        coreNs = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                                std::chrono::steady_clock::now() - coreStart)
                                                .count());
        directRangeUnlocked = true;
      } else {
        const auto writebackStart = std::chrono::steady_clock::now();
        std::memcpy(b->wow64Lock.nativePtr, shadowSrc, b->wow64Lock.rowBytes);
        writebackNs =
            static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                           std::chrono::steady_clock::now() - writebackStart)
                                           .count());
        writebackBytes = b->wow64Lock.rowBytes;
        dxmt9DebugLog("buffer_unlock shadow writeback buffer=%p native=%p shadow=%p size=%u",
                      static_cast<void*>(b), b->wow64Lock.nativePtr,
                      static_cast<const void*>(shadowSrc), b->wow64Lock.rowBytes);
      }
    } else {
      dxmt9DebugLog("buffer_unlock shadow readonly buffer=%p native=%p shadow=%p size=%u",
                    static_cast<void*>(b), b->wow64Lock.nativePtr,
                    static_cast<const void*>(shadowSrc), b->wow64Lock.rowBytes);
    }
    clearShadowLockState(b->wow64Lock);
  }
  if (!directRangeUnlocked) {
    const auto coreStart = std::chrono::steady_clock::now();
    b->obj->unlock(!b->lastLockReadOnly);
    coreNs = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                            std::chrono::steady_clock::now() - coreStart)
                                            .count());
  }
  if (!wasReadOnly) {
    b->written = true;
  }
  b->lockMode = dxmt9::d3d9::generated::ProviderBufferLockMode::None;
  b->lastLockReadOnly = false;
  b->lastLockOffset = 0;
  b->lastLockSize = 0;
  b->lastLockFlags = 0;
  b->lastLockSucceeded = false;
  const auto elapsedNs = static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - start)
          .count());
  dxmt9::perf::countD3D9BufferUnlock(elapsedNs, writebackNs, coreNs, writebackBytes, !wasReadOnly,
                                     shadowActive);
  return dxmt9::core::D3D_OK;
}

extern "C" int32_t dxmt9c_buffer_read_subrange(D9CBuffer* b, uint32_t offset, uint32_t size,
                                               void* dst) {
  if (!b || !b->obj) {
    return dxmt9::core::D3DERR_INVALIDCALL;
  }
  if (size == 0u) {
    return dxmt9::core::D3D_OK;
  }
  if (!dst || offset > b->desc.size || size > b->desc.size - offset) {
    return dxmt9::core::D3DERR_INVALIDCALL;
  }
  if (b->lockMode == dxmt9::d3d9::generated::ProviderBufferLockMode::DrawTimeUpload) {
    const auto* src = b->drawTimeUploadLow4.ptr
                          ? static_cast<const std::uint8_t*>(b->drawTimeUploadLow4.ptr)
                          : b->drawTimeUploadCpu.data();
    if (!src) return dxmt9::core::D3DERR_INVALIDCALL;
    std::memcpy(dst, src + offset, size);
    return dxmt9::core::D3D_OK;
  }
  const auto& desc = b->obj->desc();
  // C27 / A28: drain the DirectWire queue (which ingests SharedCommandRing,
  // flushes deferred MANAGED patches in chronological order, and waits for GPU
  // completion) before reading active GPU-visible contents.
  if (b->device != nullptr && desc.pool != dxmt9::core::Pool::SystemMem) {
    if (!dxmt9::d3d9::drainDirectQueue(b->device, "dxmt9c_buffer_read_subrange")) {
      return dxmt9::core::D3DERR_DEVICELOST;
    }
  }
  const auto readSource = dxmt9::d3d9::generated::planProviderBufferReadSource(
      b->lockMode, static_cast<std::uint32_t>(b->desc.pool), b->desc.usage, b->obj->locked(),
      b->obj->hasCpuStorage());
  switch (readSource) {
    case dxmt9::d3d9::generated::ProviderBufferReadSource::DrawTimeUpload:
      break;
    case dxmt9::d3d9::generated::ProviderBufferReadSource::ManagedPartialPatch:
      if (b->managedPartialPatchBackingPtr) {
        if (b->device) {
          std::lock_guard dirtyLock(b->device->dirtyManagedPatchesMutex);
          b->managedDirtyRanges.seedFromStaged(offset, size, static_cast<std::uint8_t*>(dst),
                                               b->managedPartialPatchBackingPtr, b->desc.size);
        } else {
          std::memcpy(dst, b->managedPartialPatchBackingPtr + offset, size);
        }
        return dxmt9::core::D3D_OK;
      }
      break;
    case dxmt9::d3d9::generated::ProviderBufferReadSource::DirectUmaManaged:
      if (b->directUmaManagedBackingPtr) {
        std::memcpy(dst, b->directUmaManagedBackingPtr + offset, size);
        return dxmt9::core::D3D_OK;
      }
      break;
    case dxmt9::d3d9::generated::ProviderBufferReadSource::ManagedGpuReadback:
      if (const auto upper = b->obj->backend(); upper && desc.size > 0u) {
        std::vector<std::uint8_t> backing(static_cast<std::size_t>(desc.size));
        if (upper->readActiveBufferContents(b->obj->handle(), backing)) {
          if (b->device) {
            std::lock_guard dirtyLock(b->device->dirtyManagedPatchesMutex);
            b->managedDirtyRanges.seedFromStaged(offset, size, static_cast<std::uint8_t*>(dst),
                                                 backing.data(), desc.size);
          } else {
            std::memcpy(dst, backing.data() + offset, size);
          }
          return dxmt9::core::D3D_OK;
        }
      }
      break;
    case dxmt9::d3d9::generated::ProviderBufferReadSource::DynamicSeedAndStorage:
      (void)b->obj->seedStorageFromActiveBacking();
      break;
    case dxmt9::d3d9::generated::ProviderBufferReadSource::CoreStorageOrTempLock:
      break;
  }
  if (b->obj->readStorageRange(offset, size, dst)) {
    return dxmt9::core::D3D_OK;
  }
  if (!b->obj->locked()) {
    auto lock = b->obj->lock(offset, size, lockFlagsToCore(kD3DLockReadOnly));
    if (lock.data) {
      std::memcpy(dst, lock.data, size);
      b->obj->unlock(false);
      return dxmt9::core::D3D_OK;
    }
  }
  std::memset(dst, 0, size);
  return dxmt9::core::D3D_OK;
}

namespace {

bool resolveBufferRangeUploadSpecs(D9CDevice* device, const D9CBufferRangeUpload* ranges,
                                   uint32_t rangeCount, uint32_t dataBytes, bool dataPtrPresent,
                                   std::span<void*> objectsSpan,
                                   std::span<dxmt9::core::BufferRangeUploadSpec> specsSpan,
                                   std::uint64_t& outTotalBytes) {
  const std::span<const D9CBufferRangeUpload> rangeSpan(ranges, rangeCount);
  if (!device->wireObjects.resolveBorrowedBatch(D9C_CHUNK_HANDLE_KIND_BUFFER, rangeSpan,
                                                objectsSpan)) {
    return false;
  }
  outTotalBytes = 0u;
  for (uint32_t i = 0u; i < rangeCount; ++i) {
    auto* buf = static_cast<D9CBuffer*>(objectsSpan[i]);
    if (!buf || !buf->obj) {
      return false;
    }
    const auto& r = ranges[i];
    const bool isDirectSlabSwitch =
        (r.flags & D9C_BUFFER_RANGE_UPLOAD_FLAG_DIRECT_SLAB_SWITCH) != 0u;
    if (isDirectSlabSwitch) {
      if (r.flags != D9C_BUFFER_RANGE_UPLOAD_FLAG_DIRECT_SLAB_SWITCH || r.size != 0u ||
          r.srcOffset >= D9C_BUFFER_DIRECT_RING_MAX_SLABS) {
        return false;
      }
    } else if ((r.flags & ~D9C_BUFFER_RANGE_UPLOAD_FLAG_DISCARD) != 0u || r.srcOffset > dataBytes ||
               r.size > dataBytes - r.srcOffset || (r.size != 0u && !dataPtrPresent)) {
      return false;
    }
    specsSpan[i] = {
        .handleValue = buf->obj->handle().value,
        .dstOffset = r.dstOffset,
        .srcOffset = r.srcOffset,
        .size = r.size,
        .flags = r.flags,
    };
    outTotalBytes += r.size;
  }
  return true;
}

}  // namespace

namespace dxmt9::d3d9 {

bool prepareSharedUploadRingChunkBatchForIngress(
    D9CDevice* device, std::span<const SharedUploadChunkRecordInput> records,
    std::vector<dxmt9::direct_wire::DirectInStreamUpload>& outUploads, bool* outAnyZeroCopy,
    std::uint64_t replayToken) noexcept {
  if (outAnyZeroCopy) *outAnyZeroCopy = false;
  if (records.empty()) return true;
  if (!device || !device->sharedUploadRing || !device->sharedUploadRing->header ||
      !device->sharedUploadRing->data) {
    return false;
  }
  const auto& ring = device->sharedUploadRing;
  const auto& upper = device->dev().upperDevice();
  if (!upper) return false;
  try {
    const std::size_t nRecs = records.size();
    std::size_t totalRanges = 0u;
    for (const auto& rec : records) {
      if (!rec.ranges || rec.rangeCount == 0u) return false;
      totalRanges += rec.rangeCount;
    }

    struct BatchIngressScratch {
      std::vector<void*> allObjects;
      std::vector<dxmt9::core::BufferRangeUploadSpec> allSpecs;
      std::vector<std::size_t> recOffsets;
      std::vector<dxmt9::core::BufferRangeUploadSpec> batchedCopySpecs;
      std::vector<std::uint32_t> copySpecOwnerRec;
      std::vector<dxmt9::direct_wire::DirectBufferUploadCopy> allCopies;
      std::vector<dxmt9::direct_wire::DirectBufferUploadOverride> allPoolOverrides;
    };
    thread_local BatchIngressScratch batchScratch;
    auto& allObjects = batchScratch.allObjects;
    auto& allSpecs = batchScratch.allSpecs;
    auto& recOffsets = batchScratch.recOffsets;
    auto& batchedCopySpecs = batchScratch.batchedCopySpecs;
    auto& copySpecOwnerRec = batchScratch.copySpecOwnerRec;
    auto& allCopies = batchScratch.allCopies;
    auto& allPoolOverrides = batchScratch.allPoolOverrides;
    allObjects.resize(totalRanges);
    allSpecs.resize(totalRanges);
    recOffsets.assign(nRecs, 0u);
    std::size_t cursor = 0u;
    for (std::size_t ri = 0u; ri < nRecs; ++ri) {
      recOffsets[ri] = cursor;
      std::uint64_t totalBytes = 0u;
      if (!resolveBufferRangeUploadSpecs(
              device, records[ri].ranges, records[ri].rangeCount, ring->capacity, true,
              std::span<void*>(allObjects.data() + cursor, records[ri].rangeCount),
              std::span<dxmt9::core::BufferRangeUploadSpec>(allSpecs.data() + cursor,
                                                            records[ri].rangeCount),
              totalBytes)) {
        return false;
      }
      cursor += records[ri].rangeCount;
    }

    const bool ringHwReady = ring->metalBufferHandle != 0u && ring->metalGpuAddress != 0u;
    constexpr std::size_t kNoOverridePlaceholder = std::numeric_limits<std::size_t>::max();
    thread_local std::vector<std::size_t> copySpecOverrideSlot;
    batchedCopySpecs.clear();
    copySpecOwnerRec.clear();
    copySpecOverrideSlot.clear();
    batchedCopySpecs.reserve(totalRanges);
    copySpecOwnerRec.reserve(totalRanges);
    copySpecOverrideSlot.reserve(totalRanges);

    const std::size_t baseOutIdx = outUploads.size();
    outUploads.resize(baseOutIdx + nRecs);
    bool anyZeroCopy = false;

    for (std::size_t ri = 0u; ri < nRecs; ++ri) {
      const auto& rec = records[ri];
      auto& up = outUploads[baseOutIdx + ri];
      up.recordIndex = rec.recordIndex;
      up.ringHeader = ring->header;
      up.consumerTracker = &ring->consumerTracker;
      up.ringData = ring->data;
      up.ringCapacity = ring->capacity;
      up.advanceConsumerCursor = rec.newProducerCursor;
      const bool canZc = ringHwReady && !rec.zeroCopyEligible.empty() &&
                         rec.zeroCopyEligible.size() == rec.rangeCount;
      for (std::uint32_t i = 0u; i < rec.rangeCount; ++i) {
        const auto& s = allSpecs[recOffsets[ri] + i];
        if (s.handleValue != 0u) {
          const dxmt9::core::Handle bh{s.handleValue};
          if (std::find(up.touchedBuffers.begin(), up.touchedBuffers.end(), bh) ==
              up.touchedBuffers.end()) {
            up.touchedBuffers.push_back(bh);
          }
        }
        const bool isDirectSlabSwitch =
            (s.flags & D9C_BUFFER_RANGE_UPLOAD_FLAG_DIRECT_SLAB_SWITCH) != 0u;
        if (isDirectSlabSwitch) {
          const std::uint8_t zcMode = canZc ? rec.zeroCopyEligible[i] : 0u;
          auto* buf = static_cast<D9CBuffer*>(allObjects[recOffsets[ri] + i]);
          if (zcMode == 3u && replayToken == 0u && buf && s.srcOffset < buf->directRingSlabCount &&
              buf->directRingSlabMetalMeta[s.srcOffset].backingIdentity != 0u) {
            const auto& meta = buf->directRingSlabMetalMeta[s.srcOffset];
            up.overrides.push_back(dxmt9::direct_wire::DirectBufferUploadOverride{
                .buffer = dxmt9::core::Handle{s.handleValue},
                .backingIdentity = meta.backingIdentity,
                .gpuAddress = meta.gpuAddress,
                .contentsAddress = meta.contentsAddress,
                .offset = meta.subOffset,
                .size = buf->desc.size,
                .zeroCopyRing = true,
                .isSliceOverride = false,
                .isDiscard = true,
            });
            dxmt9::perf::countUmaRingBufZeroCopyHit();
            continue;
          }
          batchedCopySpecs.push_back(s);
          copySpecOwnerRec.push_back(static_cast<std::uint32_t>(ri));
          copySpecOverrideSlot.push_back(up.overrides.size());
          up.overrides.emplace_back();
          dxmt9::perf::countUmaRingBufZeroCopyHit();
          continue;
        }
        const bool isDiscard = (s.flags & D9C_BUFFER_RANGE_UPLOAD_FLAG_DISCARD) != 0u;
        const std::uint8_t zcMode = canZc ? rec.zeroCopyEligible[i] : 0u;
        const bool isZeroCopyFull = zcMode == 1u && isDiscard && s.dstOffset == 0u && s.size > 0u;
        const bool isZeroCopySlice = zcMode == 2u && !isDiscard && s.size > 0u;
        if (isZeroCopyFull || isZeroCopySlice) {
          up.overrides.push_back(dxmt9::direct_wire::DirectBufferUploadOverride{
              .buffer = dxmt9::core::Handle{s.handleValue},
              .backingIdentity = ring->metalBufferHandle,
              .gpuAddress = ring->metalGpuAddress,
              .contentsAddress = static_cast<std::uint64_t>(
                  reinterpret_cast<std::uintptr_t>(ring->data + s.srcOffset)),
              .offset = static_cast<std::uint64_t>(ring->dataBaseOffset) + s.srcOffset,
              .dstOffset = s.dstOffset,
              .size = s.size,
              .zeroCopyRing = true,
              .isSliceOverride = isZeroCopySlice,
              .isDiscard = isDiscard,
          });
          up.deferConsumerAdvanceToGpu = true;
          anyZeroCopy = true;
          dxmt9::perf::countUmaRingBufZeroCopyHit();
        } else {
          batchedCopySpecs.push_back(s);
          copySpecOwnerRec.push_back(static_cast<std::uint32_t>(ri));
          if (isDiscard) {
            copySpecOverrideSlot.push_back(up.overrides.size());
            up.overrides.emplace_back();
          } else {
            copySpecOverrideSlot.push_back(kNoOverridePlaceholder);
          }
          dxmt9::perf::countUmaRingBufCopyFallback(s.size, isDiscard, !canZc);
        }
      }
    }

    if (!batchedCopySpecs.empty()) {
      allCopies.clear();
      allPoolOverrides.clear();
      std::uint64_t totalOffloadBytes = 0u;
      if (!upper->prepareOffloadedBufferDataRanges(batchedCopySpecs, ring->data, ring->capacity,
                                                   allCopies, totalOffloadBytes, &allPoolOverrides,
                                                   replayToken)) {
        allCopies.clear();
        allPoolOverrides.clear();
        outUploads.resize(baseOutIdx);
        return false;
      }
      // Distribute copies and DISCARD overrides back to their originating upload records
      // in exact API chronological order using reserved override placeholder slots.
      std::size_t copyIdx = 0u;
      std::size_t ovIdx = 0u;
      for (std::size_t si = 0u; si < batchedCopySpecs.size(); ++si) {
        const auto& s = batchedCopySpecs[si];
        auto& dstUp = outUploads[baseOutIdx + copySpecOwnerRec[si]];
        if ((s.flags & (D9C_BUFFER_RANGE_UPLOAD_FLAG_DISCARD |
                        D9C_BUFFER_RANGE_UPLOAD_FLAG_DIRECT_SLAB_SWITCH)) != 0u &&
            ovIdx < allPoolOverrides.size() &&
            allPoolOverrides[ovIdx].buffer.value == s.handleValue) {
          const std::size_t slotIdx = copySpecOverrideSlot[si];
          if (slotIdx != kNoOverridePlaceholder && slotIdx < dstUp.overrides.size()) {
            dstUp.overrides[slotIdx] = std::move(allPoolOverrides[ovIdx++]);
          } else {
            dstUp.overrides.push_back(std::move(allPoolOverrides[ovIdx++]));
          }
        }
        if (s.size > 0u && copyIdx < allCopies.size() &&
            allCopies[copyIdx].srcOffset == s.srcOffset && allCopies[copyIdx].size == s.size) {
          dstUp.totalBytes += allCopies[copyIdx].size;
          dstUp.copies.push_back(std::move(allCopies[copyIdx++]));
        }
      }
      while (ovIdx < allPoolOverrides.size()) {
        outUploads[baseOutIdx + copySpecOwnerRec.back()].overrides.push_back(
            std::move(allPoolOverrides[ovIdx++]));
      }
      while (copyIdx < allCopies.size()) {
        outUploads[baseOutIdx + copySpecOwnerRec.back()].totalBytes += allCopies[copyIdx].size;
        outUploads[baseOutIdx + copySpecOwnerRec.back()].copies.push_back(
            std::move(allCopies[copyIdx++]));
      }
      // Drop any unfilled override placeholders in case a spec did not emit a pool override.
      for (std::size_t ri = 0u; ri < nRecs; ++ri) {
        auto& ovs = outUploads[baseOutIdx + ri].overrides;
        ovs.erase(std::remove_if(ovs.begin(), ovs.end(),
                                 [](const dxmt9::direct_wire::DirectBufferUploadOverride& ov) {
                                   return !ov.buffer;
                                 }),
                  ovs.end());
      }
      allCopies.clear();
      allPoolOverrides.clear();
    }

    if (outAnyZeroCopy) *outAnyZeroCopy = anyZeroCopy;
    return true;
  } catch (...) {
    return false;
  }
}

}  // namespace dxmt9::d3d9

extern "C" int32_t dxmt9c_device_upload_shared_ring_ranges(D9CDevice* device,
                                                           const D9CBufferRangeUpload* ranges,
                                                           uint32_t rangeCount,
                                                           uint64_t newProducerCursor) {
  DXMT9_TERMINAL_OR_RETURN(device);
  if (!device || !device->sharedUploadRing || !device->sharedUploadRing->header ||
      !device->sharedUploadRing->data) {
    return dxmt9::core::D3DERR_INVALIDCALL;
  }
  {
    const auto ingestHr = dxmt9::d3d9::waitForSharedCommandRingIngested(device);
    if (ingestHr != dxmt9::core::D3D_OK) return ingestHr;
  }
  const auto& ring = device->sharedUploadRing;
  const auto& upper = device->dev().upperDevice();
  if (!upper) {
    return dxmt9::core::D3DERR_INVALIDCALL;
  }
  auto* encodeQueue = upper->directEncodeQueue();
  if (rangeCount == 0u) {
    if (newProducerCursor != dxmt9::d3d9::kSharedUploadNoAdvance) {
      if (encodeQueue && !encodeQueue->isStoppedOrFailStoppedFast()) {
        dxmt9::direct_wire::DirectBufferUploadTask task;
        task.ringHeader = ring->header;
        task.consumerTracker = &ring->consumerTracker;
        task.ringData = ring->data;
        task.ringCapacity = ring->capacity;
        task.advanceConsumerCursor = newProducerCursor;
        if (!encodeQueue->enqueueBufferUpload(std::move(task), true)) {
          ring->consumerTracker.completeNonDeferredUpload(newProducerCursor, ring->header);
        }
      } else {
        ring->consumerTracker.completeNonDeferredUpload(newProducerCursor, ring->header);
      }
    }
    return dxmt9::core::D3D_OK;
  }
  if (!ranges) {
    return dxmt9::core::D3DERR_INVALIDCALL;
  }
  const bool perfEnabled = dxmt9::perf::enabled();
  const auto start =
      perfEnabled ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
  constexpr std::size_t kStackCap = 64u;
  std::array<void*, kStackCap> stackObjects{};
  std::array<dxmt9::core::BufferRangeUploadSpec, kStackCap> stackSpecs{};
  std::vector<void*> heapObjects;
  std::vector<dxmt9::core::BufferRangeUploadSpec> heapSpecs;
  std::span<void*> objectsSpan;
  std::span<dxmt9::core::BufferRangeUploadSpec> specsSpan;
  if (rangeCount <= kStackCap) {
    objectsSpan = std::span<void*>(stackObjects.data(), rangeCount);
    specsSpan = std::span<dxmt9::core::BufferRangeUploadSpec>(stackSpecs.data(), rangeCount);
  } else {
    heapObjects.resize(rangeCount);
    heapSpecs.resize(rangeCount);
    objectsSpan = heapObjects;
    specsSpan = heapSpecs;
  }
  std::uint64_t totalBytes = 0u;
  if (!resolveBufferRangeUploadSpecs(device, ranges, rangeCount, ring->capacity, true, objectsSpan,
                                     specsSpan, totalBytes)) {
    return dxmt9::core::D3DERR_INVALIDCALL;
  }
  std::vector<dxmt9::direct_wire::DirectBufferUploadCopy> copies;
  std::uint64_t offloadBytes = 0u;
  auto replayToken = upper->beginReplayToken();
  if (!upper->prepareOffloadedBufferDataRanges(specsSpan, ring->data, ring->capacity, copies,
                                               offloadBytes, nullptr, replayToken.token())) {
    return dxmt9::core::D3DERR_INVALIDCALL;
  }
  dxmt9::direct_wire::DirectBufferUploadTask task;
  task.ringHeader = ring->header;
  task.consumerTracker = &ring->consumerTracker;
  task.ringData = ring->data;
  task.ringCapacity = ring->capacity;
  task.advanceConsumerCursor = newProducerCursor;
  task.copies = std::move(copies);
  task.totalBytes = offloadBytes;
  task.replayToken = std::move(replayToken);
  bool offloaded = false;
  if (encodeQueue && !encodeQueue->isStoppedOrFailStoppedFast()) {
    offloaded = encodeQueue->enqueueBufferUploadPreserve(task, true);
  }
  if (!offloaded) {
    for (const auto& c : task.copies) {
      if (c.size != 0u) {
        std::memcpy(c.dst, ring->data + c.srcOffset, c.size);
      }
    }
    if (newProducerCursor != dxmt9::d3d9::kSharedUploadNoAdvance) {
      ring->consumerTracker.completeNonDeferredUpload(newProducerCursor, ring->header);
    }
  }
  if (perfEnabled) {
    const auto elapsedNs =
        static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                       std::chrono::steady_clock::now() - start)
                                       .count());
    dxmt9::perf::countD3D9BufferUploadRange(elapsedNs, totalBytes, false);
  }
  return dxmt9::core::D3D_OK;
}

extern "C" int32_t dxmt9c_buffer_get_desc(D9CBuffer* b, D9CBufferDesc* out) {
  DXMT9_TERMINAL_OR_RETURN(b);
  if (!b || !out) {
    return dxmt9::core::D3DERR_INVALIDCALL;
  }
  *out = b->desc;
  return dxmt9::core::D3D_OK;
}

namespace {

static_assert(D9C_BUFFER_DIRECT_RING_MAX_SLABS == dxmt9::resources::kDirectRingMaxSlabs);

// Own the VA reservation and any aliases until the pool accepts the complete
// mapping. No operation after publication needs a second allocation.
class PendingDirectRing final : public dxmt9::resources::DirectRingMapper {
public:
  PendingDirectRing(const dxmt9::resources::DirectRingPlan& plan, std::uint32_t size,
                    bool allowHigh) noexcept
      : plan_(plan), size_(size), allowHigh_(allowHigh) {}
  PendingDirectRing(const PendingDirectRing&) = delete;
  PendingDirectRing& operator=(const PendingDirectRing&) = delete;

  ~PendingDirectRing() {
    if (published_) return;
    for (const auto& remap : remaps_) {
      if (remap) unmapLow4GBRemap(remap);
    }
    directDynamicRingVaBudgetUsed().fetch_sub(plan_.vaBytes, std::memory_order_relaxed);
  }

  bool prepare(std::span<void* const> contents, std::uint32_t slabSize) noexcept override {
    if (contents.size() != plan_.slabs || slabSize != size_) return false;
    const auto mappings = plan_.packed.packed ? 1u : plan_.slabs;
    const auto bytes = plan_.vaBytes / mappings;
    constexpr std::uint64_t lowLimit = 1ull << 32u;
    for (std::uint32_t i = 0u; i < mappings; ++i) {
      const auto raw = reinterpret_cast<std::uintptr_t>(contents[i]);
      if (!raw) return false;
      if (raw <= lowLimit - bytes) {
        addresses_[i] = raw;
      } else {
        remaps_[i] = remapMemoryToLow4GB(contents[i], bytes);
        if (remaps_[i])
          addresses_[i] = reinterpret_cast<std::uintptr_t>(remaps_[i].ptr);
        else if (allowHigh_)
          addresses_[i] = raw;
        else
          return false;
      }
    }
    if (plan_.packed.packed) {
      for (std::uint32_t i = 1u; i < plan_.slabs; ++i) {
        addresses_[i] = addresses_[0] + static_cast<std::uint64_t>(i) * plan_.packed.subStride;
      }
    }
    return true;
  }

  void recordSlabMetalMeta(
      std::span<const dxmt9::resources::DirectRingSlabMetalMeta> meta) noexcept override {
    const std::size_t count = std::min(meta.size(), slabMetalMeta_.size());
    for (std::size_t i = 0u; i < count; ++i) {
      slabMetalMeta_[i] = meta[i];
    }
  }

  void publish(D9CBuffer& buffer) noexcept {
    buffer.directRingRemaps = remaps_;
    buffer.directRingSlabAddrs = addresses_;
    buffer.directRingSlabMetalMeta = slabMetalMeta_;
    buffer.directRingSlabCount = plan_.slabs;
    buffer.directRingSlabSize = size_;
    buffer.directRingReservedVaBytes = plan_.vaBytes;
    published_ = true;
  }

private:
  dxmt9::resources::DirectRingPlan plan_;
  std::uint32_t size_;
  bool allowHigh_;
  bool published_ = false;
  std::array<Low4GBRemap, D9C_BUFFER_DIRECT_RING_MAX_SLABS> remaps_{};
  std::array<std::uint64_t, D9C_BUFFER_DIRECT_RING_MAX_SLABS> addresses_{};
  std::array<dxmt9::resources::DirectRingSlabMetalMeta, D9C_BUFFER_DIRECT_RING_MAX_SLABS>
      slabMetalMeta_{};
};

bool installDirectRing(D9CBuffer& buffer) {
  const auto& desc = buffer.obj->desc();
  if (desc.pool != dxmt9::core::Pool::Default || (desc.usage & dxmt9::core::UsageDynamic) == 0u ||
      desc.size == 0u || desc.size > dxmt9::resources::kDirectRingMaxSize) {
    return false;
  }
  const auto upper = buffer.device->dev().upperDevice();
  if (!upper) return false;
  auto& budget = directDynamicRingVaBudgetUsed();
  std::size_t prevUsed = budget.load(std::memory_order_relaxed);
  dxmt9::resources::DirectRingPlan plan;
  do {
    plan = dxmt9::resources::planDirectRingWithBudget(desc.size, prevUsed,
                                                      kDirectDynamicRingVaBudgetMax);
    if (plan.slabs < 2u) {
      upper->kickThrottleFlush();
      return false;
    }
  } while (!budget.compare_exchange_weak(prevUsed, prevUsed + plan.vaBytes,
                                         std::memory_order_acq_rel, std::memory_order_relaxed));
  const bool wow64Client = requiresWow64PointerShadow() || buffer.device->wow64Client;
  const bool allowHigh = !wow64Client && buffer.device->sharedUploadRing &&
                         !pointerRangeFits32Bit(buffer.device->sharedUploadRing->header,
                                                sizeof(D9CSharedUploadRingHeader) +
                                                    buffer.device->sharedUploadRing->capacity);
  PendingDirectRing mapping(plan, static_cast<std::uint32_t>(desc.size), allowHigh);
  if (prevUsed + plan.vaBytes >= (kDirectDynamicRingVaBudgetMax * 3u) / 4u ||
      upper->shouldThrottleAllocations()) {
    upper->kickThrottleFlush();
  }
  if (!upper->enableDirectDynamicBufferRing(buffer.obj->handle(), plan.slabs, mapping))
    return false;

  mapping.publish(buffer);
  // Keep the counter comparable with the initial fixed-count, 256 B..4 KiB
  // packed layout. The reference layout has no runtime allocation path.
  const bool changedLayout = desc.size < 256u || (desc.size > 4096u && plan.packed.packed);
  dxmt9::perf::countDirectRing(
      plan.vaBytes,
      changedLayout || plan.slabs != dxmt9::resources::preferredDirectRingSlabs(desc.size));
  return true;
}

}  // namespace

extern "C" int32_t dxmt9c_buffer_try_enable_direct_ring(D9CBuffer* b,
                                                        D9CBufferDirectRingDesc* out) {
  DXMT9_TERMINAL_OR_RETURN(b);
  if (!b || !out || !b->obj || !b->device) return dxmt9::core::D3DERR_INVALIDCALL;
  *out = {};
  try {
    if (b->directRingSlabCount < 2u) {
      // Quiesce any prior warmup-lock staged uploads in SharedCommandRing /
      // DirectEncodeQueue (CPU encode worker only; zero GPU stall) so
      // Pool::enableDirectDynamicBufferRing sees final Lock #1 contents and
      // a quiescent contentRevision.
      if (dxmt9::d3d9::waitForSharedCommandRingIngested(b->device) != dxmt9::core::D3D_OK) {
        return dxmt9::core::D3DERR_DEVICELOST;
      }
      if (const auto upper = b->device->dev().upperDevice();
          upper && upper->directEncodeQueue() && !upper->directEncodeQueue()->waitDrained()) {
        return dxmt9::core::D3DERR_NOTAVAILABLE;
      }
      if (!installDirectRing(*b)) return dxmt9::core::D3DERR_NOTAVAILABLE;
    }
  } catch (...) {
    return dxmt9::core::D3DERR_NOTAVAILABLE;
  }
  std::copy_n(b->directRingSlabAddrs.begin(), b->directRingSlabCount, out->slabAddrs);
  out->slabCount = b->directRingSlabCount;
  out->slabSize = b->directRingSlabSize;
  return dxmt9::core::D3D_OK;
}

namespace dxmt9::d3d9 {

namespace {

struct ManagedPatchFlushWakeGuard {
  D9CDevice* device = nullptr;
  std::unique_lock<std::mutex>* lock = nullptr;
  ~ManagedPatchFlushWakeGuard() {
    if (lock && lock->owns_lock()) {
      lock->unlock();
    }
    if (device && device->managedPatchFlushContended.exchange(false, std::memory_order_seq_cst)) {
      if (device->coreDev) {
        if (const auto u = device->dev().upperDevice(); u && u->directEncodeQueue()) {
          u->directEncodeQueue()->notifyConsumer();
        }
      }
    }
  }
};

void clearHasDirtyManagedPatchesIfEmpty(D9CDevice* device) noexcept {
  std::lock_guard lock(device->dirtyManagedPatchesMutex);
  if (device->dirtyManagedPatchBuffers.empty() && device->deferredManagedPatchFlushes.empty()) {
    device->hasDirtyManagedPatches.store(false, std::memory_order_release);
  }
}

}  // namespace

bool flushManagedBufferDirtyPatches(D9CBuffer* buffer) noexcept {
  if (!buffer || !buffer->device) {
    return true;
  }
  D9CDevice* device = buffer->device;
  std::uint64_t targetMaxSeq = 0u;
  bool anyForBuffer = false;
  {
    std::lock_guard lock(device->dirtyManagedPatchesMutex);
    if (!buffer->managedDirtyRanges.empty()) {
      if (!sealBufferDirtyRangesLocked(device, buffer)) {
        return false;
      }
    }
    for (const auto& pf : device->deferredManagedPatchFlushes) {
      if (pf.obj.get() == buffer->obj.get() && pf.payload) {
        if (!anyForBuffer || pf.afterProducerSeq > targetMaxSeq) {
          targetMaxSeq = pf.afterProducerSeq;
          anyForBuffer = true;
        }
      }
    }
  }
  if (!anyForBuffer) {
    clearHasDirtyManagedPatchesIfEmpty(device);
    return true;
  }
  return flushDirtyManagedBufferPatches(device, /*waitIfFull=*/true, nullptr, nullptr,
                                        targetMaxSeq);
}

bool flushDirtyManagedBufferPatches(D9CDevice* device, bool waitIfFull,
                                    std::size_t* outFlushedCount, bool* outQueueFull,
                                    std::uint64_t maxAfterProducerSeq) noexcept {
  if (outFlushedCount) *outFlushedCount = 0u;
  if (outQueueFull) *outQueueFull = false;
  if (!device || !device->hasDirtyManagedPatches.load(std::memory_order_acquire)) {
    return true;
  }
  std::unique_lock<std::mutex> flushLock(device->managedPatchFlushMutex, std::defer_lock);
  if (waitIfFull) {
    flushLock.lock();
  } else {
    if (!flushLock.try_lock()) {
      device->managedPatchFlushContended.store(true, std::memory_order_seq_cst);
      if (!flushLock.try_lock()) {
        if (outQueueFull) *outQueueFull = true;
        return true;
      }
      device->managedPatchFlushContended.store(false, std::memory_order_seq_cst);
    }
  }
  ManagedPatchFlushWakeGuard wakeGuard{device, &flushLock};
  for (;;) {
    D9CDevice::PendingManagedPatchFlush pf{};
    bool haveBatch = false;
    {
      std::lock_guard lock(device->dirtyManagedPatchesMutex);
      auto& list = device->dirtyManagedPatchBuffers;
      for (std::size_t i = 0u; i < list.size();) {
        D9CBuffer* b = list[i];
        if (!b || !b->obj || b->managedDirtyRanges.empty()) {
          if (b) b->inDeviceDirtyManagedList = false;
          list.erase(list.begin() + static_cast<std::ptrdiff_t>(i));
          continue;
        }
        const bool shouldFlushBefore =
            maxAfterProducerSeq == std::numeric_limits<std::uint64_t>::max() ||
            dxmt9::resources::shouldFlushOrderedManagedPatchBeforeSlot(
                b->managedDirtyAfterProducerSeq, maxAfterProducerSeq + 1u);
        if (shouldFlushBefore) {
          if (!sealBufferDirtyRangesLocked(device, b)) {
            return false;
          }
          continue;
        }
        ++i;
      }
      if (device->deferredManagedPatchFlushes.empty() ||
          device->deferredManagedPatchFlushes.front().afterProducerSeq > maxAfterProducerSeq) {
        if (device->deferredManagedPatchFlushes.empty() &&
            device->dirtyManagedPatchBuffers.empty()) {
          device->hasDirtyManagedPatches.store(false, std::memory_order_release);
        }
        break;
      }
      // Peek without popping so concurrent acquireDirectManagedUmaLock sees the
      // live payload until patchManagedBufferPayloadGpu registers it in the
      // pool overlay (deduplicated by shared_ptr identity).
      pf = device->deferredManagedPatchFlushes.front();
      haveBatch = true;
    }
    if (!haveBatch || !pf.obj || !pf.payload || pf.payload->slices.empty() ||
        pf.payload->bytes.empty()) {
      std::lock_guard lock(device->dirtyManagedPatchesMutex);
      auto& dq = device->deferredManagedPatchFlushes;
      for (auto it = dq.begin(); it != dq.end(); ++it) {
        if (it->payload.get() == pf.payload.get() && it->obj.get() == pf.obj.get()) {
          dq.erase(it);
          break;
        }
      }
      continue;
    }
    const auto upper = pf.obj->backend();
    bool qFull = false;
    const bool ok = upper && upper->patchManagedBufferPayloadGpu(pf.obj->handle(), pf.payload,
                                                                 waitIfFull, &qFull);
    if (ok) {
      {
        std::lock_guard lock(device->dirtyManagedPatchesMutex);
        auto& dq = device->deferredManagedPatchFlushes;
        for (auto it = dq.begin(); it != dq.end(); ++it) {
          if (it->payload.get() == pf.payload.get() && it->obj.get() == pf.obj.get()) {
            dq.erase(it);
            break;
          }
        }
        if (dq.empty() && device->dirtyManagedPatchBuffers.empty()) {
          device->hasDirtyManagedPatches.store(false, std::memory_order_release);
        }
      }
      if (outFlushedCount) ++(*outFlushedCount);
      continue;
    }
    {
      std::lock_guard lock(device->dirtyManagedPatchesMutex);
      device->hasDirtyManagedPatches.store(true, std::memory_order_release);
    }
    if (qFull && !waitIfFull) {
      if (outQueueFull) *outQueueFull = true;
      return true;
    }
    return false;
  }
  return true;
}

bool flushDrawTimeUploadBuffers(D9CDevice* device) noexcept {
  if (!device || !device->hasDrawTimeUploadBuffers.load(std::memory_order_acquire)) {
    return true;
  }
  struct PendingUpload {
    std::shared_ptr<core::Buffer> obj;
    std::vector<std::uint8_t> bytes;
  };
  std::vector<PendingUpload> batches;
  {
    std::lock_guard lock(device->drawTimeUploadMutex);
    auto& list = device->drawTimeUploadBuffers;
    std::size_t writeIdx = 0u;
    for (std::size_t readIdx = 0u; readIdx < list.size(); ++readIdx) {
      D9CBuffer* b = list[readIdx];
      if (!b || !b->obj) {
        continue;
      }
      const std::size_t sizeBytes = static_cast<std::size_t>(b->obj->desc().size);
      const std::uint8_t* src = b->drawTimeUploadLow4.ptr
                                    ? static_cast<const std::uint8_t*>(b->drawTimeUploadLow4.ptr)
                                    : b->drawTimeUploadCpu.data();
      if (src == nullptr || sizeBytes == 0u) {
        b->inDeviceDrawTimeUploadList = false;
        continue;
      }
      const bool dirty = b->drawTimeUploadPending ||
                         b->drawTimeUploadLastUploaded.size() != sizeBytes ||
                         std::memcmp(src, b->drawTimeUploadLastUploaded.data(), sizeBytes) != 0;
      if (dirty) {
        b->drawTimeUploadLastUploaded.assign(src, src + sizeBytes);
        PendingUpload pu;
        pu.obj = b->obj;
        pu.bytes = b->drawTimeUploadLastUploaded;
        batches.push_back(std::move(pu));
        b->drawTimeUploadPending = false;
        b->drawTimeUploadCleanSubmits = 0u;
        list[writeIdx++] = b;
      } else {
        if (b->drawTimeUploadCleanSubmits < 2u) {
          ++b->drawTimeUploadCleanSubmits;
          list[writeIdx++] = b;
        } else {
          // Keep persistent backing mapped until release so later post-Unlock
          // writes never fault, while stopping per-submit scans on idle buffers.
          b->inDeviceDrawTimeUploadList = false;
        }
      }
    }
    list.resize(writeIdx);
    if (list.empty()) {
      device->hasDrawTimeUploadBuffers.store(false, std::memory_order_release);
    }
  }
  for (const auto& pu : batches) {
    const auto upper = pu.obj->backend();
    if (!upper) {
      return false;
    }
    upper->uploadBufferData(pu.obj->handle(),
                            std::span<const std::uint8_t>(pu.bytes.data(), pu.bytes.size()));
  }
  return true;
}

}  // namespace dxmt9::d3d9
