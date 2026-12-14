#include "present/dxmt9_hud.hpp"
#include "present/dxmt9_present_policy.hpp"

#include <cmath>
#include <iostream>
#include <stdexcept>
#include <string>

namespace {

struct TestFailure : std::runtime_error {
  using std::runtime_error::runtime_error;
};

void check(bool cond, const char* msg) {
  if (!cond) {
    throw TestFailure(msg);
  }
}

void testPresentPacingAndIntervals() {
  using dxmt9::core::PresentInterval;
  using dxmt9::util::FrameLimiterMode;

  // Forced VSync OFF via DXMT9_DISABLE_VSYNC overrides app interval & config interval.
  const auto vsyncOff = dxmt9::resolvePresentPacing(PresentInterval::Default, 2, true, true, 0u,
                                                    FrameLimiterMode::Auto, 60.0);
  check(!vsyncOff.displaySyncEnabled && vsyncOff.minimumPresentDurationSec == 0.0 &&
            vsyncOff.cpuFramePeriodNs == 0u,
        "DXMT9_DISABLE_VSYNC must force VSync off");

  // Forced config presentInterval=2 with 60 Hz display.
  const auto interval2 = dxmt9::resolvePresentPacing(PresentInterval::Immediate, 2, false, false,
                                                     0u, FrameLimiterMode::Auto, 60.0);
  check(std::abs(interval2.minimumPresentDurationSec - (2.0 / 60.0)) < 1e-6,
        "config presentInterval=2 must set 2/60 minimum duration");

  // Auto mode uses Metal pacing for clean divisor (30 FPS on 120 Hz).
  const auto metalDivisor = dxmt9::resolvePresentPacing(PresentInterval::Immediate, -1, false,
                                                        false, 30u, FrameLimiterMode::Auto, 120.0);
  check(metalDivisor.cpuFramePeriodNs == 0u &&
            std::abs(metalDivisor.minimumPresentDurationSec - (1.0 / 30.0)) < 1e-6,
        "Auto mode must select Metal pacing for divisor 30 on 120 Hz");

  // Auto mode uses CPU pacing for non-divisor (45 FPS on 60 Hz).
  const auto cpuNonDivisor = dxmt9::resolvePresentPacing(PresentInterval::Immediate, -1, false,
                                                         false, 45u, FrameLimiterMode::Auto, 60.0);
  check(cpuNonDivisor.cpuFramePeriodNs == static_cast<std::uint64_t>(1'000'000'000.0 / 45.0) &&
            cpuNonDivisor.minimumPresentDurationSec == 0.0,
        "Auto mode must fall back to CPU pacing for non-divisor 45 on 60 Hz");

  // Explicit CPU mode uses CPU pacing even for clean divisor.
  const auto forcedCpu = dxmt9::resolvePresentPacing(PresentInterval::Default, -1, false, false,
                                                     60u, FrameLimiterMode::Cpu, 120.0);
  check(forcedCpu.cpuFramePeriodNs > 0u, "explicit Cpu mode must populate cpuFramePeriodNs");
}

void testFrameDeadline() {
  check(dxmt9::nextFrameDeadlineNs(0u, 1'000'000u, 16'666'666u) == 0u,
        "first frame must not sleep");
  check(dxmt9::nextFrameDeadlineNs(1'000'000u, 5'000'000u, 16'666'666u) == 17'666'666u,
        "early frame must return target deadline");
  check(dxmt9::nextFrameDeadlineNs(1'000'000u, 25'000'000u, 16'666'666u) == 0u,
        "late frame must not sleep");
}

void testHudFormattingAndThrottle() {
  check(dxmt9::formatHudHeader("v0.2.0", true, false) == "dxmt9 v0.2.0 (Metal4/AIR)",
        "header must render AIR backend");
  check(dxmt9::formatHudHeader("v0.2.0", false, true) == "dxmt9 v0.2.0 (Metal4/MSL+MetalFX)",
        "header must render MSL+MetalFX");

  dxmt9::HudFrameMetrics m{};
  m.frames = 10;
  m.drawCalls = 4000;
  m.renderPasses = 180;
  m.commandBuffers = 30;
  m.gpuTimeNs = 84'000'000ull;
  m.gpuSamples = 10;
  m.presentWaitNs = 3'000'000ull;
  const std::string line = dxmt9::formatHudMetricsLine(m);
  check(line == "Draws: 400 | Passes: 18 | CB: 3 | GPU: 8.4ms | Wait: 0.3ms",
        "HUD metrics formatting mismatch");

  check(dxmt9::shouldRefreshHud(100u, 0u), "initial refresh must run");
  check(!dxmt9::shouldRefreshHud(200'000'000ull, 100'000'000ull, 300'000'000ull),
        "HUD refresh before interval must be throttled");
  check(dxmt9::shouldRefreshHud(450'000'000ull, 100'000'000ull, 300'000'000ull),
        "HUD refresh after interval must run");
}

}  // namespace

int main() {
  try {
    testPresentPacingAndIntervals();
    testFrameDeadline();
    testHudFormattingAndThrottle();
  } catch (const std::exception& ex) {
    std::cerr << "FAIL: " << ex.what() << '\n';
    return 1;
  }
  return 0;
}
