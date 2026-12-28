#include "core/core_private.hpp"
#include "provider/ingress/device_c_provider.hpp"
#include "provider/ingress/device_c_direct_queue.hpp"
#include "provider/ingress/device_c_direct_wire_ingress.hpp"
#include "tracing/dxmt9_trace_bindings.hpp"
#include "config/config.hpp"
#include "metal/runtime/dxmt9_device.hpp"
#include "wire/generated/d3d9_query_api_tables.generated.hpp"

#include <new>

using namespace dxmt9::d3d9::devicec;

namespace {

std::optional<dxmt9::core::QueryType> queryTypeFromD3D(uint32_t type) {
  switch (type) {
    case 4:
      return dxmt9::core::QueryType::VCache;
    case 8:
      return dxmt9::core::QueryType::Event;
    case 9:
      return dxmt9::core::QueryType::Occlusion;
    case 10:
      return dxmt9::core::QueryType::Timestamp;
    case 11:
      return dxmt9::core::QueryType::TimestampDisjoint;
    case 12:
      return dxmt9::core::QueryType::TimestampFreq;
    default:
      return std::nullopt;
  }
}

}  // namespace

extern "C" D9CSwapChain* dxmt9c_device_get_swap_chain(D9CDevice* d, uint32_t idx) {
  try {
    DXMT9_TERMINAL_OR_RETURN(d);
    auto swapChain = d && d->coreDev ? d->dev().swapChain(idx) : nullptr;
    if (!swapChain) {
      return nullptr;
    }
    auto* out = new (std::nothrow) D9CSwapChain(std::move(swapChain));
    if (!out) {
      return nullptr;
    }
    out->owner = d;
    return out;
  } catch (...) {
    return nullptr;
  }
}

extern "C" uint32_t dxmt9c_device_get_swap_chain_count(D9CDevice* d) {
  DXMT9_TERMINAL_OR_RETURN(d);
  return static_cast<uint32_t>(d->dev().swapChainCount());
}

extern "C" D9CSwapChain* dxmt9c_device_create_additional_swap_chain(D9CDevice* d,
                                                                    const D9CPresentParams* pp) {
  try {
    DXMT9_DRAIN_OR_RETURN(d, "dxmt9c_device_create_additional_swap_chain");
    if (!pp) {
      return nullptr;
    }
    auto swapChain = d && d->coreDev ? d->dev().createAdditionalSwapChain(ppFromC(*pp)) : nullptr;
    if (!swapChain) {
      return nullptr;
    }
    auto* out = new (std::nothrow) D9CSwapChain(std::move(swapChain));
    if (!out) {
      return nullptr;
    }
    out->owner = d;
    return out;
  } catch (...) {
    return nullptr;
  }
}

extern "C" int32_t dxmt9c_swapchain_adopt_wsi_surface(D9CSwapChain* s,
                                                      const D9CWsiSurfaceBinding* binding) {
  try {
    DXMT9_DRAIN_OR_RETURN(s, "dxmt9c_swapchain_adopt_wsi_surface");
    if (!s || !s->obj || !binding || binding->structSize != sizeof(D9CWsiSurfaceBinding)) {
      return dxmt9::core::D3DERR_INVALIDCALL;
    }
    return s->obj->adoptWsiSurface(binding->protocol, binding->hwnd, binding->surfaceToken,
                                   binding->layerToken);
  } catch (const std::bad_alloc&) {
    return dxmt9::core::E_OUTOFMEMORY;
  } catch (...) {
    return dxmt9::core::D3DERR_NOTAVAILABLE;
  }
}

extern "C" int32_t dxmt9c_swapchain_teardown_wsi_surface(D9CSwapChain* s) {
  try {
    DXMT9_DRAIN_OR_RETURN(s, "dxmt9c_swapchain_teardown_wsi_surface");
    if (!s || !s->obj) {
      return dxmt9::core::D3DERR_INVALIDCALL;
    }
    return s->obj->teardownWsiSurface();
  } catch (...) {
    return dxmt9::core::D3DERR_NOTAVAILABLE;
  }
}

extern "C" D9CQuery* dxmt9c_device_create_query(D9CDevice* d, uint32_t type,
                                                D9CWireObjectIdentity* outIdentity,
                                                uint32_t* outSharedSlot) {
  DXMT9_TERMINAL_OR_RETURN(d);
  const auto queryType = queryTypeFromD3D(type);
  if (!queryType) {
    return nullptr;
  }
  auto query = d->dev().createQuery(*queryType);
  if (!query) {
    return nullptr;
  }
  try {
    auto* out = new D9CQuery{query, d};
    if (outIdentity) *outIdentity = out->wireIdentity;
    if (outSharedSlot) *outSharedSlot = out->sharedSlotIndex;
    return out;
  } catch (...) {
    return nullptr;
  }
}

extern "C" uint32_t dxmt9c_swapchain_release(D9CSwapChain* s) {
  if (!s) {
    return 0;
  }
  const uint32_t refs = s->refs.fetch_sub(1) - 1;
  if (refs == 0) {
    delete s;
  }
  return refs;
}

extern "C" int32_t dxmt9c_swapchain_present(D9CSwapChain* s, const D9CRect* src, const D9CRect* dst,
                                            uint64_t destWindow, const void* dirty,
                                            uint32_t flags) {
  (void)dirty;
  DXMT9_DRAIN_OR_RETURN(s, "dxmt9c_swapchain_present");
  if (!s || !s->obj || !s->owner || !s->owner->coreDev) {
    return dxmt9::core::D3DERR_INVALIDCALL;
  }
  if (src && (src->right < src->left || src->bottom < src->top)) {
    return dxmt9::core::D3DERR_INVALIDCALL;
  }
  if (dst && (dst->right < dst->left || dst->bottom < dst->top)) {
    return dxmt9::core::D3DERR_INVALIDCALL;
  }
  if ((flags & 0x00000004u) != 0u) {  // D3DPRESENT_DONOTFLIP
    return dxmt9::core::D3D_OK;
  }
  auto desc = dxmt9::core::makeSwapDesc(s->obj->params());
  if (auto backBuffer = s->obj->backBuffer(0u)) {
    desc.sourceSurface = backBuffer->handle();
  }
  if (src) {
    desc.sourceRect = dxmt9::core::Rect{src->left, src->top, src->right, src->bottom};
  }
  if (dst) {
    desc.destRect = dxmt9::core::Rect{dst->left, dst->top, dst->right, dst->bottom};
  }
  if (destWindow != 0u) {
    desc.window = {destWindow};
  }
  desc.presentFlags = flags;
  if ((flags & 0x00000100u) != 0u) {  // D3DPRESENT_FORCEIMMEDIATE
    desc.displaySyncEnabled = false;
    desc.interval = dxmt9::core::PresentInterval::Immediate;
  }
  desc.gammaRamp = s->owner->dev().gammaRamp();
  desc.gammaRampIsIdentity = s->owner->dev().gammaRampIsIdentity();
  desc.presentId = s->obj->snapshotPresentId();
  return s->obj->present(s->owner->dev().backend(), desc);
}

extern "C" D9CSurface* dxmt9c_swapchain_get_back_buffer(D9CSwapChain* s, uint32_t index,
                                                        uint32_t type,
                                                        D9CWireObjectIdentity* outIdentity) {
  (void)type;
  DXMT9_TERMINAL_OR_RETURN(s);
  if (!s || !s->obj) {
    return nullptr;
  }
  auto surface = s->obj->backBuffer(index);
  if (!surface) {
    return nullptr;
  }
  auto* out = new D9CSurface{surface, nullptr, 0u, s->owner};
  if (outIdentity) *outIdentity = out->wireIdentity;
  return out;
}

extern "C" int32_t dxmt9c_swapchain_get_present_params(D9CSwapChain* s, D9CPresentParams* out) {
  DXMT9_TERMINAL_OR_RETURN(s);
  if (!s || !s->obj || !out) {
    return dxmt9::core::D3DERR_INVALIDCALL;
  }
  auto& params = s->obj->params();
  std::memset(out, 0, sizeof(*out));
  out->backBufferWidth = params.backBufferWidth;
  out->backBufferHeight = params.backBufferHeight;
  out->backBufferFormat = fmtToD3D(params.backBufferFormat);
  out->backBufferCount = params.backBufferCount;
  out->multiSampleType = msTypeToD3D(params.multiSampleType);
  out->multiSampleQuality = params.multiSampleQuality;
  out->swapEffect = params.swapEffect;
  out->deviceWindow = params.deviceWindow.value;
  out->windowed = params.windowed;
  out->enableAutoDepthStencil = params.enableAutoDepthStencil;
  out->autoDepthStencilFormat = fmtToD3D(params.autoDepthStencilFormat);
  out->flags = params.flags;
  out->fullScreenRefreshRateHz = params.fullScreenRefreshRateInHz;
  out->presentationInterval = params.presentationIntervalRaw;
  return dxmt9::core::D3D_OK;
}

extern "C" void dxmt9c_query_addref(D9CQuery* q) {
  if (q) {
    q->refs.fetch_add(1);
  }
}

extern "C" uint32_t dxmt9c_query_release(D9CQuery* q) {
  if (!q) {
    return 0;
  }
  const uint32_t refs = q->refs.fetch_sub(1) - 1;
  if (refs == 0) {
    delete q;
  }
  return refs;
}

extern "C" int32_t dxmt9c_query_get_data_wait_hint(D9CQuery* q, void* data, uint32_t size,
                                                   uint32_t flags, uint64_t* outWaitTarget,
                                                   uint32_t* outWaitKind, uint32_t* outEpoch) {
  return dxmt9::d3d9::pollDirectWireQueryDataWithHint(q, data, size, flags, outWaitTarget,
                                                      outWaitKind, outEpoch);
}

extern "C" uint32_t dxmt9c_query_get_shared_slot(D9CQuery* q) {
  if (!q || dxmt9::d3d9::directQueueTerminal(q)) {
    return D9C_SHARED_QUERY_INVALID_SLOT;
  }
  return q->sharedSlotIndex;
}

extern "C" uint32_t dxmt9c_query_get_data_size(D9CQuery* q) {
  DXMT9_TERMINAL_OR_RETURN(q);
  // F-QUERY-1.2: single Lean-reflected query data-size table shared with PE.
  return dxmt9::d3d9::generated::queryDataSize(dxmt9c_query_get_type(q));
}

extern "C" uint32_t dxmt9c_query_get_type(D9CQuery* q) {
  DXMT9_TERMINAL_OR_RETURN(q);
  switch (q->obj->type()) {
    case dxmt9::core::QueryType::VCache:
      return 4;
    case dxmt9::core::QueryType::Event:
      return 8;
    case dxmt9::core::QueryType::Occlusion:
      return 9;
    case dxmt9::core::QueryType::Timestamp:
      return 10;
    case dxmt9::core::QueryType::TimestampDisjoint:
      return 11;
    case dxmt9::core::QueryType::TimestampFreq:
      return 12;
  }
  return 0;
}
