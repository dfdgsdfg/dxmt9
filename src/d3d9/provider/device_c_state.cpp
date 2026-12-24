#include "tracing/dxmt9_trace_bindings.hpp"
#include "device_c_provider.hpp"
#include "device_c_direct_wire_ingress.hpp"
#include "metal/dxmt9_device.hpp"
#include "device_c_direct_queue.hpp"

#include <cstdint>
#include <cstring>

using namespace dxmt9::d3d9::devicec;

bool D9CDevice::isDirectQueueFailStopped() const noexcept {
  if (!directWireEnabled) {
    return false;
  }
  if (cachedDirectEncodeQueue) {
    return cachedDirectEncodeQueue->isStoppedOrFailStoppedFast();
  }
  if (coreDev) {
    if (auto upper = coreDev->upperDevice()) {
      if (auto* q = upper->directEncodeQueue()) {
        return q->isStoppedOrFailStoppedFast();
      }
    }
  }
  return false;
}

void D9CDevice::registerUploadSync(const std::shared_ptr<TextureUploadSyncState>& sync) noexcept {
  if (!sync) {
    return;
  }
  try {
    std::lock_guard lock(uploadWaitersMutex);
    std::size_t write = 0u;
    for (std::size_t i = 0u; i < uploadWaiters.size(); ++i) {
      if (!uploadWaiters[i].expired()) {
        if (write != i) {
          uploadWaiters[write] = std::move(uploadWaiters[i]);
        }
        ++write;
      }
    }
    uploadWaiters.resize(write);
    uploadWaiters.push_back(sync);
  } catch (...) {
  }
}

void D9CDevice::wakeUploadWaitersOnFailStop() noexcept {
  std::vector<std::shared_ptr<TextureUploadSyncState>> live;
  try {
    std::lock_guard lock(uploadWaitersMutex);
    live.reserve(uploadWaiters.size());
    std::size_t write = 0u;
    for (std::size_t i = 0u; i < uploadWaiters.size(); ++i) {
      if (auto s = uploadWaiters[i].lock()) {
        live.push_back(std::move(s));
        if (write != i) {
          uploadWaiters[write] = std::move(uploadWaiters[i]);
        }
        ++write;
      }
    }
    uploadWaiters.resize(write);
  } catch (...) {
  }
  for (const auto& s : live) {
    s->notifyFailStop();
  }
}

// Queue work must settle while adapters and core device are still alive.
D9CDevice::~D9CDevice() {
  if (directWireEnabled) {
    (void)dxmt9::d3d9::waitForSharedCommandRingIngested(this);
    if (auto upper = dev().upperDevice()) {
      if (auto* q = upper->directEncodeQueue()) {
        q->clearSharedCommandIngestCallback();
        q->clearFailStopNotifier();
      }
      if (!upper->drainDirectEncodeQueue()) {
        // Track C.4: even after fail-stop, wait for all in-flight Metal 4 CBs
        // to retire before tearing down device-lived shared ring mappings.
        upper->waitGpuIdleForTeardown();
      }
      warmPinCache.drainAll();
      upper->unregisterDirectAdapters();
    }
  }
  warmPinCache.drainAll();
  coreDev.reset();
  dxmt9::tracing::unregister_owner(this);
}

namespace {

void clearBoundRenderTargetCache(D9CDevice* d, bool preserveNonTargetState = false) {
  if (d->directWireEnabled) {
    if (auto upper = d->dev().upperDevice()) {
      auto defaults = dxmt9::directEncodeDefaultsFromDevice(d->dev());
      defaults.preserveNonTargetState = preserveNonTargetState;
      upper->resetDirectEncodeState(defaults);
    }
  }
}

}  // namespace

extern "C" uint32_t dxmt9c_device_release(D9CDevice* d) {
  (void)dxmt9::d3d9::drainDirectQueue(d, "dxmt9c_device_release");
  if (!d) {
    return 0;
  }
  const uint32_t refs = d->refs.fetch_sub(1) - 1;
  if (refs == 0) {
    delete d;
  }
  return refs;
}

extern "C" int32_t dxmt9c_device_get_caps(D9CDevice* d, D9CCaps* out) {
  DXMT9_TERMINAL_OR_RETURN(d);
  if (!out) {
    return dxmt9::core::D3DERR_INVALIDCALL;
  }
  fillCCaps(d->dev().caps(), out);
  dxmt9DebugLog(
      "device_get_caps vs=0x%x ps=0x%x maxTex=%ux%u maxRT=%u maxLights=%u maxStreams=%u "
      "maxAniso=%u intervals=0x%x devCaps=0x%x rasterCaps=0x%x texCaps=0x%x "
      "textureOpCaps=0x%x",
      out->vertexShaderVersion, out->pixelShaderVersion, out->maxTextureWidth,
      out->maxTextureHeight, out->numSimultaneousRTs, out->maxActiveLights, out->maxStreams,
      out->maxAnisotropy, out->presentationIntervals, out->devCaps, out->rasterCaps,
      out->textureCaps, out->textureBlendCaps);
  return dxmt9::core::D3D_OK;
}

extern "C" int32_t dxmt9c_device_test_cooperative_level(D9CDevice* d) {
  if (!d || !d->coreDev) {
    return dxmt9::core::D3DERR_INVALIDCALL;
  }
  if (dxmt9::d3d9::directQueueTerminal(d)) {
    // PE already short-circuits D3D9Ex to S_OK before calling across the bridge;
    // dxmt9c_factory_create_device2 always sets extendedDevice_=true, so report
    // DEVICENOTRESET unconditionally on a fail-stopped resettable direct queue.
    return dxmt9::core::D3DERR_DEVICENOTRESET;
  }
  return d->dev().testCooperativeLevel();
}

extern "C" int32_t dxmt9c_device_check_device_state(D9CDevice* d, uint64_t w) {
  DXMT9_TERMINAL_OR_RETURN(d);
  (void)w;
  return d->dev().checkDeviceState();
}

namespace {

void resetDirectQueryEpochState(D9CDevice* dev, bool reconcilePending) noexcept {
  if (!dev) return;
  dev->directQueries.forEachLocked([dev, reconcilePending](D9CQuery* q) noexcept {
    if (!q || !q->pollState) return;
    std::lock_guard qLock(q->pollState->mutex);
    if (reconcilePending) {
      const auto admitted = q->pollState->admittedIssueCount.load(std::memory_order_acquire);
      const auto encoded = q->pollState->encodedIssueCount.load(std::memory_order_acquire);
      if (encoded < admitted) {
        q->pollState->encodedIssueCount.store(admitted, std::memory_order_release);
        q->pollState->snapshot.failed = true;
      }
    }
    q->sharedBeginBound = false;
    // C19: re-anchor per-epoch generation counter and clear shared query slot
    // so reused Event/Occlusion/Timestamp queries re-sync at gen=1 on epoch change.
    q->unixEndGen = 0u;
    if (dev->sharedQueryTable && dev->sharedQueryTable->slots &&
        q->sharedSlotIndex < D9CSharedQueryTableStorage::kSlotCount) {
      auto* spin = &dev->sharedQueryTable->locks[q->sharedSlotIndex];
      while (spin->test_and_set(std::memory_order_acquire)) {
      }
      auto* slot = &dev->sharedQueryTable->slots[q->sharedSlotIndex];
      const auto tok = __atomic_load_n(&slot->activeToken, __ATOMIC_RELAXED) + 2u;
      __atomic_store_n(&slot->activeToken, tok, __ATOMIC_RELEASE);
      __atomic_store_n(&slot->endSeqId, 0u, __ATOMIC_RELAXED);
      __atomic_store_n(&slot->resultValue, 0u, __ATOMIC_RELAXED);
      __atomic_store_n(&slot->epoch, 0u, __ATOMIC_RELAXED);
      __atomic_store_n(&slot->failed, 0u, __ATOMIC_RELAXED);
      __atomic_store_n(&slot->readyGen, 0u, __ATOMIC_RELEASE);
      spin->clear(std::memory_order_release);
    }
  });
}

int32_t prepareDeviceForReset(D9CDevice* d, const char* op) {
  if (!d || !d->coreDev) {
    return dxmt9::core::D3DERR_INVALIDCALL;
  }
  const auto upper = d->dev().upperDevice();
  if (!upper) {
    return dxmt9::core::D3DERR_DEVICELOST;
  }
  if (auto* dq = upper->directEncodeQueue(); dq && dq->isStoppedOrFailStoppedFast()) {
    auto resetSharedRings = [](void* ctx) noexcept {
      auto* dev = static_cast<D9CDevice*>(ctx);
      dxmt9::d3d9::resetDeferredSharedCommandIngest(dev);
      {
        std::lock_guard flushLock(dev->managedPatchFlushMutex);
        dev->managedPatchFlushContended.store(false, std::memory_order_release);
        std::lock_guard dirtyLock(dev->dirtyManagedPatchesMutex);
        // C24: apply any deferred MANAGED buffer patches to CPU backing while
        // the worker is stopped and GPU is idle instead of discarding writes.
        for (const auto& pf : dev->deferredManagedPatchFlushes) {
          if (!pf.obj || pf.slices.empty() || pf.bytes.empty()) continue;
          if (const auto u = pf.obj->backend()) {
            (void)u->applyManagedBufferPatchCpu(pf.obj->handle(), pf.slices, pf.bytes);
          }
        }
        dev->deferredManagedPatchFlushes.clear();
        dev->hasDirtyManagedPatches.store(!dev->dirtyManagedPatchBuffers.empty(),
                                          std::memory_order_release);
      }
      if (dev->sharedCommandRing && dev->sharedCommandRing->header) {
        auto* hdr = dev->sharedCommandRing->header;
        const uint64_t prod = __atomic_load_n(&hdr->producerSeq, __ATOMIC_ACQUIRE);
        for (uint32_t i = 0u; i < hdr->slotCount && i < D9C_SHARED_COMMAND_RING_SLOTS; ++i) {
          __atomic_store_n(&hdr->slots[i].state, 0u, __ATOMIC_RELEASE);
        }
        __atomic_store_n(&hdr->consumerSeq, prod, __ATOMIC_RELEASE);
        __atomic_store_n(&hdr->completedProducerSeq, prod, __ATOMIC_RELEASE);
        __atomic_store_n(&hdr->requestedFlushProducerSeq, prod, __ATOMIC_RELEASE);
        const uint64_t prodPresent =
            __atomic_load_n(&hdr->producerPresentOrdinal, __ATOMIC_ACQUIRE);
        __atomic_store_n(&hdr->completedPresentOrdinal, prodPresent, __ATOMIC_RELEASE);
        dev->lastIngestedPresentOrdinal.store(prodPresent, std::memory_order_release);
        if (const auto u = dev->dev().upperDevice()) {
          u->queue().syncPresentOrdinalFloor(prodPresent);
        }
        __atomic_store_n(&hdr->failStop, 0u, __ATOMIC_SEQ_CST);
      }
      resetDirectQueryEpochState(dev, /*reconcilePending=*/true);
      if (const auto u = dev->dev().upperDevice(); u && u->directEncodeQueue()) {
        u->directEncodeQueue()->bumpSharedProgressEpoch();
      }
      if (dev->sharedUploadRing && dev->sharedUploadRing->header) {
        auto* hdr = dev->sharedUploadRing->header;
        const uint64_t prod = __atomic_load_n(&hdr->producerCursor, __ATOMIC_ACQUIRE);
        dev->sharedUploadRing->consumerTracker.reset(prod);
        __atomic_store_n(&hdr->consumerCursor, prod, __ATOMIC_RELEASE);
        __atomic_store_n(&hdr->failStop, 0u, __ATOMIC_SEQ_CST);
      }
      if (dev->sharedConstRing && dev->sharedConstRing->header) {
        auto* hdr = dev->sharedConstRing->header;
        const uint64_t prod = __atomic_load_n(&hdr->producerCursor, __ATOMIC_ACQUIRE);
        __atomic_store_n(&hdr->gpuCompletedCursor, prod, __ATOMIC_RELEASE);
        __atomic_store_n(&hdr->failStop, 0u, __ATOMIC_SEQ_CST);
      }
    };
    if (!upper->recoverDirectEncodeQueueFromFailStop(resetSharedRings, d)) {
      return dxmt9::core::D3DERR_DEVICELOST;
    }
  } else if (!dxmt9::d3d9::drainDirectQueue(d, op)) {
    return dxmt9::core::D3DERR_DEVICELOST;
  }
  {
    std::lock_guard rbLock(d->pendingReadbackMutex);
    d->pendingReadbackDestinations.clear();
  }
  const uint64_t admittedRb = d->lastAdmittedReadbackSeqId.load(std::memory_order_acquire);
  d->lastDrainedReadbackSeqId.store(admittedRb, std::memory_order_release);
  return dxmt9::core::D3D_OK;
}

}  // namespace

extern "C" int32_t dxmt9c_device_prepare_reset(D9CDevice* d) {
  return prepareDeviceForReset(d, "dxmt9c_device_prepare_reset");
}

extern "C" int32_t dxmt9c_device_reset(D9CDevice* d, const D9CPresentParams* pp) {
  if (const int32_t prepHr = prepareDeviceForReset(d, "dxmt9c_device_reset");
      prepHr != dxmt9::core::D3D_OK) {
    return prepHr;
  }
  if (!pp) {
    return dxmt9::core::D3DERR_INVALIDCALL;
  }
  d->warmPinCache.drainAll();
  const int32_t hr = d->dev().reset(ppFromC(*pp));
  if (hr == dxmt9::core::D3D_OK) {
    clearBoundRenderTargetCache(d);
    if (auto upper = d->dev().upperDevice(); upper && upper->directEncodeQueue()) {
      resetDirectQueryEpochState(d, /*reconcilePending=*/false);
      upper->directEncodeQueue()->bumpSharedProgressEpoch();
    }
  }
  return hr;
}

extern "C" int32_t dxmt9c_device_reset_ex(D9CDevice* d, const D9CPresentParams* pp,
                                          const D9CDisplayModeEx* dm) {
  if (const int32_t prepHr = prepareDeviceForReset(d, "dxmt9c_device_reset_ex");
      prepHr != dxmt9::core::D3D_OK) {
    return prepHr;
  }
  if (!pp) {
    return dxmt9::core::D3DERR_INVALIDCALL;
  }
  d->warmPinCache.drainAll();
  auto params = ppFromC(*pp);
  if (dm) {
    auto dmex = dmExFromC(*dm);
    const int32_t hr = d->dev().resetEx(params, &dmex);
    if (hr == dxmt9::core::D3D_OK) {
      clearBoundRenderTargetCache(d, /*preserveNonTargetState=*/true);
      if (auto upper = d->dev().upperDevice(); upper && upper->directEncodeQueue()) {
        resetDirectQueryEpochState(d, /*reconcilePending=*/false);
        upper->directEncodeQueue()->bumpSharedProgressEpoch();
      }
    }
    return hr;
  }
  const int32_t hr = d->dev().resetEx(params, nullptr);
  if (hr == dxmt9::core::D3D_OK) {
    clearBoundRenderTargetCache(d, /*preserveNonTargetState=*/true);
    if (auto upper = d->dev().upperDevice(); upper && upper->directEncodeQueue()) {
      resetDirectQueryEpochState(d, /*reconcilePending=*/false);
      upper->directEncodeQueue()->bumpSharedProgressEpoch();
    }
  }
  return hr;
}

extern "C" int32_t dxmt9c_device_get_shared_progress(D9CDevice* d, uint64_t* outAddress) {
  DXMT9_TERMINAL_OR_RETURN(d);
  if (!outAddress) {
    return dxmt9::core::D3DERR_INVALIDCALL;
  }
  if (!d) {
    *outAddress = 0u;
    return dxmt9::core::D3DERR_INVALIDCALL;
  }
  *outAddress = static_cast<uint64_t>(reinterpret_cast<std::uintptr_t>(d->sharedQueueProgress));
  return dxmt9::core::D3D_OK;
}

extern "C" void dxmt9c_device_set_gamma_ramp(D9CDevice* d, const uint16_t* ramp) {
  // POD copy from a 768-u16 buffer into the core::Device shadow. The PE
  // side memcpys from the D3DGAMMARAMP it received; we trust the wire
  // shape and reinterpret as the layout-identical core::GammaRamp.
  if (!d || !ramp) return;
  const auto* typed = reinterpret_cast<const dxmt9::core::GammaRamp*>(ramp);
  d->dev().setGammaRamp(typed);
}

extern "C" int32_t dxmt9c_device_set_maximum_frame_latency(D9CDevice* d, uint32_t l) {
  DXMT9_DRAIN_OR_RETURN(d, "dxmt9c_device_set_maximum_frame_latency");
  return d->dev().setMaximumFrameLatency(l);
}

extern "C" int32_t dxmt9c_device_wait_for_vblank(D9CDevice* d, uint32_t idx) {
  DXMT9_DRAIN_OR_RETURN(d, "dxmt9c_device_wait_for_vblank");
  return d->dev().waitForVBlank(idx);
}
