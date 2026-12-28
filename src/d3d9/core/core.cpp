#include "dxmt9/core.hpp"
#include "core_private.hpp"
#include "dxmt9/assert.hpp"
#include "metal/runtime/dxmt9_device.hpp"
#include "config/config.hpp"
#include "log/log.hpp"
#include "wire/generated/d3d9_present_params_tables.generated.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <numeric>
#include <optional>
#include <sstream>
#include <type_traits>

namespace dxmt9::core {

namespace {

class QueryResetScope {
public:
  explicit QueryResetScope(std::atomic<bool>& resetting) noexcept : resetting_(&resetting) {
    resetting_->store(true, std::memory_order_release);
  }
  ~QueryResetScope() { resetting_->store(false, std::memory_order_release); }
  QueryResetScope(const QueryResetScope&) = delete;
  QueryResetScope& operator=(const QueryResetScope&) = delete;

private:
  std::atomic<bool>* resetting_;
};

std::optional<u32> parseEnvU32(const char* name) {
  return dxmt9::util::getenvU32(name);
}

std::string getenvString(const char* name) {
  return dxmt9::util::getenvString(name);
}

void parseFrameList(const std::string& text, std::vector<u32>& out) {
  std::size_t start = 0;
  while (start < text.size()) {
    const auto comma = text.find(',', start);
    const auto end = comma == std::string::npos ? text.size() : comma;
    if (end > start) {
      const auto token = text.substr(start, end - start);
      char* tail = nullptr;
      const unsigned long value = std::strtoul(token.c_str(), &tail, 10);
      if (tail != token.c_str() && tail && *tail == '\0' &&
          value <= std::numeric_limits<u32>::max()) {
        out.push_back(static_cast<u32>(value));
      }
    }
    if (comma == std::string::npos) {
      break;
    }
    start = comma + 1;
  }
}

bool parseFrameRange(const std::string& text, u32& start, u32& end, u32& interval) {
  std::array<unsigned long, 3> values{0, 0, 1};
  std::size_t count = 0;
  std::size_t pos = 0;
  while (count < values.size() && pos <= text.size()) {
    const auto colon = text.find(':', pos);
    const auto partEnd = colon == std::string::npos ? text.size() : colon;
    if (partEnd == pos) {
      return false;
    }
    const auto token = text.substr(pos, partEnd - pos);
    char* tail = nullptr;
    values[count] = std::strtoul(token.c_str(), &tail, 10);
    if (tail == token.c_str() || !tail || *tail != '\0' ||
        values[count] > std::numeric_limits<u32>::max()) {
      return false;
    }
    ++count;
    if (colon == std::string::npos) {
      break;
    }
    pos = colon + 1;
  }
  if (count < 2 || values[1] < values[0] || values[2] == 0) {
    return false;
  }
  start = static_cast<u32>(values[0]);
  end = static_cast<u32>(values[1]);
  interval = static_cast<u32>(values[2]);
  return true;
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

}  // namespace

// hashBytes / hashString moved to src/util/util_hash.cpp so the ELF
// winemetal_dxmt9.so unix module can link them without pulling d3d9 in.

Device::Device(AdapterInfo adapter, BackendLimits limits, PresentParameters params,
               u32 behaviorFlags, std::shared_ptr<dxmt9::Device> upperDevice, bool extendedDevice)
    : adapter_(std::move(adapter)),
      limits_(limits),
      caps_(makeDefaultCaps(limits_)),
      upperDevice_(std::move(upperDevice)),
      presentParameters_(normalizePresentParameters(adapter_, params)),
      behaviorFlags_(behaviorFlags),
      extendedDevice_(extendedDevice) {
  deviceLost_ = false;
  maximumFrameLatency_ = kDefaultFrameLatency;
  // Identity ramp baseline — entries[i] = i << 8 per channel. Apps that
  // never call SetGammaRamp see the identity shadow in GetGammaRamp and
  // the unix-side presenter routes through the no-op fast-path.
  for (u32 i = 0; i < kMaxGammaRampEntries; ++i) {
    const u16 v = static_cast<u16>(i << 8);
    gammaRamp_.red[i] = v;
    gammaRamp_.green[i] = v;
    gammaRamp_.blue[i] = v;
  }
  gammaRampIsIdentity_ = true;
  if (upperDevice_) {
    upperDevice_->setMaxFrameLatency(maximumFrameLatency_);
  }
  experimentCapture_.path = getenvString("DXMT9_EXPERIMENT_CAPTURE_PATH");
  experimentCapture_.dir = getenvString("DXMT9_EXPERIMENT_CAPTURE_DIR");
  experimentCapture_.frame = parseEnvU32("DXMT9_CAPTURE_FRAME").value_or(0);
  parseFrameList(getenvString("DXMT9_CAPTURE_FRAMES"), experimentCapture_.frames);
  const auto range = getenvString("DXMT9_CAPTURE_RANGE");
  if (!range.empty()) {
    if (!parseFrameRange(range, experimentCapture_.rangeStart, experimentCapture_.rangeEnd,
                         experimentCapture_.rangeInterval)) {
      experimentCapture_.rangeStart = 0;
      experimentCapture_.rangeEnd = 0;
      experimentCapture_.rangeInterval = 0;
    }
  }
}

Device::~Device() {
  if (upperDevice_) {
    upperDevice_->flush();
  }
  completeUpTo(submittedSequenceId_);
  // SeqIdSafety / drain-before-teardown: pending work is drained before the
  // default-pool resources are invalidated.
  DXMT9_ASSERT(completedSequenceId_ == submittedSequenceId_);
  invalidateDefaultPoolResources();
}

HResult Device::testCooperativeLevel() const {
  const auto phase = dxmt9::d3d9::generated::deriveDevicePhase(
      extendedDevice_, false, false, false, deviceLost_.load(std::memory_order_acquire));
  const auto outcome = dxmt9::d3d9::generated::queryCooperativeLevel(extendedDevice_, phase);
  switch (outcome) {
    case dxmt9::d3d9::generated::LifecycleOutcome::Ok:
      return D3D_OK;
    case dxmt9::d3d9::generated::LifecycleOutcome::DeviceNotReset:
      return D3DERR_DEVICENOTRESET;
    default:
      return D3DERR_DEVICELOST;
  }
}

HResult Device::checkDeviceState() const {
  const auto phase = dxmt9::d3d9::generated::deriveDevicePhase(
      extendedDevice_, false, false, false, deviceLost_.load(std::memory_order_acquire));
  const auto outcome = dxmt9::d3d9::generated::queryCheckDeviceState(phase, presentOccluded_);
  switch (outcome) {
    case dxmt9::d3d9::generated::LifecycleOutcome::Ok:
      return D3D_OK;
    case dxmt9::d3d9::generated::LifecycleOutcome::PresentOccluded:
      return S_PRESENT_OCCLUDED;
    case dxmt9::d3d9::generated::LifecycleOutcome::DeviceNotReset:
      return D3DERR_DEVICENOTRESET;
    default:
      return D3DERR_DEVICELOST;
  }
}

SwapDesc Device::snapshotSwapDesc() const {
  SwapDesc desc;
  desc.window = presentParameters_.deviceWindow;
  desc.width = std::max(1u, presentParameters_.backBufferWidth);
  desc.height = std::max(1u, presentParameters_.backBufferHeight);
  desc.format = presentParameters_.backBufferFormat;
  desc.interval = presentParameters_.presentationInterval;
  desc.windowed = presentParameters_.windowed;
  desc.backBufferCount = std::max(1u, presentParameters_.backBufferCount);
  desc.displaySyncEnabled = presentParameters_.presentationInterval != PresentInterval::Immediate;
  desc.multiSampleType = presentParameters_.multiSampleType;
  desc.gammaRamp = gammaRamp_;
  desc.gammaRampIsIdentity = gammaRampIsIdentity_;
  if (!swapChains_.empty()) {
    if (auto backBuffer = swapChains_[0]->backBuffer()) {
      desc.sourceSurface = backBuffer->handle();
    }
    desc.presentId = swapChains_[0]->snapshotPresentId();
  }
  return desc;
}

SwapDesc Device::snapshotSwapDescForSource(Handle sourceSurface) const {
  if (sourceSurface) {
    std::lock_guard lock(resourceRegistryMutex_);
    auto matchesSwapChain = [&](const std::shared_ptr<SwapChain>& sc) -> bool {
      if (!sc) return false;
      const u32 count = sc->backBufferCount();
      for (u32 i = 0u; i < count; ++i) {
        if (auto bb = sc->backBuffer(i); bb && bb->handle() == sourceSurface) {
          return true;
        }
      }
      return false;
    };
    auto buildMatched = [&](const std::shared_ptr<SwapChain>& sc) {
      auto desc = makeSwapDesc(sc->params());
      desc.sourceSurface = sourceSurface;
      desc.presentId = sc->snapshotPresentId();
      desc.gammaRamp = gammaRamp_;
      desc.gammaRampIsIdentity = gammaRampIsIdentity_;
      return desc;
    };
    for (const auto& sc : swapChains_) {
      if (matchesSwapChain(sc)) return buildMatched(sc);
    }
    for (const auto& weak : additionalSwapChains_) {
      if (auto sc = weak.lock(); sc && matchesSwapChain(sc)) {
        return buildMatched(sc);
      }
    }
  }
  auto desc = snapshotSwapDesc();
  if (sourceSurface) {
    desc.sourceSurface = sourceSurface;
  }
  return desc;
}

HResult Device::presentEx(const Rect* sourceRect, const Rect* destRect,
                          Handle destinationWindowOverride, const void* dirtyRegion, u32 flags) {
  (void)sourceRect;
  (void)destRect;
  (void)destinationWindowOverride;
  (void)dirtyRegion;
  (void)flags;
  if (deviceLost_) {
    return D3DERR_DEVICELOST;
  }
  auto desc = snapshotSwapDesc();
  const auto submitResult = submitPresentInternal(desc);
  if (submitResult != D3D_OK) {
    deviceLost_ = true;
    return submitResult;
  }
  completeUpTo(submittedSequenceId_);
  ++presentCount_;
  maybeCaptureExperimentFrame();
  // SeqIdSafety: a completed present must not outrun the submitted sequence.
  DXMT9_ASSERT(completedSequenceId_ == submittedSequenceId_);
  return D3D_OK;
}

HResult Device::reset(const PresentParameters& params) {
  if (const auto hr = validatePresentParameters(params, extendedDevice_); hr != D3D_OK) {
    return hr;
  }
  return resetValidated(params, /*isExReset=*/extendedDevice_);
}

HResult Device::resetEx(const PresentParameters& params, const DisplayModeEx* fullscreenMode) {
  if (const auto hr = validatePresentParameters(params, true); hr != D3D_OK) {
    return hr;
  }
  if (const auto hr = validateFullscreenModeRelation(params, fullscreenMode); hr != D3D_OK) {
    return hr;
  }
  return resetValidated(applyFullscreenMode(params, fullscreenMode), /*isExReset=*/true);
}

HResult Device::resetValidated(const PresentParameters& params, bool isExReset) {
  const auto normalized = normalizePresentParameters(adapter_, params);
  if (!supportsFullscreenTarget(normalized, limits_)) return D3DERR_INVALIDCALL;
  if (queryDeviceEpoch_.load(std::memory_order_acquire) == std::numeric_limits<u64>::max())
    return D3DERR_DEVICELOST;
  QueryResetScope queryResetScope(queryResetInProgress_);
  presentParameters_ = normalized;
  deviceLost_ = false;
  presentOccluded_ = false;
  if (upperDevice_) {
    upperDevice_->flush();
  }
  if (activeGpuOcclusionScope_) {
    // DirectWire owns occlusion scopes inside the encode queue rather than
    // DeviceImpl::setOcclusionScope; only invoke setOcclusionScope on backends
    // that opt into Metal-side direct occlusion scopes without DirectEncodeQueue.
    if (!upperDevice_) return D3DERR_DEVICELOST;
    if (!upperDevice_->directEncodeQueue() && !upperDevice_->setOcclusionScope({})) {
      return D3DERR_DEVICELOST;
    }
    activeGpuOcclusionScope_.reset();
  }
  activeOcclusionQuery_.reset();
  activeOcclusionCount_ = 0;
  completeUpTo(submittedSequenceId_);
  // DeviceResetDrain::NoPrematureResetReclaim: Reset waits for queued work to
  // drain before invalidating default-pool/swapchain backings.
  DXMT9_ASSERT(completedSequenceId_ == submittedSequenceId_);
  // Per D3D9Ex spec (DeviceLifecycleSemantics.lean, F-CORE-2.2), POOL_DEFAULT
  // resources survive ResetEx; only non-Ex Reset invalidates them.
  if (!isExReset) {
    invalidateDefaultPoolResources();
  }
  // Only the primary implicit swapchain (index 0) adopts the Reset parameters;
  // additional swapchains retain their own dimensions/window/format.
  if (!swapChains_.empty() && swapChains_[0]) {
    swapChains_[0]->resize(presentParameters_);
  }
  submittedSequenceId_ = 0;
  completedSequenceId_ = 0;
  // Async receipts refer to the old device issue epoch even though the upper
  // queue's actual publication/completion waterlines remain monotone.
  ++queryDeviceEpoch_;
  presentCount_ = 0;
  experimentCapture_.captured = false;
  if (upperDevice_) {
    upperDevice_->setMaxFrameLatency(maximumFrameLatency_);
  }
  return D3D_OK;
}

HResult Device::setMaximumFrameLatency(u32 latency) {
  if (latency > kMaxFrameLatency) {
    return D3DERR_INVALIDCALL;
  }
  maximumFrameLatency_ = latency == 0 ? kDefaultFrameLatency : latency;
  if (upperDevice_) {
    upperDevice_->setMaxFrameLatency(maximumFrameLatency_);
  }
  return D3D_OK;
}

HResult Device::waitForVBlank(size_t swapChainIndex) {
  auto chain = swapChain(swapChainIndex);
  if (!chain) {
    return D3DERR_INVALIDCALL;
  }
  if (upperDevice_) {
    auto vblankDesc = makeSwapDesc(chain->params());
    vblankDesc.presentId = chain->snapshotPresentId();
    return upperDevice_->waitForVBlank(vblankDesc);
  }
  return D3D_OK;
}

void Device::setGammaRamp(const GammaRamp* ramp) noexcept {
  if (!ramp) return;
  gammaRamp_ = *ramp;
  // Identity check — D3D9's documented identity table is entries[i] = i << 8
  // per channel. Recomputed lazily so the unix presenter only checks one
  // bool to decide whether to enable the gamma-apply encoder. Worst-case
  // 768 u16 compares; an order-of-magnitude cheaper than one 1.5 KB
  // setFragmentBytes per present.
  bool identity = true;
  for (u32 i = 0; identity && i < kMaxGammaRampEntries; ++i) {
    const u16 expected = static_cast<u16>(i << 8);
    if (gammaRamp_.red[i] != expected || gammaRamp_.green[i] != expected ||
        gammaRamp_.blue[i] != expected) {
      identity = false;
    }
  }
  gammaRampIsIdentity_ = identity;
}

HResult Device::checkDeviceMultiSampleType(Format format, MultiSampleType type) const {
  if (type == MultiSampleType::None) {
    return D3D_OK;
  }

  const auto supportsCount = [this](u32 count) {
    switch (count) {
      case 2:
        return limits_.supportsSampleCount2;
      case 4:
        return limits_.supportsSampleCount4;
      case 8:
        return limits_.supportsSampleCount8;
      default:
        return false;
    }
  };

  const u32 count = dxmt9::core::sampleCount(type);
  if (!supportsCount(count)) {
    return D3DERR_NOTAVAILABLE;
  }
  // A31: ATI DF16/DF24 pseudo-formats are single-sample depth textures only.
  if (format == Format::DF16 || format == Format::DF24) {
    return D3DERR_NOTAVAILABLE;
  }
  if (!formatSupportsUsage(format, UsageRenderTarget, limits_) &&
      !formatSupportsUsage(format, UsageDepthStencil, limits_)) {
    return D3DERR_NOTAVAILABLE;
  }
  return D3D_OK;
}

HResult Device::submitPresentInternal(const SwapDesc& desc) {
  if (deviceLost_ || !upperDevice_) {
    deviceLost_ = true;
    return D3DERR_DEVICELOST;
  }
  if (renderTraceEnabled()) {
    emitRenderTrace("present seq=%llu window=0x%llx size=%ux%u fmt=%u windowed=%d interval=%u",
                    static_cast<unsigned long long>(submittedSequenceId_ + 1),
                    static_cast<unsigned long long>(desc.window.value), desc.width, desc.height,
                    static_cast<unsigned>(desc.format), desc.windowed ? 1 : 0,
                    static_cast<unsigned>(desc.interval));
  }
  upperDevice_->present(desc);
  ++submittedSequenceId_;
  // SeqIdSafety: a submission can advance the current sequence, but never
  // below the completed sequence.
  DXMT9_ASSERT(submittedSequenceId_ >= completedSequenceId_);
  return D3D_OK;
}

}  // namespace dxmt9::core
