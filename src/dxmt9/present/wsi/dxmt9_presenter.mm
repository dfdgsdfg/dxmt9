// @formal-binding: domain=present lean=Dxmt9Semantics.TexturePolicyPresentSemantics
#import <AppKit/AppKit.h>
#import <CoreGraphics/CoreGraphics.h>
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <MetalFX/MetalFX.h>
#import <QuartzCore/CABase.h>
#import <QuartzCore/CAEDRMetadata.h>
#import <QuartzCore/CAMetalLayer.h>
#import <QuartzCore/CATransaction.h>
#import <dispatch/dispatch.h>
#include <dlfcn.h>

#include "present/wsi/dxmt9_presenter.hpp"
#include "generated/d3d9_present_params_tables.generated.hpp"
#include "metal_base/generated/dxmt9_pipeline_policy_tables.generated.hpp"
#include "dxmt9/assert.hpp"
#include "dxmt9_version.generated.h"
#include "metal_base/dxmt9_metal_direct.hpp"
#include "metal_base/dxmt9_metal_labels.hpp"
#include "perf/dxmt9_perf_counters.hpp"
#include "pipeline/archive/dxmt9_archive_prewarm.hpp"
#include "pipeline/archive/dxmt9_shader_archive.hpp"
#include "pipeline/cache/dxmt9_pipeline_cache.hpp"
#include "perf/dxmt9_queue.hpp"
#include "resources/heap/dxmt9_residency_set.hpp"
#include "tracing/dxmt9_trace_bindings.hpp"
#include "tracing/dxmt9_trace_triggers.hpp"
#include "dxmt9/wsi_surface_protocol.hpp"
#include "config/config.hpp"
#include "config/runtime_config.hpp"
#include "log/log.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <sstream>
#include <thread>

namespace dxmt9 {

namespace {

void setLayerPropsOnMain(obj_handle_t layer, const metal_base::LayerProps& props,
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
    if (props.hdr_enabled) {
      metalLayer.wantsExtendedDynamicRangeContent = YES;
      CGColorSpaceRef cs = CGColorSpaceCreateWithName(kCGColorSpaceExtendedLinearSRGB);
      if (cs) {
        metalLayer.colorspace = cs;
        CGColorSpaceRelease(cs);
      }
      if (@available(macOS 12.0, *)) {
        metalLayer.EDRMetadata = [CAEDRMetadata
            HDR10MetadataWithMinLuminance:0.005f
                             maxLuminance:std::max(props.hdr_paper_white_nits, props.hdr_max_nits)
                       opticalOutputScale:std::max(80.0f, props.hdr_paper_white_nits)];
      }
    } else {
      metalLayer.wantsExtendedDynamicRangeContent = NO;
      metalLayer.colorspace = nil;
      if (@available(macOS 12.0, *)) {
        metalLayer.EDRMetadata = nil;
      }
    }
    if ([metalLayer respondsToSelector:@selector(setMaximumDrawableCount:)]) {
      metalLayer.maximumDrawableCount = maxDrawableCount;
    }
  };
  @autoreleasepool {
    [CATransaction begin];
    [CATransaction setDisableActions:YES];
    apply();
    [CATransaction commit];
  }
}

bool envFlagSet(const char* env) {
  return env && env[0] != '\0' && std::strcmp(env, "0") != 0;
}

Class loadMetalFxSpatialDescriptorClass() noexcept {
  static Class cls = []() -> Class {
    (void)dlopen("/System/Library/Frameworks/MetalFX.framework/MetalFX", RTLD_LAZY);
    return NSClassFromString(@"MTLFXSpatialScalerDescriptor");
  }();
  return cls;
}

bool probeMetalFxSpatialSupport(id<MTLDevice> device) noexcept {
  if (!device) return false;
  if (@available(macOS 26.0, *)) {
    Class descClass = loadMetalFxSpatialDescriptorClass();
    if (!descClass || ![descClass respondsToSelector:@selector(supportsMetal4FX:)]) {
      return false;
    }
    return [descClass supportsMetal4FX:device] != NO;
  }
  return false;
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

Presenter::DisplayCaps queryDisplayCapabilitiesOnMainThread(obj_handle_t layer) noexcept {
  Presenter::DisplayCaps caps{};
  caps.refreshHz = queryMainDisplayRefreshHz();
  @autoreleasepool {
    NSScreen* screen = nil;
    if (layer) {
      CAMetalLayer* metalLayer = (CAMetalLayer*)layer;
      CALayer* superLayer = metalLayer.superlayer;
      id delegate = superLayer ? superLayer.delegate : nil;
      if ([delegate isKindOfClass:[NSView class]]) {
        screen = ((NSView*)delegate).window.screen;
      }
    }
    if (!screen) {
      screen = [NSScreen mainScreen];
    }
    if (screen) {
      if (@available(macOS 12.0, *)) {
        const NSInteger maxFps = screen.maximumFramesPerSecond;
        if (maxFps >= 24 && maxFps <= 480) {
          caps.refreshHz = static_cast<double>(maxFps);
        }
        const NSTimeInterval minIv = screen.minimumRefreshInterval;
        const NSTimeInterval maxIv = screen.maximumRefreshInterval;
        if (minIv > 0.0 && maxIv > minIv * 1.05 && maxFps >= 90) {
          caps.isProMotion = true;
        }
      }
      if (@available(macOS 10.15, *)) {
        if (screen.maximumPotentialExtendedDynamicRangeColorComponentValue > 1.01) {
          caps.supportsEdr = true;
        }
      }
    }
  }
  return caps;
}

std::uint64_t steadyNowNsPresenter() noexcept {
  return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                        std::chrono::steady_clock::now().time_since_epoch())
                                        .count());
}

bool sameLayerProps(const metal_base::LayerProps& a, const metal_base::LayerProps& b) {
  return a.device == b.device && a.contents_scale == b.contents_scale &&
         a.drawable_width == b.drawable_width && a.drawable_height == b.drawable_height &&
         a.opaque == b.opaque && a.display_sync_enabled == b.display_sync_enabled &&
         a.framebuffer_only == b.framebuffer_only && a.pixel_format == b.pixel_format &&
         a.hdr_enabled == b.hdr_enabled && a.hdr_paper_white_nits == b.hdr_paper_white_nits &&
         a.hdr_max_nits == b.hdr_max_nits;
}

}  // namespace

AcquirePolicy resolveAcquirePolicy(const char* preAcquireEnv) {
  // Keep Sync as default because background PreAcquire can deadlock Wine's
  // CAMetalLayer drawable acquisition during window/loading-screen setup.
  return envFlagSet(preAcquireEnv) ? AcquirePolicy::PreAcquire : AcquirePolicy::Sync;
}

AcquirePolicy resolveAcquirePolicyFromEnv() {
  static const AcquirePolicy value = [] {
    const auto preacquire = util::getenvOptionalString("DXMT9_PRESENT_PREACQUIRE");
    return resolveAcquirePolicy(preacquire ? preacquire->c_str() : nullptr);
  }();
  return value;
}

namespace {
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

bool resolveDisableVsync(const char* env) {
  return env != nullptr && env[0] != '\0' && env[0] != '0';
}

PresentOutputTarget OffscreenPresentOutput::acquire(std::uint64_t) noexcept {
  return target_;
}

void OffscreenPresentOutput::schedule(std::uint64_t) noexcept {
  scheduledCount_.fetch_add(1u, std::memory_order_release);
}

HeadlessPresentOutput::HeadlessPresentOutput(metal_base::MtlDeviceRef device, std::uint32_t width,
                                             std::uint32_t height,
                                             ResidencySetTracker* residencySet) noexcept
    : device_(device), residencySet_(residencySet) {
  std::lock_guard lock(mutex_);
  (void)allocateLocked(width, height);
}

HeadlessPresentOutput::~HeadlessPresentOutput() {
  std::lock_guard lock(mutex_);
  releaseLocked();
}

bool HeadlessPresentOutput::allocateLocked(std::uint32_t width, std::uint32_t height) noexcept {
  if (!device_) {
    return false;
  }
  const std::uint32_t clampedW = std::max<std::uint32_t>(1u, width);
  const std::uint32_t clampedH = std::max<std::uint32_t>(1u, height);
  metal_base::MtlTextureHandle created{};
  @autoreleasepool {
    id<MTLDevice> mtlDev = metal_direct::mtlDevice(metal_base::MtlDeviceRef{device_.handle});
    if (!mtlDev) {
      return false;
    }
    MTLTextureDescriptor* desc =
        [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                                           width:clampedW
                                                          height:clampedH
                                                       mipmapped:NO];
    if (!desc) {
      return false;
    }
    desc.storageMode = MTLStorageModeShared;
    desc.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
    id<MTLTexture> tex = [mtlDev newTextureWithDescriptor:desc];
    if (!tex) {
      return false;
    }
    tex.label = @"dxmt9_headless_present_target";
    created = metal_direct::adoptNewRetained<metal_base::MtlTextureHandle>(tex);
  }
  if (!created) {
    return false;
  }
  if (residencySet_) {
    residencySet_->addAllocation(created.handle);
  }
  releaseLocked();
  texture_ = std::move(created);
  width_ = clampedW;
  height_ = clampedH;
  return true;
}

void HeadlessPresentOutput::releaseLocked() noexcept {
  if (texture_) {
    if (residencySet_) {
      // ResidencySetTracker::removeAllocation retains the underlying allocation
      // until the GPU completes past submittedSeq_, preserving sequence-ID safety.
      residencySet_->removeAllocation(texture_.handle);
    }
    texture_.reset();
  }
  width_ = 0u;
  height_ = 0u;
}

bool HeadlessPresentOutput::valid() const noexcept {
  std::lock_guard lock(mutex_);
  return static_cast<bool>(texture_);
}

bool HeadlessPresentOutput::resize(std::uint32_t width, std::uint32_t height) noexcept {
  const std::uint32_t clampedW = std::max<std::uint32_t>(1u, width);
  const std::uint32_t clampedH = std::max<std::uint32_t>(1u, height);
  std::lock_guard lock(mutex_);
  if (texture_ && width_ == clampedW && height_ == clampedH) {
    return true;
  }
  return allocateLocked(clampedW, clampedH);
}

PresentOutputTarget HeadlessPresentOutput::acquire(std::uint64_t) noexcept {
  std::lock_guard lock(mutex_);
  if (!texture_) {
    return {};
  }
  return PresentOutputTarget{
      .texture = metal_base::MtlTextureRef{texture_.handle},
      .retainedTexture = texture_,
      .width = width_,
      .height = height_,
      .loadPolicy = PresentOutputLoadPolicy::DeterministicClear,
  };
}

void HeadlessPresentOutput::schedule(std::uint64_t) noexcept {
  scheduledCount_.fetch_add(1u, std::memory_order_release);
}

metal_base::MtlTextureRef HeadlessPresentOutput::texture() const noexcept {
  std::lock_guard lock(mutex_);
  return texture_ ? metal_base::MtlTextureRef{texture_.handle} : metal_base::MtlTextureRef{};
}

std::uint32_t HeadlessPresentOutput::width() const noexcept {
  std::lock_guard lock(mutex_);
  return width_;
}

std::uint32_t HeadlessPresentOutput::height() const noexcept {
  std::lock_guard lock(mutex_);
  return height_;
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

struct Presenter::DisplayCapsCache {
  std::mutex mutex;
  DisplayCaps caps{};
  std::uint64_t lastRefreshNs = 0u;
  std::atomic<bool> refreshInFlight{false};
};

namespace {
void refreshDisplayCapsAsync(std::shared_ptr<Presenter::DisplayCapsCache> cache,
                             obj_handle_t layer) noexcept {
  if (!cache) return;
  if ([NSThread isMainThread]) {
    const auto caps = queryDisplayCapabilitiesOnMainThread(layer);
    std::lock_guard lock(cache->mutex);
    cache->caps = caps;
    cache->lastRefreshNs = steadyNowNsPresenter();
    return;
  }
  if (cache->refreshInFlight.exchange(true, std::memory_order_acq_rel)) {
    return;
  }
  if (layer != kNullObjHandle) {
    NSObject_retain(layer);
  }
  dispatch_async(dispatch_get_main_queue(), ^{
    const auto caps = queryDisplayCapabilitiesOnMainThread(layer);
    if (layer != kNullObjHandle) {
      NSObject_release(layer);
    }
    {
      std::lock_guard lock(cache->mutex);
      cache->caps = caps;
      cache->lastRefreshNs = steadyNowNsPresenter();
    }
    cache->refreshInFlight.store(false, std::memory_order_release);
  });
}
}  // namespace

Presenter::Presenter(metal_base::MtlDeviceRef device, uint64_t hwnd, uint32_t protocol,
                     uint64_t layerToken, metal_base::MtlArchiveHandle* archive)
    : device_(device),
      hwnd_(hwnd),
      acquisition_([&] {
        const auto adapter = d3d9::generated::selectWsiAdapter(
            /*hasUnixCallSurface=*/false,
            /*hasOwnedLayer=*/protocol == static_cast<uint32_t>(wsi::SurfaceProtocol::OwnedLayer),
            protocol == static_cast<uint32_t>(wsi::SurfaceProtocol::ExtEscapeV1),
            protocol == static_cast<uint32_t>(wsi::SurfaceProtocol::LegacyMacdrvSymbols),
            protocol == static_cast<uint32_t>(wsi::SurfaceProtocol::Headless));
        if (adapter == d3d9::generated::WsiAdapterKind::OwnedLayer) {
          return presentimpl::acquireOwnedLayerForHwnd(hwnd, 0ull);
        }
        if (adapter == d3d9::generated::WsiAdapterKind::ExtEscape) {
          return presentimpl::borrowLayerForHwnd(hwnd, layerToken, 0ull);
        }
        if (adapter == d3d9::generated::WsiAdapterKind::LegacyMacdrv) {
          return presentimpl::acquireLegacyLayerForHwnd(hwnd, 0ull);
        }
        return presentimpl::LayerAcquisition{};
      }()),
      layer_(acquisition_.layerHandle()),
      policy_(resolveAcquirePolicyFromEnv()),
      archive_(archive),
      displayCapsCache_(std::make_shared<DisplayCapsCache>()) {
  displayCapsCache_->caps.refreshHz = queryMainDisplayRefreshHz();
  if (tracing::session_configured()) tracing::register_owner(this);
  if (acquisition_.valid()) {
    refreshDisplayCapsAsync(displayCapsCache_, layer_.handle);
    const auto& cfg = util::runtimeConfig();
    const auto dispCaps = queryDisplayCaps();
    const bool metalFxActive =
        cfg.metalFxSpatial &&
        probeMetalFxSpatialSupport(metal_direct::objcCast<id<MTLDevice>>(device_.handle));
    const bool hdrActive = pipeline::generated::resolvePresentHdrActive(
        cfg.hdr, /*isOffscreen=*/false, dispCaps.supportsEdr);
    const auto passLoweringEnv = util::getenvOptionalString("DXMT9_PASS_LOWERING");
    HudRuntimeOptions hudOpts{};
    hudOpts.airBackend = shaders::useAirShaderBackend();
    hudOpts.tbdrLowering =
        resolveHudPassLoweringTbdr(passLoweringEnv ? passLoweringEnv->c_str() : nullptr);
    switch (archive_prewarm::resolveMode()) {
      case archive_prewarm::Mode::Full:
        hudOpts.prewarm = HudPrewarmKind::Full;
        break;
      case archive_prewarm::Mode::Lazy:
        hudOpts.prewarm = HudPrewarmKind::Lazy;
        break;
      case archive_prewarm::Mode::Disabled:
        hudOpts.prewarm = HudPrewarmKind::Disabled;
        break;
    }
    hudOpts.validationActive =
        util::getenvFlag("MTL_DEBUG_LAYER") || util::getenvFlag("DXMT9_VALIDATE");
    hudOpts.hdrActive = hdrActive;
    hudOpts.metalFxActive = metalFxActive;
    hudOpts.metalFxFactor = cfg.metalFxSpatialFactor;
    hudOpts.framebufferOnly = layerFramebufferOnlyEnabled();
    hudOpts.samplerAnisotropy = cfg.samplerAnisotropy;
    hudOpts.samplerLodBias = cfg.samplerLodBias;
    hudOpts.clampNegativeLodBias = cfg.clampNegativeLodBias;
    hudOpts.shaderModel = cfg.shaderModel;
    hudOpts.floatEmulation = static_cast<util::FloatEmulationMode>(cfg.floatEmulation);
    hudOpts.aliasSameSizeDepth = cfg.aliasSameSizeDepth;
    hudOpts.drawTimeUpload = cfg.drawTimeUpload;
    hudOpts.lenientClear = cfg.lenientClear;
    hudOpts.allowDiscard = cfg.allowDiscard;
    hudOpts.allowDirectBufferMapping = cfg.allowDirectBufferMapping;
    hudOpts.appProfile = (cfg.detectedAppProfile != 0u && cfg.detectedAppProfileName[0] != '\0')
                             ? std::string(cfg.detectedAppProfileName)
                             : std::string{};
    HudPresentSnapshot initialPresent{};
    const bool eligibleAsyncBoot =
        cfg.asyncPresent && cfg.maxFrameRate == 0u && cfg.presentClockHz < 24.0f;
    if (eligibleAsyncBoot && cfg.asyncPresentDisplaySync) {
      initialPresent.kind = HudPresentKind::AsyncDisplaySync;
      initialPresent.targetHz = safeRefreshHzU32(dispCaps.refreshHz);
    } else if (eligibleAsyncBoot) {
      initialPresent.kind = HudPresentKind::AsyncUnsynced;
    } else if (cfg.presentClockHz >= 24.0f) {
      initialPresent.kind = HudPresentKind::Clock;
      initialPresent.targetHz = static_cast<std::uint32_t>(std::lround(cfg.presentClockHz));
    } else if (cfg.presentInterval > 0) {
      initialPresent.kind = HudPresentKind::VSync;
    } else {
      initialPresent.kind = HudPresentKind::Sync;
    }
    initialPresent.maxFrameRate = cfg.maxFrameRate;
    initialPresent.lowLatencyPacer = static_cast<util::LowLatencyPacerMode>(cfg.lowLatencyPacer);
    initialPresent.preAcquire = (policy_ == AcquirePolicy::PreAcquire);
    initialPresent.hdrActive = hdrActive;
    initialPresent.metalFxActive = metalFxActive;
    hud_.initialize(cfg.hud, static_cast<util::HudDetailMode>(cfg.hudDetail), DXMT9_VERSION_STR,
                    hudOpts, initialPresent);
  }
}

Presenter::Presenter(metal_base::MtlDeviceRef device, std::shared_ptr<PresentOutput> output,
                     metal_base::MtlArchiveHandle* archive)
    : device_(device),
      output_(std::move(output)),
      policy_(AcquirePolicy::Sync),
      archive_(archive),
      displayCapsCache_(std::make_shared<DisplayCapsCache>()) {
  displayCapsCache_->caps.refreshHz = queryMainDisplayRefreshHz();
  if (tracing::session_configured()) tracing::register_owner(this);
}

Presenter::~Presenter() {
  asyncPresenter_.shutdown();
  hud_.shutdown();
  metalFxScaler_.reset();
  metalFxCompiler_.reset();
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
  layer_ = metal_base::MtlLayerRef{};
  tracing::unregister_owner(this);
}

std::shared_future<metal_base::MtlRenderPipelineHandle>& Presenter::pipelineFor(bool opaqueAlpha,
                                                                                bool applyGamma) {
  auto& slot = applyGamma ? (opaqueAlpha ? pipelineGammaOpaque_ : pipelineGammaAlpha_)
                          : (opaqueAlpha ? pipelineOpaque_ : pipelineAlpha_);
  if (!slot.valid()) {
    slot = applyGamma ? pipeline::buildGammaApplyPresentPipeline(
                            metal_base::MtlDeviceHandle{device_}, opaqueAlpha, archive_)
                      : pipeline::buildPresentPipeline(metal_base::MtlDeviceHandle{device_},
                                                       opaqueAlpha, archive_);
  }
  return slot;
}

metal_base::MtlRenderPipelineRef Presenter::resolvePipeline(bool opaqueAlpha, bool applyGamma) {
  const std::size_t idx =
      pipeline::generated::resolvePresentSdrPipelineIdx(opaqueAlpha, applyGamma);
  if (resolvedPipelines_[idx]) {
    return metal_base::MtlRenderPipelineRef{resolvedPipelines_[idx].handle};
  }
  auto& fut = pipelineFor(opaqueAlpha, applyGamma);
  auto built = fut.get();
  if (built) {
    resolvedPipelines_[idx] = std::move(built);
    return metal_base::MtlRenderPipelineRef{resolvedPipelines_[idx].handle};
  }
  return {};
}

Presenter::DisplayCaps Presenter::queryDisplayCaps() const noexcept {
  if (!displayCapsCache_) {
    DisplayCaps caps{};
    caps.refreshHz = queryMainDisplayRefreshHz();
    return caps;
  }
  if ([NSThread isMainThread]) {
    const auto caps = queryDisplayCapabilitiesOnMainThread(layer_.handle);
    std::lock_guard lock(displayCapsCache_->mutex);
    displayCapsCache_->caps = caps;
    displayCapsCache_->lastRefreshNs = steadyNowNsPresenter();
    return caps;
  }
  const std::uint64_t nowNs = steadyNowNsPresenter();
  DisplayCaps cached{};
  bool shouldRefresh = false;
  {
    std::lock_guard lock(displayCapsCache_->mutex);
    cached = displayCapsCache_->caps;
    shouldRefresh = (displayCapsCache_->lastRefreshNs == 0u) ||
                    (nowNs >= displayCapsCache_->lastRefreshNs &&
                     nowNs - displayCapsCache_->lastRefreshNs >= 2'000'000'000ull);
  }
  if (shouldRefresh) {
    refreshDisplayCapsAsync(displayCapsCache_, layer_.handle);
  }
  return cached;
}

metal_base::MtlRenderPipelineRef Presenter::resolveHdrPipeline(bool opaqueAlpha, bool sourceIsFloat,
                                                               bool applyGamma) {
  const std::size_t idx =
      pipeline::generated::resolvePresentHdrPipelineIdx(opaqueAlpha, sourceIsFloat, applyGamma);
  if (resolvedHdrPipelines_[idx]) {
    return metal_base::MtlRenderPipelineRef{resolvedHdrPipelines_[idx].handle};
  }
  auto& fut = hdrPipelines_[idx];
  if (!fut.valid()) {
    fut = pipeline::buildHdrPresentPipeline(metal_base::MtlDeviceHandle{device_}, opaqueAlpha,
                                            sourceIsFloat, applyGamma, archive_);
  }
  auto built = fut.get();
  if (built) {
    resolvedHdrPipelines_[idx] = std::move(built);
    return metal_base::MtlRenderPipelineRef{resolvedHdrPipelines_[idx].handle};
  }
  return {};
}

bool Presenter::supportsMetalFxSpatial() const noexcept {
  id<MTLDevice> mtlDevice = metal_direct::objcCast<id<MTLDevice>>(device_.handle);
  return probeMetalFxSpatialSupport(mtlDevice);
}

bool Presenter::hasReadyAsyncRingFor(uint32_t width, uint32_t height,
                                     metal_base::PixelFormat pixelFormat) const noexcept {
  return cachedLayerPropsValid_ && asyncPresenter_.isReadyFor(width, height, pixelFormat);
}

bool Presenter::matchesCachedLayerProps(const AcquireParams& params,
                                        bool forceNonFramebufferOnly) const noexcept {
  if (!cachedLayerPropsValid_) {
    return false;
  }
  metal_base::LayerProps props{};
  props.device = device_.handle;
  props.pixel_format = static_cast<metal_base::PixelFormat>(
      pipeline::generated::resolvePresentLayerPixelFormat(params.hdrEnabled));
  props.hdr_enabled = params.hdrEnabled;
  props.hdr_paper_white_nits = params.hdrPaperWhiteNits;
  props.hdr_max_nits = params.hdrMaxNits;
  props.opaque = true;
  props.framebuffer_only = pipeline::generated::resolvePresentLayerFramebufferOnly(
      forceNonFramebufferOnly, layerFramebufferOnlyEnabled());
  props.drawable_width = std::max(1u, params.width);
  props.drawable_height = std::max(1u, params.height);
  props.display_sync_enabled = params.displaySyncEnabled;
  props.contents_scale = params.contentsScale;
  const auto maxDrawableCount =
      pipeline::generated::clampPresentMaxDrawableCount(params.maxDrawableCount);
  return sameLayerProps(cachedLayerProps_, props) && cachedMaxDrawableCount_ == maxDrawableCount;
}

bool Presenter::configureLayer(const AcquireParams& params, bool forceNonFramebufferOnly) {
  metal_base::LayerProps props{};
  props.device = device_.handle;
  props.pixel_format = static_cast<metal_base::PixelFormat>(
      pipeline::generated::resolvePresentLayerPixelFormat(params.hdrEnabled));
  props.hdr_enabled = params.hdrEnabled;
  props.hdr_paper_white_nits = params.hdrPaperWhiteNits;
  props.hdr_max_nits = params.hdrMaxNits;
  props.opaque = true;
  props.framebuffer_only = pipeline::generated::resolvePresentLayerFramebufferOnly(
      forceNonFramebufferOnly, layerFramebufferOnlyEnabled());
  props.drawable_width = std::max(1u, params.width);
  props.drawable_height = std::max(1u, params.height);
  // Match upstream dxmt: keep CAMetalLayer out of present pacing by
  // default, and let the D3D9/queue layer own latency boundaries.
  // Effective displaySyncEnabled is already resolved by resolvePresentPacing().
  props.display_sync_enabled = params.displaySyncEnabled;
  props.contents_scale = params.contentsScale;
  const auto maxDrawableCount =
      pipeline::generated::clampPresentMaxDrawableCount(params.maxDrawableCount);
  if (!cachedLayerPropsValid_ || !sameLayerProps(cachedLayerProps_, props) ||
      cachedMaxDrawableCount_ != maxDrawableCount) {
    if (!asyncPresenter_.barrierAndReset()) {
      return false;
    }
    lowLatencyPacer_.reset();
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
    asyncPresenter_.setDisplaySyncEnabled(props.display_sync_enabled);
  }
  return true;
}

namespace {
std::pair<std::uint32_t, std::uint32_t> resolveMetalFxLayerDims(std::uint32_t width,
                                                                std::uint32_t height,
                                                                const util::RuntimeConfig& cfg,
                                                                bool metalFxSupported) noexcept {
  if (!metalFxSupported) {
    return {width, height};
  }
  const std::uint32_t factorMilli = d3d9::generated::clampMetalFxSpatialFactorMilli(
      static_cast<std::uint32_t>(std::lround(cfg.metalFxSpatialFactor * 1000.0f)));
  return {
      d3d9::generated::computeMetalFxScaledDim(width, factorMilli, 8192u),
      d3d9::generated::computeMetalFxScaledDim(height, factorMilli, 8192u),
  };
}
}  // namespace

metal_base::MtlDrawableHandle Presenter::takeOrWaitForPrefetchedDrawable() {
  if (policy_ != AcquirePolicy::PreAcquire) {
    return {};
  }
  ScopedUniqueLock lock(preAcquireMutex_);
  if (!prefetchedDrawable_ && preAcquireInFlight_) {
    tracing::TraceScope waitScope{};
    if (tracing::enabled()) {
      waitScope = tracing::TraceScope(
          static_cast<std::uint8_t>(tracing::Category::Wait),
          static_cast<std::uint16_t>(tracing::EventId::PresentPreAcquireWaitBegin),
          static_cast<std::uint16_t>(tracing::EventId::PresentPreAcquireWaitEnd), 0u,
          preAcquireSeqId_, tracing::owner_id(this));
    }
    preAcquireCv_.wait(lock.native(), [this]() DXMT9_REQUIRES(preAcquireMutex_) {
      return preAcquireStop_ || prefetchedDrawable_ || !preAcquireInFlight_;
    });
  }
  metal_base::MtlDrawableHandle drawable = std::move(prefetchedDrawable_);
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
      ScopedUniqueLock lock(preAcquireMutex_);
      preAcquireCv_.wait(lock.native(), [this]() DXMT9_REQUIRES(preAcquireMutex_) {
        return preAcquireStop_ || preAcquireRequested_;
      });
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
    metal_base::MtlDrawableHandle drawable{};
    @autoreleasepool {
      tracing::TraceScope waitScope{};
      if (tracing::enabled()) {
        waitScope =
            tracing::TraceScope(static_cast<std::uint8_t>(tracing::Category::Wait),
                                static_cast<std::uint16_t>(tracing::EventId::DrawableWaitBegin),
                                static_cast<std::uint16_t>(tracing::EventId::DrawableWaitEnd), 0u,
                                seqId, tracing::owner_id(this));
      }
      drawable = metal_direct::adoptAutoreleasedRetained<metal_base::MtlDrawableHandle>(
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

Presenter::PreparedMetal4Present Presenter::prepareCommandsMetal4(
    metal4::Metal4LayerResidencyTarget& m4ctx, const EncodeParams& params) {
  PreparedMetal4Present prepared{};
  prepared.params = params;
  prepared.prepareAttempted = true;
  if (!layer_ && !output_) {
    prepared.earlyReturn = true;
    return prepared;
  }

  if (@available(macOS 26.0, *)) {
    const auto& rtCfg = util::runtimeConfig();
    id<MTLDevice> mtlDevice = metal_direct::objcCast<id<MTLDevice>>(device_.handle);
    const bool metalFxSupported = rtCfg.metalFxSpatial && probeMetalFxSpatialSupport(mtlDevice);
    prepared.metalFxSupported = metalFxSupported;
    if (rtCfg.metalFxSpatial && !metalFxSupported && !metalFxWarnedOnce_) {
      metalFxWarnedOnce_ = true;
      util::logf(util::LogLevel::Warn, "dxmt9-present",
                 "dxmt9.metalFxSpatial requested but Metal4FX spatial scaling is unsupported on "
                 "this device; falling back to unscaled presentation");
    }
    const auto [layerWidth, layerHeight] =
        resolveMetalFxLayerDims(params.width, params.height, rtCfg, metalFxSupported);
    prepared.layerWidth = layerWidth;
    prepared.layerHeight = layerHeight;
    const DisplayCaps dispCaps =
        params.displayCaps ? *params.displayCaps : (output_ ? DisplayCaps{} : queryDisplayCaps());
    prepared.displayCaps = dispCaps;
    asyncPresenter_.setDisplayRefreshHz(dispCaps.refreshHz);
    const bool hdrRequested = rtCfg.hdr && !output_;
    const bool hasPendingMirror = hasPendingMirror_.load(std::memory_order_acquire);
    prepared.hasPendingMirror = hasPendingMirror;
    const auto plan = resolvePresentFramePlan(
        params.displaySyncEnabled, params.minimumPresentDuration, params.cpuFramePeriodNs,
        params.useClockPacing, rtCfg.asyncPresent, rtCfg.asyncPresentDisplaySync,
        rtCfg.maxFrameRate > 0u, rtCfg.presentClockHz >= 24.0f, static_cast<bool>(output_),
        util::getenvFlag("DXMT9_METAL_CAPTURE_DESTINATION"), hasPendingMirror, rtCfg.hdr,
        dispCaps.supportsEdr, layerWidth, layerHeight);
    const bool hdrActive = plan.hdrActive;
    prepared.hdrActive = hdrActive;
    prepared.layerDisplaySyncEnabled = plan.layerDisplaySyncEnabled;
    if (hdrRequested && !dispCaps.supportsEdr && !hdrWarnedOnce_) {
      hdrWarnedOnce_ = true;
      util::logf(util::LogLevel::Warn, "dxmt9-present",
                 "dxmt9.hdr requested but display does not report EDR capability; falling back "
                 "to SDR presentation");
    }
    const AcquireParams acquireParams{
        .width = plan.layerWidth,
        .height = plan.layerHeight,
        .displaySyncEnabled = plan.layerDisplaySyncEnabled,
        .contentsScale = params.contentsScale,
        .maxDrawableCount = params.maxDrawableCount,
        .seqId = params.seqId,
        .hdrEnabled = hdrActive,
        .hdrPaperWhiteNits = rtCfg.hdrPaperWhiteNits,
        .hdrMaxNits = rtCfg.hdrMaxNits,
    };
    if (!output_) {
      if (!configureLayer(acquireParams, /*forceNonFramebufferOnly=*/metalFxSupported)) {
        // C23/C31: skip frame if async ring barrier timed out while reconfiguring layer.
        prepared.result.acquired = true;
        prepared.result.encoded = false;
        prepared.result.skipped = true;
        prepared.earlyReturn = true;
        return prepared;
      }
      if (attachedMetal4Queue_ != m4ctx.queueHandle()) {
        m4ctx.ensureLayerResidencyAttached(layer_.handle);
        attachedMetal4Queue_ = m4ctx.queueHandle();
      }
    }

    const bool applyGamma = !params.gammaRampIsIdentity && params.gammaRamp != nullptr;
    prepared.applyGamma = applyGamma;
    id<MTLTexture> sourceTexProbe = metal_direct::mtlTexture(params.source);
    const MTLPixelFormat sourceFmtProbe =
        sourceTexProbe ? [sourceTexProbe pixelFormat] : MTLPixelFormatInvalid;
    const bool sourceIsFloat = (sourceFmtProbe == MTLPixelFormatRGBA16Float ||
                                sourceFmtProbe == MTLPixelFormatRGBA32Float ||
                                sourceFmtProbe == MTLPixelFormatRG11B10Float);
    prepared.sourceIsFloat = sourceIsFloat;
    const auto sdrPipeline = resolvePipeline(params.opaqueAlpha, applyGamma);
    const auto pipeline =
        hdrActive ? resolveHdrPipeline(params.opaqueAlpha, sourceIsFloat, applyGamma) : sdrPipeline;
    prepared.sdrPipeline = sdrPipeline;
    prepared.pipeline = pipeline;
    if (!pipeline || !sdrPipeline) {
      presentimpl::traceEvent("pipeline.nil", params.seqId, hwnd_);
      prepared.earlyReturn = true;
      return prepared;
    }

    if (!sampler_) {
      metal_base::SamplerDesc info{};
      info.min_filter = metal_base::SamplerMinMagFilter::Linear;
      info.mag_filter = metal_base::SamplerMinMagFilter::Linear;
      info.mip_filter = metal_base::SamplerMipFilter::NotMipmapped;
      info.s_address_mode = metal_base::SamplerAddressMode::ClampToEdge;
      info.t_address_mode = metal_base::SamplerAddressMode::ClampToEdge;
      info.r_address_mode = metal_base::SamplerAddressMode::ClampToEdge;
      info.max_anisotroy = 1;
      info.compare_function = metal_base::CompareFunction::Never;
      info.lod_max_clamp = 1e9f;
      info.normalized_coords = true;
      info.support_argument_buffers = true;
      sampler_ = metal_direct::newSamplerStateDirect(device_, info);
    }

    if (!output_ && !params.useClockPacing && params.cpuFramePeriodNs > 0u) {
      const auto nowTp = std::chrono::steady_clock::now();
      const auto nowNs = static_cast<std::uint64_t>(
          std::chrono::duration_cast<std::chrono::nanoseconds>(nowTp.time_since_epoch()).count());
      const std::uint64_t deadlineNs =
          nextFrameDeadlineNs(lastPresentSteadyNs_, nowNs, params.cpuFramePeriodNs);
      if (deadlineNs > nowNs) {
        std::this_thread::sleep_until(
            std::chrono::steady_clock::time_point(std::chrono::nanoseconds(deadlineNs)));
      }
      lastPresentSteadyNs_ =
          static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                         std::chrono::steady_clock::now().time_since_epoch())
                                         .count());
    }

    const auto ringPixelFormat = static_cast<metal_base::PixelFormat>(plan.layerPixelFormatRaw);
    bool useAsyncRing = false;
    std::size_t asyncSlot = AsyncLatestFrameRingState::kInvalidSlot;
    std::uint64_t asyncSerial = 0u;
    std::uint64_t asyncGeneration = 0u;
    if (plan.asyncEligible && !output_) {
      auto slotRes = asyncPresenter_.acquireSlot(device_, layer_, plan.layerWidth, plan.layerHeight,
                                                 ringPixelFormat, m4ctx);
      if (!slotRes.ok) {
        // All 5 private ring slots busy or barrier timed out: skip producer
        // encode cleanly rather than stalling on Core Animation (R-BACK-6.17).
        prepared.result.acquired = true;
        prepared.result.encoded = false;
        prepared.result.skipped = true;
        prepared.earlyReturn = true;
        return prepared;
      }
      asyncSlot = slotRes.slot;
      asyncSerial = slotRes.serial;
      asyncGeneration = slotRes.generation;
      useAsyncRing = true;
      prepared.asyncRing = std::move(slotRes.ring);
    } else if (!asyncPresenter_.barrierAndReset()) {
      prepared.result.acquired = true;
      prepared.result.encoded = false;
      prepared.result.skipped = true;
      prepared.earlyReturn = true;
      return prepared;
    }
    prepared.useAsyncRing = useAsyncRing;
    prepared.asyncSlot = asyncSlot;
    prepared.asyncSerial = asyncSerial;
    prepared.asyncGeneration = asyncGeneration;

    lowLatencyPacer_.configure(static_cast<util::LowLatencyPacerMode>(rtCfg.lowLatencyPacer));
    const bool isFifoPaced = params.displaySyncEnabled || params.minimumPresentDuration > 0.0;
    if (!output_ && !useAsyncRing && lowLatencyPacer_.mode() != util::LowLatencyPacerMode::Off) {
      const std::uint64_t jitDelayNs = lowLatencyPacer_.recommendedDelayNs();
      if (jitDelayNs > 0u) {
        std::this_thread::sleep_for(std::chrono::nanoseconds(jitDelayNs));
      }
    }

    presentimpl::traceEvent("nextDrawable.begin", params.seqId, hwnd_);
    const auto acquireStarted = std::chrono::steady_clock::now();
    if (useAsyncRing) {
      metal_base::MtlTextureHandle slotTexCopy = asyncPresenter_.copySlotTexture(asyncSlot);
      prepared.outputTarget = PresentOutputTarget{
          .texture = metal_base::MtlTextureRef{slotTexCopy.handle},
          .retainedTexture = std::move(slotTexCopy),
          .width = layerWidth,
          .height = layerHeight,
          .loadPolicy = PresentOutputLoadPolicy::DontCare,
      };
      prepared.result.acquired = true;
    } else if (output_) {
      tracing::TraceScope waitScope{};
      if (tracing::enabled()) {
        waitScope = tracing::TraceScope(
            static_cast<std::uint8_t>(tracing::Category::Wait),
            static_cast<std::uint16_t>(tracing::EventId::OffscreenAcquireWaitBegin),
            static_cast<std::uint16_t>(tracing::EventId::OffscreenAcquireWaitEnd), 0u, params.seqId,
            tracing::owner_id(this));
      }
      prepared.outputTarget = output_->acquire(params.seqId);
      if (!prepared.outputTarget.texture) {
        presentimpl::traceEvent("presentOutput.nil", params.seqId, hwnd_);
        prepared.earlyReturn = true;
        return prepared;
      }
      prepared.result.acquired = true;
    }
    if (!output_ && !useAsyncRing) {
      if (policy_ == AcquirePolicy::PreAcquire) {
        prepared.prefetchedDrawable = takeOrWaitForPrefetchedDrawable();
      }
      if (prepared.prefetchedDrawable) {
        perf::countPresentPreAcquireHit();
        prepared.drawable = metal_base::MtlDrawableRef{prepared.prefetchedDrawable.handle};
      } else {
        if (policy_ == AcquirePolicy::PreAcquire) {
          perf::countPresentPreAcquireMiss();
        }
        @autoreleasepool {
          tracing::TraceScope waitScope{};
          if (tracing::enabled()) {
            waitScope =
                tracing::TraceScope(static_cast<std::uint8_t>(tracing::Category::Wait),
                                    static_cast<std::uint16_t>(tracing::EventId::DrawableWaitBegin),
                                    static_cast<std::uint16_t>(tracing::EventId::DrawableWaitEnd),
                                    0u, params.seqId, tracing::owner_id(this));
          }
          prepared.prefetchedDrawable =
              metal_direct::adoptAutoreleasedRetained<metal_base::MtlDrawableHandle>(
                  [metal_direct::mtlLayer(layer_) nextDrawable]);
        }
        if (prepared.prefetchedDrawable) {
          prepared.drawable = metal_base::MtlDrawableRef{prepared.prefetchedDrawable.handle};
        }
      }
    }
    const auto acquireElapsed = std::chrono::steady_clock::now() - acquireStarted;
    const auto acquireWaitNs = static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(acquireElapsed).count());
    perf::countPresentAcquireWait(acquireWaitNs);
    if (!output_ && !useAsyncRing && !prepared.drawable) {
      lowLatencyPacer_.reset();
      if (params.useClockPacing && params.clockHz >= 24.0) {
        const auto nowNs = static_cast<std::uint64_t>(CACurrentMediaTime() * 1.0e9);
        const std::uint64_t targetNs = clockScheduler_.occludedSleepTargetNs(nowNs, params.clockHz);
        if (targetNs > nowNs) {
          std::this_thread::sleep_for(std::chrono::nanoseconds(targetNs - nowNs));
        } else {
          const auto sleepNs = static_cast<std::uint64_t>(1.0e9 / params.clockHz);
          std::this_thread::sleep_for(std::chrono::nanoseconds(sleepNs));
        }
      }
      presentimpl::traceEvent("nextDrawable.nil", params.seqId, hwnd_);
      prepared.earlyReturn = true;
      return prepared;
    }
    if (!output_ && !useAsyncRing && lowLatencyPacer_.mode() != util::LowLatencyPacerMode::Off) {
      lowLatencyPacer_.observeFrame(acquireWaitNs, 0u, 0u, 0u, isFifoPaced, /*dropped=*/false);
    }
    prepared.result.acquired = true;
    presentimpl::traceEvent("nextDrawable.ok", params.seqId, hwnd_);
    return prepared;
  }
  prepared.earlyReturn = true;
  return prepared;
}

Presenter::EncodeResult Presenter::encodePreparedCommandsMetal4(
    metal4::Metal4ActiveRecording& rec, metal4::Metal4LayerResidencyTarget& m4ctx,
    PreparedMetal4Present& prepared, const Metal4PresentSync& sync,
    const UploadBytesFn& uploadBytes, Metal4PresentOutput& outPresent) {
  outPresent = {};
  if (prepared.earlyReturn) {
    outPresent.skipped = prepared.result.skipped;
    return prepared.result;
  }
  EncodeResult result = prepared.result;
  if ((!layer_ && !output_) || !rec.valid()) {
    prepared.cancelUnusedAsyncSlot();
    return result;
  }

  if (@available(macOS 26.0, *)) {
    const auto& rtCfg = util::runtimeConfig();
    id<MTLDevice> mtlDevice = metal_direct::objcCast<id<MTLDevice>>(device_.handle);
    const auto& params = prepared.params;
    const bool hdrActive = prepared.hdrActive;
    const bool applyGamma = prepared.applyGamma;
    const bool sourceIsFloat = prepared.sourceIsFloat;
    const bool metalFxSupported = prepared.metalFxSupported;
    const bool useAsyncRing = prepared.useAsyncRing;
    const std::size_t asyncSlot = prepared.asyncSlot;
    const std::uint64_t asyncSerial = prepared.asyncSerial;
    const std::uint64_t asyncGeneration = prepared.asyncGeneration;
    const auto sdrPipeline = prepared.sdrPipeline;
    const auto pipeline = prepared.pipeline;
    const auto& outputTarget = prepared.outputTarget;
    const auto drawable = prepared.drawable;

    std::uint64_t hdrGpuAddr = 0;
    if (hdrActive && uploadBytes) {
      struct HdrPresentUniforms {
        float paperWhiteScale;
        float pad[3];
      };
      const float scale = sourceIsFloat ? 1.0f : std::max(0.1f, rtCfg.hdrPaperWhiteNits / 203.0f);
      const HdrPresentUniforms u{scale, {0.0f, 0.0f, 0.0f}};
      hdrGpuAddr = uploadBytes.invoke(&u, sizeof(u));
      if (!hdrGpuAddr) {
        prepared.cancelUnusedAsyncSlot();
        return result;
      }
    }

    std::uint64_t gammaGpuAddr = 0;
    if (applyGamma && uploadBytes) {
      gammaGpuAddr = uploadBytes.invoke(params.gammaRamp, sizeof(core::GammaRamp));
      if (!gammaGpuAddr) {
        prepared.cancelUnusedAsyncSlot();
        return result;
      }
    }

    @autoreleasepool {
      id<MTL4CommandBuffer> cb = metal_direct::objcCast<id<MTL4CommandBuffer>>(rec.commandBuffer);
      id<MTL4ArgumentTable> fsTable = metal_direct::objcCast<id<MTL4ArgumentTable>>(
          rec.auxFsTable ? rec.auxFsTable : rec.fsTable);
      id<CAMetalDrawable> mtlDrawableObj = drawable ? metal_direct::mtlDrawable(drawable) : nil;
      id<MTLTexture> drawableMtlTex = (output_ || useAsyncRing)
                                          ? metal_direct::mtlTexture(outputTarget.texture)
                                          : [mtlDrawableObj texture];
      const auto drawableWidth = (output_ || useAsyncRing)
                                     ? outputTarget.width
                                     : static_cast<std::uint64_t>([drawableMtlTex width]);
      const auto drawableHeight = (output_ || useAsyncRing)
                                      ? outputTarget.height
                                      : static_cast<std::uint64_t>([drawableMtlTex height]);
      const auto fallbackWidth = static_cast<std::uint64_t>(std::max<uint32_t>(1u, params.width));
      const auto fallbackHeight = static_cast<std::uint64_t>(std::max<uint32_t>(1u, params.height));
      const auto targetWidth =
          pipeline::generated::resolvePresentTargetDim(drawableWidth, fallbackWidth);
      const auto targetHeight =
          pipeline::generated::resolvePresentTargetDim(drawableHeight, fallbackHeight);

      bool encodedPrimary = false;
      bool renderSyncConsumed = (!sync.render.needsBarrier && sync.render.fenceCount == 0u);
      id<MTLTexture> sourceMtlTex = metal_direct::mtlTexture(params.source);
      const std::uint32_t srcW =
          sourceMtlTex ? static_cast<std::uint32_t>([sourceMtlTex width]) : 0u;
      const std::uint32_t srcH =
          sourceMtlTex ? static_cast<std::uint32_t>([sourceMtlTex height]) : 0u;
      if (sourceMtlTex && drawableMtlTex &&
          d3d9::generated::metalFxSpatialEligible(rtCfg.metalFxSpatial, metalFxSupported, srcW,
                                                  srcH, static_cast<std::uint32_t>(targetWidth),
                                                  static_cast<std::uint32_t>(targetHeight),
                                                  applyGamma)) {
        const MTLPixelFormat srcFmt = [sourceMtlTex pixelFormat];
        const MTLPixelFormat dstFmt = [drawableMtlTex pixelFormat];
        const bool perceptual =
            (srcFmt == MTLPixelFormatBGRA8Unorm_sRGB || srcFmt == MTLPixelFormatRGBA8Unorm_sRGB);
        if (!metalFxCompiler_) {
          auto compDesc = metal_direct::adoptObjC([[MTL4CompilerDescriptor alloc] init]);
          NSError* compErr = nil;
          id<MTL4Compiler> compiler = [mtlDevice newCompilerWithDescriptor:compDesc.get()
                                                                     error:&compErr];
          if (compiler) {
            metalFxCompiler_ =
                metal_direct::adoptRetainedObjC<metal_base::Mtl4CompilerTag>(compiler);
          }
        }
        const bool scalerDimsMatch =
            static_cast<bool>(metalFxScaler_) && metalFxSrcW_ == srcW && metalFxSrcH_ == srcH &&
            metalFxDstW_ == targetWidth && metalFxDstH_ == targetHeight &&
            metalFxSrcFmt_ == static_cast<uint32_t>(srcFmt) &&
            metalFxDstFmt_ == static_cast<uint32_t>(dstFmt) && metalFxPerceptual_ == perceptual;
        if (!scalerDimsMatch && metalFxCompiler_) {
          if (metalFxScaler_) {
            m4ctx.waitUntilGpuIdle();
            metalFxScaler_.reset();
          }
          Class descClass = loadMetalFxSpatialDescriptorClass();
          if (descClass) {
            auto fxDesc =
                metal_direct::adoptObjC<MTLFXSpatialScalerDescriptor*>([[descClass alloc] init]);
            fxDesc.get().colorTextureFormat = srcFmt;
            fxDesc.get().outputTextureFormat = dstFmt;
            fxDesc.get().inputWidth = srcW;
            fxDesc.get().inputHeight = srcH;
            fxDesc.get().outputWidth = targetWidth;
            fxDesc.get().outputHeight = targetHeight;
            fxDesc.get().colorProcessingMode = perceptual
                                                   ? MTLFXSpatialScalerColorProcessingModePerceptual
                                                   : MTLFXSpatialScalerColorProcessingModeLinear;
            id<MTL4FXSpatialScaler> scaler =
                [fxDesc.get() newSpatialScalerWithDevice:mtlDevice
                                                compiler:metal_direct::objcGet<id<MTL4Compiler>>(
                                                             metalFxCompiler_)];
            if (scaler) {
              metalFxScaler_ =
                  metal_direct::adoptRetainedObjC<metal_base::Mtl4FxSpatialScalerTag>(scaler);
              metalFxSrcW_ = srcW;
              metalFxSrcH_ = srcH;
              metalFxDstW_ = static_cast<uint32_t>(targetWidth);
              metalFxDstH_ = static_cast<uint32_t>(targetHeight);
              metalFxSrcFmt_ = static_cast<uint32_t>(srcFmt);
              metalFxDstFmt_ = static_cast<uint32_t>(dstFmt);
              metalFxPerceptual_ = perceptual;
            }
          }
        }
        id<MTL4FXSpatialScaler> activeScaler =
            metalFxScaler_ ? metal_direct::objcGet<id<MTL4FXSpatialScaler>>(metalFxScaler_) : nil;
        if (activeScaler &&
            (([sourceMtlTex usage] & activeScaler.colorTextureUsage) ==
             activeScaler.colorTextureUsage) &&
            (([drawableMtlTex usage] & activeScaler.outputTextureUsage) ==
             activeScaler.outputTextureUsage)) {
          if (!renderSyncConsumed) {
            if (id<MTL4ComputeCommandEncoder> barrierEnc = [cb computeCommandEncoder]) {
              for (std::uint8_t fi = 0u; fi < sync.render.fenceCount; ++fi) {
                if (sync.render.waitFences[fi]) {
                  [barrierEnc waitForFence:metal_direct::objcCast<id<MTLFence>>(
                                               sync.render.waitFences[fi])
                       beforeEncoderStages:MTLStageDispatch];
                }
              }
              if (sync.render.needsBarrier) {
                [barrierEnc barrierAfterQueueStages:(MTLStageFragment | MTLStageBlit)
                                       beforeStages:MTLStageDispatch
                                  visibilityOptions:sync.render.needsDeviceVisibility
                                                        ? MTL4VisibilityOptionDevice
                                                        : MTL4VisibilityOptionNone];
              }
              [barrierEnc endEncoding];
              renderSyncConsumed = true;
            }
          }
          activeScaler.colorTexture = sourceMtlTex;
          activeScaler.inputContentWidth = srcW;
          activeScaler.inputContentHeight = srcH;
          activeScaler.outputTexture = drawableMtlTex;
          [activeScaler encodeToCommandBuffer:cb];
          if (id<MTL4ComputeCommandEncoder> fenceEnc = [cb computeCommandEncoder]) {
            [fenceEnc barrierAfterQueueStages:MTLStageDispatch
                                 beforeStages:(MTLStageBlit | MTLStageFragment)
                            visibilityOptions:MTL4VisibilityOptionDevice];
            if (sync.updateFence) {
              [fenceEnc updateFence:metal_direct::objcCast<id<MTLFence>>(sync.updateFence)
                  afterEncoderStages:(MTLStageDispatch | MTLStageBlit)];
              outPresent.fenceUpdated = true;
            }
            [fenceEnc endEncoding];
          }
          encodedPrimary = true;
          outPresent.encoded = true;
          outPresent.usedMetalFx = true;
        } else if (!metalFxWarnedOnce_) {
          metalFxWarnedOnce_ = true;
          util::logf(util::LogLevel::Warn, "dxmt9-present",
                     "dxmt9.metalFxSpatial scaler unavailable for %ux%u -> %llux%llu (fmt %u->%u); "
                     "falling back to unscaled presentation",
                     srcW, srcH, static_cast<unsigned long long>(targetWidth),
                     static_cast<unsigned long long>(targetHeight), static_cast<unsigned>(srcFmt),
                     static_cast<unsigned>(dstFmt));
        }
      }
      if (!encodedPrimary &&
          pipeline::generated::presentBlitFastPathEligible(
              sync.allowBlit, static_cast<bool>(output_), useAsyncRing, hdrActive,
              layerFramebufferOnlyEnabled(), applyGamma, params.opaqueAlpha, sourceMtlTex != nil,
              drawableMtlTex != nil,
              sourceMtlTex ? static_cast<std::uint64_t>([sourceMtlTex width]) : 0u,
              sourceMtlTex ? static_cast<std::uint64_t>([sourceMtlTex height]) : 0u, targetWidth,
              targetHeight,
              sourceMtlTex ? static_cast<std::uint64_t>([sourceMtlTex pixelFormat]) : 0u,
              drawableMtlTex ? static_cast<std::uint64_t>([drawableMtlTex pixelFormat]) : 0u)) {
        if (id<MTL4ComputeCommandEncoder> comp = [cb computeCommandEncoder]) {
          for (std::uint8_t fi = 0u; fi < sync.blit.fenceCount; ++fi) {
            if (sync.blit.waitFences[fi]) {
              [comp waitForFence:metal_direct::objcCast<id<MTLFence>>(sync.blit.waitFences[fi])
                  beforeEncoderStages:MTLStageBlit];
            }
          }
          if (sync.blit.needsBarrier) {
            [comp
                barrierAfterQueueStages:(MTLStageFragment | MTLStageBlit)
                           beforeStages:MTLStageBlit
                      visibilityOptions:sync.blit.needsDeviceVisibility ? MTL4VisibilityOptionDevice
                                                                        : MTL4VisibilityOptionNone];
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
          outPresent.encoded = true;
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
          if (loadAct == metal_base::LoadAction::Clear) {
            ca.clearColor = MTLClearColorMake(0.0, 0.0, 0.0, 0.0);
          }
          ca.storeAction = MTLStoreActionStore;
          enc = [cb renderCommandEncoderWithDescriptor:desc];
          ca.texture = nil;
        }
        if (!enc) {
          prepared.cancelUnusedAsyncSlot();
          presentimpl::traceEvent("encoder.nil", params.seqId, hwnd_);
          return result;
        }
        if (!renderSyncConsumed) {
          for (std::uint8_t fi = 0u; fi < sync.render.fenceCount; ++fi) {
            if (sync.render.waitFences[fi]) {
              [enc waitForFence:metal_direct::objcCast<id<MTLFence>>(sync.render.waitFences[fi])
                  beforeEncoderStages:MTLStageFragment];
            }
          }
          if (sync.render.needsBarrier) {
            [enc barrierAfterQueueStages:(MTLStageFragment | MTLStageBlit)
                            beforeStages:MTLStageFragment
                       visibilityOptions:sync.render.needsDeviceVisibility
                                             ? MTL4VisibilityOptionDevice
                                             : MTL4VisibilityOptionNone];
          }
          renderSyncConsumed = true;
        }
        outPresent.encoded = true;
        [enc setLabel:@"Present4"];
        [enc setArgumentTable:fsTable atStages:MTLRenderStageFragment];
        [enc setRenderPipelineState:metal_direct::mtlRenderPipeline(
                                        metal_base::MtlRenderPipelineRef{pipeline.handle})];
        [fsTable setTexture:[sourceMtlTex gpuResourceID] atIndex:0];
        if (sampler_) {
          [fsTable setSamplerState:[metal_direct::mtlSampler(
                                       metal_base::MtlSamplerRef{sampler_.handle}) gpuResourceID]
                           atIndex:0];
        }
        if (hdrActive) {
          if (hdrGpuAddr) {
            [fsTable setAddress:hdrGpuAddr atIndex:0];
          }
          if (gammaGpuAddr) {
            [fsTable setAddress:gammaGpuAddr atIndex:1];
          }
        } else if (gammaGpuAddr) {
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
          if (mirrorLoad == metal_base::LoadAction::Clear) {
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
          if (!renderSyncConsumed) {
            for (std::uint8_t fi = 0u; fi < sync.render.fenceCount; ++fi) {
              if (sync.render.waitFences[fi]) {
                [mirrorEnc waitForFence:metal_direct::objcCast<id<MTLFence>>(
                                            sync.render.waitFences[fi])
                    beforeEncoderStages:MTLStageFragment];
              }
            }
            if (sync.render.needsBarrier) {
              [mirrorEnc barrierAfterQueueStages:(MTLStageFragment | MTLStageBlit)
                                    beforeStages:MTLStageFragment
                               visibilityOptions:sync.render.needsDeviceVisibility
                                                     ? MTL4VisibilityOptionDevice
                                                     : MTL4VisibilityOptionNone];
            }
            renderSyncConsumed = true;
          }
          outPresent.usedMirrorRender = true;
          [mirrorEnc
              setLabel:[NSString stringWithFormat:@"PresentMirror4[seq=%llu]",
                                                  static_cast<unsigned long long>(params.seqId)]];
          [mirrorEnc setArgumentTable:fsTable atStages:MTLRenderStageFragment];
          [mirrorEnc
              setRenderPipelineState:metal_direct::mtlRenderPipeline(
                                         metal_base::MtlRenderPipelineRef{sdrPipeline.handle})];
          [fsTable setTexture:[sourceMtlTex gpuResourceID] atIndex:0];
          if (sampler_) {
            [fsTable setSamplerState:[metal_direct::mtlSampler(
                                         metal_base::MtlSamplerRef{sampler_.handle}) gpuResourceID]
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
      if (useAsyncRing) {
        prepared.asyncRing->markSubmitted(asyncSlot);
        outPresent.asyncRing = std::move(prepared.asyncRing);
        outPresent.asyncSlot = asyncSlot;
        outPresent.asyncSerial = asyncSerial;
        outPresent.asyncGeneration = asyncGeneration;
        outPresent.usedAsyncLatestFrame = true;
        prepared.asyncSlot = AsyncLatestFrameRingState::kInvalidSlot;
        prepared.useAsyncRing = false;
      } else if (output_) {
        output_->schedule(params.seqId);
      } else {
        outPresent.drawable = std::move(prepared.prefetchedDrawable);
        outPresent.minPresentDuration = params.minimumPresentDuration;
        if (params.useClockPacing && params.clockHz >= 24.0) {
          outPresent.presentAtTime =
              clockScheduler_.schedule(CACurrentMediaTime(), params.clockHz, 0.004, 3u);
        }
      }
    }

    result.encoded = true;
    static std::atomic<std::uint64_t> gEncodedPresentOrdinal{0u};
    const std::uint64_t frameOrdinal =
        gEncodedPresentOrdinal.fetch_add(1u, std::memory_order_relaxed) + 1u;
    if (tracing::triggers_active()) {
      const perf::CounterSnapshot curr = perf::snapshot();
      tracing::TriggerPresentSample sample{};
      sample.now_ns = tracing::now_ns();
      sample.frame_ordinal = frameOrdinal;
      sample.cb_gpu_peak_ns = perf::exchangeRecentGpuCbPeakNs();
      sample.refresh_hz = safeRefreshHzU32(prepared.displayCaps.refreshHz);
      sample.draw_calls = curr.drawCalls;
      sample.render_pass_begin = curr.renderPassBegin;
      sample.command_buffers = curr.commandBuffers;
      sample.present_encoded = frameOrdinal;
      sample.present_acquire_wait_ns = curr.presentAcquireWaitNs;
      sample.gpu_cb_time_ns = curr.gpuCommandBufferTimeNs;
      sample.gpu_cb_errors = curr.gpuCommandBufferErrors;
      sample.pipeline_builds = perf::readColdPipelineBuildCount();
      sample.async_present_hitches = perf::readColdAsyncPresentHitchCount();
      tracing::evaluate_present_triggers(sample);
    }
    if (hud_.active()) {
      HudPresentSnapshot snap{};
      if (outPresent.usedAsyncLatestFrame) {
        snap.kind = prepared.layerDisplaySyncEnabled ? HudPresentKind::AsyncDisplaySync
                                                     : HudPresentKind::AsyncUnsynced;
        snap.targetHz = prepared.layerDisplaySyncEnabled
                            ? safeRefreshHzU32(prepared.displayCaps.refreshHz)
                            : 0u;
      } else if (params.useClockPacing) {
        snap.kind = HudPresentKind::Clock;
        snap.targetHz =
            params.clockHz >= 24.0 ? static_cast<std::uint32_t>(std::lround(params.clockHz)) : 0u;
      } else if (params.displaySyncEnabled) {
        snap.kind = HudPresentKind::VSync;
      } else if (params.minimumPresentDuration > 0.0) {
        snap.kind = HudPresentKind::MetalCap;
      } else if (params.cpuFramePeriodNs > 0u) {
        snap.kind = HudPresentKind::CpuCap;
      } else {
        snap.kind = HudPresentKind::Sync;
      }
      snap.maxFrameRate = rtCfg.maxFrameRate;
      snap.lowLatencyPacer = static_cast<util::LowLatencyPacerMode>(rtCfg.lowLatencyPacer);
      snap.preAcquire = (policy_ == AcquirePolicy::PreAcquire);
      snap.hdrActive = hdrActive;
      snap.metalFxActive = outPresent.usedMetalFx;
      snap.usedPresentBlit = outPresent.usedBlit;
      hud_.tickPresent(snap);
    }
    if (!output_ && !useAsyncRing && policy_ == AcquirePolicy::PreAcquire) {
      preAcquireNextDrawable(params.seqId + 1u);
    }
    presentimpl::traceEvent("scheduled", params.seqId, hwnd_);
    return result;
  }
  prepared.cancelUnusedAsyncSlot();
  return result;
}

Presenter::EncodeResult Presenter::encodeCommandsMetal4(metal4::Metal4ActiveRecording& rec,
                                                        metal4::Metal4LayerResidencyTarget& m4ctx,
                                                        const EncodeParams& params,
                                                        const Metal4PresentSync& sync,
                                                        const UploadBytesFn& uploadBytes,
                                                        Metal4PresentOutput& outPresent) {
  auto prepared = prepareCommandsMetal4(m4ctx, params);
  return encodePreparedCommandsMetal4(rec, m4ctx, prepared, sync, uploadBytes, outPresent);
}

bool canCoalescePresentMetal4(resources::Pool& pool, Presenter* presenter,
                              const core::SwapDesc& present, core::Handle sourceHandle,
                              metal4::Metal4LayerResidencyTarget* m4ctx) noexcept {
  if (!presenter) {
    return true;
  }
  if (presenter->hasOffscreenOutput()) {
    return true;
  }
  auto* source = pool.findSurface(sourceHandle.value);
  if (!source || !source->texture) {
    return true;
  }
  if (m4ctx && !presenter->isAttachedToMetal4Queue(m4ctx->queueHandle())) {
    return false;
  }
  const auto& cfg = util::runtimeConfig();
  const auto dispCaps = presenter->queryDisplayCaps();
  const double effectiveRefreshHz =
      dispCaps.refreshHz >= 24.0 ? dispCaps.refreshHz : presentRefreshHz();
  const auto pacing = resolvePresentPacing(
      present.interval, cfg.presentInterval, disableVsyncEnv(), /*forceDisplaySync=*/false,
      cfg.maxFrameRate, static_cast<util::FrameLimiterMode>(cfg.frameLimiterMode),
      effectiveRefreshHz, static_cast<double>(cfg.presentClockHz), dispCaps.isProMotion);
  const bool metalFxSupported = cfg.metalFxSpatial && presenter->supportsMetalFxSpatial();
  const auto [layerWidth, layerHeight] =
      resolveMetalFxLayerDims(present.width, present.height, cfg, metalFxSupported);
  const auto plan = resolvePresentFramePlan(
      pacing.displaySyncEnabled, pacing.minimumPresentDurationSec, pacing.cpuFramePeriodNs,
      pacing.useClockPacing, cfg.asyncPresent, cfg.asyncPresentDisplaySync, cfg.maxFrameRate > 0u,
      cfg.presentClockHz >= 24.0f, /*isOffscreen=*/false,
      util::getenvFlag("DXMT9_METAL_CAPTURE_DESTINATION"), presenter->hasPendingMirror(), cfg.hdr,
      dispCaps.supportsEdr, layerWidth, layerHeight);
  if (!plan.asyncEligible) {
    return false;
  }
  const auto ringPixelFormat = static_cast<metal_base::PixelFormat>(plan.layerPixelFormatRaw);
  const Presenter::AcquireParams acquireParams{
      .width = plan.layerWidth,
      .height = plan.layerHeight,
      .displaySyncEnabled = plan.layerDisplaySyncEnabled,
      .contentsScale = 1.0,
      .maxDrawableCount = kDefaultMetalDrawableCount,
      .seqId = 0u,
      .hdrEnabled = plan.hdrActive,
      .hdrPaperWhiteNits = cfg.hdrPaperWhiteNits,
      .hdrMaxNits = cfg.hdrMaxNits,
  };
  return presenter->matchesCachedLayerProps(acquireParams,
                                            /*forceNonFramebufferOnly=*/metalFxSupported) &&
         presenter->hasReadyAsyncRingFor(plan.layerWidth, plan.layerHeight, ringPixelFormat);
}

bool canAttemptPresentBlitMetal4(resources::Pool& pool, Presenter* presenter,
                                 const core::SwapDesc& present, core::Handle sourceHandle,
                                 bool useAsyncRing) noexcept {
  if (!presenter || presenter->hasOffscreenOutput() || !present.gammaRampIsIdentity) {
    return false;
  }
  if (!useAsyncRing && layerFramebufferOnlyEnabled()) {
    return false;
  }
  const auto* source = pool.findSurface(sourceHandle.value);
  if (!source || !source->texture) {
    return false;
  }
  const bool opaqueAlpha = source->desc.format == core::Format::X8R8G8B8 ||
                           source->desc.format == core::Format::X8B8G8R8;
  return !opaqueAlpha;
}

bool preparePresentMetal4(metal4::Metal4LayerResidencyTarget* m4ctx, resources::Pool& pool,
                          Presenter* presenter, const core::SwapDesc& present,
                          core::Handle sourceHandle, std::uint64_t seqId,
                          Presenter::PreparedMetal4Present& outPrepared) {
  outPrepared = {};
  presentimpl::traceEvent("begin", seqId, present.window.value);
  auto* source = pool.findSurface(sourceHandle.value);
  if (!source || !source->texture) {
    outPrepared.earlyReturn = true;
    presentimpl::traceEvent("missing-source", seqId, present.window.value);
    return false;
  }
  obj_handle_t sourceTextureHandle =
      source->resolveTexture ? source->resolveTexture.handle : source->texture.handle;
  if (!present.windowed) {
    perf::countPresentFullscreen();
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
    outPrepared.earlyReturn = true;
    presentimpl::traceEvent("missing-layer", seqId, present.window.value);
    return false;
  }
  const bool opaqueAlpha = source->desc.format == core::Format::X8R8G8B8 ||
                           source->desc.format == core::Format::X8B8G8R8;
  const auto& cfg = util::runtimeConfig();
  const auto dispCaps =
      presenter->hasOffscreenOutput() ? Presenter::DisplayCaps{} : presenter->queryDisplayCaps();
  const double effectiveRefreshHz =
      dispCaps.refreshHz >= 24.0 ? dispCaps.refreshHz : presentRefreshHz();
  const auto pacing = resolvePresentPacing(
      present.interval, cfg.presentInterval, disableVsyncEnv(), /*forceDisplaySync=*/false,
      cfg.maxFrameRate, static_cast<util::FrameLimiterMode>(cfg.frameLimiterMode),
      effectiveRefreshHz, static_cast<double>(cfg.presentClockHz), dispCaps.isProMotion);
  Presenter::EncodeParams params{};
  params.source = metal_base::MtlTextureRef{sourceTextureHandle};
  params.width = present.width;
  params.height = present.height;
  params.displaySyncEnabled = pacing.displaySyncEnabled;
  params.contentsScale = 1.0;
  params.minimumPresentDuration = pacing.minimumPresentDurationSec;
  params.cpuFramePeriodNs = pacing.cpuFramePeriodNs;
  params.useClockPacing = pacing.useClockPacing;
  params.clockHz = pacing.clockHz;
  params.maxDrawableCount = kDefaultMetalDrawableCount;
  params.opaqueAlpha = opaqueAlpha;
  params.seqId = seqId;
  params.gammaRamp = &present.gammaRamp;
  params.gammaRampIsIdentity = present.gammaRampIsIdentity;
  params.displayCaps = dispCaps;

  outPrepared = presenter->prepareCommandsMetal4(*m4ctx, params);
  return !outPrepared.earlyReturn;
}

bool encodePreparedPresentMetal4(metal4::Metal4ActiveRecording& rec,
                                 metal4::Metal4LayerResidencyTarget* m4ctx, Presenter* presenter,
                                 const core::SwapDesc& present,
                                 Presenter::PreparedMetal4Present& prepared,
                                 const Presenter::Metal4PresentSync& sync,
                                 const Presenter::UploadBytesFn& uploadBytes,
                                 Presenter::Metal4PresentOutput& outPresent) {
  outPresent = {};
  if (!presenter || !m4ctx || prepared.earlyReturn) {
    prepared.cancelUnusedAsyncSlot();
    outPresent.skipped = prepared.result.skipped;
    perf::countPresentSkipped();
    if (prepared.prepareAttempted && present.notifyPresentationStatus) {
      present.notifyPresentationStatus(!prepared.result.acquired);
    }
    return false;
  }
  const auto presentResult =
      presenter->encodePreparedCommandsMetal4(rec, *m4ctx, prepared, sync, uploadBytes, outPresent);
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
  return presentResult.encoded && !presentResult.skipped;
}

bool encodePresentMetal4(metal4::Metal4ActiveRecording& rec,
                         metal4::Metal4LayerResidencyTarget* m4ctx, resources::Pool& pool,
                         Presenter* presenter, const core::SwapDesc& present,
                         core::Handle sourceHandle, std::uint64_t seqId,
                         const Presenter::Metal4PresentSync& sync,
                         const Presenter::UploadBytesFn& uploadBytes,
                         Presenter::Metal4PresentOutput& outPresent) {
  Presenter::PreparedMetal4Present prepared{};
  (void)preparePresentMetal4(m4ctx, pool, presenter, present, sourceHandle, seqId, prepared);
  return encodePreparedPresentMetal4(rec, m4ctx, presenter, present, prepared, sync, uploadBytes,
                                     outPresent);
}

}  // namespace dxmt9
