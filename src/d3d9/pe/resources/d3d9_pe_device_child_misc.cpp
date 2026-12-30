// @formal-binding: domain=queries lean=Dxmt9Semantics.QueryApiSemantics
// @formal-binding: domain=present lean=Dxmt9Semantics.WsiLifecycleSemantics
/* src/d3d9/pe/d3d9_pe_device_child_misc.cpp — PE-side child COM wrappers
 * for IDirect3DVertexDeclaration9, IDirect3DQuery9, IDirect3DStateBlock9
 * and IDirect3DSwapChain9Ex (the non-resource families). */

#include "pe/resources/d3d9_pe_device_child.hpp"
#include "pe/abi/d3d9_pe_hresult.hpp"
#include "pe/lifetime/d3d9_pe_hot_child_header.hpp"
#include "pe/abi/d3d9_pe_hot_knobs.hpp"
#include "pe/recorder/d3d9_pe_query_stall.hpp"
#include "pe/state/d3d9_pe_validated_object_writer.hpp"
#include "pe/lifetime/d3d9_pe_com_cache.hpp"
#include "pe/lifetime/d3d9_pe_cached_com_lifetime.hpp"
#include "pe/lifetime/d3d9_pe_dual_com_lifetime.hpp"
#include "pe/state/d3d9_pe_stateblock_fault.hpp"
#include "pe/state/d3d9_pe_stateblock_transaction.hpp"
#include "pe/state/d3d9_pe_stateblock_value.hpp"
#include "pe/resources/d3d9_pe_wsi.hpp"
#include "wire/d3d9_shared_ring_abi.hpp"

#include "wire/d3d9_raster_status.hpp"
#include "wire/generated/d3d9_present_params_tables.generated.hpp"
#include "wire/generated/d3d9_query_api_tables.generated.hpp"
#include "config/config.hpp"
#include "config/runtime_config.hpp"
#include "log/log.hpp"

#include <array>
#include <atomic>
#include <cstdarg>
#include <cstdint>
#include <cstring>
#include <new>
#include <unordered_map>

template <typename T, typename... Args>
T* peNewNoexcept(Args&&... args) noexcept {
  try {
    return new (std::nothrow) T(std::forward<Args>(args)...);
  } catch (...) {
    return nullptr;
  }
}

static D3DFORMAT exposeAdapterDisplayFormat(D3DFORMAT fmt) {
  if (fmt == D3DFMT_A8R8G8B8) return D3DFMT_X8R8G8B8;
  return fmt;
}

static void dxmt9DeviceDebugLogImpl(const char* fmt, ...) noexcept {
  va_list args;
  va_start(args, fmt);
  dxmt9::util::vlogf(dxmt9::util::LogLevel::Debug, "dxmt9-device", fmt, args);
  va_end(args);
}

static inline bool dxmt9DeviceDebugLogEnabled() noexcept {
  return dxmt9::d3d9::pe::dxmt9PeHotDebugLogEnabledDirect();
}

#define dxmt9DeviceDebugLog(...)            \
  do {                                      \
    if (dxmt9DeviceDebugLogEnabled()) {     \
      dxmt9DeviceDebugLogImpl(__VA_ARGS__); \
    }                                       \
  } while (0)

static D9CRect toR(const RECT& r) {
  D9CRect c;
  c.left = r.left;
  c.top = r.top;
  c.right = r.right;
  c.bottom = r.bottom;
  return c;
}

template <typename Context>
[[nodiscard]] static HRESULT flushChildRecorder(Context* recorder) {
  return recorder ? recorder->FlushPeRecorderForChild() : S_OK;
}

static bool isChildStateBlockRecording(D3D9PeStateBlockContext* recorder) {
  return recorder && recorder->IsStateBlockRecordingForChild();
}

/* ── VertexDeclaration ──────────────────────────────────────────────────────
 */

class D3D9VertexDeclImpl final : public IDirect3DVertexDeclaration9 {
  dxmt9::d3d9::pe::PeHotChildHeader hot_{};
  D9CVertexDecl* d_;
  IDirect3DDevice9* device_;
  [[maybe_unused]] D3D9PeShaderDeclarationContext* context_;
  dxmt9::d3d9::pe::DeclarationRef wireObject_{};

public:
  D3D9VertexDeclImpl(D9CVertexDecl* d, IDirect3DDevice9* device,
                     D3D9PeShaderDeclarationContext* recorder,
                     const D9CWireObjectIdentity* seededIdentity = nullptr)
      : d_(d), device_(device), context_(recorder) {
    dxmt9::d3d9::pe::verifyHotChildLayout(static_cast<IDirect3DVertexDeclaration9*>(this), &hot_);
    hot_.ownerDevice = device;
    hot_.kind = static_cast<std::uint8_t>(D9C_CHUNK_HANDLE_KIND_VERTEX_DECL);
    if (device_) device_->AddRef();
    dxmt9::d3d9::pe::cacheWireObjectRef(d_, dxmt9c_vdecl_get_wire_identity, wireObject_,
                                        seededIdentity);
    hot_.wire = wireObject_;
    dxmt9::d3d9::pe::publishHotChildVtable(dxmt9::d3d9::pe::peVertexDeclVtable,
                                           static_cast<IDirect3DVertexDeclaration9*>(this));
  }
  ~D3D9VertexDeclImpl() {
    if (context_) {
      context_->ReleaseUnixHandleDeferredForChild(D9C_CHUNK_HANDLE_KIND_VERTEX_DECL, d_);
    } else {
      dxmt9c_vdecl_release(d_);
    }
  }

  D9CVertexDecl* raw() const { return d_; }
  IDirect3DDevice9* ownerDevice() const { return device_; }
  const dxmt9::d3d9::pe::DeclarationRef& wireObject() const { return wireObject_; }

  void acquirePrivateRef() noexcept { hot_.acquirePrivate(); }
  void releasePrivateRef() noexcept {
    if (hot_.releasePrivate().destroy) delete this;
  }

  ULONG STDMETHODCALLTYPE AddRef() noexcept override {
    auto* const device = device_;
    return hot_.acquirePublicWithParents([&]() noexcept {
      if (device) device->AddRef();
    });
  }
  ULONG STDMETHODCALLTYPE Release() noexcept override {
    auto* const device = device_;
    return hot_.releasePublicWithParents(
        [&]() noexcept {
          if (device) device->Release();
        },
        [this]() noexcept { delete this; });
  }
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) noexcept override {
    if (!ppv) return E_POINTER;
    if (IsEqualGUID(riid, IID_IUnknown) || IsEqualGUID(riid, IID_IDirect3DVertexDeclaration9)) {
      *ppv = this;
      AddRef();
      return S_OK;
    }
    *ppv = nullptr;
    return E_NOINTERFACE;
  }
  HRESULT STDMETHODCALLTYPE GetDevice(IDirect3DDevice9** pp) noexcept override {
    if (!pp) return D3DERR_INVALIDCALL;
    if (!device_) {
      *pp = nullptr;
      return D3DERR_INVALIDCALL;
    }
    device_->AddRef();
    *pp = device_;
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE GetDeclaration(D3DVERTEXELEMENT9* pE, UINT* pCount) noexcept override {
    if (!pCount) return D3DERR_INVALIDCALL;
    D9CVertexElement tmp[64]{};
    HRESULT hr = hr32(dxmt9c_vdecl_get_declaration(d_, tmp, pCount));
    if (SUCCEEDED(hr) && pE) {
      for (UINT i = 0; i < *pCount; ++i) {
        pE[i].Stream = tmp[i].stream;
        pE[i].Offset = tmp[i].offset;
        pE[i].Type = tmp[i].type;
        pE[i].Method = tmp[i].method;
        pE[i].Usage = tmp[i].usage;
        pE[i].UsageIndex = tmp[i].usageIndex;
      }
    }
    return hr;
  }
};

/* ── Query ──────────────────────────────────────────────────────────────────
 */

class D3D9QueryImpl final : public IDirect3DQuery9 {
  std::atomic<ULONG> refs_{1};
  D9CQuery* q_;
  IDirect3DDevice9* device_;
  D3D9PeQueryContext* context_;
  dxmt9::d3d9::pe::QueryRef wireObject_{};
  D3DQUERYTYPE type_ = static_cast<D3DQUERYTYPE>(0);
  DWORD dataSize_ = 0;
  const D9CSharedQueueProgress* sharedProgress_ = nullptr;
  std::uint64_t waitTarget_ = 0u;
  std::uint32_t waitKind_ = 0u;
  std::uint32_t waitEpoch_ = 0u;
  bool flushedForCurrentIssue_ = false;
  bool resolved_ = false;
  std::uint32_t resolvedEpoch_ = 0u;
  std::array<std::uint8_t, 16> resolvedBytes_{};
  DWORD resolvedSize_ = 0u;
  const D9CSharedQuerySlot* sharedSlot_ = nullptr;
  std::uint64_t peEndGen_ = 0u;
  std::uint32_t peIssueEpoch_ = 0u;
  bool inBeginOnly_ = false;
  const bool recorderLockRequired_;
  dxmt9::d3d9::pe::PeQueryStallTracker stalls_{};

  void noteSharedPending(DWORD flags) noexcept {
    // The shared-slot path already checked generation ownership, epoch,
    // argument validity and failure before returning S_FALSE.
    stalls_.notePending(flags == D3DGETDATA_FLUSH, true);
  }

  bool isConstantQuery() const noexcept {
    return type_ == D3DQUERYTYPE_TIMESTAMPFREQ || type_ == D3DQUERYTYPE_TIMESTAMPDISJOINT ||
           type_ == D3DQUERYTYPE_VCACHE;
  }

public:
  D3D9QueryImpl(D9CQuery* q, IDirect3DDevice9* device, D3D9PeQueryContext* recorder = nullptr,
                D3DQUERYTYPE knownType = static_cast<D3DQUERYTYPE>(0),
                std::uint32_t knownDataSize = 0u,
                const D9CWireObjectIdentity* seededIdentity = nullptr,
                std::uint32_t seededSharedSlot = D9C_SHARED_QUERY_INVALID_SLOT)
      : q_(q),
        device_(device),
        context_(recorder),
        sharedProgress_(recorder ? recorder->SharedQueueProgressForChild() : nullptr),
        recorderLockRequired_(recorder && recorder->RecorderLockRequiredForChild()) {
    if (device_) device_->AddRef();
    if (q_) {
      if (knownDataSize != 0u) {
        type_ = knownType;
        dataSize_ = knownDataSize;
      } else {
        type_ = static_cast<D3DQUERYTYPE>(dxmt9c_query_get_type(q_));
        dataSize_ = dxmt9c_query_get_data_size(q_);
      }
    }
    dxmt9::d3d9::pe::cacheWireObjectRef(q_, dxmt9c_query_get_wire_identity, wireObject_,
                                        seededIdentity);
    if (q_ && sharedProgress_ &&
        (type_ == D3DQUERYTYPE_OCCLUSION || type_ == D3DQUERYTYPE_EVENT ||
         type_ == D3DQUERYTYPE_TIMESTAMP) &&
        (__atomic_load_n(&sharedProgress_->sharedFlags, __ATOMIC_ACQUIRE) &
         D9C_SHARED_PROGRESS_FLAG_QUERY_TABLE) != 0u &&
        dxmt9::d3d9::sharedRingRangeFitsClient(
            sharedProgress_->sharedQueryTableAddr,
            dxmt9::d3d9::sharedQueryTableTotalBytes(sharedProgress_->sharedQueryTableCount))) {
      const std::uint32_t slotIdx = (seededSharedSlot != D9C_SHARED_QUERY_INVALID_SLOT)
                                        ? seededSharedSlot
                                        : dxmt9c_query_get_shared_slot(q_);
      if (slotIdx < sharedProgress_->sharedQueryTableCount) {
        sharedSlot_ = reinterpret_cast<const D9CSharedQuerySlot*>(
                          static_cast<std::uintptr_t>(sharedProgress_->sharedQueryTableAddr)) +
                      slotIdx;
        using namespace dxmt9::d3d9::pe;
        if (type_ == D3DQUERYTYPE_EVENT) {
          stalls_ = PeQueryStallTracker(PeQueryStallPolicy::EventAdaptive);
        } else if (type_ == D3DQUERYTYPE_OCCLUSION) {
          stalls_ = PeQueryStallTracker(PeQueryStallPolicy::OcclusionRecent);
        }
      }
    }
  }
  ~D3D9QueryImpl() {
    if (context_) {
      context_->ReleaseUnixHandleDeferredForChild(D9C_CHUNK_HANDLE_KIND_QUERY, q_);
    } else {
      dxmt9c_query_release(q_);
    }
    if (device_) device_->Release();
  }

  D9CQuery* raw() const { return q_; }
  IDirect3DDevice9* ownerDevice() const { return device_; }
  const dxmt9::d3d9::pe::QueryRef& wireObject() const { return wireObject_; }

  ULONG STDMETHODCALLTYPE AddRef() noexcept override {
    return refs_.fetch_add(1u, std::memory_order_relaxed) + 1u;
  }
  ULONG STDMETHODCALLTYPE Release() noexcept override {
    const ULONG r = refs_.fetch_sub(1u, std::memory_order_acq_rel) - 1u;
    if (!r) delete this;
    return r;
  }
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) noexcept override {
    if (!ppv) return E_POINTER;
    if (IsEqualGUID(riid, IID_IUnknown) || IsEqualGUID(riid, IID_IDirect3DQuery9)) {
      *ppv = this;
      AddRef();
      return S_OK;
    }
    *ppv = nullptr;
    return E_NOINTERFACE;
  }
  HRESULT STDMETHODCALLTYPE GetDevice(IDirect3DDevice9** pp) noexcept override {
    if (!pp) return D3DERR_INVALIDCALL;
    if (!device_) {
      *pp = nullptr;
      return D3DERR_INVALIDCALL;
    }
    device_->AddRef();
    *pp = device_;
    return S_OK;
  }
  D3DQUERYTYPE STDMETHODCALLTYPE GetType() noexcept override { return type_; }
  DWORD STDMETHODCALLTYPE GetDataSize() noexcept override { return dataSize_; }
  HRESULT STDMETHODCALLTYPE Issue(DWORD flags) noexcept override {
    // PeQuerySubmissionHints.Issue is one recorder transition. Another
    // thread's BEGIN must not slip between an END and arming its group.
    D3D9PeChildOperationGuard operation(recorderLockRequired_ ? context_ : nullptr);
    // F-QUERY-1.1: validate (type, phase, flags) via Lean-reflected FSM before
    // mutating any local state or emitting a wire record.
    const auto curPhase = inBeginOnly_
                              ? dxmt9::d3d9::generated::QueryApiPhase::Building
                              : (peEndGen_ > 0u ? dxmt9::d3d9::generated::QueryApiPhase::Issued
                                                : dxmt9::d3d9::generated::QueryApiPhase::Signaled);
    const auto step = dxmt9::d3d9::generated::stepQueryApi(
        static_cast<std::uint32_t>(type_), curPhase, static_cast<std::uint32_t>(flags));
    if (step.outcome == dxmt9::d3d9::generated::QueryApiOutcome::NotAvailable) {
      return D3DERR_NOTAVAILABLE;
    }
    if (step.outcome == dxmt9::d3d9::generated::QueryApiOutcome::InvalidCall) {
      return D3DERR_INVALIDCALL;
    }
    waitKind_ = 0u;
    waitTarget_ = 0u;
    flushedForCurrentIssue_ = false;
    resolved_ = false;
    resolvedEpoch_ = 0u;
    resolvedSize_ = 0u;
    if (!context_) {
      return D3DERR_INVALIDCALL;
    }
    const HRESULT hr = context_->AppendQueryIssueForChild(
        static_cast<std::uint32_t>(flags), wireObject_, type_ == D3DQUERYTYPE_OCCLUSION);
    if (SUCCEEDED(hr)) {
      if (step.nextPhase == dxmt9::d3d9::generated::QueryApiPhase::Building) {
        inBeginOnly_ = true;
      } else if (step.nextPhase == dxmt9::d3d9::generated::QueryApiPhase::Issued) {
        inBeginOnly_ = false;
        const auto previousEpoch = peIssueEpoch_;
        const auto currentEpoch =
            sharedProgress_ ? dxmt9::d3d9::loadDeviceHealthWord(sharedProgress_).epoch : 0u;
        // C19: re-anchor per-epoch generation counter when deviceEpoch changes so
        // reused queries match Unix's post-recovery unixEndGen reset (gen=1).
        if (previousEpoch != currentEpoch) {
          peEndGen_ = 0u;
        }
        peIssueEpoch_ = currentEpoch;
        ++peEndGen_;
        if (stalls_.onEnd(previousEpoch != peIssueEpoch_)) {
          DXMT9_ASSERT(sharedSlot_ != nullptr);
          if (type_ == D3DQUERYTYPE_OCCLUSION) {
            const HRESULT hint = context_->TryHintOcclusionForChild(wireObject_, peIssueEpoch_);
            if (FAILED(hint)) return hint;
            // Group registration does not cover END; GetData(FLUSH) remains
            // responsible until a later draw submits the group.
          } else {
            const HRESULT flushHr = flushChildRecorder(context_);
            if (FAILED(flushHr)) return flushHr;
            flushedForCurrentIssue_ = context_->RequestSharedRingFlushForQueryForChild();
          }
        }
      }
    }
    return hr;
  }
  HRESULT STDMETHODCALLTYPE GetData(void* pData, DWORD size, DWORD flags) noexcept override {
    D3D9PeChildOperationGuard operation(recorderLockRequired_ ? context_ : nullptr);
    // F-QUERY-1.3: classify phase & arguments pre-effect using real QueryApiPhase.
    const auto phase = inBeginOnly_ ? dxmt9::d3d9::generated::QueryApiPhase::Building
                                    : (resolved_ ? dxmt9::d3d9::generated::QueryApiPhase::Signaled
                                                 : dxmt9::d3d9::generated::QueryApiPhase::Issued);
    const auto argCheck = dxmt9::d3d9::generated::classifyQueryGetData(
        phase, pData == nullptr, static_cast<std::uint32_t>(size), dataSize_,
        static_cast<std::uint32_t>(flags), resolved_);
    if (argCheck.outcome == dxmt9::d3d9::generated::QueryApiOutcome::InvalidCall) {
      return D3DERR_INVALIDCALL;
    }
    const auto& rtCfg = dxmt9::util::runtimeConfig();
    if (dxmt9::d3d9::generated::queryAllowsImmediateCompletion(
            static_cast<std::uint32_t>(type_), phase, static_cast<std::uint32_t>(flags),
            rtCfg.queryEventImmediate, rtCfg.queryFlushImmediate)) {
      const BOOL signaled = TRUE;
      std::memcpy(resolvedBytes_.data(), &signaled, sizeof(signaled));
      resolvedSize_ = sizeof(signaled);
      if (argCheck.copyBytes > 0u && pData != nullptr) {
        const DWORD copyLen = std::min<DWORD>(argCheck.copyBytes, resolvedSize_);
        std::memcpy(pData, resolvedBytes_.data(), copyLen);
      }
      resolved_ = true;
      resolvedEpoch_ = sharedProgress_ ? dxmt9::d3d9::loadDeviceHealthWord(sharedProgress_).epoch
                                       : peIssueEpoch_;
      waitKind_ = 0u;
      waitTarget_ = 0u;
      flushedForCurrentIssue_ = false;
      return S_OK;
    }
    if (resolved_ && (size == 0u || pData != nullptr)) {
      const bool epochValid = isConstantQuery() || (sharedProgress_ != nullptr && [&]() noexcept {
                                const auto health =
                                    dxmt9::d3d9::loadDeviceHealthWord(sharedProgress_);
                                return !health.failStopOrLost() && health.epoch == resolvedEpoch_;
                              }());
      if (epochValid) {
        const DWORD copyLen = std::min<DWORD>(argCheck.copyBytes, resolvedSize_);
        if (copyLen > 0u && pData != nullptr) {
          std::memcpy(pData, resolvedBytes_.data(), copyLen);
        }
        return S_OK;
      }
      resolved_ = false;
    }
    if (!isConstantQuery() && context_ &&
        context_->PendingChunkReferencesQueryForChild(wireObject())) {
      if ((flags & D3DGETDATA_FLUSH) == 0u) {
        return S_FALSE;
      }
      const HRESULT flushHr = flushChildRecorder(context_);
      if (FAILED(flushHr)) {
        waitKind_ = 0u;
        waitTarget_ = 0u;
        flushedForCurrentIssue_ = false;
        return flushHr;
      }
    }
    if (sharedSlot_ != nullptr && sharedProgress_ != nullptr && peEndGen_ > 0u && !inBeginOnly_ &&
        (size == 0u || (pData != nullptr && size >= dataSize_)) &&
        (flags & ~D3DGETDATA_FLUSH) == 0u) {
      const auto health = dxmt9::d3d9::loadDeviceHealthWord(sharedProgress_);
      if (!health.failStopOrLost() && health.epoch == peIssueEpoch_) {
        const auto devEpoch = health.epoch;
        const auto readyGen = __atomic_load_n(&sharedSlot_->readyGen, __ATOMIC_ACQUIRE);
        if (readyGen == peEndGen_) {
          const auto slotEpoch = __atomic_load_n(&sharedSlot_->epoch, __ATOMIC_RELAXED);
          const auto slotFailed = __atomic_load_n(&sharedSlot_->failed, __ATOMIC_RELAXED);
          const auto slotEndSeq = __atomic_load_n(&sharedSlot_->endSeqId, __ATOMIC_RELAXED);
          const auto slotVal = __atomic_load_n(&sharedSlot_->resultValue, __ATOMIC_RELAXED);
          if (slotEpoch == devEpoch && slotFailed == 0u) {
            const auto completedSeq =
                __atomic_load_n(&sharedProgress_->completedSeqId, __ATOMIC_ACQUIRE);
            if (completedSeq >= slotEndSeq) {
              // PeQuerySubmissionHints.NoEarlyResult: a hint never grants readiness.
              DXMT9_ASSERT(readyGen == peEndGen_ && slotEpoch == peIssueEpoch_ &&
                           slotFailed == 0u && completedSeq >= slotEndSeq);
              if (type_ == D3DQUERYTYPE_OCCLUSION) {
                const DWORD pixels = static_cast<DWORD>(
                    std::min<std::uint64_t>(slotVal, std::numeric_limits<DWORD>::max()));
                std::memcpy(resolvedBytes_.data(), &pixels, sizeof(pixels));
                resolvedSize_ = sizeof(pixels);
                if (pData != nullptr && size >= sizeof(pixels)) {
                  std::memcpy(pData, &pixels, sizeof(pixels));
                }
              } else if (type_ == D3DQUERYTYPE_TIMESTAMP) {
                const UINT64 ts = slotVal;
                std::memcpy(resolvedBytes_.data(), &ts, sizeof(ts));
                resolvedSize_ = sizeof(ts);
                if (pData != nullptr && size >= sizeof(ts)) {
                  std::memcpy(pData, &ts, sizeof(ts));
                }
              } else {
                const BOOL signaled = TRUE;
                std::memcpy(resolvedBytes_.data(), &signaled, sizeof(signaled));
                resolvedSize_ = sizeof(signaled);
                if (pData != nullptr && size >= sizeof(signaled)) {
                  std::memcpy(pData, &signaled, sizeof(signaled));
                }
              }
              resolved_ = true;
              resolvedEpoch_ = devEpoch;
              waitKind_ = 0u;
              waitTarget_ = 0u;
              flushedForCurrentIssue_ = false;
              return S_OK;
            }
            if (!dxmt9::d3d9::pe::needsQueryFlush(flags == D3DGETDATA_FLUSH,
                                                  flushedForCurrentIssue_)) {
              if (flags == D3DGETDATA_FLUSH && context_) {
                const HRESULT preHr = context_->TryPrePublishPendingChunkForQueryForChild();
                if (FAILED(preHr)) return D3DERR_DEVICELOST;
              }
              noteSharedPending(flags);
              return S_FALSE;
            }
            if (context_ && context_->RequestSharedRingFlushForQueryForChild()) {
              flushedForCurrentIssue_ = true;
              const HRESULT preHr = context_->TryPrePublishPendingChunkForQueryForChild();
              if (FAILED(preHr)) return D3DERR_DEVICELOST;
              noteSharedPending(flags);
              return S_FALSE;
            }
          }
        } else if (!dxmt9::d3d9::pe::needsQueryFlush(flags == D3DGETDATA_FLUSH,
                                                     flushedForCurrentIssue_)) {
          if (flags == D3DGETDATA_FLUSH && context_) {
            const HRESULT preHr = context_->TryPrePublishPendingChunkForQueryForChild();
            if (FAILED(preHr)) return D3DERR_DEVICELOST;
          }
          noteSharedPending(flags);
          return S_FALSE;
        } else if (context_ && context_->RequestSharedRingFlushForQueryForChild()) {
          flushedForCurrentIssue_ = true;
          const HRESULT preHr = context_->TryPrePublishPendingChunkForQueryForChild();
          if (FAILED(preHr)) return D3DERR_DEVICELOST;
          noteSharedPending(flags);
          return S_FALSE;
        }
      }
    }
    if (!isConstantQuery() && sharedProgress_ && waitKind_ != 0u) {
      const auto health = dxmt9::d3d9::loadDeviceHealthWord(sharedProgress_);
      if (!health.failStopOrLost() && health.epoch == waitEpoch_) {
        const auto epoch = health.epoch;
        if (waitKind_ == 1u && ((flags & D3DGETDATA_FLUSH) == 0u || flushedForCurrentIssue_) &&
            __atomic_load_n(&sharedProgress_->encodedOrdinal, __ATOMIC_ACQUIRE) < waitTarget_) {
          return S_FALSE;
        }
        if (waitKind_ == 2u) {
          const auto completedSeq =
              __atomic_load_n(&sharedProgress_->completedSeqId, __ATOMIC_ACQUIRE);
          if (completedSeq < waitTarget_) {
            if ((flags & D3DGETDATA_FLUSH) == 0u || flushedForCurrentIssue_) {
              return S_FALSE;
            }
          } else if (type_ == D3DQUERYTYPE_EVENT && (size == 0u || pData != nullptr)) {
            const BOOL done = TRUE;
            std::memcpy(resolvedBytes_.data(), &done, sizeof(done));
            resolvedSize_ = sizeof(done);
            if (pData != nullptr && size > 0u) {
              const DWORD copyLen = std::min<DWORD>(size, resolvedSize_);
              std::memcpy(pData, resolvedBytes_.data(), copyLen);
            }
            resolved_ = true;
            resolvedEpoch_ = epoch;
            waitKind_ = 0u;
            waitTarget_ = 0u;
            flushedForCurrentIssue_ = false;
            return S_OK;
          }
        }
      }
    }
    waitKind_ = 0u;
    waitTarget_ = 0u;
    std::uint64_t nextTarget = 0u;
    std::uint32_t nextKind = 0u;
    std::uint32_t nextEpoch = 0u;
    const HRESULT hr = hr32(dxmt9c_query_get_data_wait_hint(q_, pData, size, flags, &nextTarget,
                                                            &nextKind, &nextEpoch));
    if (hr == S_FALSE) {
      if (sharedSlot_ && flags == D3DGETDATA_FLUSH &&
          (size == 0u || (pData != nullptr && size >= dataSize_))) {
        stalls_.notePending(
            true, peEndGen_ != 0u && !inBeginOnly_ && nextEpoch == peIssueEpoch_ && [&]() noexcept {
              const auto health = dxmt9::d3d9::loadDeviceHealthWord(sharedProgress_);
              return !health.failStopOrLost() && health.epoch == peIssueEpoch_;
            }());
      }
      waitTarget_ = nextTarget;
      waitKind_ = nextKind;
      waitEpoch_ = nextEpoch;
      flushedForCurrentIssue_ |= ((flags & D3DGETDATA_FLUSH) != 0u);
    } else {
      flushedForCurrentIssue_ = false;
      if (hr == S_OK && (type_ == D3DQUERYTYPE_EVENT || (pData != nullptr && size >= dataSize_ &&
                                                         dataSize_ <= resolvedBytes_.size()))) {
        if (type_ == D3DQUERYTYPE_EVENT) {
          const BOOL done = TRUE;
          std::memcpy(resolvedBytes_.data(), &done, sizeof(done));
          resolvedSize_ = sizeof(done);
          if (pData != nullptr && size > 0u) {
            std::memcpy(pData, &done, std::min<DWORD>(size, static_cast<DWORD>(sizeof(done))));
          }
        } else if (dataSize_ > 0u && pData != nullptr && size >= dataSize_ &&
                   dataSize_ <= resolvedBytes_.size()) {
          std::memcpy(resolvedBytes_.data(), pData, dataSize_);
          resolvedSize_ = dataSize_;
        } else {
          resolvedSize_ = 0u;
        }
        resolvedEpoch_ =
            sharedProgress_ ? dxmt9::d3d9::loadDeviceHealthWord(sharedProgress_).epoch : 0u;
        resolved_ = isConstantQuery() || (sharedProgress_ != nullptr);
      }
    }
    return hr;
  }
};

/* ── StateBlock ─────────────────────────────────────────────────────────────
 */

class D3D9StateBlockImpl final : public IDirect3DStateBlock9 {
  std::atomic<ULONG> refs_{1};
  IDirect3DDevice9* device_;
  D3D9PeStateBlockContext* context_;
  const bool recorderLockRequired_;
  StateBlockCaptureDisposition captureDisposition_ = StateBlockCaptureDisposition::All;
  // PE-side snapshot of transforms / shader constants / vdecl populated by
  // CaptureStateBlockShadowForChild on End/Capture and replayed by Apply.
  // Lives only in the PE process — never crosses the unix boundary.
  D3D9StateBlockShadow saved_{};
  bool savedValid_ = false;

public:
  D3D9StateBlockImpl(IDirect3DDevice9* device, D3D9PeStateBlockContext* recorder = nullptr,
                     StateBlockCaptureDisposition disposition = StateBlockCaptureDisposition::All)
      : device_(device),
        context_(recorder),
        recorderLockRequired_(recorder && recorder->RecorderLockRequiredForChild()),
        captureDisposition_(disposition) {
    // Snapshot the device's current PE shadow at construction so a
    // CreateStateBlock(D3DSBT_ALL) / EndStateBlock-produced block holds the
    // transforms / constants / vdecl the upstream tests check on Apply.
    if (context_) {
      savedValid_ =
          SUCCEEDED(context_->CaptureStateBlockShadowForChild(saved_, captureDisposition_));
    }
    if (device_) device_->AddRef();
    dxmt9DeviceDebugLog("stateblock_ctor this=%p device=%p refs=%u", this,
                        static_cast<void*>(device_), (unsigned)refs_.load());
  }
  bool snapshotValid() const noexcept { return !context_ || savedValid_; }
  ~D3D9StateBlockImpl() {
    dxmt9DeviceDebugLog("stateblock_dtor this=%p device=%p", this, static_cast<void*>(device_));
    if (device_) device_->Release();
    device_ = nullptr;
  }

  ULONG STDMETHODCALLTYPE AddRef() noexcept override {
    const ULONG refs = refs_.fetch_add(1) + 1;
    dxmt9DeviceDebugLog("stateblock_addref this=%p refs=%u", this, (unsigned)refs);
    return refs;
  }
  ULONG STDMETHODCALLTYPE Release() noexcept override {
    const ULONG refs = refs_.fetch_sub(1) - 1;
    dxmt9DeviceDebugLog("stateblock_release this=%p refs=%u", this, (unsigned)refs);
    if (!refs) delete this;
    return refs;
  }
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) noexcept override {
    if (!ppv) return E_POINTER;
    if (IsEqualGUID(riid, IID_IUnknown) || IsEqualGUID(riid, IID_IDirect3DStateBlock9)) {
      *ppv = this;
      AddRef();
      return S_OK;
    }
    *ppv = nullptr;
    return E_NOINTERFACE;
  }
  HRESULT STDMETHODCALLTYPE GetDevice(IDirect3DDevice9** pp) noexcept override {
    if (!pp) return D3DERR_INVALIDCALL;
    if (!device_) {
      *pp = nullptr;
      return D3DERR_INVALIDCALL;
    }
    device_->AddRef();
    *pp = device_;
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE Capture() noexcept override {
    dxmt9DeviceDebugLog("stateblock_capture sb=%p", this);
    D3D9PeChildOperationGuard operation(recorderLockRequired_ ? context_ : nullptr);
    if (isChildStateBlockRecording(context_)) {
      return D3DERR_INVALIDCALL;
    }
    if (context_ && context_->IsStateBlockRecorderPoisonedForChild()) {
      return D3DERR_DEVICELOST;
    }
    std::int32_t injectedHr = 0;
    if (dxmt9PeConsumeStateBlockFault(PeStateBlockFaultPoint::CapturePre, injectedHr)) {
      return hr32(injectedHr);
    }
    D3D9StateBlockShadow candidate{};
    if (context_) {
      try {
        if (savedValid_) {
          candidate = saved_;
          // Copy assignment retains vdecl; this candidate does not need that
          // separate owner because CaptureStateBlockShadowForChild refreshes
          // the fixed candidate and the original snapshot remains alive.
          candidate.writer().discardVdecl();
        }
      } catch (const std::bad_alloc&) {
        (void)planPeStateBlockTransition(
            {PeStateBlockPhase::Idle, PeStateBlockEvent::CapturePreEffectFailed});
        return E_OUTOFMEMORY;
      }
      const HRESULT captureHr =
          context_->CaptureStateBlockShadowForChild(candidate, captureDisposition_);
      if (FAILED(captureHr)) {
        (void)planPeStateBlockTransition(
            {PeStateBlockPhase::Idle, PeStateBlockEvent::CapturePreEffectFailed});
        return captureHr;
      }
    }
    if (dxmt9PeConsumeStateBlockFault(PeStateBlockFaultPoint::BridgePre, injectedHr)) {
      return hr32(injectedHr);
    }
    const HRESULT hr = S_OK;
    if (context_ && SUCCEEDED(hr) &&
        dxmt9PeConsumeStateBlockEnteredFault(PeStateBlockFaultPoint::CaptureEntered, injectedHr)) {
      context_->PoisonStateBlockRecorderForChild();
      return hr32(injectedHr);
    }
    const auto valuePlan =
        planPeStateBlockValue(FAILED(hr) ? PeStateBlockValueEvent::CaptureBackendFailed
                                         : PeStateBlockValueEvent::CaptureAccepted);
    const auto capturePlan = planPeStateBlockTransition(
        {PeStateBlockPhase::Idle, FAILED(hr) ? PeStateBlockEvent::CaptureBackendFailed
                                             : PeStateBlockEvent::CapturePublished});
    if (capturePlan.action() == PeStateBlockAction::FailStop || valuePlan.poison()) {
      if (context_) context_->PoisonStateBlockRecorderForChild();
      dxmt9DeviceDebugLog("stateblock_capture -> hr=0x%08x", (unsigned)hr);
      return hr;
    }
    if (context_ && valuePlan.refreshSnapshot()) {
      saved_ = std::move(candidate);
      savedValid_ = true;
    }
    dxmt9DeviceDebugLog("stateblock_capture -> hr=0x%08x", (unsigned)hr);
    return hr;
  }
  HRESULT STDMETHODCALLTYPE Apply() noexcept override {
    dxmt9DeviceDebugLog("stateblock_apply sb=%p", this);
    D3D9PeChildOperationGuard operation(recorderLockRequired_ ? context_ : nullptr);
    if (isChildStateBlockRecording(context_)) {
      return D3DERR_INVALIDCALL;
    }
    if (context_ && context_->IsStateBlockRecorderPoisonedForChild()) {
      return D3DERR_DEVICELOST;
    }
    std::int32_t injectedHr = 0;
    if (dxmt9PeConsumeStateBlockFault(PeStateBlockFaultPoint::ApplyPre, injectedHr)) {
      return hr32(injectedHr);
    }
    if (context_) {
      const HRESULT capHr = context_->EnsureStateBlockApplyCapacityForChild(saved_);
      if (FAILED(capHr)) return capHr;
    }
    if (dxmt9PeConsumeStateBlockFault(PeStateBlockFaultPoint::BridgePre, injectedHr)) {
      return hr32(injectedHr);
    }
    if (context_) {
      const HRESULT prepareHr = context_->PrepareStateBlockApplyForChild(saved_);
      const auto valuePlan = planPeStateBlockValue(
          SUCCEEDED(prepareHr) ? PeStateBlockValueEvent::ApplyPrepared
                               : PeStateBlockValueEvent::ApplyPreEffectFailed);
      if (peStateBlockApplyTransition(PeStateBlockApplyPhase::Prepare, SUCCEEDED(prepareHr)) !=
              PeStateBlockApplyAction::Continue ||
          (!SUCCEEDED(prepareHr) && !valuePlan.preserveTrackedSet())) {
        return prepareHr;
      }
    }
    const HRESULT hr = S_OK;
    if (context_ && SUCCEEDED(hr) &&
        dxmt9PeConsumeStateBlockEnteredFault(PeStateBlockFaultPoint::ApplyEntered, injectedHr)) {
      context_->DiscardPreparedStateBlockApplyForChild();
      context_->PoisonStateBlockRecorderForChild();
      return hr32(injectedHr);
    }
    const auto valuePlan =
        planPeStateBlockValue(FAILED(hr) ? PeStateBlockValueEvent::ApplyBackendFailed
                                         : PeStateBlockValueEvent::ApplyAccepted);
    if (peStateBlockApplyTransition(PeStateBlockApplyPhase::Backend, SUCCEEDED(hr)) ==
            PeStateBlockApplyAction::Poison ||
        valuePlan.poison()) {
      if (context_) {
        context_->DiscardPreparedStateBlockApplyForChild();
        context_->PoisonStateBlockRecorderForChild();
      }
      dxmt9DeviceDebugLog("stateblock_apply -> hr=0x%08x", (unsigned)hr);
      return hr;
    }
    if (context_ && valuePlan.publishLive()) {
      const HRESULT commitHr = context_->CommitStateBlockApplyForChild(saved_, captureDisposition_);
      if (FAILED(commitHr)) {
        dxmt9DeviceDebugLog("stateblock_apply -> hr=0x%08x", (unsigned)commitHr);
        return commitHr;
      }
    }
    dxmt9DeviceDebugLog("stateblock_apply -> hr=0x%08x", (unsigned)hr);
    return hr;
  }
};

/* ── SwapChain ──────────────────────────────────────────────────────────────
 */

class D3D9SwapChainImpl final : public IDirect3DSwapChain9Ex {
  dxmt9::d3d9::pe::DualComLifetime lifetime_{};
  D9CSwapChain* sc_;
  IDirect3DDevice9* device_;
  D3D9PePresentationContext* context_;
  const bool recorderLockRequired_;
  bool extended_ = false;
  bool isPrimary_ = false;
  bool tracksResetPoolDefault_ = false;
  // Wine d3d9 contract (test_swapchain_backbuffer_getter_policy +
  // test_additional_swapchain_backbuffer_bounds): repeated
  // GetBackBuffer(idx, *, &out) calls must return the same COM pointer
  // for the same idx regardless of D3DBACKBUFFER_TYPE.
  std::unordered_map<UINT, IDirect3DSurface9*> cachedBackBuffers_;
  // Wine reset_lockable_backbuffer_policy / lockable_backbuffer_lock_policy:
  // the C ABI does not currently preserve D3DPRESENT_PARAMETERS.Flags
  // through CreateDevice / Reset, so cache the originally-requested Flags
  // on the wrapper and OR them into the value reported by
  // GetPresentParameters.
  DWORD flagsShadow_ = 0;
  D3D9PeWsiBinding wsiBinding_{};
  D9CPresentParams cachedPresentParams_{};
  bool hasCachedPresentParams_ = false;
  std::atomic<UINT> localPresentCount_{0};
  std::atomic<int64_t> localPresentQpc_{0};

  void recordLocalPresentStats() noexcept {
    LARGE_INTEGER qpc{};
    QueryPerformanceCounter(&qpc);
    localPresentQpc_.store(static_cast<int64_t>(qpc.QuadPart), std::memory_order_relaxed);
    localPresentCount_.fetch_add(1u, std::memory_order_release);
  }
  void queryPresentStats(UINT& countOut, LARGE_INTEGER& qpcOut) const noexcept {
    if (isPrimary_ && context_) {
      context_->QueryPrimaryPresentStatsForChild(countOut, qpcOut);
      return;
    }
    countOut = localPresentCount_.load(std::memory_order_acquire);
    qpcOut.QuadPart = static_cast<LONGLONG>(localPresentQpc_.load(std::memory_order_relaxed));
  }

  HRESULT getPresentParamsCached(D9CPresentParams& out) noexcept {
    if (hasCachedPresentParams_) {
      out = cachedPresentParams_;
      return S_OK;
    }
    D9CPresentParams cpp{};
    const HRESULT hr = hr32(dxmt9c_swapchain_get_present_params(sc_, &cpp));
    if (SUCCEEDED(hr)) {
      cachedPresentParams_ = cpp;
      hasCachedPresentParams_ = true;
      out = cpp;
    }
    return hr;
  }

public:
  D3D9SwapChainImpl(D9CSwapChain* sc, IDirect3DDevice9* device,
                    D3D9PePresentationContext* recorder = nullptr, bool extended = false,
                    D3D9PeWsiBinding* wsiBinding = nullptr, bool isPrimary = false)
      : sc_(sc),
        device_(device),
        context_(recorder),
        recorderLockRequired_(recorder && recorder->RecorderLockRequiredForChild()),
        extended_(extended),
        isPrimary_(isPrimary),
        tracksResetPoolDefault_(
            dxmt9::d3d9::generated::swapChainTracksResetPoolDefault(isPrimary)) {
    if (device_) device_->AddRef();
    if (tracksResetPoolDefault_ && context_) {
      if (auto* surfCtx = context_->surfaceTextureContextForChild()) {
        surfCtx->AddDefaultPoolResourceRefForChild();
      }
    }
    if (wsiBinding) wsiBinding_ = std::move(*wsiBinding);
  }

  void setFlagsShadow(DWORD flags) { flagsShadow_ = flags; }
  void invalidateForDeviceReset(DWORD newFlags) noexcept {
    while (!cachedBackBuffers_.empty()) {
      auto entry = cachedBackBuffers_.extract(cachedBackBuffers_.begin());
      D3D9PeBackBufferCacheCredit::release(entry.mapped());
    }
    hasCachedPresentParams_ = false;
    cachedPresentParams_ = {};
    flagsShadow_ = newFlags;
  }
  ~D3D9SwapChainImpl() {
    while (!cachedBackBuffers_.empty()) {
      auto entry = cachedBackBuffers_.extract(cachedBackBuffers_.begin());
      D3D9PeBackBufferCacheCredit::release(entry.mapped());
    }
    dxmt9PeFinalizeAndReleaseWsiBinding(sc_, wsiBinding_);
    dxmt9c_swapchain_release(sc_);
  }

  void acquireCacheCredit() noexcept { lifetime_.acquirePrivate(); }
  void releaseCacheCredit() noexcept {
    if (lifetime_.releasePrivate()) delete this;
  }

  ULONG STDMETHODCALLTYPE AddRef() noexcept override {
    auto* const device = device_;
    auto* const context = context_;
    const bool tracksResetPoolDefault = tracksResetPoolDefault_;
    return lifetime_.acquirePublicWithParents([&]() noexcept {
      if (device) device->AddRef();
      if (tracksResetPoolDefault && context) {
        if (auto* surfCtx = context->surfaceTextureContextForChild()) {
          surfCtx->AddDefaultPoolResourceRefForChild();
        }
      }
    });
  }
  ULONG STDMETHODCALLTYPE Release() noexcept override {
    auto* const device = device_;
    auto* const context = context_;
    const bool tracksResetPoolDefault = tracksResetPoolDefault_;
    return lifetime_.releasePublicWithParents(
        [&]() noexcept {
          if (tracksResetPoolDefault && context) {
            if (auto* surfCtx = context->surfaceTextureContextForChild()) {
              surfCtx->ReleaseDefaultPoolResourceRefForChild();
            }
          }
          if (device) device->Release();
        },
        [this]() noexcept { delete this; });
  }
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) noexcept override {
    if (!ppv) return E_POINTER;
    if (IsEqualGUID(riid, IID_IUnknown) || IsEqualGUID(riid, IID_IDirect3DSwapChain9)) {
      *ppv = static_cast<IDirect3DSwapChain9*>(this);
      AddRef();
      return S_OK;
    }
    if (IsEqualGUID(riid, IID_IDirect3DSwapChain9Ex)) {
      if (!extended_) {
        *ppv = nullptr;
        return E_NOINTERFACE;
      }
      *ppv = static_cast<IDirect3DSwapChain9Ex*>(this);
      AddRef();
      return S_OK;
    }
    *ppv = nullptr;
    return E_NOINTERFACE;
  }
  HRESULT STDMETHODCALLTYPE Present(const RECT* src, const RECT* dst, HWND wnd,
                                    const RGNDATA* dirty, DWORD flags) noexcept override {
    D3D9PeChildOperationGuard operation(recorderLockRequired_ ? context_ : nullptr);
    dxmt9DeviceDebugLog("swapchain_present sc=%p wnd=%p flags=0x%x src=%s dst=%s dirty=%p", this,
                        wnd, (unsigned)flags, src ? "<custom>" : "<full>",
                        dst ? "<custom>" : "<full>", dirty);
    const auto route = dxmt9::d3d9::generated::resolveSwapChainPresentRoute(
        isPrimary_, context_ != nullptr, dirty != nullptr, true);
    if (route == dxmt9::d3d9::generated::SwapChainPresentRoute::DirectWirePrimary) {
      return context_->PresentPrimarySwapChainForChild(src, dst, wnd, dirty, flags);
    }
    if (route == dxmt9::d3d9::generated::SwapChainPresentRoute::DirectWireAdditional) {
      IDirect3DSurface9* backBuffer = acquireCachedBackBuffer(0u);
      if (dxmt9::d3d9::generated::resolveSwapChainPresentRoute(
              isPrimary_, context_ != nullptr, dirty != nullptr, backBuffer != nullptr) ==
          dxmt9::d3d9::generated::SwapChainPresentRoute::DirectWireAdditional) {
        const HRESULT hr =
            context_->PresentSwapChainForChild(backBuffer, src, dst, wnd, dirty, flags);
        backBuffer->Release();
        if (SUCCEEDED(hr)) recordLocalPresentStats();
        return hr;
      }
    }
    D9CRect cs{}, cd{};
    if (src) cs = toR(*src);
    if (dst) cd = toR(*dst);
    const HRESULT flushHr = flushChildRecorder(context_);
    if (FAILED(flushHr)) return flushHr;
    const HRESULT hr = hr32(dxmt9c_swapchain_present(sc_, src ? &cs : nullptr, dst ? &cd : nullptr,
                                                     (uint64_t)(uintptr_t)wnd, dirty, flags));
    if (SUCCEEDED(hr)) recordLocalPresentStats();
    return hr;
  }
  HRESULT queryAdapterDisplayMode(D3DDISPLAYMODE* out) noexcept {
    if (!device_ || !out) return D3DERR_INVALIDCALL;
    IDirect3D9* d3d = nullptr;
    D3DDEVICE_CREATION_PARAMETERS cp{};
    HRESULT hr = device_->GetDirect3D(&d3d);
    if (FAILED(hr) || !d3d) return FAILED(hr) ? hr : D3DERR_INVALIDCALL;
    hr = device_->GetCreationParameters(&cp);
    if (SUCCEEDED(hr)) {
      hr = d3d->GetAdapterDisplayMode(cp.AdapterOrdinal, out);
    }
    d3d->Release();
    return hr;
  }
  HRESULT STDMETHODCALLTYPE GetFrontBufferData(IDirect3DSurface9* destination) noexcept override {
    D3D9PeChildOperationGuard operation(recorderLockRequired_ ? context_ : nullptr);
    if (!destination || !device_) return D3DERR_INVALIDCALL;

    D3DSURFACE_DESC destinationDesc{};
    if (FAILED(destination->GetDesc(&destinationDesc)) ||
        destinationDesc.Pool != D3DPOOL_SYSTEMMEM || destinationDesc.Format != D3DFMT_A8R8G8B8)
      return D3DERR_INVALIDCALL;

    D9CPresentParams cpp{};
    HRESULT hr = getPresentParamsCached(cpp);
    if (FAILED(hr)) return hr;

    IDirect3DSurface9* backBuffer = nullptr;
    hr = GetBackBuffer(0, D3DBACKBUFFER_TYPE_MONO, &backBuffer);
    if (FAILED(hr) || !backBuffer) return hr;

    D3DSURFACE_DESC backBufferDesc{};
    hr = backBuffer->GetDesc(&backBufferDesc);
    if (FAILED(hr)) {
      backBuffer->Release();
      return hr;
    }

    POINT origin{0, 0};
    if (cpp.windowed) {
      D3DDISPLAYMODE dm{};
      hr = queryAdapterDisplayMode(&dm);
      if (FAILED(hr) || destinationDesc.Width < dm.Width || destinationDesc.Height < dm.Height) {
        backBuffer->Release();
        return D3DERR_INVALIDCALL;
      }
      HWND targetWnd = reinterpret_cast<HWND>(static_cast<std::uintptr_t>(cpp.deviceWindow));
      if (!targetWnd) {
        D3DDEVICE_CREATION_PARAMETERS cp{};
        if (SUCCEEDED(device_->GetCreationParameters(&cp))) targetWnd = cp.hFocusWindow;
      }
      if (targetWnd && IsWindow(targetWnd)) {
        ClientToScreen(targetWnd, &origin);
      }
    } else if (destinationDesc.Width < backBufferDesc.Width ||
               destinationDesc.Height < backBufferDesc.Height) {
      backBuffer->Release();
      return D3DERR_INVALIDCALL;
    }

    IDirect3DSurface9* readbackSource = backBuffer;
    IDirect3DSurface9* resolved = nullptr;
    if (backBufferDesc.MultiSampleType != D3DMULTISAMPLE_NONE ||
        backBufferDesc.Format != D3DFMT_A8R8G8B8) {
      hr = device_->CreateRenderTarget(backBufferDesc.Width, backBufferDesc.Height, D3DFMT_A8R8G8B8,
                                       D3DMULTISAMPLE_NONE, 0, FALSE, &resolved, nullptr);
      if (SUCCEEDED(hr))
        hr = device_->StretchRect(backBuffer, nullptr, resolved, nullptr, D3DTEXF_NONE);
      if (SUCCEEDED(hr)) readbackSource = resolved;
    }
    if (SUCCEEDED(hr)) {
      if (origin.x == 0 && origin.y == 0 && backBufferDesc.Width == destinationDesc.Width &&
          backBufferDesc.Height == destinationDesc.Height) {
        hr = device_->GetRenderTargetData(readbackSource, destination);
      } else {
        // Windowed GetFrontBufferData supplies a desktop-sized SYSTEMMEM A8R8G8B8
        // surface; place the backbuffer copy at the window client screen origin
        // clipped to both surfaces (A55).
        IDirect3DSurface9* staging = nullptr;
        hr = device_->CreateOffscreenPlainSurface(backBufferDesc.Width, backBufferDesc.Height,
                                                  D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, &staging,
                                                  nullptr);
        if (SUCCEEDED(hr) && staging) {
          hr = device_->GetRenderTargetData(readbackSource, staging);
          if (SUCCEEDED(hr)) {
            const UINT srcX0 = origin.x < 0 ? static_cast<UINT>(-origin.x) : 0u;
            const UINT srcY0 = origin.y < 0 ? static_cast<UINT>(-origin.y) : 0u;
            const UINT dstX0 = origin.x > 0 ? static_cast<UINT>(origin.x) : 0u;
            const UINT dstY0 = origin.y > 0 ? static_cast<UINT>(origin.y) : 0u;
            if (srcX0 < backBufferDesc.Width && srcY0 < backBufferDesc.Height &&
                dstX0 < destinationDesc.Width && dstY0 < destinationDesc.Height) {
              D3DLOCKED_RECT srcLr{};
              D3DLOCKED_RECT dstLr{};
              hr = staging->LockRect(&srcLr, nullptr, D3DLOCK_READONLY);
              if (SUCCEEDED(hr)) {
                hr = destination->LockRect(&dstLr, nullptr, 0);
                if (SUCCEEDED(hr)) {
                  const UINT copyW =
                      std::min(backBufferDesc.Width - srcX0, destinationDesc.Width - dstX0);
                  const UINT copyH =
                      std::min(backBufferDesc.Height - srcY0, destinationDesc.Height - dstY0);
                  const std::size_t rowBytes = static_cast<std::size_t>(copyW) * 4u;
                  if (!srcLr.pBits || !dstLr.pBits ||
                      srcLr.Pitch <
                          static_cast<INT>(static_cast<std::size_t>(srcX0) * 4u + rowBytes) ||
                      dstLr.Pitch <
                          static_cast<INT>(static_cast<std::size_t>(dstX0) * 4u + rowBytes)) {
                    hr = D3DERR_INVALIDCALL;
                  } else {
                    const auto* srcBytes = static_cast<const std::uint8_t*>(srcLr.pBits);
                    auto* dstBytes = static_cast<std::uint8_t*>(dstLr.pBits);
                    for (UINT y = 0u; y < copyH; ++y) {
                      std::memcpy(dstBytes +
                                      static_cast<std::size_t>(dstY0 + y) *
                                          static_cast<std::size_t>(dstLr.Pitch) +
                                      static_cast<std::size_t>(dstX0) * 4u,
                                  srcBytes +
                                      static_cast<std::size_t>(srcY0 + y) *
                                          static_cast<std::size_t>(srcLr.Pitch) +
                                      static_cast<std::size_t>(srcX0) * 4u,
                                  rowBytes);
                    }
                  }
                  destination->UnlockRect();
                }
                staging->UnlockRect();
              }
            }
          }
          staging->Release();
        }
      }
    }

    if (resolved) resolved->Release();
    backBuffer->Release();
    return hr;
  }
  // Cache lookup shared by the swapchain-level and device-level
  // GetBackBuffer paths so the same idx always reports the same COM
  // pointer regardless of the entry surface (see
  // test_swapchain_backbuffer_getter_policy where the device-level
  // IDirect3DDevice9::GetBackBuffer call must match the prior
  // swapchain-level call).
  IDirect3DSurface9* acquireCachedBackBuffer(UINT idx) {
    D3D9PeChildOperationGuard operation(recorderLockRequired_ ? context_ : nullptr);
    if (auto it = cachedBackBuffers_.find(idx); it != cachedBackBuffers_.end()) {
      it->second->AddRef();
      return it->second;
    }
    D9CWireObjectIdentity wireId{};
    D9CSurface* s = dxmt9c_swapchain_get_back_buffer(sc_, idx, 0, &wireId);
    if (!s) return nullptr;
    auto* surface = CreatePeSurface(s, device_, static_cast<IDirect3DSwapChain9*>(this),
                                    context_->surfaceTextureContextForChild(), false, nullptr, 0,
                                    nullptr, &wireId);
    if (!surface) {
      dxmt9c_surface_release(s);
      return nullptr;
    }
    IDirect3DSurface9* canonical = nullptr;
    const auto insertStatus = D3D9PeCanonicalizeComCacheInsertion<D3D9PeBackBufferCacheCredit>(
        cachedBackBuffers_, idx, surface, &canonical);
    if (insertStatus == D3D9PeComCacheInsertStatus::OutOfMemory ||
        insertStatus == D3D9PeComCacheInsertStatus::Failed) {
      return nullptr;
    }
    return canonical;
  }

  HRESULT STDMETHODCALLTYPE GetBackBuffer(UINT idx, D3DBACKBUFFER_TYPE,
                                          IDirect3DSurface9** ppS) noexcept override {
    if (!ppS) return D3DERR_INVALIDCALL;
    D3D9PeChildOperationGuard operation(recorderLockRequired_ ? context_ : nullptr);
    dxmt9DeviceDebugLog("swapchain_get_back_buffer sc=%p idx=%u", this, idx);
    // Wine d3d9 test_swapchain_parameters: GetBackBuffer with an index
    // >= BackBufferCount returns D3DERR_INVALIDCALL and must NOT
    // overwrite the caller-supplied *ppS (the test seeds it with
    // 0xdeadbeef and asserts the sentinel survives).
    D9CPresentParams cppGuard{};
    if (SUCCEEDED(getPresentParamsCached(cppGuard))) {
      if (idx >= cppGuard.backBufferCount) return D3DERR_INVALIDCALL;
    }
    *ppS = nullptr;
    if (auto it = cachedBackBuffers_.find(idx); it != cachedBackBuffers_.end()) {
      it->second->AddRef();
      *ppS = it->second;
      return S_OK;
    }
    D9CWireObjectIdentity wireId{};
    D9CSurface* s = dxmt9c_swapchain_get_back_buffer(sc_, idx, 0, &wireId);
    if (!s) return D3DERR_INVALIDCALL;
    auto* surface = CreatePeSurface(s, device_, static_cast<IDirect3DSwapChain9*>(this),
                                    context_->surfaceTextureContextForChild(), false, nullptr, 0,
                                    nullptr, &wireId);
    if (!surface) {
      dxmt9c_surface_release(s);
      return E_OUTOFMEMORY;
    }
    // Wine d3d9: same idx must yield the same COM pointer across calls.
    // Keep one allocation credit, not a public reference back to this
    // container. Future live-parent getters may reacquire the public count.
    IDirect3DSurface9* canonical = nullptr;
    const auto insertStatus = D3D9PeCanonicalizeComCacheInsertion<D3D9PeBackBufferCacheCredit>(
        cachedBackBuffers_, idx, surface, &canonical);
    if (insertStatus == D3D9PeComCacheInsertStatus::OutOfMemory) return E_OUTOFMEMORY;
    if (insertStatus == D3D9PeComCacheInsertStatus::Failed) return D3DERR_INVALIDCALL;
    *ppS = canonical;
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE GetRasterStatus(D3DRASTER_STATUS* p) noexcept override {
    D3D9PeChildOperationGuard operation(recorderLockRequired_ ? context_ : nullptr);
    if (!p) return S_OK;
    // Synthesize a monotonically-advancing ScanLine so apps that VBlank-poll do
    // not spin forever. dxmt9 has no real per-line vblank signal from Metal;
    // we derive a counter-modulo-height estimate from the swapchain backbuffer.
    static std::atomic<uint64_t> rasterTick{0};
    uint32_t displayHeight = 0;
    D9CPresentParams cpp{};
    if (SUCCEEDED(getPresentParamsCached(cpp))) {
      displayHeight = cpp.backBufferHeight;
    }
    const auto tick = rasterTick.fetch_add(1, std::memory_order_relaxed) + 1;
    const auto est = ::dxmt9::d3d9::computeRasterStatusEstimate(tick, displayHeight);
    memset(p, 0, sizeof(*p));
    p->ScanLine = est.scanLine;
    p->InVBlank = est.inVBlank ? TRUE : FALSE;
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE GetDisplayMode(D3DDISPLAYMODE* p) noexcept override {
    D3D9PeChildOperationGuard operation(recorderLockRequired_ ? context_ : nullptr);
    if (!p) return D3DERR_INVALIDCALL;
    dxmt9DeviceDebugLog("swapchain_get_display_mode sc=%p", this);
    D9CPresentParams cpp{};
    const HRESULT hr = getPresentParamsCached(cpp);
    if (FAILED(hr)) {
      dxmt9DeviceDebugLog("swapchain_get_display_mode -> hr=0x%08x", (unsigned)hr);
      return hr;
    }
    if (cpp.windowed && SUCCEEDED(queryAdapterDisplayMode(p))) {
      dxmt9DeviceDebugLog("swapchain_get_display_mode (windowed) -> %ux%u fmt=%u hz=%u", p->Width,
                          p->Height, (unsigned)p->Format, p->RefreshRate);
      return S_OK;
    }
    p->Width = cpp.backBufferWidth;
    p->Height = cpp.backBufferHeight;
    p->RefreshRate = cpp.fullScreenRefreshRateHz;
    p->Format = exposeAdapterDisplayFormat(static_cast<D3DFORMAT>(cpp.backBufferFormat));
    dxmt9DeviceDebugLog("swapchain_get_display_mode -> %ux%u fmt=%u hz=%u", p->Width, p->Height,
                        (unsigned)p->Format, p->RefreshRate);
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE GetDevice(IDirect3DDevice9** pp) noexcept override {
    if (!pp) return D3DERR_INVALIDCALL;
    if (!device_) {
      *pp = nullptr;
      return D3DERR_INVALIDCALL;
    }
    device_->AddRef();
    *pp = device_;
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE GetPresentParameters(D3DPRESENT_PARAMETERS* pPP) noexcept override {
    D3D9PeChildOperationGuard operation(recorderLockRequired_ ? context_ : nullptr);
    if (!pPP) return D3DERR_INVALIDCALL;
    D9CPresentParams cpp{};
    HRESULT hr = getPresentParamsCached(cpp);
    if (SUCCEEDED(hr)) {
      pPP->BackBufferWidth = cpp.backBufferWidth;
      pPP->BackBufferHeight = cpp.backBufferHeight;
      pPP->BackBufferFormat = (D3DFORMAT)cpp.backBufferFormat;
      pPP->BackBufferCount = cpp.backBufferCount;
      pPP->MultiSampleType = (D3DMULTISAMPLE_TYPE)cpp.multiSampleType;
      pPP->MultiSampleQuality = cpp.multiSampleQuality;
      pPP->SwapEffect = (D3DSWAPEFFECT)cpp.swapEffect;
      pPP->hDeviceWindow = (HWND)(uintptr_t)cpp.deviceWindow;
      pPP->Windowed = cpp.windowed ? TRUE : FALSE;
      pPP->EnableAutoDepthStencil = cpp.enableAutoDepthStencil ? TRUE : FALSE;
      pPP->AutoDepthStencilFormat = (D3DFORMAT)cpp.autoDepthStencilFormat;
      pPP->Flags = cpp.flags | flagsShadow_;
      pPP->FullScreen_RefreshRateInHz = cpp.fullScreenRefreshRateHz;
      pPP->PresentationInterval = cpp.presentationInterval;
    }
    return hr;
  }

  HRESULT STDMETHODCALLTYPE GetLastPresentCount(UINT* pLastPresentCount) noexcept override {
    D3D9PeChildOperationGuard operation(recorderLockRequired_ ? context_ : nullptr);
    if (!pLastPresentCount) return D3DERR_INVALIDCALL;
    UINT count = 0u;
    LARGE_INTEGER qpc{};
    queryPresentStats(count, qpc);
    *pLastPresentCount = count;
    return S_OK;
  }

  HRESULT STDMETHODCALLTYPE
  GetPresentStats(D3DPRESENTSTATS* pPresentationStatistics) noexcept override {
    D3D9PeChildOperationGuard operation(recorderLockRequired_ ? context_ : nullptr);
    if (!pPresentationStatistics) return D3DERR_INVALIDCALL;
    UINT count = 0u;
    LARGE_INTEGER qpc{};
    queryPresentStats(count, qpc);
    memset(pPresentationStatistics, 0, sizeof(*pPresentationStatistics));
    pPresentationStatistics->PresentCount = count;
    pPresentationStatistics->PresentRefreshCount = count;
    pPresentationStatistics->SyncRefreshCount = count;
    pPresentationStatistics->SyncQPCTime = qpc;
    pPresentationStatistics->SyncGPUTime = qpc;
    return S_OK;
  }

  HRESULT STDMETHODCALLTYPE GetDisplayModeEx(D3DDISPLAYMODEEX* pMode,
                                             D3DDISPLAYROTATION* pRotation) noexcept override {
    D3D9PeChildOperationGuard operation(recorderLockRequired_ ? context_ : nullptr);
    if (!pMode) return D3DERR_INVALIDCALL;
    if (pMode->Size != sizeof(D3DDISPLAYMODEEX)) return D3DERR_INVALIDCALL;
    D3DDISPLAYMODE mode{};
    const HRESULT hr = GetDisplayMode(&mode);
    if (FAILED(hr)) return hr;
    pMode->Size = sizeof(D3DDISPLAYMODEEX);
    pMode->Width = mode.Width;
    pMode->Height = mode.Height;
    pMode->RefreshRate = mode.RefreshRate;
    pMode->Format = mode.Format;
    pMode->ScanLineOrdering = D3DSCANLINEORDERING_PROGRESSIVE;
    if (pRotation) *pRotation = D3DDISPLAYROTATION_IDENTITY;
    return S_OK;
  }
};

/* =========================================================================
 * Public factory + trusted reference helpers for misc family.
 * ========================================================================= */

IDirect3DVertexDeclaration9* CreatePeVertexDecl(
    D9CVertexDecl* decl, IDirect3DDevice9* device, D3D9PeShaderDeclarationContext* recorder,
    const D9CWireObjectIdentity* seededIdentity) noexcept {
  return peNewNoexcept<D3D9VertexDeclImpl>(decl, device, recorder, seededIdentity);
}

IDirect3DQuery9* CreatePeQuery(D9CQuery* query, IDirect3DDevice9* device,
                               D3D9PeQueryContext* recorder, D3DQUERYTYPE knownType,
                               std::uint32_t knownDataSize,
                               const D9CWireObjectIdentity* seededIdentity,
                               std::uint32_t seededSharedSlot) noexcept {
  auto* impl = peNewNoexcept<D3D9QueryImpl>(query, device, recorder, knownType, knownDataSize,
                                            seededIdentity, seededSharedSlot);
  if (impl) {
    dxmt9::d3d9::pe::publishHotChildVtable(dxmt9::d3d9::pe::peQueryVtable,
                                           static_cast<IDirect3DQuery9*>(impl));
  }
  return impl;
}

IDirect3DStateBlock9* CreatePeStateBlock(IDirect3DDevice9* device,
                                         D3D9PeStateBlockContext* recorder,
                                         StateBlockCaptureDisposition disposition) noexcept {
  D3D9StateBlockImpl* impl = nullptr;
  try {
    impl = new (std::nothrow) D3D9StateBlockImpl(device, recorder, disposition);
  } catch (...) {
    return nullptr;
  }
  if (!impl) {
    return nullptr;
  }
  if (!impl->snapshotValid()) {
    delete impl;
    return nullptr;
  }
  return impl;
}

IDirect3DSwapChain9Ex* CreatePeSwapChain(D9CSwapChain* swapChain, IDirect3DDevice9* device,
                                         D3D9PePresentationContext* recorder, bool extended,
                                         DWORD presentFlagsShadow, D3D9PeWsiBinding wsiBinding,
                                         bool isPrimary) noexcept {
  auto* impl = peNewNoexcept<D3D9SwapChainImpl>(swapChain, device, recorder, extended, &wsiBinding,
                                                isPrimary);
  if (!impl) {
    dxmt9PeFinalizeAndReleaseWsiBinding(swapChain, wsiBinding);
    return nullptr;
  }
  impl->setFlagsShadow(presentFlagsShadow);
  return impl;
}

void D3D9PeSwapChainCacheCredit::acquire(IDirect3DSwapChain9* object) noexcept {
  static_cast<D3D9SwapChainImpl*>(object)->acquireCacheCredit();
}

void D3D9PeSwapChainCacheCredit::release(IDirect3DSwapChain9* object) noexcept {
  static_cast<D3D9SwapChainImpl*>(object)->releaseCacheCredit();
}

void D3D9PeResetSwapChainWrapper(IDirect3DSwapChain9* object, DWORD newFlags) noexcept {
  if (object) {
    static_cast<D3D9SwapChainImpl*>(object)->invalidateForDeviceReset(newFlags);
  }
}

void D3D9PeAcquirePrivateVertexDecl(IDirect3DVertexDeclaration9* object) noexcept {
  if (!object) return;
  const void* vptr = *reinterpret_cast<const void* const*>(object);
  const void* expectedVptr =
      dxmt9::d3d9::pe::loadImmutableOncePtr(dxmt9::d3d9::pe::peVertexDeclVtable);
  auto* impl = (vptr && vptr == expectedVptr) ? static_cast<D3D9VertexDeclImpl*>(object)
                                              : dynamic_cast<D3D9VertexDeclImpl*>(object);
  if (impl) {
    impl->acquirePrivateRef();
  } else {
    object->AddRef();
  }
}

void D3D9PeReleasePrivateVertexDecl(IDirect3DVertexDeclaration9* object) noexcept {
  if (!object) return;
  const void* vptr = *reinterpret_cast<const void* const*>(object);
  const void* expectedVptr =
      dxmt9::d3d9::pe::loadImmutableOncePtr(dxmt9::d3d9::pe::peVertexDeclVtable);
  auto* impl = (vptr && vptr == expectedVptr) ? static_cast<D3D9VertexDeclImpl*>(object)
                                              : dynamic_cast<D3D9VertexDeclImpl*>(object);
  if (impl) {
    impl->releasePrivateRef();
  } else {
    object->Release();
  }
}

HRESULT D3D9PeValidateVertexDecl(IDirect3DVertexDeclaration9* object,
                                 const void* expectedOwnerDevice,
                                 D3D9PeValidatedDeclaration* out) noexcept {
  D3D9PeValidatedObjectWriter::clear(out);
  if (!object) return S_OK;
  const void* vptr = *reinterpret_cast<const void* const*>(object);
  const void* expectedVptr =
      dxmt9::d3d9::pe::loadImmutableOncePtr(dxmt9::d3d9::pe::peVertexDeclVtable);
  D3D9VertexDeclImpl* impl = (vptr && vptr == expectedVptr)
                                 ? static_cast<D3D9VertexDeclImpl*>(object)
                                 : dynamic_cast<D3D9VertexDeclImpl*>(object);
  if (!impl || static_cast<IDirect3DVertexDeclaration9*>(impl) != object) {
    return D3DERR_INVALIDCALL;
  }
  const auto& wire = impl->wireObject();
  const dxmt9::d3d9::pe::PeConcreteMemberIdentity identity{
      .kind = dxmt9::d3d9::pe::PeConcreteObjectKind::VertexDeclaration,
      .ownerDevice = impl->ownerDevice(),
      .publicIdentity = static_cast<IDirect3DVertexDeclaration9*>(impl),
      .wireIdentity = wire.identity,
  };
  if (!dxmt9::d3d9::pe::validateConcreteMemberIdentity(
          identity, dxmt9::d3d9::pe::PeConcreteObjectKind::VertexDeclaration, expectedOwnerDevice,
          object)) {
    return D3DERR_INVALIDCALL;
  }
  D3D9PeValidatedObjectWriter::assign(out, object, expectedOwnerDevice, impl->raw(), wire, 0u,
                                      dxmt9::d3d9::pe::PeConcreteObjectKind::VertexDeclaration);
  return S_OK;
}

HRESULT D3D9PeValidateQuery(IDirect3DQuery9* object, const void* expectedOwnerDevice,
                            D3D9PeValidatedQuery* out) noexcept {
  D3D9PeValidatedObjectWriter::clear(out);
  if (!object) return S_OK;
  const void* vptr = *reinterpret_cast<const void* const*>(object);
  const void* expectedVptr = dxmt9::d3d9::pe::loadImmutableOncePtr(dxmt9::d3d9::pe::peQueryVtable);
  D3D9QueryImpl* impl = (vptr && vptr == expectedVptr) ? static_cast<D3D9QueryImpl*>(object)
                                                       : dynamic_cast<D3D9QueryImpl*>(object);
  if (!impl || static_cast<IDirect3DQuery9*>(impl) != object) {
    return D3DERR_INVALIDCALL;
  }
  const auto& wire = impl->wireObject();
  const dxmt9::d3d9::pe::PeConcreteMemberIdentity identity{
      .kind = dxmt9::d3d9::pe::PeConcreteObjectKind::Query,
      .ownerDevice = impl->ownerDevice(),
      .publicIdentity = static_cast<IDirect3DQuery9*>(impl),
      .wireIdentity = wire.identity,
  };
  if (!dxmt9::d3d9::pe::validateConcreteMemberIdentity(
          identity, dxmt9::d3d9::pe::PeConcreteObjectKind::Query, expectedOwnerDevice, object)) {
    return D3DERR_INVALIDCALL;
  }
  D3D9PeValidatedObjectWriter::assign(out, object, expectedOwnerDevice, impl->raw(), wire, 0u,
                                      dxmt9::d3d9::pe::PeConcreteObjectKind::Query);
  return S_OK;
}
