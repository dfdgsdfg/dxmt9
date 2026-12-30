// @formal-binding: domain=direct_wire lean=Dxmt9Semantics.DeviceLifecycleSemantics tla=formal/tla/direct_wire/DirectWireFailStopRecovery.tla
#include "tracing/dxmt9_trace_bindings.hpp"
#include "provider/ingress/device_c_provider.hpp"
#include "provider/ingress/device_c_direct_wire_ingress.hpp"
#include "metal/runtime/dxmt9_device.hpp"
#include "metal/abi/dxmt9_progress_ledger.hpp"
#include "provider/ingress/device_c_direct_queue.hpp"
#include "log/log.hpp"
#include "wire/d3d9_shared_ring_abi.hpp"
#include "wire/generated/d3d9_present_params_tables.generated.hpp"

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
  const auto phase = dxmt9::d3d9::generated::deriveDevicePhase(
      d->dev().isExtended(), false, false, dxmt9::d3d9::directQueueTerminal(d), d->dev().isLost());
  const auto outcome = dxmt9::d3d9::generated::queryCooperativeLevel(d->dev().isExtended(), phase);
  switch (outcome) {
    case dxmt9::d3d9::generated::LifecycleOutcome::Ok:
      return dxmt9::core::D3D_OK;
    case dxmt9::d3d9::generated::LifecycleOutcome::DeviceNotReset:
      return dxmt9::core::D3DERR_DEVICENOTRESET;
    default:
      return dxmt9::core::D3DERR_DEVICELOST;
  }
}

extern "C" int32_t dxmt9c_device_check_device_state(D9CDevice* d, uint64_t w) {
  if (!d || !d->coreDev) {
    return dxmt9::core::D3DERR_INVALIDCALL;
  }
  (void)w;
  const auto phase = dxmt9::d3d9::generated::deriveDevicePhase(
      d->dev().isExtended(), false, false, dxmt9::d3d9::directQueueTerminal(d), d->dev().isLost());
  const auto outcome =
      dxmt9::d3d9::generated::queryCheckDeviceState(phase, d->dev().isPresentOccluded());
  switch (outcome) {
    case dxmt9::d3d9::generated::LifecycleOutcome::Ok:
      return dxmt9::core::D3D_OK;
    case dxmt9::d3d9::generated::LifecycleOutcome::PresentOccluded:
      return dxmt9::core::S_PRESENT_OCCLUDED;
    case dxmt9::d3d9::generated::LifecycleOutcome::DeviceNotReset:
      return dxmt9::core::D3DERR_DEVICENOTRESET;
    default:
      return dxmt9::core::D3DERR_DEVICELOST;
  }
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
        // C24/H9: apply older sealed deferred flushes FIRST, then newer unsealed
        // dirty MANAGED buffer ranges, while worker is stopped and GPU is idle.
        for (const auto& pf : dev->deferredManagedPatchFlushes) {
          if (!pf.obj || !pf.payload || pf.payload->slices.empty() || pf.payload->bytes.empty()) {
            continue;
          }
          if (const auto u = pf.obj->backend()) {
            (void)u->applyManagedBufferPatchCpu(pf.obj->handle(), pf.payload->slices,
                                                pf.payload->bytes);
          }
        }
        dev->deferredManagedPatchFlushes.clear();
        for (D9CBuffer* b : dev->dirtyManagedPatchBuffers) {
          if (!b) continue;
          b->inDeviceDirtyManagedList = false;
          if (!b->obj || b->managedDirtyRanges.empty()) continue;
          try {
            const auto payload = b->managedDirtyRanges.takeCoalescedPayload();
            if (!payload || payload->slices.empty() || payload->bytes.empty()) continue;
            if (const auto u = b->obj->backend()) {
              (void)u->applyManagedBufferPatchCpu(b->obj->handle(), payload->slices,
                                                  payload->bytes);
            }
          } catch (...) {
            dxmt9::util::logf(dxmt9::util::LogLevel::Error, "dxmt9-provider",
                              "failed to coalesce MANAGED buffer dirty ranges during reset");
          }
        }
        dev->dirtyManagedPatchBuffers.clear();
        dev->hasDirtyManagedPatches.store(false, std::memory_order_release);
      }
      auto* cmdHdr = dev->sharedCommandRing ? dev->sharedCommandRing->header : nullptr;
      auto* uploadHdr = dev->sharedUploadRing ? dev->sharedUploadRing->header : nullptr;
      auto* constHdr = dev->sharedConstRing ? dev->sharedConstRing->header : nullptr;
      const uint64_t cmdProd =
          cmdHdr ? __atomic_load_n(&cmdHdr->producerSeq, __ATOMIC_ACQUIRE) : 0u;
      const uint64_t cmdPresentProd =
          cmdHdr ? __atomic_load_n(&cmdHdr->producerPresentOrdinal, __ATOMIC_ACQUIRE) : 0u;
      const uint64_t uploadProd =
          uploadHdr ? __atomic_load_n(&uploadHdr->producerCursor, __ATOMIC_ACQUIRE) : 0u;
      const uint64_t constProd =
          constHdr ? __atomic_load_n(&constHdr->producerCursor, __ATOMIC_ACQUIRE) : 0u;
      const auto rebase = dxmt9::direct_wire::planSharedRingRebase(
          dxmt9::direct_wire::ProducerSeq{cmdProd},
          dxmt9::direct_wire::PresentOrdinal{cmdPresentProd}, uploadProd, constProd);
      if (cmdHdr) {
        dxmt9::direct_wire::rebaseSharedCommandRing(cmdHdr, rebase);
        dev->lastIngestedPresentOrdinal.store(rebase.newCompletedPresentOrdinal,
                                              std::memory_order_release);
        if (const auto u = dev->dev().upperDevice()) {
          u->queue().syncPresentOrdinalFloor(rebase.newCompletedPresentOrdinal);
        }
      }
      resetDirectQueryEpochState(dev, /*reconcilePending=*/true);
      if (const auto u = dev->dev().upperDevice(); u && u->directEncodeQueue()) {
        u->directEncodeQueue()->bumpSharedProgressEpoch();
      }
      if (uploadHdr) {
        dev->sharedUploadRing->consumerTracker.reset(rebase.newUploadConsumerCursor);
      }
      dxmt9::direct_wire::rebaseSharedUploadAndConstRings(uploadHdr, constHdr, rebase);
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

D9CPresentParams ppToC(const dxmt9::core::PresentParameters& pp) noexcept {
  D9CPresentParams out{};
  out.backBufferWidth = pp.backBufferWidth;
  out.backBufferHeight = pp.backBufferHeight;
  out.backBufferFormat = static_cast<uint32_t>(pp.backBufferFormat);
  out.backBufferCount = pp.backBufferCount;
  out.multiSampleType = static_cast<uint32_t>(pp.multiSampleType);
  out.multiSampleQuality = pp.multiSampleQuality;
  out.swapEffect = static_cast<uint32_t>(pp.swapEffect);
  out.deviceWindow = pp.deviceWindow.value;
  out.windowed = pp.windowed ? 1u : 0u;
  out.enableAutoDepthStencil = pp.enableAutoDepthStencil ? 1u : 0u;
  out.autoDepthStencilFormat = static_cast<uint32_t>(pp.autoDepthStencilFormat);
  out.flags = pp.flags;
  out.fullScreenRefreshRateHz = pp.fullScreenRefreshRateInHz;
  out.presentationInterval = pp.presentationIntervalRaw != 0u
                                 ? pp.presentationIntervalRaw
                                 : static_cast<uint32_t>(pp.presentationInterval);
  return out;
}

uint32_t currentDeviceEpoch(D9CDevice* d) noexcept {
  if (d && d->coreDev) {
    if (auto upper = d->dev().upperDevice(); upper && upper->directEncodeQueue()) {
      return upper->directEncodeQueue()->sharedProgressEpochFast();
    }
  }
  return 0u;
}

int32_t executeDeviceResetTransaction(D9CDevice* d, const D9CResetRequest& req,
                                      D9CResetOutcome* out) {
  D9CResetOutcome local{};
  local.adoptedBinding = req.hasFallbackWsi ? D9C_RESET_ADOPTED_OLD : D9C_RESET_ADOPTED_NONE;
  local.deviceEpoch = currentDeviceEpoch(d);
  if (!d || !d->coreDev) {
    local.hr = dxmt9::core::D3DERR_INVALIDCALL;
    if (out) *out = local;
    return local.hr;
  }
  const bool isEx = (req.flavor == D9C_RESET_FLAVOR_EX);
  const char* op = isEx ? "dxmt9c_device_reset_ex" : "dxmt9c_device_reset";
  // Step 1: Recover/quiesce BEFORE any WSI swapchain lookup or adoption so a
  // fail-stopped DirectEncodeQueue never deadlocks Reset behind TERMINAL_OR_RETURN.
  if (const int32_t prepHr = prepareDeviceForReset(d, op); prepHr != dxmt9::core::D3D_OK) {
    local.hr = prepHr;
    local.deviceEpoch = currentDeviceEpoch(d);
    if (out) *out = local;
    return local.hr;
  }
  // Step 2: Adopt candidate WSI binding on the recovered active queue.
  auto implicitSc = d->dev().swapChain(0);
  bool adoptedCandidate = false;
  if (req.hasCandidateWsi) {
    if (!implicitSc) {
      local.hr = dxmt9::core::D3DERR_NOTAVAILABLE;
      local.deviceEpoch = currentDeviceEpoch(d);
      if (out) *out = local;
      return local.hr;
    }
    int32_t adoptHr =
        implicitSc->adoptWsiSurface(req.candidateWsi.protocol, req.candidateWsi.hwnd,
                                    req.candidateWsi.surfaceToken, req.candidateWsi.layerToken);
    if (adoptHr != dxmt9::core::D3D_OK && req.candidateWsi.protocol == 2u &&
        (req.flags & D9C_RESET_REQ_ALLOW_HEADLESS_FALLBACK) != 0u) {
      adoptHr = implicitSc->adoptWsiSurface(3u, req.candidateWsi.hwnd, 0u, 0u);
      if (adoptHr == dxmt9::core::D3D_OK) {
        local.flags |= D9C_RESET_OUTCOME_FLAG_CANDIDATE_HEADLESS;
      }
    }
    if (adoptHr != dxmt9::core::D3D_OK) {
      local.hr = dxmt9::core::D3DERR_NOTAVAILABLE;
      local.deviceEpoch = currentDeviceEpoch(d);
      if (out) *out = local;
      return local.hr;
    }
    adoptedCandidate = true;
  }
  // Step 3: Core reset.
  d->warmPinCache.drainAll();
  auto params = ppFromC(req.presentParams);
  int32_t hr = dxmt9::core::D3DERR_INVALIDCALL;
  if (isEx) {
    if (req.hasFullscreenMode) {
      auto dmex = dmExFromC(req.fullscreenMode);
      hr = d->dev().resetEx(params, &dmex);
    } else {
      hr = d->dev().resetEx(params, nullptr);
    }
  } else {
    hr = d->dev().reset(params);
  }
  // Step 4: Commit or roll back WSI binding inside Unix.
  if (hr == dxmt9::core::D3D_OK) {
    clearBoundRenderTargetCache(d, /*preserveNonTargetState=*/isEx);
    if (auto upper = d->dev().upperDevice(); upper && upper->directEncodeQueue()) {
      resetDirectQueryEpochState(d, /*reconcilePending=*/false);
      upper->directEncodeQueue()->bumpSharedProgressEpoch();
    }
    if (auto sc = d->dev().swapChain(0)) {
      local.actualPresentParams = ppToC(sc->params());
    } else {
      local.actualPresentParams = req.presentParams;
    }
    local.adoptedBinding = adoptedCandidate ? D9C_RESET_ADOPTED_CANDIDATE : local.adoptedBinding;
  } else if (adoptedCandidate) {
    bool restoredOld = false;
    if (req.hasFallbackWsi && implicitSc) {
      restoredOld = implicitSc->adoptWsiSurface(req.fallbackWsi.protocol, req.fallbackWsi.hwnd,
                                                req.fallbackWsi.surfaceToken,
                                                req.fallbackWsi.layerToken) == dxmt9::core::D3D_OK;
    }
    if (restoredOld) {
      local.adoptedBinding = D9C_RESET_ADOPTED_OLD;
    } else {
      if (implicitSc) {
        (void)implicitSc->teardownWsiSurface();
      }
      local.adoptedBinding = D9C_RESET_ADOPTED_NONE;
    }
  }
  local.hr = hr;
  local.deviceEpoch = currentDeviceEpoch(d);
  if (out) *out = local;
  return hr;
}

}  // namespace

extern "C" int32_t dxmt9c_device_reset_transaction(D9CDevice* d, const D9CResetRequest* req,
                                                   D9CResetOutcome* out) {
  if (!req || req->structSize != sizeof(D9CResetRequest) || !out) {
    if (out) {
      out->hr = dxmt9::core::D3DERR_INVALIDCALL;
      out->adoptedBinding = D9C_RESET_ADOPTED_NONE;
      out->deviceEpoch = currentDeviceEpoch(d);
      out->flags = 0u;
    }
    return dxmt9::core::D3DERR_INVALIDCALL;
  }
  return executeDeviceResetTransaction(d, *req, out);
}

extern "C" int32_t dxmt9c_device_reset(D9CDevice* d, const D9CPresentParams* pp) {
  if (!d || !d->coreDev) {
    return dxmt9::core::D3DERR_INVALIDCALL;
  }
  if (!pp) {
    return prepareDeviceForReset(d, "dxmt9c_device_reset") == dxmt9::core::D3D_OK
               ? dxmt9::core::D3DERR_INVALIDCALL
               : dxmt9::core::D3DERR_DEVICELOST;
  }
  D9CResetRequest req{};
  req.structSize = sizeof(req);
  req.flavor = D9C_RESET_FLAVOR_BASE;
  req.presentParams = *pp;
  D9CResetOutcome out{};
  return executeDeviceResetTransaction(d, req, &out);
}

extern "C" int32_t dxmt9c_device_reset_ex(D9CDevice* d, const D9CPresentParams* pp,
                                          const D9CDisplayModeEx* dm) {
  if (!d || !d->coreDev) {
    return dxmt9::core::D3DERR_INVALIDCALL;
  }
  if (!pp) {
    return prepareDeviceForReset(d, "dxmt9c_device_reset_ex") == dxmt9::core::D3D_OK
               ? dxmt9::core::D3DERR_INVALIDCALL
               : dxmt9::core::D3DERR_DEVICELOST;
  }
  D9CResetRequest req{};
  req.structSize = sizeof(req);
  req.flavor = D9C_RESET_FLAVOR_EX;
  req.presentParams = *pp;
  if (dm) {
    req.hasFullscreenMode = 1u;
    req.fullscreenMode = *dm;
  }
  D9CResetOutcome out{};
  return executeDeviceResetTransaction(d, req, &out);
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
