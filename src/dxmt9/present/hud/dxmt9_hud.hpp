#pragma once

#include "config/runtime_config.hpp"
#include "metal_base/dxmt9_objc_handle.hpp"
#include "perf/dxmt9_perf_snapshot.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace dxmt9 {

enum class HudPresentKind : std::uint8_t {
  Sync = 0,
  VSync = 1,
  MetalCap = 2,
  Clock = 3,
  CpuCap = 4,
  AsyncDisplaySync = 5,
  AsyncUnsynced = 6,
};

enum class HudPrewarmKind : std::uint8_t {
  Full = 0,
  Lazy = 1,
  Disabled = 2,
};

struct HudPresentSnapshot {
  HudPresentKind kind = HudPresentKind::Sync;
  std::uint32_t targetHz = 0u;
  std::uint32_t maxFrameRate = 0u;
  util::LowLatencyPacerMode lowLatencyPacer = util::LowLatencyPacerMode::Off;
  bool preAcquire = false;
  bool hdrActive = false;
  bool metalFxActive = false;
  bool usedPresentBlit = false;
};

struct HudRuntimeOptions {
  bool airBackend = true;
  bool tbdrLowering = true;
  HudPrewarmKind prewarm = HudPrewarmKind::Full;
  bool validationActive = false;
  bool hdrActive = false;
  bool metalFxActive = false;
  float metalFxFactor = 2.0f;
  bool framebufferOnly = true;
  std::int32_t samplerAnisotropy = -1;
  float samplerLodBias = 0.0f;
  bool clampNegativeLodBias = false;
  std::uint8_t shaderModel = 3u;
  util::FloatEmulationMode floatEmulation = util::FloatEmulationMode::Auto;
  bool aliasSameSizeDepth = false;
  bool drawTimeUpload = false;
  bool lenientClear = false;
  bool allowDiscard = true;
  bool allowDirectBufferMapping = true;
  std::string appProfile{};
};

struct HudFrameMetrics {
  std::uint64_t frames = 0;
  std::uint64_t drawCalls = 0;
  std::uint64_t renderPasses = 0;
  std::uint64_t commandBuffers = 0;
  std::uint64_t gpuTimeNs = 0;
  std::uint64_t gpuSamples = 0;
  std::uint64_t presentWaitNs = 0;
};

bool resolveHudPassLoweringTbdr(const char* env) noexcept;
std::string formatHudHeader(std::string_view version, bool airBackend, bool metalFxActive = false,
                            bool hdrActive = false);
std::string formatHudStatusName(bool airBackend, bool metalFxActive = false,
                                bool hdrActive = false);
std::string formatHudVersionValue(std::string_view version);
std::string formatHudPresentModeValue(const HudPresentSnapshot& snapshot);
std::string formatHudOptionsValue(const HudRuntimeOptions& options, std::size_t maxChars = 24u);
std::string formatHudActualFps(std::uint64_t centiFps);
std::string formatHudDrawPassValue(const HudFrameMetrics& metrics);
std::string formatHudGpuWaitValue(const HudFrameMetrics& metrics);
std::string formatHudMetricsLine(const HudFrameMetrics& metrics);
bool shouldRefreshHud(std::uint64_t nowNs, std::uint64_t lastRefreshNs,
                      std::uint64_t minIntervalNs = 300'000'000ull) noexcept;

class HudOverlay {
public:
  HudOverlay() = default;
  ~HudOverlay();

  HudOverlay(const HudOverlay&) = delete;
  HudOverlay& operator=(const HudOverlay&) = delete;

  void initialize(bool hudEnabled, util::HudDetailMode detail, std::string_view version,
                  const HudRuntimeOptions& options,
                  const HudPresentSnapshot& initialPresent = {}) noexcept;
  void initialize(bool hudEnabled, util::HudDetailMode detail, std::string_view version,
                  bool airBackend, bool metalFxActive = false, bool hdrActive = false) noexcept;
  void tickPresent(const HudPresentSnapshot& presentState) noexcept;
  void tickPresent() noexcept;
  void shutdown() noexcept;

  bool active() const noexcept { return active_; }

private:
  bool active_ = false;
  bool hasPresentedFrame_ = false;
  bool traceMetricAdded_ = false;
  util::HudDetailMode detail_ = util::HudDetailMode::Minimal;
  std::uint64_t lastRefreshNs_ = 0;
  std::uint64_t framesSinceRefresh_ = 0;
  HudRuntimeOptions options_{};
  HudPresentSnapshot lastPresent_{};
  std::string statusValue_{};
  std::string presentValue_{};
  std::string optionsValue_{};
  perf::CounterSnapshot lastSnapshot_{};
  metal_base::RetainedObjC<metal_base::ObjcObjectTag> hudProps_;
};

}  // namespace dxmt9
