#include "device_c_provider.hpp"
#include "device_c_direct_queue.hpp"
#include "device_c_direct_wire_ingress.hpp"
#include "dxmt9/core_low4gb_backing.hpp"
#include "resources/dxmt9_buffer_rename_ring.hpp"
#include "perf/dxmt9_perf_counters.hpp"
#include "metal/dxmt9_device.hpp"
#include "config/config.hpp"
#include "log/log.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdarg>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <mutex>
#include <span>
#include <unordered_map>

#include "device_c_resources_internal.hpp"

using namespace dxmt9::d3d9::devicec;

using resources_detail::allocateSharedHandleLocked;
using resources_detail::clearShadowLockState;
using resources_detail::expandP8SubresourceToBackend;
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

uint64_t traceBufferHandleFilter() {
  static const uint64_t filter =
      dxmt9::util::getenvU64Auto("DXMT9_TRACE_BUFFER_HANDLE").value_or(0ull);
  return filter;
}

uint64_t bufferHandleValue(const D9CBuffer* buffer) {
  return buffer && buffer->obj ? buffer->obj->handle().value : 0ull;
}

bool shouldTraceBufferHandle(const D9CBuffer* buffer) {
  const uint64_t filter = traceBufferHandleFilter();
  return filter != 0ull && bufferHandleValue(buffer) == filter;
}

void bufferTraceLog(const char* fmt, ...) {
  va_list args;
  va_start(args, fmt);
  dxmt9::util::vlogf(dxmt9::util::LogLevel::Warn, "dxmt9-buffer-trace", fmt, args);
  va_end(args);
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
constexpr std::size_t kDirectDynamicRingVaBudgetMax = 128u * 1024u * 1024u;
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
        if (list.empty()) {
          b->device->hasDirtyManagedPatches.store(false, std::memory_order_release);
        }
      }
      b->managedDirtyRanges.clear();
    }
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
    b->managedPartialPatchActive = false;
    b->directUmaManagedLock = false;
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
  if (!dxmt9::d3d9::drainDirectQueueForBufferLock(b, flags)) {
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
  if (offset > desc.size || (size != 0u && size > desc.size - offset)) {
    return dxmt9::core::D3DERR_INVALIDCALL;
  }
  const uint32_t actualSize = size != 0u ? size : desc.size - offset;
  const uint64_t handle = bufferHandleValue(b);
  const bool traceBuffer = shouldTraceBufferHandle(b);
  dxmt9DebugLog(
      "buffer_lock begin buffer=%p handle=0x%llx offset=%u size=%u actual_size=%u flags=0x%x "
      "desc_size=%u",
      static_cast<void*>(b), static_cast<unsigned long long>(handle), offset, size, actualSize,
      flags, desc.size);
  if (traceBuffer) {
    bufferTraceLog(
        "buffer_trace lock_begin buffer=%p handle=0x%llx offset=%u size=%u actual_size=%u "
        "flags=0x%x desc_size=%u usage=0x%x pool=%u fvf=0x%x",
        static_cast<void*>(b), static_cast<unsigned long long>(handle), offset, size, actualSize,
        flags, b->desc.size, b->desc.usage, static_cast<uint32_t>(b->desc.pool), b->desc.fvf);
  }
  const bool perfEnabled = dxmt9::perf::enabled();
  const auto start =
      perfEnabled ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
  // Zero-copy UMA path for D3DPOOL_MANAGED buffers: map active StorageModeShared
  // MTLBuffer.contents directly (or transient low-4GB mach_vm_remap on WoW64)
  // with zero core::Buffer::storage_ allocation and zero lock/unlock memcpy.
  if (desc.pool == dxmt9::core::Pool::Managed && !b->sharedOpened && !b->obj->hasCpuStorage() &&
      actualSize > 0u) {
    if (const auto upper = b->obj->backend()) {
      const bool isReadOnly = (flags & kD3DLockReadOnly) != 0u;
      if (b->device) {
        bool needFlushStaged = false;
        {
          std::lock_guard dirtyLock(b->device->dirtyManagedPatchesMutex);
          if (!b->managedDirtyRanges.empty()) {
            const bool tooLargeForCoalesce =
                isReadOnly || (b->managedDirtyRanges.totalBytes() + actualSize > desc.size / 4u);
            needFlushStaged = tooLargeForCoalesce;
          }
        }
        if (needFlushStaged) {
          if (!dxmt9::d3d9::flushManagedBufferDirtyPatches(b)) {
            return dxmt9::core::D3DERR_DEVICELOST;
          }
        }
      }
      dxmt9::resources::DirectManagedUmaLockResult umaRes{};
      bool umaOk = upper->acquireDirectManagedUmaLock(b->obj->handle(), offset, actualSize,
                                                      isReadOnly, umaRes);
      if (!umaOk && umaRes.needsPendingPatchDrain && b->device) {
        if (!dxmt9::d3d9::drainDirectQueue(b->device)) {
          return dxmt9::core::D3DERR_DEVICELOST;
        }
        umaRes = {};
        umaOk = upper->acquireDirectManagedUmaLock(b->obj->handle(), offset, actualSize, isReadOnly,
                                                   umaRes);
      }
      if (umaOk && umaRes.ok && umaRes.contents != nullptr) {
        if (!umaRes.partialPatch && b->device) {
          bool hasStaged = false;
          {
            std::lock_guard dirtyLock(b->device->dirtyManagedPatchesMutex);
            hasStaged = !b->managedDirtyRanges.empty();
          }
          if (hasStaged) {
            if (!dxmt9::d3d9::flushManagedBufferDirtyPatches(b) ||
                !dxmt9::d3d9::drainDirectQueue(b->device)) {
              return dxmt9::core::D3DERR_DEVICELOST;
            }
            umaRes = {};
            umaOk = upper->acquireDirectManagedUmaLock(b->obj->handle(), offset, actualSize,
                                                       isReadOnly, umaRes);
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
            // Preserve D3D9 Read-Modify-Write semantics for the locked subrange,
            // overlaying any previously staged uncommitted dirty ranges on this buffer.
            const auto* backingBytes = static_cast<const std::uint8_t*>(umaRes.contents);
            if (b->device) {
              std::lock_guard dirtyLock(b->device->dirtyManagedPatchesMutex);
              b->managedDirtyRanges.seedFromStaged(offset, actualSize,
                                                   static_cast<std::uint8_t*>(patchPtr),
                                                   backingBytes, desc.size);
            } else {
              std::memcpy(patchPtr, backingBytes + offset, actualSize);
            }
            b->managedPartialPatchBackingPtr = backingBytes;
            b->directUmaManagedLock = true;
            b->managedPartialPatchActive = true;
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
          b->directUmaManagedLock = true;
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
  auto lock = b->obj->lock(offset, actualSize, lockFlagsToCore(flags));
  *data = lock.data;
  bool shadowCopy = false;
  std::uint64_t shadowAllocNs = 0;
  std::uint64_t shadowCopyNs = 0;
  if (lock.data && requiresWow64PointerShadow() && !pointerFits32Bit(lock.data)) {
    if (!b->wow64Lock.shadow || b->wow64Lock.shadow.size < actualSize) {
      releaseShadowLock(b->wow64Lock);
      const auto allocStart =
          perfEnabled ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
      b->wow64Lock.shadow = acquireLow4GB(actualSize);
      if (perfEnabled) {
        shadowAllocNs +=
            static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                           std::chrono::steady_clock::now() - allocStart)
                                           .count());
      }
    }
    if (!b->wow64Lock.shadow) {
      dxmt9DebugLog("buffer_lock shadow alloc failed buffer=%p native=%p size=%u",
                    static_cast<void*>(b), lock.data, actualSize);
      *data = nullptr;
      return dxmt9::core::D3DERR_INVALIDCALL;
    }
    b->wow64Lock.nativePtr = lock.data;
    b->wow64Lock.rowBytes = actualSize;
    b->wow64Lock.rows = 1;
    b->wow64Lock.active = true;
    const bool isDynamic = (b->desc.usage & 0x00000200u) != 0u;
    const bool isWriteOnly = (b->desc.usage & 0x00000008u) != 0u;
    const bool isDiscard = (flags & kD3DLockDiscard) != 0u;
    const bool isNoOverwrite = (flags & kD3DLockNoOverwrite) != 0u;
    const bool isReadOnly = (flags & kD3DLockReadOnly) != 0u;
    const bool unwrittenFullWriteOnly = !isReadOnly && !isDynamic && isWriteOnly && !b->written &&
                                        !b->sharedOpened && offset == 0u && actualSize == desc.size;
    const bool skipShadowPreCopy =
        unwrittenFullWriteOnly ||
        (!isReadOnly && isDynamic && (isDiscard || (isWriteOnly && isNoOverwrite)));
    if (!skipShadowPreCopy) {
      const auto copyStart =
          perfEnabled ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
      std::memcpy(b->wow64Lock.shadow.ptr, lock.data, actualSize);
      if (perfEnabled) {
        shadowCopyNs +=
            static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                           std::chrono::steady_clock::now() - copyStart)
                                           .count());
      }
    }
    shadowCopy = true;
    *data = b->wow64Lock.shadow.ptr;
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
  if (traceBuffer) {
    bufferTraceLog("buffer_trace lock_ok buffer=%p handle=0x%llx data=%p pitch=%u shadow=%u",
                   static_cast<void*>(b), static_cast<unsigned long long>(handle), *data,
                   lock.pitch, shadowCopy ? 1u : 0u);
  }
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
  const uint64_t handle = bufferHandleValue(b);
  const bool traceBuffer = shouldTraceBufferHandle(b);
  const bool shadowActive = b->wow64Lock.active;
  const bool wasReadOnly = b->lastLockReadOnly;
  if (b->directUmaManagedLock) {
    bool patchOk = true;
    if (b->managedPartialPatchActive) {
      b->managedPartialPatchActive = false;
      const std::uint8_t* patchSrc =
          requiresWow64PointerShadow()
              ? static_cast<const std::uint8_t*>(b->managedPartialPatchLow4.ptr)
              : b->managedPartialPatchHeap.data();
      const std::uint8_t* backingPtr = b->managedPartialPatchBackingPtr;
      b->managedPartialPatchBackingPtr = nullptr;
      if (patchSrc != nullptr && b->lastLockSize != 0u) {
        if (b->device) {
          // Stage and coalesce into this buffer's dirty-range list; the merged
          // spans upload as one batched GPU patch right before the next draw.
          std::lock_guard dirtyLock(b->device->dirtyManagedPatchesMutex);
          b->managedDirtyRanges.addRange(b->lastLockOffset,
                                         std::span<const std::uint8_t>(patchSrc, b->lastLockSize),
                                         backingPtr, b->obj->desc().size);
          if (!b->inDeviceDirtyManagedList) {
            b->device->dirtyManagedPatchBuffers.push_back(b);
            b->inDeviceDirtyManagedList = true;
          }
          b->device->hasDirtyManagedPatches.store(true, std::memory_order_release);
          patchOk = true;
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
        std::memcpy(b->wow64Lock.nativePtr, b->wow64Lock.shadow.ptr, b->wow64Lock.rowBytes);
      }
      b->wow64Lock.active = false;
    }
    if (b->managedUmaRemap) {
      unmapLow4GBRemap(b->managedUmaRemap);
      b->managedUmaRemap = {};
    }
    b->directUmaManagedLock = false;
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
  std::uint64_t writebackNs = 0;
  std::uint64_t writebackBytes = 0;
  std::uint64_t coreNs = 0;
  bool directRangeUnlocked = false;
  if (b->wow64Lock.active) {
    if (!b->lastLockReadOnly) {
      if (b->obj->canDirectUnlockRange(b->wow64Lock.rowBytes)) {
        const auto coreStart = std::chrono::steady_clock::now();
        b->obj->unlockDirectRange(std::span<const std::uint8_t>(
            static_cast<const std::uint8_t*>(b->wow64Lock.shadow.ptr), b->wow64Lock.rowBytes));
        coreNs = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                                std::chrono::steady_clock::now() - coreStart)
                                                .count());
        directRangeUnlocked = true;
      } else {
        const auto writebackStart = std::chrono::steady_clock::now();
        std::memcpy(b->wow64Lock.nativePtr, b->wow64Lock.shadow.ptr, b->wow64Lock.rowBytes);
        writebackNs =
            static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                           std::chrono::steady_clock::now() - writebackStart)
                                           .count());
        writebackBytes = b->wow64Lock.rowBytes;
        dxmt9DebugLog("buffer_unlock shadow writeback buffer=%p native=%p shadow=%p size=%u",
                      static_cast<void*>(b), b->wow64Lock.nativePtr, b->wow64Lock.shadow.ptr,
                      b->wow64Lock.rowBytes);
      }
    } else {
      dxmt9DebugLog("buffer_unlock shadow readonly buffer=%p native=%p shadow=%p size=%u",
                    static_cast<void*>(b), b->wow64Lock.nativePtr, b->wow64Lock.shadow.ptr,
                    b->wow64Lock.rowBytes);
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
  if (traceBuffer) {
    bufferTraceLog(
        "buffer_trace unlock buffer=%p handle=0x%llx offset=%u actual_size=%u flags=0x%x "
        "readonly=%u upload=%u",
        static_cast<void*>(b), static_cast<unsigned long long>(handle), b->lastLockOffset,
        b->lastLockSize, b->lastLockFlags, b->lastLockReadOnly ? 1u : 0u,
        b->lastLockReadOnly ? 0u : 1u);
  }
  if (!wasReadOnly) {
    b->written = true;
  }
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
    batchedCopySpecs.clear();
    copySpecOwnerRec.clear();
    batchedCopySpecs.reserve(totalRanges);
    copySpecOwnerRec.reserve(totalRanges);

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
        const bool isDirectSlabSwitch =
            (s.flags & D9C_BUFFER_RANGE_UPLOAD_FLAG_DIRECT_SLAB_SWITCH) != 0u;
        if (isDirectSlabSwitch) {
          batchedCopySpecs.push_back(s);
          copySpecOwnerRec.push_back(static_cast<std::uint32_t>(ri));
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
          dxmt9::perf::countUmaRingBufCopyFallback();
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
      // in exact API order (1:1 with non-zero-size specs and DISCARD specs respectively).
      std::size_t copyIdx = 0u;
      std::size_t ovIdx = 0u;
      for (std::size_t si = 0u; si < batchedCopySpecs.size(); ++si) {
        const auto& s = batchedCopySpecs[si];
        auto& dstUp = outUploads[baseOutIdx + copySpecOwnerRec[si]];
        if ((s.flags & (D9C_BUFFER_RANGE_UPLOAD_FLAG_DISCARD |
                        D9C_BUFFER_RANGE_UPLOAD_FLAG_DIRECT_SLAB_SWITCH)) != 0u &&
            ovIdx < allPoolOverrides.size() &&
            allPoolOverrides[ovIdx].buffer.value == s.handleValue) {
          dstUp.overrides.push_back(std::move(allPoolOverrides[ovIdx++]));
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
  bool offloaded = false;
  if (encodeQueue && !encodeQueue->isStoppedOrFailStoppedFast()) {
    dxmt9::direct_wire::DirectBufferUploadTask task;
    task.ringHeader = ring->header;
    task.consumerTracker = &ring->consumerTracker;
    task.ringData = ring->data;
    task.ringCapacity = ring->capacity;
    task.advanceConsumerCursor = newProducerCursor;
    task.copies = std::move(copies);
    task.totalBytes = offloadBytes;
    task.replayToken = std::move(replayToken);
    offloaded = encodeQueue->enqueueBufferUpload(std::move(task), true);
  }
  if (!offloaded) {
    for (const auto& c : copies) {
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

extern "C" int32_t dxmt9c_buffer_try_enable_direct_ring(D9CBuffer* b,
                                                        D9CBufferDirectRingDesc* out) {
  DXMT9_TERMINAL_OR_RETURN(b);
  if (!b || !out || !b->obj || !b->device) {
    return dxmt9::core::D3DERR_INVALIDCALL;
  }
  *out = {};
  if (b->directRingSlabCount >= 2u) {
    for (std::uint32_t i = 0u; i < b->directRingSlabCount; ++i) {
      out->slabAddrs[i] = b->directRingSlabAddrs[i];
    }
    out->slabCount = b->directRingSlabCount;
    out->slabSize = b->directRingSlabSize;
    out->activeSlab = 0u;
    return dxmt9::core::D3D_OK;
  }
  const auto& desc = b->obj->desc();
  if (desc.pool != dxmt9::core::Pool::Default || (desc.usage & dxmt9::core::UsageDynamic) == 0u ||
      desc.size < 256u || desc.size > 4u * 1024u * 1024u) {
    return dxmt9::core::D3DERR_NOTAVAILABLE;
  }
  const auto upper = b->device->dev().upperDevice();
  if (!upper) {
    return dxmt9::core::D3DERR_NOTAVAILABLE;
  }
  // 16 KiB satisfies both Apple Silicon native 16 KiB and x86_64/Rosetta 4 KiB VM pages.
  constexpr std::size_t pageSize = 16384u;
  const std::uint32_t wantSlabs = (desc.size <= 256u * 1024u)    ? 16u
                                  : (desc.size <= 1024u * 1024u) ? 8u
                                                                 : 4u;
  const auto packedLayout = dxmt9::resources::computePackedDirectRingLayout(desc.size, wantSlabs);
  const std::size_t alignedSlabBytes =
      (static_cast<std::size_t>(desc.size) + pageSize - 1u) & ~(pageSize - 1u);
  const std::size_t totalVaBytes = packedLayout.packed
                                       ? static_cast<std::size_t>(packedLayout.totalBackingBytes)
                                       : (alignedSlabBytes * wantSlabs);
  auto& budget = directDynamicRingVaBudgetUsed();
  std::size_t prevUsed = budget.load(std::memory_order_relaxed);
  while (prevUsed + totalVaBytes <= kDirectDynamicRingVaBudgetMax) {
    if (budget.compare_exchange_weak(prevUsed, prevUsed + totalVaBytes, std::memory_order_acq_rel,
                                     std::memory_order_relaxed)) {
      break;
    }
  }
  if (prevUsed + totalVaBytes > kDirectDynamicRingVaBudgetMax) {
    upper->kickThrottleFlush();
    return dxmt9::core::D3DERR_NOTAVAILABLE;
  }
  if (prevUsed + totalVaBytes >= (kDirectDynamicRingVaBudgetMax * 3u) / 4u ||
      upper->shouldThrottleAllocations()) {
    upper->kickThrottleFlush();
  }
  std::array<void*, D9C_BUFFER_DIRECT_RING_MAX_SLABS> rawContents{};
  std::uint32_t slabCount = 0u;
  std::uint32_t slabSize = 0u;
  std::uint32_t activeSlab = 0u;
  if (!upper->enableDirectDynamicBufferRing(b->obj->handle(), wantSlabs, rawContents, slabCount,
                                            slabSize, activeSlab) ||
      slabCount < 2u || slabCount > D9C_BUFFER_DIRECT_RING_MAX_SLABS) {
    budget.fetch_sub(totalVaBytes, std::memory_order_relaxed);
    return dxmt9::core::D3DERR_NOTAVAILABLE;
  }
  const bool allow64BitDirectAddr = b->device->sharedUploadRing != nullptr &&
                                    !pointerFits32Bit(b->device->sharedUploadRing->header);
  std::array<Low4GBRemap, D9C_BUFFER_DIRECT_RING_MAX_SLABS> remaps{};
  std::array<std::uint64_t, D9C_BUFFER_DIRECT_RING_MAX_SLABS> addrs{};
  bool remapOk = true;
  if (packedLayout.packed) {
    const std::uint64_t baseRaw =
        static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(rawContents[0]));
    std::uint64_t mappedBase = 0u;
    if (baseRaw != 0u && baseRaw < 0x100000000ull &&
        baseRaw + static_cast<std::uint64_t>(totalVaBytes) <= 0x100000000ull) {
      mappedBase = baseRaw;
    } else {
      remaps[0] = remapMemoryToLow4GB(rawContents[0], totalVaBytes);
      if (remaps[0]) {
        mappedBase = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(remaps[0].ptr));
      } else if (allow64BitDirectAddr && baseRaw != 0u) {
        mappedBase = baseRaw;
      } else {
        remapOk = false;
      }
    }
    if (remapOk) {
      for (std::uint32_t i = 0u; i < slabCount; ++i) {
        addrs[i] = mappedBase + static_cast<std::uint64_t>(i) *
                                    static_cast<std::uint64_t>(packedLayout.subStride);
      }
    }
  } else {
    for (std::uint32_t i = 0u; i < slabCount; ++i) {
      const std::uint64_t rawAddr =
          static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(rawContents[i]));
      if (rawAddr != 0u && rawAddr < 0x100000000ull &&
          rawAddr + static_cast<std::uint64_t>(alignedSlabBytes) <= 0x100000000ull) {
        addrs[i] = static_cast<std::uint64_t>(rawAddr);
      } else {
        remaps[i] = remapMemoryToLow4GB(rawContents[i], alignedSlabBytes);
        if (remaps[i]) {
          addrs[i] = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(remaps[i].ptr));
        } else if (allow64BitDirectAddr && rawAddr != 0u) {
          addrs[i] = rawAddr;
        } else {
          remapOk = false;
          break;
        }
      }
    }
  }
  if (!remapOk) {
    for (std::uint32_t i = 0u; i < slabCount; ++i) {
      if (remaps[i]) {
        unmapLow4GBRemap(remaps[i]);
      }
    }
    budget.fetch_sub(totalVaBytes, std::memory_order_relaxed);
    return dxmt9::core::D3DERR_NOTAVAILABLE;
  }
  b->directRingRemaps = remaps;
  b->directRingSlabAddrs = addrs;
  b->directRingSlabCount = slabCount;
  b->directRingSlabSize = slabSize;
  b->directRingReservedVaBytes = totalVaBytes;
  for (std::uint32_t i = 0u; i < slabCount; ++i) {
    out->slabAddrs[i] = addrs[i];
  }
  out->slabCount = slabCount;
  out->slabSize = slabSize;
  out->activeSlab = activeSlab;
  return dxmt9::core::D3D_OK;
}

namespace dxmt9::d3d9 {

bool flushManagedBufferDirtyPatches(D9CBuffer* buffer) noexcept {
  if (!buffer || !buffer->device) {
    return true;
  }
  D9CDevice* device = buffer->device;
  std::shared_ptr<core::Buffer> obj;
  std::vector<resources::ManagedPatchSlice> slices;
  std::vector<std::uint8_t> bytes;
  {
    std::lock_guard lock(device->dirtyManagedPatchesMutex);
    if (buffer->inDeviceDirtyManagedList) {
      auto& list = device->dirtyManagedPatchBuffers;
      list.erase(std::remove(list.begin(), list.end(), buffer), list.end());
      buffer->inDeviceDirtyManagedList = false;
      if (list.empty()) {
        device->hasDirtyManagedPatches.store(false, std::memory_order_release);
      }
    }
    if (buffer->managedDirtyRanges.empty()) {
      return true;
    }
    obj = buffer->obj;
    buffer->managedDirtyRanges.takeCoalesced(slices, bytes);
  }
  if (!obj || slices.empty() || bytes.empty()) {
    return true;
  }
  const auto upper = obj->backend();
  if (!upper) {
    return false;
  }
  return upper->patchManagedBufferRangesGpu(obj->handle(), slices, bytes);
}

bool flushDirtyManagedBufferPatches(D9CDevice* device) noexcept {
  if (!device || !device->hasDirtyManagedPatches.load(std::memory_order_acquire)) {
    return true;
  }
  struct PendingFlush {
    std::shared_ptr<core::Buffer> obj;
    std::vector<resources::ManagedPatchSlice> slices;
    std::vector<std::uint8_t> bytes;
  };
  std::vector<PendingFlush> batches;
  {
    std::lock_guard lock(device->dirtyManagedPatchesMutex);
    auto& list = device->dirtyManagedPatchBuffers;
    batches.reserve(list.size());
    for (D9CBuffer* b : list) {
      if (!b) continue;
      b->inDeviceDirtyManagedList = false;
      if (b->managedDirtyRanges.empty() || !b->obj) continue;
      PendingFlush pf;
      pf.obj = b->obj;
      b->managedDirtyRanges.takeCoalesced(pf.slices, pf.bytes);
      if (!pf.slices.empty() && !pf.bytes.empty()) {
        batches.push_back(std::move(pf));
      }
    }
    list.clear();
    device->hasDirtyManagedPatches.store(false, std::memory_order_release);
  }
  bool allOk = true;
  for (const auto& pf : batches) {
    const auto upper = pf.obj->backend();
    if (!upper || !upper->patchManagedBufferRangesGpu(pf.obj->handle(), pf.slices, pf.bytes)) {
      allOk = false;
    }
  }
  return allOk;
}

}  // namespace dxmt9::d3d9
