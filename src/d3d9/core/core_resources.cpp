// @formal-binding: domain=present lean=Dxmt9Semantics.WsiLifecycleSemantics tla=formal/tla/present/WsiPresenterReplacement.tla
// @formal-binding: domain=present lean=Dxmt9Semantics.WsiLifecycleSemantics tla=formal/tla/present/WsiSurfaceQuiescentRelease.tla
#include "present/wsi/dxmt9_presenter.hpp"
#include "core_format_utils.hpp"
#include "core_private.hpp"
#include "core_resources_internal.hpp"
#include "core_query_observer.hpp"
#include "dxmt9/assert.hpp"
#include "dxmt9/core.hpp"
#include "metal/runtime/dxmt9_device.hpp"
#include "core_progress_predicates.hpp"
#include "dxmt9/wsi_surface_protocol.hpp"
#include "wire/generated/d3d9_present_params_tables.generated.hpp"
#include "config/config.hpp"
#include "log/log.hpp"

#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <filesystem>
#include <limits>
#include <memory>
#include <new>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace dxmt9::core {

// Split from core.cpp; keep this unit private to the D3D9 frontend. Pure
// pixel-format helpers (pitch math, packed-format encoders, BMP screenshot,
// fill/copy helpers) live in core_format_utils.cpp. Per-class resource
// implementations were further split into core_buffer.cpp, core_texture.cpp,
// and core_surface.cpp; this file now hosts the small Query and SwapChain
// classes plus the cross-cutting Device::* clear/query/sequence/swap-chain
// helpers, together with the file-local env/trace helpers shared with the
// per-class units (declared in core_resources_internal.hpp).

namespace {

class WsiQuiescenceScope {
public:
  explicit WsiQuiescenceScope(dxmt9::Device& device) noexcept : device_(&device) {}
  ~WsiQuiescenceScope() {
    if (device_) {
      device_->endWsiQuiescence();
    }
  }
  WsiQuiescenceScope(const WsiQuiescenceScope&) = delete;
  WsiQuiescenceScope& operator=(const WsiQuiescenceScope&) = delete;

private:
  dxmt9::Device* device_;
};

bool frameInList(std::span<const u32> frames, u32 frame) {
  return std::find(frames.begin(), frames.end(), frame) != frames.end();
}

bool frameInRange(u32 frame, u32 start, u32 end, u32 interval) {
  return interval != 0 && frame >= start && frame <= end && ((frame - start) % interval) == 0;
}

std::string captureFramePath(const std::string& dir, u32 frame) {
  char name[32];
  std::snprintf(name, sizeof(name), "frame%06u.bmp", frame);
  return (std::filesystem::path(dir) / name).string();
}

std::string captureSkipPath(const std::string& capturePath) {
  return capturePath + ".skipped.json";
}

std::string jsonEscape(std::string_view value) {
  std::string escaped;
  escaped.reserve(value.size());
  for (char ch : value) {
    switch (ch) {
      case '\\':
        escaped += "\\\\";
        break;
      case '"':
        escaped += "\\\"";
        break;
      case '\n':
        escaped += "\\n";
        break;
      case '\r':
        escaped += "\\r";
        break;
      case '\t':
        escaped += "\\t";
        break;
      default:
        escaped.push_back(ch);
        break;
    }
  }
  return escaped;
}

bool ensureParentDirectory(const std::string& path) {
  const auto parent = std::filesystem::path(path).parent_path();
  if (parent.empty()) {
    return true;
  }
  std::error_code ec;
  std::filesystem::create_directories(parent, ec);
  return !ec;
}

}  // namespace

namespace detail {

bool backendOwnsSurfaceContents(const SurfaceDesc& desc) {
  return desc.renderTarget || desc.depthStencil ||
         (desc.usage & (UsageRenderTarget | UsageDepthStencil)) != 0 ||
         desc.multiSampleType != MultiSampleType::None;
}

bool backendOwnsTextureContents(const TextureDesc& desc) {
  return (desc.usage & (UsageRenderTarget | UsageDepthStencil)) != 0;
}

bool backendOwnsAttachmentContents(const std::shared_ptr<dxmt9::Device>& backend) {
  return backend && backendAttachmentContents(backend->attachmentContentOwner(), true);
}

bool renderTraceEnabled() {
  static const bool enabled = [] { return dxmt9::util::getenvFlag("DXMT9_TRACE_RENDER"); }();
  return enabled;
}

void emitRenderTrace(const char* fmt, ...) {
  if (!renderTraceEnabled()) {
    return;
  }
  va_list args;
  va_start(args, fmt);
  dxmt9::util::vlogf(dxmt9::util::LogLevel::Info, "dxmt9-render", fmt, args);
  va_end(args);
}

}  // namespace detail

Query::Query(QueryType type) : type_(type) {
  static std::atomic<u64> nextIdentity{1};
  auto identity = nextIdentity.load(std::memory_order_relaxed);
  while (identity != std::numeric_limits<u64>::max()) {
    if (nextIdentity.compare_exchange_weak(identity, identity + 1, std::memory_order_relaxed)) {
      identity_ = identity;
      break;
    }
  }
  if (type_ == QueryType::TimestampFreq) {
    resolvedValue_ = 1000000000ull;
  } else if (type_ == QueryType::TimestampDisjoint || type_ == QueryType::VCache) {
    resolvedValue_ = 0ull;
  }
}

/*
 * Legacy QuerySeqId predicate binding only, not a proof that the public
 * FLUSH wrapper is nonblocking. The opt-in QueryPublicationFence binding
 * uses backendFence_, not these logical core ordinals.
 *   QueryIds[q]       -> each core::Query instance.
 *   qIssuedSeqId[q]  -> Query::issuedSequenceId_.
 *   currentSeqId     -> Device::submittedSequenceId_ + 1 before assignment;
 *                       the assigned seqId is submittedSequenceId_ after ++.
 *   completedSeqId   -> Device::completedSequenceId_.
 *   qState[q]        -> derived at GetData: unresolved while
 *                       completedSeqId < qIssuedSeqId[q], resolved at the
 *                       S_OK/data path once completedSeqId >= qIssuedSeqId[q].
 *   pendingFlush     -> caller-side Query::GetData(FLUSH) recorder/bridge
 *                       flush before this core query read observes the fence.
 *
 * Action mapping:
 *   IssueQuery       -> Device::issueQuery() assigns the seqId; Query::end()
 *                       stores it as qIssuedSeqId for D3DISSUE_END.
 *   GetDataFlush    -> Query::getData() unresolved FLUSH branch returns
 *                       S_FALSE after the synchronous flush boundary.
 *   GetDataSOK      -> Query::getData() resolved branch guarded by
 *                       completedSeqId >= qIssuedSeqId[q].
 *   GPUComplete     -> Device::completeUpTo() advances completedSeqId.
 */
Query::~Query() {
  if (occlusionResult_) occlusionResult_->abandoned.store(true, std::memory_order_release);
}

void Query::begin(u64 sequenceId) {
  ++issueOrdinal_;
  backendFence_ = {};
  timestampResult_.reset();
  failedIssue_ = false;
  active_ = true;
  issuedSequenceId_ = sequenceId;
  resolvedValue_.reset();
}

void Query::end(u64 sequenceId) {
  ++issueOrdinal_;
  backendFence_ = {};
  timestampResult_.reset();
  failedIssue_ = false;
  active_ = false;
  issuedSequenceId_ = sequenceId;
}

void Query::resolve(u64 value) {
  resolvedValue_ = value;
}

HRESULT Query::getData(void* output, size_t size, u32 flags, u64 completedSequenceId) const {
  if (type_ == QueryType::TimestampFreq) {
    if (output && size >= sizeof(u64)) {
      *static_cast<u64*>(output) = 1000000000ull;
    }
    return S_OK;
  }
  if (type_ == QueryType::TimestampDisjoint) {
    if (output && size >= sizeof(u32)) {
      *static_cast<u32*>(output) = 0u;
    }
    return S_OK;
  }
  if (type_ == QueryType::VCache) {
    if (output && size >= sizeof(VCacheQueryData)) {
      std::memcpy(output, &kDefaultVCacheQueryData, sizeof(VCacheQueryData));
    }
    return S_OK;
  }

  // Query::GetData is a non-blocking completion poll, not a condition-variable
  // wait. FLUSH may publish pending work, but this predicate never blocks.
  if (!dxmt9::queue::queryGetDataPollSatisfied(completedSequenceId, issuedSequenceId_)) {
    if ((flags & QUERY_GETDATA_FLUSH) != 0) {
      // TLA+: QuerySeqId / GetDataFlush
      // The FLUSH caller has committed pending query records before this
      // read; the fence is still unresolved, so the poll reports S_FALSE.
      // TLA+: QuerySeqId / NoDeadlockOnFlushSpin
      // A repeated FLUSH spin observes progress through completedSequenceId.
      return S_FALSE;
    }
    return S_FALSE;
  }

  // TLA+: QuerySeqId / GetDataSOK
  // TLA+: QuerySeqId / QueryResolutionSafety
  // A resolved query is only reported once the GPU has completed the chunk
  // that issued it.
  DXMT9_ASSERT(completedSequenceId >= issuedSequenceId_);
  return formatQueryPollResult(type_, resolvedValue_, output, size);
}

QueryPollSnapshot Device::captureQueryPollSnapshot(const std::shared_ptr<Query>& query) const {
  QueryPollSnapshot snapshot;
  if (!query) {
    return snapshot;
  }
  snapshot.owner = this;
  snapshot.identity = query->identity_;
  snapshot.type = query->type_;
  snapshot.issueOrdinal = query->issueOrdinal_;
  snapshot.issueDeviceEpoch = query->issueDeviceEpoch_;
  snapshot.active = query->active_;
  snapshot.failed = query->failedIssue_;
  snapshot.issuedSequenceId = query->issuedSequenceId_;
  snapshot.resolvedValue = query->resolvedValue_;
  snapshot.backendFence = query->backendFence_;
  snapshot.occlusionResult = query->occlusionResult_;
  snapshot.backend = upperDevice_;

  // Constants and pre-issue queries do not need a backend receipt. A
  // synchronous legacy query with an issued END is intentionally ineligible:
  // callers retain the legacy Query for that path. Deferred END markers are
  // likewise rejected unless the retained cancellable range owner explicitly
  // grants independent polling through the backend's locked FLUSH protocol.
  const bool constant = snapshot.constant();
  const bool preIssue = snapshot.preIssue();
  const bool async =
      snapshot.backend &&
      (snapshot.backend->usesAsyncQueryFences() ||
       (snapshot.type == QueryType::Occlusion && snapshot.backend->usesMetalOcclusion()));
  snapshot.eligible = constant || preIssue || (async && !snapshot.deferredBackendFence());
  return snapshot;
}

bool Device::queryPollSnapshotCurrent(const QueryPollSnapshot& snapshot) const noexcept {
  return snapshot.identity && snapshot.owner == this &&
         snapshot.backend.get() == upperDevice_.get() &&
         !queryResetInProgress_.load(std::memory_order_acquire) &&
         !deviceLost_.load(std::memory_order_acquire) &&
         (!snapshot.issueOrdinal ||
          snapshot.issueDeviceEpoch == queryDeviceEpoch_.load(std::memory_order_acquire));
}

bool Device::promotePublishedQueryPollSnapshot(QueryPollSnapshot& snapshot) const {
  const auto epoch = queryDeviceEpoch_.load(std::memory_order_acquire);
  if (!snapshot.identity || snapshot.owner != this ||
      snapshot.backend.get() != upperDevice_.get() ||
      queryResetInProgress_.load(std::memory_order_acquire) ||
      deviceLost_.load(std::memory_order_acquire) || !snapshot.issueOrdinal ||
      snapshot.issueDeviceEpoch != epoch || snapshot.constant() || snapshot.active ||
      snapshot.failed || !snapshot.backend ||
      !(snapshot.backend->usesAsyncQueryFences() ||
        (snapshot.type == QueryType::Occlusion && snapshot.backend->usesMetalOcclusion())) ||
      !snapshot.publishedReceiptAdmitted(query::Poll::Pending)) {
    return false;
  }
  // The non-FLUSH backend poll checks this actual publication under the queue
  // mutex. It cannot manufacture a prefix or publish an unbound writer.
  const auto poll = snapshot.backend->pollQueryFence(snapshot.backendFence, false);
  if (!snapshot.publishedReceiptAdmitted(poll) ||
      queryResetInProgress_.load(std::memory_order_acquire) ||
      deviceLost_.load(std::memory_order_acquire) ||
      queryDeviceEpoch_.load(std::memory_order_acquire) != epoch) {
    return false;
  }
  snapshot.publishedOnly = true;
  snapshot.eligible = true;
  return true;
}

HResult Device::pollQuerySnapshot(const QueryPollSnapshot& snapshot, void* output, size_t size,
                                  u32 flags) const {
  // This method deliberately reads no mutable Query state and no ordinary
  // Device cursor. The atomics are the only control state observed here.
  const auto epoch = queryDeviceEpoch_.load(std::memory_order_acquire);
  if (!snapshot.identity || snapshot.owner != this ||
      snapshot.backend.get() != upperDevice_.get() ||
      queryResetInProgress_.load(std::memory_order_acquire) ||
      deviceLost_.load(std::memory_order_acquire) ||
      (snapshot.issueOrdinal && snapshot.issueDeviceEpoch != epoch)) {
    return D3DERR_DEVICELOST;
  }
  if (!snapshot.eligible || snapshot.failed ||
      (snapshot.issueOrdinal && snapshot.deferredBackendFence() && !snapshot.publishedOnly)) {
    return snapshot.eligible ? D3DERR_DEVICELOST : D3DERR_NOTAVAILABLE;
  }
  if (snapshot.publishedOnly && !snapshot.publishedReceiptAdmitted(query::Poll::Pending)) {
    return D3DERR_DEVICELOST;
  }

  if (snapshot.constant() || snapshot.preIssue()) {
    if (queryResetInProgress_.load(std::memory_order_acquire) ||
        deviceLost_.load(std::memory_order_acquire) ||
        queryDeviceEpoch_.load(std::memory_order_acquire) != epoch) {
      return D3DERR_DEVICELOST;
    }
    return formatQueryPollResult(snapshot.type, snapshot.resolvedValue, output, size);
  }
  if (snapshot.active) {
    return S_FALSE;
  }
  if (!snapshot.backend || !snapshot.backendFence.valid()) {
    return D3DERR_DEVICELOST;
  }

  const auto poll =
      snapshot.backend->pollQueryFence(snapshot.backendFence, (flags & QUERY_GETDATA_FLUSH) != 0);
  if (snapshot.publishedOnly && !snapshot.publishedReceiptAdmitted(poll)) {
    return D3DERR_DEVICELOST;
  }
  switch (poll) {
    case query::Poll::Pending:
      return S_FALSE;
    case query::Poll::Invalid:
    case query::Poll::Failed:
      return D3DERR_DEVICELOST;
    case query::Poll::Complete:
      break;
  }
  std::optional<u64> value = snapshot.resolvedValue;
  if (snapshot.occlusionResult) {
    if (!snapshot.occlusionResult->readableAfterFence()) {
      return D3DERR_DEVICELOST;
    }
    value = snapshot.occlusionResult->samples.load(std::memory_order_acquire);
  }
  // Recheck control state before exposing bytes, preserving output on error.
  // This is the successful poll's control linearization point: a Reset/loss
  // starting afterward may overlap the return, but cannot redirect its value.
  if (queryResetInProgress_.load(std::memory_order_acquire) ||
      deviceLost_.load(std::memory_order_acquire) ||
      queryDeviceEpoch_.load(std::memory_order_acquire) != epoch ||
      (snapshot.publishedOnly && !snapshot.publishedReceiptAdmitted(poll))) {
    return D3DERR_DEVICELOST;
  }
  return formatQueryPollResult(snapshot.type, value, output, size);
}

SwapChain::SwapChain(std::shared_ptr<Device> owner, SwapChainHandle handle,
                     PresentParameters params, std::vector<std::shared_ptr<Surface>> backBuffers,
                     std::shared_ptr<Surface> depthStencil)
    : owner_(std::move(owner)),
      handle_(handle),
      params_(params),
      backBuffers_(std::move(backBuffers)),
      depthStencilSurface_(std::move(depthStencil)) {
  if (auto ownerRef = owner_.lock()) {
    upperDevice_ = ownerRef->upperDevice();
  }
}

SwapChain::SwapChain(std::shared_ptr<Device> owner, SwapChainHandle handle,
                     PresentParameters params, std::shared_ptr<Surface> backBuffer,
                     std::shared_ptr<Surface> depthStencil)
    : SwapChain(std::move(owner), handle, params,
                backBuffer ? std::vector<std::shared_ptr<Surface>>{std::move(backBuffer)}
                           : std::vector<std::shared_ptr<Surface>>{},
                std::move(depthStencil)) {}

SwapChain::~SwapChain() {
  // Release the queue-local Presenter binding before the Presenter
  // itself disappears. Generation bump in CommandQueue::unregisterPresenter
  // invalidates any in-flight PresentId so a late submitPresent / encode
  // sees a nullptr and skips the present instead of dereferencing
  // freed memory.
  (void)teardownWsiSurface();
  std::lock_guard wsiLock(wsiMutex_);
  if (presentId_.value != 0 || presenter_) {
    unregisterPresenter();
  }
  wsiProtocol_ = 0u;
  wsiHwnd_ = 0u;
  wsiLayerToken_ = 0u;
}

void SwapChain::unregisterPresenter(
    std::shared_ptr<dxmt9::Presenter>* outDropped,
    std::shared_ptr<dxmt9::HeadlessPresentOutput>* outDroppedHeadless) {
  if (presentId_.value != 0) {
    if (auto upper = lockUpperDevice()) {
      upper->queue().unregisterPresenter(presentId_);
    }
    presentId_ = {};
  }
  if (outDropped) {
    *outDropped = presenter_;
  }
  presenter_.reset();
  if (outDroppedHeadless) {
    *outDroppedHeadless = headlessOutput_;
  }
  headlessOutput_.reset();
}

std::shared_ptr<dxmt9::Device> SwapChain::lockUpperDevice() const noexcept {
  if (auto upper = upperDevice_.lock()) {
    return upper;
  }
  if (auto owner = owner_.lock()) {
    return owner->upperDevice();
  }
  return {};
}

PresentId SwapChain::snapshotPresentId() const noexcept {
  std::lock_guard wsiLock(wsiMutex_);
  return presentId_;
}

bool SwapChain::reservePresentMirror(const dxmt9::PresentOutputTarget& target,
                                     std::shared_ptr<dxmt9::PresentMirrorTicket> ticket) noexcept {
  std::lock_guard wsiLock(wsiMutex_);
  return presenter_ && presenter_->reservePresentMirror(target, std::move(ticket));
}

void SwapChain::cancelPresentMirror(
    const std::shared_ptr<dxmt9::PresentMirrorTicket>& ticket) noexcept {
  std::lock_guard wsiLock(wsiMutex_);
  if (presenter_) {
    presenter_->cancelPresentMirror(ticket);
  } else if (ticket) {
    ticket->cancel();
  }
}

std::shared_ptr<dxmt9::HeadlessPresentOutput> SwapChain::headlessPresentOutput() const noexcept {
  std::lock_guard wsiLock(wsiMutex_);
  return headlessOutput_;
}

std::shared_ptr<dxmt9::Presenter> SwapChain::makeWindowPresenter(
    u32 protocol, u64 hwnd, u64 layerToken, HResult& failure,
    std::shared_ptr<dxmt9::HeadlessPresentOutput>* outHeadless) const noexcept {
  failure = D3DERR_NOTAVAILABLE;
  if (outHeadless) {
    outHeadless->reset();
  }
  const auto upper = lockUpperDevice();
  if (!upper) {
    return {};
  }
  auto metalDevice = upper->metalDevice();
  if (!metalDevice) {
    return {};
  }
  const auto surfaceProtocol = static_cast<dxmt9::wsi::SurfaceProtocol>(protocol);
  if (!dxmt9::d3d9::generated::validWsiPresenterRestore(static_cast<std::uint32_t>(surfaceProtocol),
                                                        hwnd, layerToken)) {
    return {};
  }
  if (surfaceProtocol == dxmt9::wsi::SurfaceProtocol::Headless) {
    try {
      const u32 width = std::max<u32>(1u, params_.backBufferWidth);
      const u32 height = std::max<u32>(1u, params_.backBufferHeight);
      auto headless = std::make_shared<dxmt9::HeadlessPresentOutput>(
          metalDevice, width, height, &upper->queue().residencySet());
      if (!headless || !headless->valid()) {
        failure = E_OUTOFMEMORY;
        return {};
      }
      auto presenter =
          std::make_shared<dxmt9::Presenter>(metalDevice, headless, upper->shaderArchive());
      if (outHeadless) {
        *outHeadless = std::move(headless);
      }
      return presenter;
    } catch (const std::bad_alloc&) {
      failure = E_OUTOFMEMORY;
      return {};
    } catch (...) {
      return {};
    }
  }
  if (!hwnd) {
    return {};
  }
  if (surfaceProtocol == dxmt9::wsi::SurfaceProtocol::ExtEscapeV1) {
    try {
      return std::make_shared<dxmt9::Presenter>(metalDevice, hwnd, protocol, layerToken,
                                                upper->shaderArchive());
    } catch (const std::bad_alloc&) {
      failure = E_OUTOFMEMORY;
      return {};
    } catch (...) {
      return {};
    }
  }
  if (surfaceProtocol == dxmt9::wsi::SurfaceProtocol::LegacyMacdrvSymbols ||
      surfaceProtocol == dxmt9::wsi::SurfaceProtocol::OwnedLayer) {
    try {
      return std::make_shared<dxmt9::Presenter>(metalDevice, hwnd, protocol, 0ull,
                                                upper->shaderArchive());
    } catch (const std::bad_alloc&) {
      failure = E_OUTOFMEMORY;
      return {};
    } catch (...) {
      return {};
    }
  }
  return {};
}

class SwapChain::UnixQuiescenceWitness {
public:
  static UnixQuiescenceWitness acquire(dxmt9::Device& device) noexcept {
    const auto disp = device.beginWsiQuiescence();
    return UnixQuiescenceWitness(dxmt9::wsi::quiescenceComplete(disp) ? &device : nullptr, disp);
  }

  UnixQuiescenceWitness(UnixQuiescenceWitness&& other) noexcept
      : device_(std::exchange(other.device_, nullptr)), disposition_(other.disposition_) {}
  UnixQuiescenceWitness& operator=(UnixQuiescenceWitness&& other) noexcept {
    if (this != &other) {
      reset();
      device_ = std::exchange(other.device_, nullptr);
      disposition_ = other.disposition_;
    }
    return *this;
  }
  ~UnixQuiescenceWitness() { reset(); }

  UnixQuiescenceWitness(const UnixQuiescenceWitness&) = delete;
  UnixQuiescenceWitness& operator=(const UnixQuiescenceWitness&) = delete;

  bool complete() const noexcept {
    return device_ != nullptr && dxmt9::wsi::quiescenceComplete(disposition_);
  }
  dxmt9::wsi::QuiescenceDisposition disposition() const noexcept { return disposition_; }

private:
  UnixQuiescenceWitness(dxmt9::Device* device,
                        dxmt9::wsi::QuiescenceDisposition disposition) noexcept
      : device_(device), disposition_(disposition) {}

  void reset() noexcept {
    if (auto* dev = std::exchange(device_, nullptr)) {
      dev->endWsiQuiescence();
    }
  }

  dxmt9::Device* device_ = nullptr;
  dxmt9::wsi::QuiescenceDisposition disposition_ = dxmt9::wsi::QuiescenceDisposition::QueueStopped;
};

class SwapChain::RegisteredPresenterCandidate {
public:
  static RegisteredPresenterCandidate create(
      dxmt9::CommandQueue& queue, std::shared_ptr<dxmt9::Presenter> presenter,
      std::shared_ptr<dxmt9::HeadlessPresentOutput> headless = {}) noexcept {
    if (!presenter || !presenter->valid()) {
      return RegisteredPresenterCandidate();
    }
    const PresentId id = queue.registerPresenter(presenter);
    if (!id) {
      return RegisteredPresenterCandidate();
    }
    return RegisteredPresenterCandidate(&queue, std::move(presenter), std::move(headless), id);
  }

  RegisteredPresenterCandidate() noexcept = default;
  RegisteredPresenterCandidate(RegisteredPresenterCandidate&& other) noexcept
      : queue_(std::exchange(other.queue_, nullptr)),
        presenter_(std::move(other.presenter_)),
        headless_(std::move(other.headless_)),
        presentId_(std::exchange(other.presentId_, PresentId{})) {}
  RegisteredPresenterCandidate& operator=(RegisteredPresenterCandidate&& other) noexcept {
    if (this != &other) {
      reset();
      queue_ = std::exchange(other.queue_, nullptr);
      presenter_ = std::move(other.presenter_);
      headless_ = std::move(other.headless_);
      presentId_ = std::exchange(other.presentId_, PresentId{});
    }
    return *this;
  }
  ~RegisteredPresenterCandidate() { reset(); }

  RegisteredPresenterCandidate(const RegisteredPresenterCandidate&) = delete;
  RegisteredPresenterCandidate& operator=(const RegisteredPresenterCandidate&) = delete;

  bool valid() const noexcept { return presenter_ != nullptr && presenter_->valid(); }
  bool registered() const noexcept { return queue_ != nullptr && static_cast<bool>(presentId_); }
  PresentId presentId() const noexcept { return presentId_; }

  void take(std::shared_ptr<dxmt9::Presenter>& outPresenter,
            std::shared_ptr<dxmt9::HeadlessPresentOutput>& outHeadless, PresentId& outId) noexcept {
    queue_ = nullptr;
    outPresenter = std::move(presenter_);
    outHeadless = std::move(headless_);
    outId = std::exchange(presentId_, PresentId{});
  }

private:
  RegisteredPresenterCandidate(dxmt9::CommandQueue* queue,
                               std::shared_ptr<dxmt9::Presenter> presenter,
                               std::shared_ptr<dxmt9::HeadlessPresentOutput> headless,
                               PresentId id) noexcept
      : queue_(queue),
        presenter_(std::move(presenter)),
        headless_(std::move(headless)),
        presentId_(id) {}

  void reset() noexcept {
    if (queue_ && presentId_) {
      queue_->unregisterPresenter(presentId_);
    }
    queue_ = nullptr;
    presentId_ = PresentId{};
    presenter_.reset();
    headless_.reset();
  }

  dxmt9::CommandQueue* queue_ = nullptr;
  std::shared_ptr<dxmt9::Presenter> presenter_{};
  std::shared_ptr<dxmt9::HeadlessPresentOutput> headless_{};
  PresentId presentId_{};
};

bool SwapChain::commitPresenterReplacement(UnixQuiescenceWitness&& witness,
                                           RegisteredPresenterCandidate&& candidate,
                                           const WsiBindingMetadata* metadata) noexcept {
  if (!dxmt9::wsi::presenterReplacementMayCommit(candidate.valid(), candidate.registered(),
                                                 witness.disposition())) {
    return false;
  }
  std::shared_ptr<dxmt9::Presenter> droppedPresenter;
  std::shared_ptr<dxmt9::HeadlessPresentOutput> droppedHeadless;
  {
    std::lock_guard wsiLock(wsiMutex_);
    unregisterPresenter(&droppedPresenter, &droppedHeadless);
    candidate.take(presenter_, headlessOutput_, presentId_);
    if (metadata) {
      wsiProtocol_ = metadata->protocol;
      wsiHwnd_ = metadata->hwnd;
      wsiLayerToken_ = metadata->layerToken;
    }
  }
  return true;
}

bool SwapChain::installPresentOutput(std::shared_ptr<dxmt9::PresentOutput> output) noexcept {
  std::lock_guard transitionLock(wsiTransitionMutex_);
  if (!output) {
    return false;
  }
  const auto upper = lockUpperDevice();
  if (!upper || !upper->metalDevice()) {
    return false;
  }
  auto witness = UnixQuiescenceWitness::acquire(*upper);
  if (!witness.complete()) {
    return false;
  }
  std::shared_ptr<dxmt9::Presenter> presenter;
  try {
    presenter = std::make_shared<dxmt9::Presenter>(upper->metalDevice(), std::move(output),
                                                   upper->shaderArchive());
  } catch (...) {
    return false;
  }
  auto candidate = RegisteredPresenterCandidate::create(upper->queue(), std::move(presenter), {});
  return commitPresenterReplacement(std::move(witness), std::move(candidate), nullptr);
}

void SwapChain::restoreWindowPresenter() noexcept {
  std::lock_guard transitionLock(wsiTransitionMutex_);
  u32 protocol = 0u;
  u64 hwnd = 0u;
  u64 layerToken = 0u;
  {
    std::lock_guard wsiLock(wsiMutex_);
    protocol = wsiProtocol_;
    hwnd = wsiHwnd_;
    layerToken = wsiLayerToken_;
  }
  const auto upper = lockUpperDevice();
  if (!upper) {
    return;
  }
  auto witness = UnixQuiescenceWitness::acquire(*upper);
  if (!witness.complete()) {
    return;
  }
  HResult failure = D3DERR_NOTAVAILABLE;
  std::shared_ptr<dxmt9::HeadlessPresentOutput> candidateHeadless;
  auto presenter = makeWindowPresenter(protocol, hwnd, layerToken, failure, &candidateHeadless);
  auto candidate = RegisteredPresenterCandidate::create(upper->queue(), std::move(presenter),
                                                        std::move(candidateHeadless));
  (void)commitPresenterReplacement(std::move(witness), std::move(candidate), nullptr);
}

HResult SwapChain::adoptWsiSurface(u32 protocol, u64 hwnd, u64 surfaceToken,
                                   u64 layerToken) noexcept {
  std::lock_guard transitionLock(wsiTransitionMutex_);
  if (!dxmt9::d3d9::generated::validWsiAdoptionCandidate(protocol, hwnd, surfaceToken, layerToken,
                                                         /*releaseAttempted=*/false)) {
    return D3DERR_NOTAVAILABLE;
  }

  const auto upper = lockUpperDevice();
  if (!upper) {
    return D3DERR_NOTAVAILABLE;
  }
  auto witness = UnixQuiescenceWitness::acquire(*upper);
  if (!witness.complete()) {
    return D3DERR_NOTAVAILABLE;
  }
  HResult failure = D3DERR_NOTAVAILABLE;
  std::shared_ptr<dxmt9::HeadlessPresentOutput> candidateHeadless;
  auto presenter = makeWindowPresenter(protocol, hwnd, layerToken, failure, &candidateHeadless);
  if (!presenter || !presenter->valid()) {
    return failure;
  }
  auto candidate = RegisteredPresenterCandidate::create(upper->queue(), std::move(presenter),
                                                        std::move(candidateHeadless));
  if (!candidate.registered()) {
    return E_OUTOFMEMORY;
  }

  // The gate is armed before any legacy macdrv host-view call. Wine may return
  // the already-installed Metal view for a same-client-view rebind; the
  // LayerAcquisition claim registry keeps that one physical view alive while
  // registry ownership moves from the old Presenter to the candidate.
  const WsiBindingMetadata meta{protocol, hwnd, layerToken};
  if (!commitPresenterReplacement(std::move(witness), std::move(candidate), &meta)) {
    return D3DERR_NOTAVAILABLE;
  }
  return D3D_OK;
}

HResult SwapChain::teardownWsiSurface() noexcept {
  std::lock_guard transitionLock(wsiTransitionMutex_);
  {
    std::lock_guard wsiLock(wsiMutex_);
    if (!presenter_) {
      wsiProtocol_ = 0u;
      wsiHwnd_ = 0u;
      wsiLayerToken_ = 0u;
      return D3D_OK;
    }
  }
  const auto upper = lockUpperDevice();
  if (!upper) {
    return D3DERR_NOTAVAILABLE;
  }
  const auto quiescence = upper->beginFinalWsiQuiescence();
  if (!dxmt9::wsi::quiescenceComplete(quiescence)) {
    return D3DERR_NOTAVAILABLE;
  }
  WsiQuiescenceScope quiescenceScope(*upper);
  std::shared_ptr<dxmt9::Presenter> droppedPresenter;
  std::shared_ptr<dxmt9::HeadlessPresentOutput> droppedHeadless;
  {
    std::lock_guard wsiLock(wsiMutex_);
    unregisterPresenter(&droppedPresenter, &droppedHeadless);
    wsiProtocol_ = 0u;
    wsiHwnd_ = 0u;
    wsiLayerToken_ = 0u;
  }
  return D3D_OK;
}

bool SwapChain::displaySyncEnabled() const noexcept {
  return params_.presentationInterval != PresentInterval::Immediate;
}

void SwapChain::resize(const PresentParameters& params) {
  params_ = params;
  auto owner = owner_.lock();
  if (!owner) {
    return;
  }

  const u32 width = std::max(1u, params_.backBufferWidth);
  const u32 height = std::max(1u, params_.backBufferHeight);
  const u32 bbCount = std::clamp(params_.backBufferCount, 1u, 3u);
  const bool bbLockable = (params_.flags & kPresentFlagLockableBackBuffer) != 0u;
  const bool bbDiscardable = params_.multiSampleType != MultiSampleType::None && !bbLockable;
  backBuffers_.clear();
  backBuffers_.reserve(bbCount);
  for (u32 i = 0u; i < bbCount; ++i) {
    backBuffers_.push_back(owner->createSurface(
        {width, height, params_.backBufferFormat, Pool::Default, UsageRenderTarget, true, false,
         params_.multiSampleType, bbDiscardable, bbLockable, false}));
  }
  if (params_.enableAutoDepthStencil) {
    const bool dsLockable = isLockableDepthFormat(params_.autoDepthStencilFormat);
    const bool dsDiscardable =
        (params_.flags & kPresentFlagDiscardDepthStencil) != 0u && !dsLockable;
    depthStencilSurface_ = owner->createSurface(
        {width, height, params_.autoDepthStencilFormat, Pool::Default, UsageDepthStencil, false,
         true, params_.multiSampleType, dsDiscardable, dsLockable, false});
  } else {
    depthStencilSurface_.reset();
  }
  std::shared_ptr<dxmt9::HeadlessPresentOutput> headless;
  {
    std::lock_guard wsiLock(wsiMutex_);
    headless = headlessOutput_;
  }
  if (headless) {
    (void)headless->resize(width, height);
  }
}

HResult SwapChain::present(std::shared_ptr<dxmt9::Device> device, const SwapDesc& desc) {
  if (device) {
    SwapDesc adjusted = desc;
    if (auto primaryBb = backBuffer(0u)) {
      adjusted.sourceSurface = primaryBb->handle();
    }
    device->present(adjusted);
  }
  return D3D_OK;
}

std::shared_ptr<Query> Device::createQuery(QueryType type) {
  auto query = std::make_shared<Query>(type);
  if (!query->identity()) return {};
  return query;
}

std::shared_ptr<SwapChain> Device::createAdditionalSwapChain(const PresentParameters& params) {
  if (validatePresentParameters(params, extendedDevice_) != D3D_OK) {
    return {};
  }
  const auto normalized = normalizePresentParameters(adapter_, params);
  const u32 bbCount = std::clamp(normalized.backBufferCount, 1u, 3u);
  const bool bbLockable = (normalized.flags & kPresentFlagLockableBackBuffer) != 0u;
  const bool bbDiscardable = normalized.multiSampleType != MultiSampleType::None && !bbLockable;
  std::vector<std::shared_ptr<Surface>> backBuffers;
  backBuffers.reserve(bbCount);
  for (u32 i = 0u; i < bbCount; ++i) {
    backBuffers.push_back(createSurface(
        {std::max(1u, normalized.backBufferWidth), std::max(1u, normalized.backBufferHeight),
         normalized.backBufferFormat, Pool::Default, UsageRenderTarget, true, false,
         normalized.multiSampleType, bbDiscardable, bbLockable, false}));
  }
  std::shared_ptr<Surface> depth;
  if (normalized.enableAutoDepthStencil) {
    const bool dsLockable = isLockableDepthFormat(normalized.autoDepthStencilFormat);
    const bool dsDiscardable =
        (normalized.flags & kPresentFlagDiscardDepthStencil) != 0u && !dsLockable;
    depth = createSurface(
        {std::max(1u, normalized.backBufferWidth), std::max(1u, normalized.backBufferHeight),
         normalized.autoDepthStencilFormat, Pool::Default, UsageDepthStencil, false, true,
         normalized.multiSampleType, dsDiscardable, dsLockable, false});
  }
  auto swapChain = std::make_shared<SwapChain>(shared_from_this(), Handle{nextHandle_++},
                                               normalized, std::move(backBuffers), depth);
  {
    std::lock_guard lock(resourceRegistryMutex_);
    std::erase_if(additionalSwapChains_,
                  [](const std::weak_ptr<SwapChain>& entry) { return entry.expired(); });
    additionalSwapChains_.emplace_back(swapChain);
  }
  return swapChain;
}

void Device::initializeDefaultSwapChain() {
  {
    std::lock_guard lock(resourceRegistryMutex_);
    if (!swapChains_.empty()) {
      return;
    }
  }
  const u32 width = std::max(1u, presentParameters_.backBufferWidth);
  const u32 height = std::max(1u, presentParameters_.backBufferHeight);
  const u32 bbCount = std::clamp(presentParameters_.backBufferCount, 1u, 3u);
  const bool bbLockable = (presentParameters_.flags & kPresentFlagLockableBackBuffer) != 0u;
  const bool bbDiscardable =
      presentParameters_.multiSampleType != MultiSampleType::None && !bbLockable;
  std::vector<std::shared_ptr<Surface>> backBuffers;
  backBuffers.reserve(bbCount);
  for (u32 i = 0u; i < bbCount; ++i) {
    backBuffers.push_back(createSurface(
        {width, height, presentParameters_.backBufferFormat, Pool::Default, UsageRenderTarget, true,
         false, presentParameters_.multiSampleType, bbDiscardable, bbLockable, false}));
  }
  std::shared_ptr<Surface> depth;
  if (presentParameters_.enableAutoDepthStencil) {
    const bool dsLockable = isLockableDepthFormat(presentParameters_.autoDepthStencilFormat);
    const bool dsDiscardable =
        (presentParameters_.flags & kPresentFlagDiscardDepthStencil) != 0u && !dsLockable;
    depth = createSurface({width, height, presentParameters_.autoDepthStencilFormat, Pool::Default,
                           UsageDepthStencil, false, true, presentParameters_.multiSampleType,
                           dsDiscardable, dsLockable, false});
  }
  std::lock_guard lock(resourceRegistryMutex_);
  if (swapChains_.empty()) {
    swapChains_.push_back(std::make_shared<SwapChain>(shared_from_this(), Handle{nextHandle_++},
                                                      presentParameters_, std::move(backBuffers),
                                                      depth));
  }
}

size_t Device::swapChainCount() const noexcept {
  std::lock_guard lock(resourceRegistryMutex_);
  size_t count = swapChains_.size();
  for (const auto& weak : additionalSwapChains_) {
    if (!weak.expired()) ++count;
  }
  return count;
}

std::shared_ptr<SwapChain> Device::swapChain(size_t index) const {
  std::lock_guard lock(resourceRegistryMutex_);
  if (index < swapChains_.size()) {
    return swapChains_[index];
  }
  size_t remaining = index - swapChains_.size();
  for (const auto& weak : additionalSwapChains_) {
    if (auto sc = weak.lock()) {
      if (remaining == 0u) return sc;
      --remaining;
    }
  }
  return {};
}

HResult Device::issueDirectWireQuery(const std::shared_ptr<Query>& value, bool begin,
                                     u64 chunkSeqId, bool& scopeChanged,
                                     query::OcclusionScopeRef& scope) {
  scopeChanged = false;
  if (!value || !upperDevice_ || !chunkSeqId ||
      value->issueOrdinal_ == std::numeric_limits<u64>::max())
    return D3DERR_INVALIDCALL;
  if (value->type() == QueryType::Occlusion) {
    auto result = value->occlusionResult_;
    if (begin || !result || result->epoch != queryDeviceEpoch_)
      result = std::make_shared<query::OcclusionResult>(value->identity_, value->issueOrdinal_ + 1,
                                                        queryDeviceEpoch_);
    bool needNewScope = begin;
    if (!begin && activeGpuOcclusionScope_) {
      for (std::size_t i = 0; i < activeGpuOcclusionScope_->count; ++i) {
        const auto& r = activeGpuOcclusionScope_->results[i];
        if (r != value->occlusionResult_ && !r->abandoned.load(std::memory_order_acquire)) {
          needNewScope = true;
          break;
        }
      }
    }
    if (needNewScope) {
      auto next = std::make_shared<query::OcclusionScope>();
      if (activeGpuOcclusionScope_) {
        for (std::size_t i = 0; i < activeGpuOcclusionScope_->count; ++i) {
          const auto& existing = activeGpuOcclusionScope_->results[i];
          if (existing != value->occlusionResult_ &&
              !existing->abandoned.load(std::memory_order_acquire))
            next->results[next->count++] = existing;
        }
      }
      if (begin) {
        if (next->count == query::OcclusionScope::capacity) return E_OUTOFMEMORY;
        next->results[next->count++] = result;
      }
      activeGpuOcclusionScope_ = next->count ? next : nullptr;
    } else {
      activeGpuOcclusionScope_.reset();
    }
    value->occlusionResult_ = std::move(result);
    scope = activeGpuOcclusionScope_;
    scopeChanged = true;
  }
  if (begin)
    value->begin(chunkSeqId);
  else
    value->end(chunkSeqId);
  value->issueDeviceEpoch_ = queryDeviceEpoch_;
  if (!begin) {
    value->backendFence_ = {upperDevice_->queue().queryQueueIdentity(), chunkSeqId};
    if (value->type() == QueryType::Timestamp) value->resolve(chunkSeqId);
  }
  return D3D_OK;
}

HResult Device::getQueryData(const std::shared_ptr<Query>& query, void* output, size_t size,
                             u32 flags) {
  if (!query) {
    return D3DERR_INVALIDCALL;
  }
  const auto poll = [&]() -> HResult {
    if (upperDevice_ &&
        (upperDevice_->usesAsyncQueryFences() ||
         (query->type() == QueryType::Occlusion && upperDevice_->usesMetalOcclusion()))) {
      if (deviceLost_ || query->failedIssue_ ||
          (query->issueOrdinal_ && query->issueDeviceEpoch_ != queryDeviceEpoch_))
        return D3DERR_DEVICELOST;
      // Frequency/disjoint/vcache have no per-END GPU data in the existing provider.
      const bool constant = query->type() == QueryType::TimestampFreq ||
                            query->type() == QueryType::TimestampDisjoint ||
                            query->type() == QueryType::VCache;
      if (!constant && query->issueOrdinal_) {
        if (query->active_) return S_FALSE;
        switch (upperDevice_->pollQueryFence(query->backendFence_,
                                             (flags & QUERY_GETDATA_FLUSH) != 0)) {
          case query::Poll::Pending:
            return S_FALSE;
          case query::Poll::Invalid:
          case query::Poll::Failed:
            return D3DERR_DEVICELOST;
          case query::Poll::Complete:
            break;
        }
        if (query->occlusionResult_) {
          if (!query->occlusionResult_->readableAfterFence()) return D3DERR_DEVICELOST;
          query->resolve(query->occlusionResult_->samples.load(std::memory_order_acquire));
        } else if (query->timestampResult_ &&
                   query->timestampResult_->ready.load(std::memory_order_acquire)) {
          if (query->timestampResult_->failed.load(std::memory_order_acquire)) {
            return D3DERR_DEVICELOST;
          }
          query->resolve(query->timestampResult_->timestampNs.load(std::memory_order_acquire));
        }
      }
      // The backend receipt proved THIS issue complete. Do not advance the
      // unrelated core cursor, and never use Present's synthetic core progress
      // to resolve a GPU receipt. Existing result-byte formatting is unchanged.
      return query->getData(output, size, flags, query->issuedSequenceId_);
    }
    if ((flags & QUERY_GETDATA_FLUSH) != 0 && upperDevice_) {
      upperDevice_->flush();
      completeUpTo(submittedSequenceId_);
    }
    // Legacy fallback retains its synchronous completion contract.
    DXMT9_ASSERT(completedSequenceId_ <= submittedSequenceId_);
    return query->getData(output, size, flags, completedSequenceId_);
  };
  if (!querydiag::enabled()) return poll();
  const auto started = std::chrono::steady_clock::now();
  const auto result = poll();
  const auto elapsed = std::chrono::steady_clock::now() - started;
  querydiag::poll(
      *query, flags, result,
      static_cast<u64>(std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed).count()),
      upperDevice_ ? upperDevice_->queryProgress() : query::Progress{});
  return result;
}

void Device::completeUpTo(u64 sequenceId) {
  // TLA+: QuerySeqId / SeqIdMonotone
  // GPUComplete advances completedSeqId monotonically and keeps it bounded by
  // the submitted sequence cursor.
  DXMT9_ASSERT(sequenceId >= completedSequenceId_);
  completedSequenceId_ = std::max(completedSequenceId_, sequenceId);
  DXMT9_ASSERT(completedSequenceId_ <= submittedSequenceId_);
}

void Device::invalidateDefaultPoolResources() {
  std::lock_guard lock(resourceRegistryMutex_);
  auto invalidateWeak = [](auto& list) {
    list.erase(std::remove_if(list.begin(), list.end(),
                              [](const auto& weak) {
                                if (auto ptr = weak.lock()) {
                                  if (dxmt9::d3d9::generated::poolDefaultResetContribution(
                                          static_cast<std::uint32_t>(ptr->desc().pool),
                                          /*isImplicitContainerChild=*/false) != 0u) {
                                    ptr->invalidate();
                                  }
                                  return false;
                                }
                                return true;
                              }),
               list.end());
  };
  invalidateWeak(buffers_);
  invalidateWeak(textures_);
  invalidateWeak(surfaces_);
}

u32 Device::experimentCaptureRequestedCount() const {
  u32 count = experimentCapture_.frame != 0 ? 1u : 0u;
  count += static_cast<u32>(experimentCapture_.frames.size());
  if (experimentCapture_.rangeInterval != 0 &&
      experimentCapture_.rangeEnd >= experimentCapture_.rangeStart) {
    count += ((experimentCapture_.rangeEnd - experimentCapture_.rangeStart) /
              experimentCapture_.rangeInterval) +
             1u;
  }
  return count;
}

void Device::recordExperimentCaptureSkip(const std::string& capturePath, const char* reason) {
  ++experimentCapture_.droppedCount;
  const std::string sidecarPath = captureSkipPath(capturePath);
  if (!ensureParentDirectory(sidecarPath)) {
    return;
  }
  std::ofstream stream(sidecarPath, std::ios::out | std::ios::trunc);
  if (!stream) {
    return;
  }
  stream << "{\n"
         << "  \"schema\": \"dxmt9.render_capture.skip.v1\",\n"
         << "  \"frame_id\": " << presentCount_ << ",\n"
         << "  \"present_id\": " << presentCount_ << ",\n"
         << "  \"source\": \"internal_dump\",\n"
         << "  \"reason\": \"" << jsonEscape(reason) << "\",\n"
         << "  \"counters\": {\n"
         << "    \"present_count\": " << presentCount_ << ",\n"
         << "    \"requested_count\": " << experimentCaptureRequestedCount() << ",\n"
         << "    \"captured_count\": " << experimentCapture_.capturedCount << ",\n"
         << "    \"dropped_count\": " << experimentCapture_.droppedCount << "\n"
         << "  }\n"
         << "}\n";
}

void Device::maybeCaptureExperimentFrame() {
  const bool singleRequested = experimentCapture_.frame != 0 && !experimentCapture_.path.empty() &&
                               !experimentCapture_.captured &&
                               presentCount_ >= experimentCapture_.frame;
  const bool listRequested =
      !experimentCapture_.dir.empty() && frameInList(experimentCapture_.frames, presentCount_);
  const bool rangeRequested =
      !experimentCapture_.dir.empty() &&
      frameInRange(presentCount_, experimentCapture_.rangeStart, experimentCapture_.rangeEnd,
                   experimentCapture_.rangeInterval);
  if (!singleRequested && !listRequested && !rangeRequested) {
    return;
  }
  const std::string capturePath = singleRequested
                                      ? experimentCapture_.path
                                      : captureFramePath(experimentCapture_.dir, presentCount_);
  const bool trace = detail::renderTraceEnabled();
  if (trace) {
    detail::emitRenderTrace("capture frame=%u path=%s begin", presentCount_, capturePath.c_str());
  }
  if (!ensureParentDirectory(capturePath)) {
    if (trace) {
      detail::emitRenderTrace("capture frame=%u aborted: mkdir failed path=%s", presentCount_,
                              capturePath.c_str());
    }
    recordExperimentCaptureSkip(capturePath, "artifact-write-failed");
    return;
  }
  auto chain = swapChain(0);
  if (!chain) {
    if (trace) {
      detail::emitRenderTrace("capture frame=%u aborted: no swap chain", presentCount_);
    }
    recordExperimentCaptureSkip(capturePath, "backbuffer-unavailable");
    return;
  }
  auto backBuffer = chain->backBuffer();
  if (!backBuffer || !backBuffer->valid()) {
    if (trace) {
      detail::emitRenderTrace("capture frame=%u aborted: invalid backbuffer", presentCount_);
    }
    recordExperimentCaptureSkip(capturePath, "backbuffer-unavailable");
    return;
  }
  const auto& desc = backBuffer->desc();
  const u32 bpp = bytesPerPixel(desc.format);
  if (bpp == 0) {
    if (trace) {
      detail::emitRenderTrace("capture frame=%u aborted: unsupported format=%u", presentCount_,
                              static_cast<unsigned>(desc.format));
    }
    recordExperimentCaptureSkip(capturePath, "backbuffer-unavailable");
    return;
  }
  auto scratch = createSurface({desc.width, desc.height, desc.format, Pool::Scratch, 0, false,
                                false, MultiSampleType::None});
  if (!scratch) {
    if (trace) {
      detail::emitRenderTrace("capture frame=%u aborted: scratch alloc failed", presentCount_);
    }
    recordExperimentCaptureSkip(capturePath, "backbuffer-unavailable");
    return;
  }
  const auto readbackHr = getRenderTargetData(backBuffer, scratch);
  if (readbackHr != D3D_OK) {
    if (trace) {
      detail::emitRenderTrace("capture frame=%u aborted: getRenderTargetData hr=0x%08x",
                              presentCount_, static_cast<unsigned>(readbackHr));
    }
    recordExperimentCaptureSkip(capturePath, "backbuffer-unavailable");
    return;
  }
  auto region = scratch->lockRect(nullptr, 0);
  if (!region.data) {
    if (trace) {
      detail::emitRenderTrace("capture frame=%u aborted: lockRect failed", presentCount_);
    }
    recordExperimentCaptureSkip(capturePath, "backbuffer-unavailable");
    return;
  }
  const size_t byteCount = static_cast<size_t>(region.pitch) * desc.height;
  const bool wrote =
      writeBmpScreenshot(capturePath, desc.format, desc.width, desc.height, region.pitch,
                         std::span<const u8>(static_cast<const u8*>(region.data), byteCount));
  scratch->unlockRect();
  if (wrote) {
    if (singleRequested) {
      experimentCapture_.captured = true;
    }
    ++experimentCapture_.capturedCount;
    if (trace) {
      detail::emitRenderTrace("capture frame=%u wrote=%s", presentCount_, capturePath.c_str());
    }
  } else {
    if (trace) {
      detail::emitRenderTrace("capture frame=%u aborted: writeBmp failed", presentCount_);
    }
    recordExperimentCaptureSkip(capturePath, "artifact-write-failed");
  }
}

}  // namespace dxmt9::core
