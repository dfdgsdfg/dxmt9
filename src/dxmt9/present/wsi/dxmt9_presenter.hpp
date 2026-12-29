#pragma once

// Upper-runtime Presenter — per-window wrapper around a metal_base::MtlLayerRef.
//
// Mirrors dxmt's class Presenter (dxmt/src/dxmt/dxmt_presenter.hpp). Each
// Presenter owns the per-hwnd macdrv resources (CAMetalLayer, MetalView,
// macdrv MetalDevice) acquired at construction and released in the
// destructor. The present pipeline + sampler are owned here too — dxmt's
// "fatter" Presenter shape.

#include "present/policy/dxmt9_async_present_ring.hpp"
#include "present/policy/dxmt9_present_policy.hpp"
#include "present/wsi/dxmt9_hud.hpp"
#include "present/wsi/dxmt9_presenter_macdrv.hpp"
#include "metal_base/dxmt9_metal4_recording.hpp"
#include "resources/pool/dxmt9_resource_pool.hpp"
#include "dxmt9/core.hpp"
#include "dxmt9/thread_safety.hpp"
#include "metal_base/dxmt9_objc_handle.hpp"

#include <cstdint>
#include <atomic>
#include <condition_variable>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <thread>
#include <utility>

namespace dxmt9 {

class Device;
class ResidencySetTracker;

// Render-pass initialization policy for a non-drawable present target.
//
// CAMetalLayer drawables retain the production fast path: their present pass
// starts with DontCare because every normal compositor-facing present is
// expected to cover the drawable.  Cold offscreen targets (the replay output
// and the capture mirror) are different: a full-screen triangle can leave a
// one-pixel rasterization fringe untouched, and DontCare makes that fringe
// undefined across fresh Metal processes.  Such targets therefore opt into a
// deterministic zero clear before the textured present blit.
enum class PresentOutputLoadPolicy : std::uint8_t {
  DeterministicClear = 0,
  DontCare = 1,
};

constexpr metal_base::LoadAction resolvePresentLoadAction(bool hasOffscreenOutput,
                                                          PresentOutputLoadPolicy policy) noexcept {
  return hasOffscreenOutput && policy == PresentOutputLoadPolicy::DeterministicClear
             ? metal_base::LoadAction::Clear
             : metal_base::LoadAction::DontCare;
}

struct PresentOutputTarget {
  metal_base::MtlTextureRef texture{};
  metal_base::MtlTextureHandle retainedTexture{};
  std::uint64_t width = 0u;
  std::uint64_t height = 0u;
  PresentOutputLoadPolicy loadPolicy = PresentOutputLoadPolicy::DeterministicClear;
};

class PresentMirrorTicket {
public:
  enum class State : std::uint8_t { Reserved, Encoded, Cancelled };

  bool markEncoded() noexcept {
    State expected = State::Reserved;
    return state_.compare_exchange_strong(expected, State::Encoded, std::memory_order_acq_rel);
  }
  bool cancel() noexcept {
    State expected = State::Reserved;
    return state_.compare_exchange_strong(expected, State::Cancelled, std::memory_order_acq_rel);
  }
  bool encoded() const noexcept { return state_.load(std::memory_order_acquire) == State::Encoded; }

private:
  std::atomic<State> state_{State::Reserved};
};

// Cold replay/testing seam. Implementations replace only drawable acquisition
// and presentation scheduling; Presenter keeps the production PSO, render
// pass, source texture, queue command buffer and completion semantics.
class PresentOutput {
public:
  virtual ~PresentOutput() = default;
  virtual PresentOutputTarget acquire(std::uint64_t seqId) noexcept = 0;
  virtual void schedule(std::uint64_t seqId) noexcept = 0;
};

class OffscreenPresentOutput final : public PresentOutput {
public:
  OffscreenPresentOutput(metal_base::MtlTextureRef texture, std::uint64_t width,
                         std::uint64_t height) noexcept
      : target_{.texture = texture,
                .width = width,
                .height = height,
                .loadPolicy = PresentOutputLoadPolicy::DeterministicClear} {}

  PresentOutputTarget acquire(std::uint64_t seqId) noexcept override;
  void schedule(std::uint64_t seqId) noexcept override;
  std::uint64_t scheduledCount() const noexcept {
    return scheduledCount_.load(std::memory_order_acquire);
  }

private:
  PresentOutputTarget target_{};
  std::atomic<std::uint64_t> scheduledCount_{0u};
};

// Owned offscreen Metal texture target for desktop/NULL-window headless swap
// chains (R-CORE-WSI-1.1). Unlike a null-Presenter no-op, every Present runs
// the full Metal 4 present pass into a residency-tracked BGRA8Unorm texture
// owned by this object, supporting resize and pixel readback verification.
class HeadlessPresentOutput final : public PresentOutput {
public:
  HeadlessPresentOutput(metal_base::MtlDeviceRef device, std::uint32_t width, std::uint32_t height,
                        ResidencySetTracker* residencySet = nullptr) noexcept;
  ~HeadlessPresentOutput() override;

  HeadlessPresentOutput(const HeadlessPresentOutput&) = delete;
  HeadlessPresentOutput& operator=(const HeadlessPresentOutput&) = delete;

  bool valid() const noexcept;
  bool resize(std::uint32_t width, std::uint32_t height) noexcept;

  PresentOutputTarget acquire(std::uint64_t seqId) noexcept override;
  void schedule(std::uint64_t seqId) noexcept override;

  metal_base::MtlTextureRef texture() const noexcept;
  std::uint32_t width() const noexcept;
  std::uint32_t height() const noexcept;
  std::uint64_t scheduledCount() const noexcept {
    return scheduledCount_.load(std::memory_order_acquire);
  }

private:
  bool allocateLocked(std::uint32_t width, std::uint32_t height) noexcept DXMT9_REQUIRES(mutex_);
  void releaseLocked() noexcept DXMT9_REQUIRES(mutex_);

  metal_base::MtlDeviceHandle device_{};
  ResidencySetTracker* residencySet_ = nullptr;
  mutable std::mutex mutex_;
  metal_base::MtlTextureHandle texture_ DXMT9_GUARDED_BY(mutex_){};
  std::uint32_t width_ DXMT9_GUARDED_BY(mutex_) = 0u;
  std::uint32_t height_ DXMT9_GUARDED_BY(mutex_) = 0u;
  std::atomic<std::uint64_t> scheduledCount_{0u};
};

inline constexpr uint32_t kDefaultMetalDrawableCount = 3;

// Present-drawable acquire policy (`Sync` default vs opt-in `PreAcquire` via
// `DXMT9_PRESENT_PREACQUIRE`). Resolved once per process and cached in
// `Presenter::policy_`.
enum class AcquirePolicy : uint32_t {
  Sync = 0,    // default — acquire inline on the Present CB.
  PreAcquire,  // DXMT9_PRESENT_PREACQUIRE — prefetch via background thread.
};

// Pure resolver — takes explicit env string (nullptr / "" / "0" -> Sync).
AcquirePolicy resolveAcquirePolicy(const char* preAcquireEnv);

// Process-once env reader for DXMT9_PRESENT_PREACQUIRE.
AcquirePolicy resolveAcquirePolicyFromEnv();

// DXMT9_DISABLE_VSYNC — runtime "vsync off" override. When set to a
// non-empty non-"0" value, the presenter forces both
// CAMetalLayer.displaySyncEnabled and the software
// minimumPresentDuration pacing to off, regardless of the D3D9
// PresentationInterval the app requested. This is the production-side
// counterpart to per-swapchain D3DPRESENT_INTERVAL_IMMEDIATE — useful
// for benchmarking, perf triage, and user-controlled "vsync off"
// without modifying the D3D9 app.
//
// `env` is the env-string to evaluate (caller-supplied for testability).
// Returns true iff the string activates the disable.
bool resolveDisableVsync(const char* env);

class Presenter {
public:
  struct DisplayCaps {
    double refreshHz = 60.0;
    bool isProMotion = false;
    bool supportsEdr = false;
  };
  struct DisplayCapsCache;

  struct AcquireParams {
    uint32_t width = 0;
    uint32_t height = 0;
    bool displaySyncEnabled = true;
    double contentsScale = 1.0;
    uint32_t maxDrawableCount = kDefaultMetalDrawableCount;
    uint64_t seqId = 0;
    bool hdrEnabled = false;
    float hdrPaperWhiteNits = 200.0f;
    float hdrMaxNits = 1000.0f;
  };

  struct EncodeParams {
    metal_base::MtlTextureRef source;     // backbuffer texture (resolve target for MSAA)
    uint32_t width = 0;                   // drawable width
    uint32_t height = 0;                  // drawable height
    bool displaySyncEnabled = true;       // vsync
    double contentsScale = 1.0;           // CAMetalLayer.contentsScale
    double minimumPresentDuration = 0.0;  // presentDrawableAfterMinimumDuration
    std::uint64_t cpuFramePeriodNs = 0;   // CPU deadline fallback for non-divisor frame limits
    bool useClockPacing = false;          // ProMotion clock pacing (presentAtTime:)
    double clockHz = 0.0;                 // target clock rate in Hz
    uint32_t maxDrawableCount = kDefaultMetalDrawableCount;  // CAMetalLayer.maximumDrawableCount
    bool opaqueAlpha = false;                                // X8R8G8B8/X8B8G8R8 → force alpha=1
    uint64_t seqId = 0;                                      // for trace events
    // G2-B Option A — per-present gamma ramp. When gammaRampIsIdentity is
    // true the encoder selects the standard textured-blit PSO (fast path,
    // matches the pre-G2-B present behavior); when false the encoder
    // selects the gamma-apply PSO variant and uploads the 1.5 KB ramp via
    // setFragmentBytes(buffer 0). The pointer is borrowed from
    // SwapDesc::gammaRamp; encoders::encodePresent populates both fields
    // from the SwapDesc snapshot.
    const core::GammaRamp* gammaRamp = nullptr;
    bool gammaRampIsIdentity = true;
    std::optional<DisplayCaps> displayCaps{};
  };

  struct EncodeResult {
    bool acquired = false;  // nextDrawable succeeded
    bool encoded = false;   // render encoder was opened + committed
    bool skipped = false;   // frame intentionally skipped (no barrier/encode emitted)
  };

  struct Metal4PresentStageSync {
    bool needsBarrier = false;
    bool needsDeviceVisibility = false;
    std::uint8_t fenceCount = 0u;
    std::array<void*, 8> waitFences{};
  };

  struct Metal4PresentSync {
    bool allowBlit = false;
    Metal4PresentStageSync blit{};
    Metal4PresentStageSync render{};
    void* updateFence = nullptr;
  };

  struct Metal4PresentOutput {
    metal_base::MtlDrawableHandle drawable{};
    double minPresentDuration = 0.0;
    double presentAtTime = 0.0;
    bool encoded = false;
    bool skipped = false;
    bool usedBlit = false;
    bool usedMetalFx = false;
    bool usedMirrorRender = false;
    bool fenceUpdated = false;
    std::shared_ptr<AsyncLatestFrameRingState> asyncRing{};
    std::size_t asyncSlot = AsyncLatestFrameRingState::kInvalidSlot;
    std::uint64_t asyncSerial = 0u;
    std::uint64_t asyncGeneration = 0u;
    bool usedAsyncLatestFrame = false;
  };

  struct PreparedMetal4Present {
    EncodeParams params{};
    DisplayCaps displayCaps{};
    bool hdrActive = false;
    bool applyGamma = false;
    bool sourceIsFloat = false;
    bool metalFxSupported = false;
    uint32_t layerWidth = 0u;
    uint32_t layerHeight = 0u;
    metal_base::MtlRenderPipelineRef sdrPipeline{};
    metal_base::MtlRenderPipelineRef pipeline{};
    bool useAsyncRing = false;
    std::shared_ptr<AsyncLatestFrameRingState> asyncRing{};
    std::size_t asyncSlot = AsyncLatestFrameRingState::kInvalidSlot;
    std::uint64_t asyncSerial = 0u;
    std::uint64_t asyncGeneration = 0u;
    PresentOutputTarget outputTarget{};
    metal_base::MtlDrawableHandle prefetchedDrawable{};
    metal_base::MtlDrawableRef drawable{};
    EncodeResult result{};
    bool earlyReturn = false;
    bool hasPendingMirror = false;

    bool needsDrawableSync() const noexcept {
      return !useAsyncRing && !outputTarget.texture && drawable;
    }

    void cancelUnusedAsyncSlot() noexcept {
      if (useAsyncRing && asyncRing && asyncSlot != AsyncLatestFrameRingState::kInvalidSlot) {
        asyncRing->cancelAcquired(asyncSlot);
        asyncRing.reset();
        asyncSlot = AsyncLatestFrameRingState::kInvalidSlot;
        useAsyncRing = false;
      }
    }
  };

  DisplayCaps queryDisplayCaps() const noexcept;
  void resetClockScheduler() noexcept { clockScheduler_.reset(); }
  bool hasReadyAsyncRingFor(uint32_t width, uint32_t height,
                            metal_base::PixelFormat pixelFormat) const noexcept;
  bool matchesCachedLayerProps(const AcquireParams& params,
                               bool forceNonFramebufferOnly = false) const noexcept;
  bool isAttachedToMetal4Queue(void* queueHandle) const noexcept {
    return attachedMetal4Queue_ == queueHandle;
  }
  bool hasPendingMirror() const noexcept {
    return hasPendingMirror_.load(std::memory_order_acquire);
  }
  bool supportsMetalFxSpatial() const noexcept;

  /// Zero-allocation POD callback to upload gamma ramp bytes into the active
  /// command buffer's GPU-visible constant ring.
  struct UploadBytesCallback {
    using Fn = std::uint64_t (*)(void* userData, const void* data, std::size_t bytes) noexcept;
    Fn fn = nullptr;
    void* userData = nullptr;

    constexpr UploadBytesCallback() noexcept = default;
    constexpr UploadBytesCallback(Fn f, void* u) noexcept : fn(f), userData(u) {}

    explicit constexpr operator bool() const noexcept { return fn != nullptr; }
    std::uint64_t invoke(const void* data, std::size_t bytes) const noexcept {
      return fn ? fn(userData, data, bytes) : 0u;
    }
  };
  static_assert(std::is_trivially_copyable_v<UploadBytesCallback>,
                "UploadBytesCallback must remain trivially copyable POD");
  using UploadBytesFn = UploadBytesCallback;

  // Adopt the protocol-qualified hwnd binding up-front; on failure valid()
  // is false. ExtEscape layers are borrowed and pinned by PE's Wine surface
  // token; the exact legacy path owns its macdrv handles locally.
  // `archive` is a borrowed pointer (owned by DeviceImpl) used for pipeline
  // archive lookup — pass nullptr to skip.
  Presenter(metal_base::MtlDeviceRef device, uint64_t hwnd, uint32_t protocol, uint64_t layerToken,
            metal_base::MtlArchiveHandle* archive);
  Presenter(metal_base::MtlDeviceRef device, std::shared_ptr<PresentOutput> output,
            metal_base::MtlArchiveHandle* archive);
  ~Presenter();

  Presenter(const Presenter&) = delete;
  Presenter& operator=(const Presenter&) = delete;

  bool hasOffscreenOutput() const noexcept { return static_cast<bool>(output_); }
  bool valid() const noexcept { return output_ || acquisition_.valid(); }
  uint64_t hwnd() const noexcept { return hwnd_; }
  metal_base::MtlLayerRef layer() const noexcept { return layer_; }
  AcquirePolicy acquirePolicy() const noexcept { return policy_; }

  EncodeResult encodeCommandsMetal4(metal4::Metal4ActiveRecording& rec,
                                    metal4::Metal4LayerResidencyTarget& m4ctx,
                                    const EncodeParams& params, const Metal4PresentSync& sync,
                                    const UploadBytesFn& uploadBytes,
                                    Metal4PresentOutput& outPresent);
  PreparedMetal4Present prepareCommandsMetal4(metal4::Metal4LayerResidencyTarget& m4ctx,
                                              const EncodeParams& params);
  EncodeResult encodePreparedCommandsMetal4(metal4::Metal4ActiveRecording& rec,
                                            metal4::Metal4LayerResidencyTarget& m4ctx,
                                            PreparedMetal4Present& prepared,
                                            const Metal4PresentSync& sync,
                                            const UploadBytesFn& uploadBytes,
                                            Metal4PresentOutput& outPresent);
  void preAcquireNextDrawable(uint64_t seqId);
  bool reservePresentMirror(PresentOutputTarget target,
                            std::shared_ptr<PresentMirrorTicket> ticket) noexcept;
  void cancelPresentMirror(const std::shared_ptr<PresentMirrorTicket>& ticket) noexcept;

private:
  // Return the pipeline future for the requested variant, kicking off the
  // build if this is the first request. `applyGamma=true` selects the
  // gamma-apply PSO variant; the identity / non-applied fast-path remains
  // the standard textured-blit PSO so apps that never call SetGammaRamp
  // pay no extra cost.
  std::shared_future<metal_base::MtlRenderPipelineHandle>& pipelineFor(bool opaqueAlpha,
                                                                       bool applyGamma);
  bool configureLayer(const AcquireParams& params, bool forceNonFramebufferOnly = false);
  bool ensureAsyncPresentResources(uint32_t width, uint32_t height,
                                   metal_base::PixelFormat pixelFormat,
                                   metal4::Metal4LayerResidencyTarget& m4ctx,
                                   bool* outTimedOut = nullptr);
  void runAsyncPresentLoop();
  void shutdownAsyncPresenter();
  metal_base::MtlDrawableHandle takeOrWaitForPrefetchedDrawable();
  void discardPrefetchedDrawable();
  void runPreAcquireLoop();
  bool takePresentMirror(PresentOutputTarget& target,
                         std::shared_ptr<PresentMirrorTicket>& ticket) noexcept;

  metal_base::MtlDeviceRef device_{};
  uint64_t hwnd_ = 0;
  presentimpl::LayerAcquisition acquisition_{};
  metal_base::MtlLayerRef layer_{};
  std::shared_ptr<PresentOutput> output_{};
  // Acquire policy is resolved once at construction from env (process-
  // wide cache). Branch sites read this directly instead of going
  // through scattered env-parsing lambdas.
  AcquirePolicy policy_ = AcquirePolicy::Sync;
  // Pipeline cache — four variants: alpha-preserving / alpha-forced-to-1
  // crossed with identity-gamma (default present) / gamma-apply (G2-B
  // Option A). std::shared_future lets concurrent encodeCommands calls
  // share the result of a single async build. Lazy: the gamma variants
  // are not constructed until the first non-identity SetGammaRamp present
  // selects them, so the steady-state cost for apps that never call
  // SetGammaRamp is exactly one pipeline build per opaqueAlpha flavor.
  // Cached resolved PSOs (indexed by (applyGamma ? 2 : 0) | (opaqueAlpha ? 1 : 0))
  // so steady-state Present avoids copying/dereferencing std::shared_future per frame.
  metal_base::MtlRenderPipelineRef resolvePipeline(bool opaqueAlpha, bool applyGamma);
  metal_base::MtlRenderPipelineRef resolveHdrPipeline(bool opaqueAlpha, bool sourceIsFloat,
                                                      bool applyGamma);
  std::array<metal_base::MtlRenderPipelineHandle, 4> resolvedPipelines_{};
  std::array<metal_base::MtlRenderPipelineHandle, 8> resolvedHdrPipelines_{};
  std::array<std::shared_future<metal_base::MtlRenderPipelineHandle>, 8> hdrPipelines_{};
  std::shared_future<metal_base::MtlRenderPipelineHandle> pipelineAlpha_{};
  std::shared_future<metal_base::MtlRenderPipelineHandle> pipelineOpaque_{};
  std::shared_future<metal_base::MtlRenderPipelineHandle> pipelineGammaAlpha_{};
  std::shared_future<metal_base::MtlRenderPipelineHandle> pipelineGammaOpaque_{};
  metal_base::MtlSamplerHandle sampler_{};
  struct ReservedPresentMirror {
    PresentOutputTarget target{};
    std::shared_ptr<PresentMirrorTicket> ticket{};
  };
  std::atomic<bool> hasPendingMirror_{false};
  std::mutex mirrorMutex_{};
  std::optional<ReservedPresentMirror> mirror_ DXMT9_GUARDED_BY(mirrorMutex_){};
  metal_base::LayerProps cachedLayerProps_{};
  uint32_t cachedMaxDrawableCount_ = 0;
  bool cachedLayerPropsValid_ = false;
  void* attachedMetal4Queue_ = nullptr;
  std::mutex preAcquireMutex_{};
  std::condition_variable preAcquireCv_{};
  std::thread preAcquireThread_{};
  metal_base::MtlDrawableHandle prefetchedDrawable_ DXMT9_GUARDED_BY(preAcquireMutex_){};
  uint64_t preAcquireSeqId_ DXMT9_GUARDED_BY(preAcquireMutex_) = 0;
  uint64_t preAcquireGeneration_ DXMT9_GUARDED_BY(preAcquireMutex_) = 0;
  bool preAcquireStop_ DXMT9_GUARDED_BY(preAcquireMutex_) = false;
  bool preAcquireRequested_ DXMT9_GUARDED_BY(preAcquireMutex_) = false;
  bool preAcquireInFlight_ DXMT9_GUARDED_BY(preAcquireMutex_) = false;

  // Borrowed from DeviceImpl; used by the async pipeline builder.
  metal_base::MtlArchiveHandle* archive_ = nullptr;
  metal_base::RetainedObjC<metal_base::Mtl4RenderPassDescTag> reusablePresentPassDesc4_{};
  HudOverlay hud_{};
  std::uint64_t lastPresentSteadyNs_ = 0;
  PresentClockScheduler clockScheduler_{};
  LowLatencyFramePacer lowLatencyPacer_{};
  std::shared_ptr<AsyncLatestFrameRingState> asyncRing_{};
  mutable std::mutex asyncSlotsMutex_{};
  std::array<metal_base::MtlTextureHandle, AsyncLatestFrameRingState::kSlotCount> asyncSlotTextures_
      DXMT9_GUARDED_BY(asyncSlotsMutex_){};
  uint32_t asyncSlotWidth_ DXMT9_GUARDED_BY(asyncSlotsMutex_) = 0u;
  uint32_t asyncSlotHeight_ DXMT9_GUARDED_BY(asyncSlotsMutex_) = 0u;
  uint32_t asyncSlotFormat_ DXMT9_GUARDED_BY(asyncSlotsMutex_) = 0u;
  metal_base::RetainedObjC<metal_base::MtlCommandQueueTag> asyncPresentQueue_{};
  metal4::Metal4LayerResidencyTarget* asyncResidencyOwner_ = nullptr;
  std::thread asyncPresentThread_{};
  bool asyncThreadStarted_ = false;
  bool hdrWarnedOnce_ = false;
  std::shared_ptr<DisplayCapsCache> displayCapsCache_{};
  // R-BACK-6.15: lazily allocated Metal 4 MetalFX Spatial scaler cache.
  metal_base::RetainedObjC<metal_base::Mtl4CompilerTag> metalFxCompiler_{};
  metal_base::RetainedObjC<metal_base::Mtl4FxSpatialScalerTag> metalFxScaler_{};
  uint32_t metalFxSrcW_ = 0u;
  uint32_t metalFxSrcH_ = 0u;
  uint32_t metalFxDstW_ = 0u;
  uint32_t metalFxDstH_ = 0u;
  uint32_t metalFxSrcFmt_ = 0u;
  uint32_t metalFxDstFmt_ = 0u;
  bool metalFxPerceptual_ = false;
  bool metalFxWarnedOnce_ = false;
};

// Orchestrates a present: resolves the source surface via `pool`, builds
// EncodeParams from `present`, calls Presenter::encodeCommands, and fires
// present.notifyPresentationStatus based on the nextDrawable outcome.
// Returns true if the presenter drew (caller may then set a
// discard-after-present flag).
//
// `presenter` is the queue-resolved binding (CommandQueue::lookupPresenter
// on `present.presentId`); a null pointer means the swapchain either
// never had a layer (test path) or was destroyed between submission and
// encode — both fall through to a skipped present.
bool canCoalescePresentMetal4(resources::Pool& pool, Presenter* presenter,
                              const core::SwapDesc& present, core::Handle sourceHandle,
                              metal4::Metal4LayerResidencyTarget* m4ctx = nullptr) noexcept;

bool canAttemptPresentBlitMetal4(resources::Pool& pool, Presenter* presenter,
                                 const core::SwapDesc& present, core::Handle sourceHandle,
                                 bool useAsyncRing = false) noexcept;

bool preparePresentMetal4(metal4::Metal4LayerResidencyTarget* m4ctx, resources::Pool& pool,
                          Presenter* presenter, const core::SwapDesc& present,
                          core::Handle sourceHandle, std::uint64_t seqId,
                          Presenter::PreparedMetal4Present& outPrepared);

bool encodePreparedPresentMetal4(metal4::Metal4ActiveRecording& rec,
                                 metal4::Metal4LayerResidencyTarget* m4ctx, Presenter* presenter,
                                 const core::SwapDesc& present,
                                 Presenter::PreparedMetal4Present& prepared,
                                 const Presenter::Metal4PresentSync& sync,
                                 const Presenter::UploadBytesFn& uploadBytes,
                                 Presenter::Metal4PresentOutput& outPresent);

bool encodePresentMetal4(metal4::Metal4ActiveRecording& rec,
                         metal4::Metal4LayerResidencyTarget* m4ctx, resources::Pool& pool,
                         Presenter* presenter, const core::SwapDesc& present,
                         core::Handle sourceHandle, std::uint64_t seqId,
                         const Presenter::Metal4PresentSync& sync,
                         const Presenter::UploadBytesFn& uploadBytes,
                         Presenter::Metal4PresentOutput& outPresent);

}  // namespace dxmt9
