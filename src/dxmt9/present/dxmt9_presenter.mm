#import <CoreGraphics/CoreGraphics.h>
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <QuartzCore/CAMetalLayer.h>
#import <dispatch/dispatch.h>

#include "dxmt9_presenter.hpp"
#include "dxmt9/assert.hpp"
#include "metal_base/dxmt9_metal_direct.hpp"
#include "metal_base/dxmt9_metal_labels.hpp"
#include "perf/dxmt9_perf_counters.hpp"
#include "pipeline/dxmt9_pipeline_cache.hpp"
#include "perf/dxmt9_queue.hpp"
#include "tracing/dxmt9_trace_bindings.hpp"
#include "dxmt9/wsi_surface_protocol.hpp"
#include "config/config.hpp"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <sstream>

namespace dxmt9 {

namespace {

void setLayerPropsOnMain(obj_handle_t layer, const WMTLayerProps& props,
                         uint32_t maxDrawableCount) {
  if (!layer) {
    return;
  }
  auto apply = ^{
    CAMetalLayer* metalLayer = (CAMetalLayer*)layer;
    metalLayer.device = (id<MTLDevice>)props.device;
    metalLayer.opaque = props.opaque;
    metalLayer.framebufferOnly = props.framebuffer_only;
    metalLayer.contentsScale = props.contents_scale;
    metalLayer.displaySyncEnabled = props.display_sync_enabled;
    metalLayer.drawableSize = CGSizeMake(props.drawable_width, props.drawable_height);
    metalLayer.pixelFormat = (MTLPixelFormat)props.pixel_format;
    if ([metalLayer respondsToSelector:@selector(setMaximumDrawableCount:)]) {
      metalLayer.maximumDrawableCount = maxDrawableCount;
    }
  };
  if ([NSThread isMainThread]) {
    apply();
  } else {
    dispatch_sync(dispatch_get_main_queue(), apply);
  }
}

bool envFlagSet(const char* env) {
  return env && env[0] != '\0' && std::strcmp(env, "0") != 0;
}

bool layerDisplaySyncEnabled() {
  static const bool value = util::getenvFlag("DXMT9_LAYER_DISPLAY_SYNC");
  return value;
}

// DXMT9_DISABLE_VSYNC=1 forces every present to use
// minimumPresentDuration=0 and CAMetalLayer.displaySyncEnabled=false,
// regardless of the D3D9 PresentationInterval the app requested. This is
// the production-side counterpart to setting D3D9 PresentationInterval=
// IMMEDIATE per-swapchain — a runtime override for benchmarking, perf
// triage, or user-controlled "vsync off" without modifying the D3D9 app.
// Default off. Set to "1" / "yes" / non-empty non-"0" to enable.
bool disableVsyncEnv() {
  static const bool value = util::getenvFlag("DXMT9_DISABLE_VSYNC");
  return value;
}

double queryMainDisplayRefreshHz() noexcept {
  CGDisplayModeRef mode = CGDisplayCopyDisplayMode(CGMainDisplayID());
  if (!mode) {
    return 60.0;
  }
  const double hz = CGDisplayModeGetRefreshRate(mode);
  CGDisplayModeRelease(mode);
  return (hz >= 24.0 && hz <= 480.0) ? hz : 60.0;
}

double presentRefreshHz() {
  static const double value = [] {
    const std::string env = util::getenvString("DXMT9_PRESENT_REFRESH_HZ");
    if (env.empty()) {
      return queryMainDisplayRefreshHz();
    }
    char* end = nullptr;
    const double parsed = std::strtod(env.c_str(), &end);
    return end != env.c_str() && parsed > 0.0 ? parsed : queryMainDisplayRefreshHz();
  }();
  return value;
}

double minimumPresentDuration(core::PresentInterval interval) {
  switch (interval) {
    case core::PresentInterval::Two:
      return 2.0 / presentRefreshHz();
    case core::PresentInterval::Default:
      return 1.0 / presentRefreshHz();
    case core::PresentInterval::Immediate:
      return 0.0;
  }
  return 0.0;
}

bool sameLayerProps(const WMTLayerProps& a, const WMTLayerProps& b) {
  return a.device == b.device && a.contents_scale == b.contents_scale &&
         a.drawable_width == b.drawable_width && a.drawable_height == b.drawable_height &&
         a.opaque == b.opaque && a.display_sync_enabled == b.display_sync_enabled &&
         a.framebuffer_only == b.framebuffer_only && a.pixel_format == b.pixel_format;
}

}  // namespace

AcquirePolicy resolveAcquirePolicy(const char* asyncEnv, const char* onSubmitEnv,
                                   const char* preAcquireEnv) {
  // Priority order: Async > SyncOnSubmit > PreAcquire > Sync (default).
  // Keep Sync as default because background PreAcquire can deadlock Wine's
  // CAMetalLayer drawable acquisition during window/loading-screen setup.
  if (envFlagSet(asyncEnv)) {
    return AcquirePolicy::Async;
  }
  if (envFlagSet(onSubmitEnv)) {
    return AcquirePolicy::SyncOnSubmit;
  }
  if (envFlagSet(preAcquireEnv)) {
    return AcquirePolicy::PreAcquire;
  }
  return AcquirePolicy::Sync;
}

AcquirePolicy resolveAcquirePolicyFromEnv() {
  static const AcquirePolicy value = [] {
    const auto asyncAcquire = util::getenvOptionalString("DXMT9_PRESENT_ASYNC_ACQUIRE");
    const auto acquireOnSubmit = util::getenvOptionalString("DXMT9_PRESENT_ACQUIRE_ON_SUBMIT");
    const auto preacquire = util::getenvOptionalString("DXMT9_PRESENT_PREACQUIRE");
    return resolveAcquirePolicy(asyncAcquire ? asyncAcquire->c_str() : nullptr,
                                acquireOnSubmit ? acquireOnSubmit->c_str() : nullptr,
                                preacquire ? preacquire->c_str() : nullptr);
  }();
  return value;
}

namespace {
// DXMT9_PRESENT_BOUNDARY_PRESENT_COMPLETION historically defaulted to
// true: when the env var was unset the boundary waited on
// presentCompletedSeqId_. Treat a null / empty string as "set" while
// keeping a literal "0" as the explicit opt-out.
bool presentCompletionEnvDefaultOn(const char* env) {
  if (env == nullptr) {
    return true;
  }
  if (env[0] == '\0') {
    return true;
  }
  return std::strcmp(env, "0") != 0;
}

bool layerFramebufferOnlyEnabled() noexcept {
  // Affects only the CAMetalLayer drawable; the D3D9 backbuffer remains a
  // separate texture so D3D9 Lock()/GetRenderTargetData() stay unaffected while
  // enabling Apple's direct-display / tile-only fast path and avoiding
  // WindowServer GPU compositing. Set `DXMT9_LAYER_FRAMEBUFFER_ONLY=0` to opt
  // out.
  static const bool enabled = util::getenvFlagDefault("DXMT9_LAYER_FRAMEBUFFER_ONLY", true);
  return enabled;
}
}  // namespace

BoundaryPolicy resolveBoundaryPolicy(const char* disableEnv, const char* deferredEnv,
                                     const char* presentCompletionEnv, const char* completionEnv,
                                     const char* afterAcquireEnv) {
  // Priority order — see BoundaryPolicy doc-comment. Disabled
  // short-circuits the whole boundary, so it is consulted first. The
  // deferred branch keeps the same present-completion target but moves
  // the wait to the next Present, so it must outrank the historical
  // default-on PresentCompletion branch.
  if (envFlagSet(disableEnv)) {
    return BoundaryPolicy::Disabled;
  }
  if (envFlagSet(deferredEnv)) {
    return BoundaryPolicy::DeferredPresentCompletion;
  }
  // The default-on PresentCompletion branch matches the historical
  // `if (!env) return true;` behavior of the legacy lambda; an
  // explicit "0" demotes us to the Completion / AfterAcquire /
  // Default chain.
  if (presentCompletionEnvDefaultOn(presentCompletionEnv)) {
    return BoundaryPolicy::PresentCompletion;
  }
  if (envFlagSet(completionEnv)) {
    return BoundaryPolicy::Completion;
  }
  if (envFlagSet(afterAcquireEnv)) {
    return BoundaryPolicy::AfterAcquire;
  }
  return BoundaryPolicy::Default;
}

BoundaryPolicy resolveBoundaryPolicyFromEnv() {
  static const BoundaryPolicy value = [] {
    const auto disableEnv = util::getenvOptionalString("DXMT9_DISABLE_PRESENT_BOUNDARY");
    const auto deferredEnv = util::getenvOptionalString("DXMT9_PRESENT_BOUNDARY_DEFERRED");
    const auto presentCompletionEnv =
        util::getenvOptionalString("DXMT9_PRESENT_BOUNDARY_PRESENT_COMPLETION");
    const auto completionEnv = util::getenvOptionalString("DXMT9_PRESENT_BOUNDARY_COMPLETION");
    const auto afterAcquireEnv = util::getenvOptionalString("DXMT9_PRESENT_BOUNDARY_AFTER_ACQUIRE");
    return resolveBoundaryPolicy(disableEnv ? disableEnv->c_str() : nullptr,
                                 deferredEnv ? deferredEnv->c_str() : nullptr,
                                 presentCompletionEnv ? presentCompletionEnv->c_str() : nullptr,
                                 completionEnv ? completionEnv->c_str() : nullptr,
                                 afterAcquireEnv ? afterAcquireEnv->c_str() : nullptr);
  }();
  return value;
}

bool resolveDisableVsync(const char* env) {
  return env != nullptr && env[0] != '\0' && env[0] != '0';
}

void PresentDrawableToken::complete(WMT::Reference<WMT::MetalDrawable> drawable) {
  {
    std::lock_guard lock(mutex_);
    // TLA+: DrawableToken!NoDoubleComplete / FulfilledMonotonic.
    const bool mayFulfill = detail::drawableTokenMayFulfill(ready_);
    DXMT9_ASSERT(mayFulfill);
    if (!mayFulfill) {
      return;
    }
    drawable_ = std::move(drawable);
    ready_ = true;
  }
  cv_.notify_all();
}

void PresentDrawableToken::fail() {
  {
    std::lock_guard lock(mutex_);
    // TLA+: DrawableToken!NoDoubleComplete / FulfilledMonotonic.
    const bool mayFulfill = detail::drawableTokenMayFulfill(ready_);
    DXMT9_ASSERT(mayFulfill);
    if (!mayFulfill) {
      return;
    }
    drawable_ = nullptr;
    ready_ = true;
  }
  cv_.notify_all();
}

WMT::MetalDrawable PresentDrawableToken::waitDrawable() {
  std::unique_lock lock(mutex_);
  cv_.wait(lock, [this] { return ready_; });
  return WMT::MetalDrawable{drawable_.handle};
}

PresentOutputTarget OffscreenPresentOutput::acquire(std::uint64_t) noexcept {
  return target_;
}

void OffscreenPresentOutput::schedule(std::uint64_t) noexcept {
  scheduledCount_.fetch_add(1u, std::memory_order_release);
}

bool Presenter::reservePresentMirror(PresentOutputTarget target,
                                     std::shared_ptr<PresentMirrorTicket> ticket) noexcept {
  if (!target.texture || target.width == 0u || target.height == 0u || !ticket) {
    return false;
  }
  std::lock_guard lock(mirrorMutex_);
  if (mirror_) {
    return false;
  }
  mirror_ = ReservedPresentMirror{.target = target, .ticket = std::move(ticket)};
  hasPendingMirror_.store(true, std::memory_order_release);
  return true;
}

void Presenter::cancelPresentMirror(const std::shared_ptr<PresentMirrorTicket>& ticket) noexcept {
  std::lock_guard lock(mirrorMutex_);
  if (mirror_ && mirror_->ticket == ticket) {
    mirror_->ticket->cancel();
    mirror_.reset();
    hasPendingMirror_.store(false, std::memory_order_release);
  } else if (ticket) {
    ticket->cancel();
  }
}

bool Presenter::takePresentMirror(PresentOutputTarget& target,
                                  std::shared_ptr<PresentMirrorTicket>& ticket) noexcept {
  if (!hasPendingMirror_.load(std::memory_order_acquire)) {
    return false;
  }
  std::lock_guard lock(mirrorMutex_);
  if (!mirror_) {
    hasPendingMirror_.store(false, std::memory_order_release);
    return false;
  }
  target = mirror_->target;
  ticket = std::move(mirror_->ticket);
  mirror_.reset();
  hasPendingMirror_.store(false, std::memory_order_release);
  return true;
}

Presenter::Presenter(WMT::Device device, uint64_t hwnd, uint32_t protocol, uint64_t layerToken,
                     WMT::Reference<WMT::Archive>* archive, const std::string* archivePath)
    : device_(device),
      hwnd_(hwnd),
      acquisition_(protocol == static_cast<uint32_t>(wsi::SurfaceProtocol::ExtEscapeV1)
                       ? presentimpl::borrowLayerForHwnd(hwnd, layerToken, 0ull)
                   : protocol == static_cast<uint32_t>(wsi::SurfaceProtocol::LegacyMacdrvSymbols)
                       ? presentimpl::acquireLegacyLayerForHwnd(hwnd, 0ull)
                       : presentimpl::LayerAcquisition{}),
      layer_(acquisition_.layerHandle()),
      policy_(resolveAcquirePolicyFromEnv()),
      archive_(archive),
      archivePath_(archivePath) {
  if (tracing::session_configured()) tracing::register_owner(this);
}

Presenter::Presenter(WMT::Device device, std::shared_ptr<PresentOutput> output,
                     WMT::Reference<WMT::Archive>* archive, const std::string* archivePath)
    : device_(device),
      output_(std::move(output)),
      policy_(AcquirePolicy::Sync),
      archive_(archive),
      archivePath_(archivePath) {
  if (tracing::session_configured()) tracing::register_owner(this);
}

Presenter::~Presenter() {
  if (reusablePresentPassDesc4_) {
    reusablePresentPassDesc4_.reset();
  }
  {
    std::lock_guard lock(mirrorMutex_);
    if (mirror_ && mirror_->ticket) {
      mirror_->ticket->cancel();
    }
    mirror_.reset();
  }
  if (policy_ == AcquirePolicy::PreAcquire || preAcquireThread_.joinable()) {
    {
      std::lock_guard lock(preAcquireMutex_);
      preAcquireStop_ = true;
      preAcquireRequested_ = false;
      ++preAcquireGeneration_;
    }
    preAcquireCv_.notify_all();
    if (preAcquireThread_.joinable()) {
      preAcquireThread_.join();
    }
    discardPrefetchedDrawable();
  }
  presentimpl::releaseLayerAcquisition(acquisition_);
  layer_ = WMT::MetalLayer{};
  tracing::unregister_owner(this);
}

std::shared_future<WMT::Reference<WMT::RenderPipelineState>>& Presenter::pipelineFor(
    bool opaqueAlpha, bool applyGamma) {
  auto& slot = applyGamma ? (opaqueAlpha ? pipelineGammaOpaque_ : pipelineGammaAlpha_)
                          : (opaqueAlpha ? pipelineOpaque_ : pipelineAlpha_);
  if (!slot.valid()) {
    slot = applyGamma
               ? pipeline::buildGammaApplyPresentPipeline(WMT::Reference<WMT::Device>{device_},
                                                          opaqueAlpha, archive_, archivePath_)
               : pipeline::buildPresentPipeline(WMT::Reference<WMT::Device>{device_}, opaqueAlpha,
                                                archive_, archivePath_);
  }
  return slot;
}

WMT::RenderPipelineState Presenter::resolvePipeline(bool opaqueAlpha, bool applyGamma) {
  const std::size_t idx = (applyGamma ? 2u : 0u) | (opaqueAlpha ? 1u : 0u);
  if (resolvedPipelines_[idx]) {
    return WMT::RenderPipelineState{resolvedPipelines_[idx].handle};
  }
  auto& fut = pipelineFor(opaqueAlpha, applyGamma);
  auto built = fut.get();
  if (built) {
    resolvedPipelines_[idx] = std::move(built);
    return WMT::RenderPipelineState{resolvedPipelines_[idx].handle};
  }
  return {};
}

void Presenter::configureLayer(const AcquireParams& params) {
  WMTLayerProps props{};
  props.device = device_.handle;
  props.pixel_format = WMTPixelFormatBGRA8Unorm;
  props.opaque = true;
  props.framebuffer_only = layerFramebufferOnlyEnabled();
  props.drawable_width = std::max(1u, params.width);
  props.drawable_height = std::max(1u, params.height);
  // Match upstream dxmt: keep CAMetalLayer out of present pacing by
  // default, and let the D3D9/queue layer own latency boundaries.
  // DXMT9_DISABLE_VSYNC=1 forces the layer path off independently of the
  // env-var that controls the layer-side opt-in.
  props.display_sync_enabled =
      !disableVsyncEnv() && layerDisplaySyncEnabled() && params.displaySyncEnabled;
  props.contents_scale = params.contentsScale;
  const auto maxDrawableCount = std::clamp<uint32_t>(params.maxDrawableCount, 1u, 3u);
  if (!cachedLayerPropsValid_ || !sameLayerProps(cachedLayerProps_, props) ||
      cachedMaxDrawableCount_ != maxDrawableCount) {
    if (policy_ == AcquirePolicy::PreAcquire) {
      discardPrefetchedDrawable();
    }
    const auto propsStarted = std::chrono::steady_clock::now();
    setLayerPropsOnMain(layer_.handle, props, maxDrawableCount);
    const auto propsElapsed = std::chrono::steady_clock::now() - propsStarted;
    perf::countPresentSetPropsWait(static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(propsElapsed).count()));
    cachedLayerProps_ = props;
    cachedMaxDrawableCount_ = maxDrawableCount;
    cachedLayerPropsValid_ = true;
  }
}

WMT::Reference<WMT::MetalDrawable> Presenter::takeOrWaitForPrefetchedDrawable() {
  if (policy_ != AcquirePolicy::PreAcquire) {
    return {};
  }
  std::unique_lock lock(preAcquireMutex_);
  if (!prefetchedDrawable_ && preAcquireInFlight_) {
    tracing::TraceScope waitScope{};
    if (tracing::enabled()) {
      waitScope = tracing::TraceScope(
          static_cast<std::uint8_t>(tracing::Category::Wait),
          static_cast<std::uint16_t>(tracing::EventId::PresentPreAcquireWaitBegin),
          static_cast<std::uint16_t>(tracing::EventId::PresentPreAcquireWaitEnd), 0u,
          preAcquireSeqId_, tracing::owner_id(this));
    }
    preAcquireCv_.wait(
        lock, [this] { return preAcquireStop_ || prefetchedDrawable_ || !preAcquireInFlight_; });
  }
  WMT::Reference<WMT::MetalDrawable> drawable = std::move(prefetchedDrawable_);
  return drawable;
}

void Presenter::discardPrefetchedDrawable() {
  if (policy_ != AcquirePolicy::PreAcquire) {
    return;
  }
  std::lock_guard lock(preAcquireMutex_);
  prefetchedDrawable_ = nullptr;
  ++preAcquireGeneration_;
}

void Presenter::preAcquireNextDrawable(uint64_t seqId) {
  if (policy_ != AcquirePolicy::PreAcquire || !layer_) {
    return;
  }
  {
    std::lock_guard lock(preAcquireMutex_);
    if (prefetchedDrawable_ || preAcquireRequested_ || preAcquireInFlight_ || preAcquireStop_) {
      return;
    }
    if (!preAcquireThread_.joinable()) {
      preAcquireThread_ = std::thread([this] { runPreAcquireLoop(); });
    }
    preAcquireSeqId_ = seqId;
    preAcquireRequested_ = true;
    perf::countPresentPreAcquireRequest();
  }
  preAcquireCv_.notify_one();
}

void Presenter::runPreAcquireLoop() {
  while (true) {
    uint64_t seqId = 0;
    uint64_t generation = 0;
    {
      std::unique_lock lock(preAcquireMutex_);
      preAcquireCv_.wait(lock, [this] { return preAcquireStop_ || preAcquireRequested_; });
      if (preAcquireStop_) {
        return;
      }
      seqId = preAcquireSeqId_;
      generation = preAcquireGeneration_;
      preAcquireRequested_ = false;
      preAcquireInFlight_ = true;
    }

    presentimpl::traceEvent("preAcquire.begin", seqId, hwnd_);
    const auto acquireStarted = std::chrono::steady_clock::now();
    WMT::Reference<WMT::MetalDrawable> drawable{};
    @autoreleasepool {
      tracing::TraceScope waitScope{};
      if (tracing::enabled()) {
        waitScope =
            tracing::TraceScope(static_cast<std::uint8_t>(tracing::Category::Wait),
                                static_cast<std::uint16_t>(tracing::EventId::DrawableWaitBegin),
                                static_cast<std::uint16_t>(tracing::EventId::DrawableWaitEnd), 0u,
                                seqId, tracing::owner_id(this));
      }
      drawable = metal_direct::adoptAutoreleasedRetained<WMT::MetalDrawable>(
          [metal_direct::mtlLayer(layer_) nextDrawable]);
    }
    const auto acquireElapsed = std::chrono::steady_clock::now() - acquireStarted;
    perf::countPresentPreAcquireWait(static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(acquireElapsed).count()));
    if (!drawable) {
      presentimpl::traceEvent("preAcquire.nil", seqId, hwnd_);
    } else {
      std::lock_guard lock(preAcquireMutex_);
      if (!preAcquireStop_ && generation == preAcquireGeneration_ && !prefetchedDrawable_) {
        prefetchedDrawable_ = std::move(drawable);
        presentimpl::traceEvent("preAcquire.ok", seqId, hwnd_);
      }
    }

    {
      std::lock_guard lock(preAcquireMutex_);
      preAcquireInFlight_ = false;
    }
    preAcquireCv_.notify_all();
  }
}

Presenter::EncodeResult Presenter::encodeCommandsMetal4(metal4::Metal4ActiveRecording& rec,
                                                        metal4::Metal4LayerResidencyTarget& m4ctx,
                                                        const EncodeParams& params,
                                                        const Metal4PresentSync& sync,
                                                        const UploadBytesFn& uploadBytes,
                                                        Metal4PresentOutput& outPresent) {
  outPresent = {};
  EncodeResult result{};
  if ((!layer_ && !output_) || !rec.valid()) {
    return result;
  }

  if (@available(macOS 26.0, *)) {
    const AcquireParams acquireParams{
        .width = params.width,
        .height = params.height,
        .displaySyncEnabled = params.displaySyncEnabled,
        .contentsScale = params.contentsScale,
        .maxDrawableCount = params.maxDrawableCount,
        .seqId = params.seqId,
    };
    if (!output_) {
      configureLayer(acquireParams);
      if (attachedMetal4Queue_ != m4ctx.queueHandle()) {
        m4ctx.ensureLayerResidencyAttached(layer_.handle);
        attachedMetal4Queue_ = m4ctx.queueHandle();
      }
    }

    const bool applyGamma = !params.gammaRampIsIdentity && params.gammaRamp != nullptr;
    const auto pipeline = resolvePipeline(params.opaqueAlpha, applyGamma);
    if (!pipeline) {
      presentimpl::traceEvent("pipeline.nil", params.seqId, hwnd_);
      return result;
    }

    if (!sampler_) {
      WMTSamplerInfo info{};
      info.min_filter = WMTSamplerMinMagFilterLinear;
      info.mag_filter = WMTSamplerMinMagFilterLinear;
      info.mip_filter = WMTSamplerMipFilterNotMipmapped;
      info.s_address_mode = WMTSamplerAddressModeClampToEdge;
      info.t_address_mode = WMTSamplerAddressModeClampToEdge;
      info.r_address_mode = WMTSamplerAddressModeClampToEdge;
      info.max_anisotroy = 1;
      info.compare_function = WMTCompareFunctionNever;
      info.lod_max_clamp = 1e9f;
      info.normalized_coords = true;
      info.support_argument_buffers = true;
      sampler_ = metal_direct::newSamplerStateDirect(device_, info);
    }

    presentimpl::traceEvent("nextDrawable.begin", params.seqId, hwnd_);
    const auto acquireStarted = std::chrono::steady_clock::now();
    WMT::MetalDrawable drawable{};
    PresentOutputTarget outputTarget{};
    if (output_) {
      tracing::TraceScope waitScope{};
      if (tracing::enabled()) {
        waitScope = tracing::TraceScope(
            static_cast<std::uint8_t>(tracing::Category::Wait),
            static_cast<std::uint16_t>(tracing::EventId::OffscreenAcquireWaitBegin),
            static_cast<std::uint16_t>(tracing::EventId::OffscreenAcquireWaitEnd), 0u, params.seqId,
            tracing::owner_id(this));
      }
      outputTarget = output_->acquire(params.seqId);
      if (!outputTarget.texture) {
        presentimpl::traceEvent("presentOutput.nil", params.seqId, hwnd_);
        return result;
      }
      result.acquired = true;
    } else if (params.drawableToken) {
      const auto tokenWaitStarted = std::chrono::steady_clock::now();
      tracing::TraceScope waitScope{};
      if (tracing::enabled()) {
        waitScope =
            tracing::TraceScope(static_cast<std::uint8_t>(tracing::Category::Wait),
                                static_cast<std::uint16_t>(tracing::EventId::PresentTokenWaitBegin),
                                static_cast<std::uint16_t>(tracing::EventId::PresentTokenWaitEnd),
                                0u, params.seqId, tracing::owner_id(this));
      }
      drawable = params.drawableToken->waitDrawable();
      const auto tokenWaitElapsed = std::chrono::steady_clock::now() - tokenWaitStarted;
      perf::countPresentTokenWait(static_cast<std::uint64_t>(
          std::chrono::duration_cast<std::chrono::nanoseconds>(tokenWaitElapsed).count()));
      if (!drawable) {
        presentimpl::traceEvent("nextDrawable.token-missing", params.seqId, hwnd_);
        return result;
      }
      result.acquired = true;
      presentimpl::traceEvent("nextDrawable.token", params.seqId, hwnd_);
    } else if (params.drawableTokenRequired) {
      perf::countPresentAcquireWait(0);
      presentimpl::traceEvent("nextDrawable.token-missing", params.seqId, hwnd_);
      return result;
    }
    auto prefetchedDrawable = WMT::Reference<WMT::MetalDrawable>{};
    if (!output_) {
      if (!drawable && policy_ == AcquirePolicy::PreAcquire) {
        prefetchedDrawable = takeOrWaitForPrefetchedDrawable();
      }
      if (!drawable && prefetchedDrawable) {
        perf::countPresentPreAcquireHit();
        drawable = WMT::MetalDrawable{prefetchedDrawable.handle};
      } else {
        if (!drawable && policy_ == AcquirePolicy::PreAcquire) {
          perf::countPresentPreAcquireMiss();
        }
        if (!drawable) {
          @autoreleasepool {
            tracing::TraceScope waitScope{};
            if (tracing::enabled()) {
              waitScope = tracing::TraceScope(
                  static_cast<std::uint8_t>(tracing::Category::Wait),
                  static_cast<std::uint16_t>(tracing::EventId::DrawableWaitBegin),
                  static_cast<std::uint16_t>(tracing::EventId::DrawableWaitEnd), 0u, params.seqId,
                  tracing::owner_id(this));
            }
            prefetchedDrawable = metal_direct::adoptAutoreleasedRetained<WMT::MetalDrawable>(
                [metal_direct::mtlLayer(layer_) nextDrawable]);
          }
          if (prefetchedDrawable) {
            drawable = WMT::MetalDrawable{prefetchedDrawable.handle};
          }
        }
      }
    }
    const auto acquireElapsed = std::chrono::steady_clock::now() - acquireStarted;
    if (!params.drawableToken) {
      perf::countPresentAcquireWait(static_cast<std::uint64_t>(
          std::chrono::duration_cast<std::chrono::nanoseconds>(acquireElapsed).count()));
    }
    if (!output_ && !drawable) {
      presentimpl::traceEvent("nextDrawable.nil", params.seqId, hwnd_);
      return result;
    }
    result.acquired = true;
    presentimpl::traceEvent("nextDrawable.ok", params.seqId, hwnd_);

    std::uint64_t gammaGpuAddr = 0;
    if (applyGamma && uploadBytes) {
      gammaGpuAddr = uploadBytes.invoke(params.gammaRamp, sizeof(core::GammaRamp));
      if (!gammaGpuAddr) {
        return result;
      }
    }

    @autoreleasepool {
      id<MTL4CommandBuffer> cb = metal_direct::objcCast<id<MTL4CommandBuffer>>(rec.commandBuffer);
      id<MTL4ArgumentTable> fsTable = metal_direct::objcCast<id<MTL4ArgumentTable>>(
          rec.auxFsTable ? rec.auxFsTable : rec.fsTable);
      id<CAMetalDrawable> mtlDrawableObj = drawable ? metal_direct::mtlDrawable(drawable) : nil;
      id<MTLTexture> drawableMtlTex =
          output_ ? metal_direct::mtlTexture(outputTarget.texture) : [mtlDrawableObj texture];
      const auto drawableWidth =
          output_ ? outputTarget.width : static_cast<std::uint64_t>([drawableMtlTex width]);
      const auto drawableHeight =
          output_ ? outputTarget.height : static_cast<std::uint64_t>([drawableMtlTex height]);
      const auto fallbackWidth = static_cast<std::uint64_t>(std::max<uint32_t>(1u, params.width));
      const auto fallbackHeight = static_cast<std::uint64_t>(std::max<uint32_t>(1u, params.height));
      const auto targetWidth = drawableWidth ? drawableWidth : fallbackWidth;
      const auto targetHeight = drawableHeight ? drawableHeight : fallbackHeight;

      bool encodedPrimary = false;
      bool syncConsumed = (!sync.needsBarrier && sync.fenceCount == 0u);
      id<MTLTexture> sourceMtlTex = metal_direct::mtlTexture(params.source);
      if (!output_ && !layerFramebufferOnlyEnabled() && !applyGamma && !params.opaqueAlpha &&
          sourceMtlTex && drawableMtlTex && [sourceMtlTex width] == targetWidth &&
          [sourceMtlTex height] == targetHeight &&
          [sourceMtlTex pixelFormat] == [drawableMtlTex pixelFormat]) {
        if (id<MTL4ComputeCommandEncoder> comp = [cb computeCommandEncoder]) {
          if (!syncConsumed) {
            for (std::uint8_t fi = 0u; fi < sync.fenceCount; ++fi) {
              if (sync.waitFences[fi]) {
                [comp waitForFence:metal_direct::objcCast<id<MTLFence>>(sync.waitFences[fi])
                    beforeEncoderStages:MTLStageBlit];
              }
            }
            if (sync.needsBarrier) {
              [comp barrierAfterQueueStages:(MTLStageFragment | MTLStageBlit)
                               beforeStages:MTLStageBlit
                          visibilityOptions:sync.needsDeviceVisibility ? MTL4VisibilityOptionDevice
                                                                       : MTL4VisibilityOptionNone];
            }
            syncConsumed = true;
          }
          [comp setLabel:@"PresentBlit4"];
          [comp copyFromTexture:sourceMtlTex
                    sourceSlice:0
                    sourceLevel:0
                   sourceOrigin:MTLOriginMake(0, 0, 0)
                     sourceSize:MTLSizeMake(targetWidth, targetHeight, 1)
                      toTexture:drawableMtlTex
               destinationSlice:0
               destinationLevel:0
              destinationOrigin:MTLOriginMake(0, 0, 0)];
          if (sync.updateFence) {
            [comp updateFence:metal_direct::objcCast<id<MTLFence>>(sync.updateFence)
                afterEncoderStages:MTLStageBlit];
            outPresent.fenceUpdated = true;
          }
          [comp endEncoding];
          encodedPrimary = true;
          outPresent.usedBlit = true;
        }
      }

      if (!encodedPrimary) {
        MTL4RenderPassDescriptor* desc =
            reusablePresentPassDesc4_
                ? metal_direct::objcGet<MTL4RenderPassDescriptor*>(reusablePresentPassDesc4_)
                : [[MTL4RenderPassDescriptor alloc] init];
        if (desc && !reusablePresentPassDesc4_) {
          reusablePresentPassDesc4_ =
              metal_direct::adoptRetainedObjC<metal_base::Mtl4RenderPassDescTag>(desc);
        }
        id<MTL4RenderCommandEncoder> enc = nil;
        if (desc) {
          MTLRenderPassColorAttachmentDescriptor* ca = desc.colorAttachments[0];
          ca.texture = drawableMtlTex;
          const auto loadAct = resolvePresentLoadAction(
              static_cast<bool>(output_),
              output_ ? outputTarget.loadPolicy : PresentOutputLoadPolicy::DontCare);
          ca.loadAction = static_cast<MTLLoadAction>(loadAct);
          if (loadAct == WMTLoadActionClear) {
            ca.clearColor = MTLClearColorMake(0.0, 0.0, 0.0, 0.0);
          }
          ca.storeAction = MTLStoreActionStore;
          enc = [cb renderCommandEncoderWithDescriptor:desc];
          ca.texture = nil;
        }
        if (!enc) {
          presentimpl::traceEvent("encoder.nil", params.seqId, hwnd_);
          return result;
        }
        if (!syncConsumed) {
          for (std::uint8_t fi = 0u; fi < sync.fenceCount; ++fi) {
            if (sync.waitFences[fi]) {
              [enc waitForFence:metal_direct::objcCast<id<MTLFence>>(sync.waitFences[fi])
                  beforeEncoderStages:MTLStageFragment];
            }
          }
          if (sync.needsBarrier) {
            [enc barrierAfterQueueStages:(MTLStageFragment | MTLStageBlit)
                            beforeStages:MTLStageFragment
                       visibilityOptions:sync.needsDeviceVisibility ? MTL4VisibilityOptionDevice
                                                                    : MTL4VisibilityOptionNone];
          }
          syncConsumed = true;
        }
        [enc setLabel:@"Present4"];
        [enc setArgumentTable:fsTable atStages:MTLRenderStageFragment];
        [enc setRenderPipelineState:metal_direct::mtlRenderPipeline(
                                        WMT::RenderPipelineState{pipeline.handle})];
        [fsTable setTexture:[sourceMtlTex gpuResourceID] atIndex:0];
        if (sampler_) {
          [fsTable setSamplerState:[metal_direct::mtlSampler(WMT::SamplerState{sampler_.handle})
                                       gpuResourceID]
                           atIndex:0];
        }
        if (gammaGpuAddr) {
          [fsTable setAddress:gammaGpuAddr atIndex:0];
        }
        const double width = static_cast<double>(targetWidth);
        const double height = static_cast<double>(targetHeight);
        [enc setViewport:MTLViewport{0.0, 0.0, width, height, 0.0, 1.0}];
        [enc setScissorRect:MTLScissorRect{0, 0, targetWidth, targetHeight}];
        [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
        if (sync.updateFence) {
          [enc updateFence:metal_direct::objcCast<id<MTLFence>>(sync.updateFence)
              afterEncoderStages:MTLStageFragment];
          outPresent.fenceUpdated = true;
        }
        [enc endEncoding];
      }

      PresentOutputTarget mirrorTarget{};
      std::shared_ptr<PresentMirrorTicket> mirrorTicket;
      if (takePresentMirror(mirrorTarget, mirrorTicket)) {
        MTL4RenderPassDescriptor* mirrorDesc =
            reusablePresentPassDesc4_
                ? metal_direct::objcGet<MTL4RenderPassDescriptor*>(reusablePresentPassDesc4_)
                : [[MTL4RenderPassDescriptor alloc] init];
        if (mirrorDesc && !reusablePresentPassDesc4_) {
          reusablePresentPassDesc4_ =
              metal_direct::adoptRetainedObjC<metal_base::Mtl4RenderPassDescTag>(mirrorDesc);
        }
        id<MTL4RenderCommandEncoder> mirrorEnc = nil;
        if (mirrorDesc) {
          MTLRenderPassColorAttachmentDescriptor* mca = mirrorDesc.colorAttachments[0];
          mca.texture = metal_direct::mtlTexture(mirrorTarget.texture);
          const auto mirrorLoad = resolvePresentLoadAction(true, mirrorTarget.loadPolicy);
          mca.loadAction = static_cast<MTLLoadAction>(mirrorLoad);
          if (mirrorLoad == WMTLoadActionClear) {
            mca.clearColor = MTLClearColorMake(0.0, 0.0, 0.0, 0.0);
          }
          mca.storeAction = MTLStoreActionStore;
          mirrorEnc = [cb renderCommandEncoderWithDescriptor:mirrorDesc];
          mca.texture = nil;
        }
        if (!mirrorEnc) {
          mirrorTicket->cancel();
          presentimpl::traceEvent("mirror.encoder.nil", params.seqId, hwnd_);
        } else {
          [mirrorEnc
              setLabel:[NSString stringWithFormat:@"PresentMirror4[seq=%llu]",
                                                  static_cast<unsigned long long>(params.seqId)]];
          [mirrorEnc setArgumentTable:fsTable atStages:MTLRenderStageFragment];
          [mirrorEnc setRenderPipelineState:metal_direct::mtlRenderPipeline(
                                                WMT::RenderPipelineState{pipeline.handle})];
          [fsTable setTexture:[sourceMtlTex gpuResourceID] atIndex:0];
          if (sampler_) {
            [fsTable setSamplerState:[metal_direct::mtlSampler(WMT::SamplerState{sampler_.handle})
                                         gpuResourceID]
                             atIndex:0];
          }
          if (gammaGpuAddr) {
            [fsTable setAddress:gammaGpuAddr atIndex:0];
          }
          [mirrorEnc setViewport:MTLViewport{0.0, 0.0, static_cast<double>(mirrorTarget.width),
                                             static_cast<double>(mirrorTarget.height), 0.0, 1.0}];
          [mirrorEnc setScissorRect:MTLScissorRect{0, 0, mirrorTarget.width, mirrorTarget.height}];
          [mirrorEnc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
          [mirrorEnc endEncoding];
          if (mirrorTicket->markEncoded()) {
            presentimpl::traceEvent("mirror.encoded", params.seqId, hwnd_);
          } else {
            presentimpl::traceEvent("mirror.cancelled", params.seqId, hwnd_);
          }
        }
      }

      perf::countPresentPass(params.width, params.height, targetWidth, targetHeight);
      perf::countPresentSchedule(params.displaySyncEnabled, params.minimumPresentDuration);
      if (output_) {
        output_->schedule(params.seqId);
      } else {
        outPresent.drawable = WMT::Reference<WMT::MetalDrawable>(drawable);
        outPresent.minPresentDuration = params.minimumPresentDuration;
      }
    }

    result.encoded = true;
    if (!output_ && policy_ == AcquirePolicy::PreAcquire) {
      preAcquireNextDrawable(params.seqId + 1u);
    }
    presentimpl::traceEvent("scheduled", params.seqId, hwnd_);
    return result;
  }
  return result;
}

namespace {

std::uint64_t forcedPresentTextureHandle() {
  static const std::uint64_t value =
      util::getenvU64Auto("DXMT9_FORCE_PRESENT_TEXTURE_HANDLE").value_or(0ull);
  return value;
}

}  // namespace

bool encodePresentMetal4(metal4::Metal4ActiveRecording& rec,
                         metal4::Metal4LayerResidencyTarget* m4ctx, resources::Pool& pool,
                         Presenter* presenter, std::shared_ptr<PresentDrawableToken> drawableToken,
                         const core::SwapDesc& present, core::Handle sourceHandle,
                         std::uint64_t seqId, const Presenter::Metal4PresentSync& sync,
                         const Presenter::UploadBytesFn& uploadBytes,
                         Presenter::Metal4PresentOutput& outPresent) {
  outPresent = {};
  presentimpl::traceEvent("begin", seqId, present.window.value);
  auto* source = pool.findSurface(sourceHandle.value);
  if (!source || !source->texture) {
    perf::countPresentSkipped();
    presentimpl::traceEvent("missing-source", seqId, present.window.value);
    return false;
  }
  obj_handle_t sourceTextureHandle =
      source->resolveTexture ? source->resolveTexture.handle : source->texture.handle;
  if (!present.windowed) {
    perf::countPresentFullscreen();
  }
  const std::uint64_t forcedTextureHandle = forcedPresentTextureHandle();
  if (forcedTextureHandle != 0ull) {
    if (auto* forced = pool.findTexture(forcedTextureHandle); forced && forced->texture) {
      sourceTextureHandle = forced->texture.handle;
    }
  }
  const std::uint32_t sourceSampleCount =
      source->desc.multiSampleType == core::MultiSampleType::None
          ? 1u
          : core::sampleCount(source->desc.multiSampleType);
  perf::countPresentSourceResolved(
      true, true, static_cast<bool>(source->resolveTexture),
      source->desc.width == 0 || source->desc.height == 0 || sourceTextureHandle == 0,
      source->desc.width, source->desc.height, static_cast<std::uint32_t>(source->desc.format),
      sourceSampleCount, sourceHandle.value, sourceTextureHandle);
  if (!presenter || !m4ctx) {
    perf::countPresentSkipped();
    presentimpl::traceEvent("missing-layer", seqId, present.window.value);
    return false;
  }
  const bool opaqueAlpha = source->desc.format == core::Format::X8R8G8B8 ||
                           source->desc.format == core::Format::X8B8G8R8;
  Presenter::EncodeParams params{};
  params.source = WMT::Texture{sourceTextureHandle};
  params.width = present.width;
  params.height = present.height;
  params.displaySyncEnabled = present.displaySyncEnabled;
  params.contentsScale = 1.0;
  params.minimumPresentDuration =
      !disableVsyncEnv() && !layerDisplaySyncEnabled() && present.displaySyncEnabled
          ? minimumPresentDuration(present.interval)
          : 0.0;
  params.maxDrawableCount = kDefaultMetalDrawableCount;
  params.opaqueAlpha = opaqueAlpha;
  params.seqId = seqId;
  params.drawableToken = std::move(drawableToken);
  params.drawableTokenRequired = present.drawableTokenRequired;
  params.gammaRamp = &present.gammaRamp;
  params.gammaRampIsIdentity = present.gammaRampIsIdentity;

  const auto presentResult =
      presenter->encodeCommandsMetal4(rec, *m4ctx, params, sync, uploadBytes, outPresent);
  if (presentResult.encoded) {
    perf::countPresentEncoded();
  } else {
    perf::countPresentSkipped();
  }
  if (!presentResult.acquired) {
    if (present.notifyPresentationStatus) present.notifyPresentationStatus(true);
    return false;
  }
  if (present.notifyPresentationStatus) present.notifyPresentationStatus(false);
  return presentResult.encoded;
}

}  // namespace dxmt9
