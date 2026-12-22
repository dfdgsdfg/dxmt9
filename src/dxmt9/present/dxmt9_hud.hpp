#pragma once

#include "config/runtime_config.hpp"
#include "metal_base/dxmt9_objc_handle.hpp"
#include "perf/dxmt9_perf_snapshot.hpp"

#include <cstdint>
#include <string>
#include <string_view>

namespace dxmt9 {

struct HudFrameMetrics {
  std::uint64_t frames = 0;
  std::uint64_t drawCalls = 0;
  std::uint64_t renderPasses = 0;
  std::uint64_t commandBuffers = 0;
  std::uint64_t gpuTimeNs = 0;
  std::uint64_t gpuSamples = 0;
  std::uint64_t presentWaitNs = 0;
};

std::string formatHudHeader(std::string_view version, bool airBackend, bool metalFxActive = false,
                            bool hdrActive = false);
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
                  bool airBackend, bool metalFxActive = false, bool hdrActive = false) noexcept;
  void tickPresent() noexcept;
  void shutdown() noexcept;

  bool active() const noexcept { return active_; }

private:
  bool active_ = false;
  util::HudDetailMode detail_ = util::HudDetailMode::Minimal;
  std::uint64_t lastRefreshNs_ = 0;
  perf::CounterSnapshot lastSnapshot_{};
  metal_base::RetainedObjC<metal_base::ObjcObjectTag> hudProps_;
};

}  // namespace dxmt9
