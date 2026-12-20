#include "present/dxmt9_hud.hpp"
#include "present/dxmt9_present_policy.hpp"
#include "metal_base/dxmt9_format_convert.hpp"
#include "wire/generated/d3d9_present_params_tables.generated.hpp"

#include <bit>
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

  // ProMotion Auto selects Clock pacing for non-divisor frame cap (45 FPS on 120 Hz ProMotion).
  const auto proMotionAuto =
      dxmt9::resolvePresentPacing(PresentInterval::Default, -1, false, false, 45u,
                                  FrameLimiterMode::Auto, 120.0, 0.0, /*isProMotion=*/true);
  check(proMotionAuto.useClockPacing && std::abs(proMotionAuto.clockHz - 45.0) < 1e-6 &&
            proMotionAuto.cpuFramePeriodNs == 0u && proMotionAuto.minimumPresentDurationSec == 0.0,
        "ProMotion Auto mode must select clock pacing for non-divisor cap");

  // Explicit Clock mode selects Clock pacing even on non-ProMotion displays.
  const auto explicitClock =
      dxmt9::resolvePresentPacing(PresentInterval::Default, -1, false, false, 60u,
                                  FrameLimiterMode::Clock, 60.0, 0.0, /*isProMotion=*/false);
  check(explicitClock.useClockPacing && std::abs(explicitClock.clockHz - 60.0) < 1e-6,
        "explicit Clock mode must enable clock pacing");

  // Explicit presentClockHz enables Clock pacing unless IMMEDIATE/disableVsync.
  const auto explicitClockHz =
      dxmt9::resolvePresentPacing(PresentInterval::Default, -1, false, false, 0u,
                                  FrameLimiterMode::Auto, 120.0, 90.0, /*isProMotion=*/false);
  check(explicitClockHz.useClockPacing && std::abs(explicitClockHz.clockHz - 90.0) < 1e-6,
        "explicit presentClockHz must enable clock pacing");

  const auto immediateNoClock =
      dxmt9::resolvePresentPacing(PresentInterval::Immediate, -1, true, false, 0u,
                                  FrameLimiterMode::Auto, 120.0, 90.0, /*isProMotion=*/true);
  check(!immediateNoClock.useClockPacing,
        "IMMEDIATE / DXMT9_DISABLE_VSYNC must not enable clock pacing");
}

void testClockScheduler() {
  dxmt9::PresentClockScheduler sched{};
  const double hz = 60.0;
  const double period = 1.0 / hz;

  // Initial tick must be at least leadMargin ahead of now.
  const double t0 = sched.schedule(10.0, hz, 0.004, 3u);
  check(t0 >= 10.004 - 1e-6, "initial clock tick must honor lead margin");

  // Steady cadence advances by exactly one period.
  const double t1 = sched.schedule(10.005, hz, 0.004, 3u);
  check(std::abs((t1 - t0) - period) < 1e-5, "steady clock tick must advance by one period");
  check(sched.droppedBacklogCount() == 0u, "steady cadence must not drop backlog");

  // Occluded sleep target returns next tick deadline when called early.
  const std::uint64_t earlyNowNs = static_cast<std::uint64_t>((t1 + 0.002) * 1.0e9);
  const std::uint64_t sleepTarget = sched.occludedSleepTargetNs(earlyNowNs, hz);
  check(sleepTarget > earlyNowNs, "occluded sleep target must stay ahead of early nowNs");

  // Large stall triggers bounded backlog clamp (resets ahead of now + lead).
  const double tJump = sched.schedule(10.5, hz, 0.004, 3u);
  check(tJump >= 10.504 - 1e-6, "clock tick after stall must jump ahead of now + lead");
  check(sched.droppedBacklogCount() >= 1u, "stall jump must increment dropped backlog counter");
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
  check(dxmt9::formatHudHeader("v0.2.0", true) == "dxmt9 v0.2.0 (Metal4/AIR)",
        "header must render AIR backend");
  check(dxmt9::formatHudHeader("v0.2.0", false) == "dxmt9 v0.2.0 (Metal4/MSL)",
        "header must render MSL backend");
  check(dxmt9::formatHudHeader("v0.2.0", true, true) == "dxmt9 v0.2.0 (Metal4/AIR | MetalFX)",
        "header must append MetalFX when spatial upscaling is active");
  check(dxmt9::formatHudHeader("v0.2.0", true, false, true) == "dxmt9 v0.2.0 (Metal4/AIR | HDR)",
        "header must append HDR when EDR output is active");
  check(dxmt9::formatHudHeader("v0.2.0", true, true, true) ==
            "dxmt9 v0.2.0 (Metal4/AIR | MetalFX | HDR)",
        "header must append both MetalFX and HDR when both are active");

  // R-BACK-3.23: forced anisotropy guards POINT, PCF, and Fetch4 samplers.
  check(dxmt9::convert::toEffectiveMaxAnisotropyWithOverride(2u, 2u, 1u, false, false, 16) == 16u,
        "linear sampler must honor samplerAnisotropy override");
  check(dxmt9::convert::toEffectiveMaxAnisotropyWithOverride(1u, 1u, 1u, false, false, 16) == 1u,
        "pure POINT sampler must remain 1x under samplerAnisotropy override");
  check(dxmt9::convert::toEffectiveMaxAnisotropyWithOverride(2u, 2u, 1u, true, false, 16) == 1u,
        "depth-compare PCF sampler must remain 1x under samplerAnisotropy override");
  check(dxmt9::convert::toEffectiveMaxAnisotropyWithOverride(2u, 2u, 1u, false, true, 16) == 1u,
        "ATI Fetch4 sampler must remain 1x under samplerAnisotropy override");
  check(dxmt9::convert::toEffectiveMaxAnisotropyWithOverride(3u, 2u, 8u, false, false, 0) == 1u,
        "samplerAnisotropy=0 must force 1x");

  // R-BACK-3.24: global LOD bias + negative clamp with Fetch4 sentinel protection.
  const auto negBiasBits = std::bit_cast<std::uint32_t>(-1.5f);
  check(dxmt9::convert::computeEffectiveSamplerLodBias(0x34544547u, 2.0f, false) == 0.0f,
        "GET4 Fetch4 sentinel must stay 0.0f");
  check(dxmt9::convert::computeEffectiveSamplerLodBias(0x31544547u, 2.0f, false) == 0.0f,
        "GET1 Fetch4 sentinel must stay 0.0f");
  check(dxmt9::convert::computeEffectiveSamplerLodBias(negBiasBits, 0.5f, false) == -1.0f,
        "global LOD bias must add cleanly");
  check(dxmt9::convert::computeEffectiveSamplerLodBias(negBiasBits, 0.5f, true) == 0.0f,
        "clampNegativeLodBias must clamp negative effective bias to 0.0f");

  // R-BACK-6.15: MetalFX Spatial target scaling and fallback eligibility.
  check(dxmt9::d3d9::generated::computeMetalFxScaledDim(1280u, 2000u, 4096u) == 2560u,
        "2.0x spatial factor scales 1280 -> 2560");
  check(
      dxmt9::d3d9::generated::metalFxSpatialEligible(true, true, 1280u, 720u, 2560u, 1440u, false),
      "upscaling with HW support and identity gamma is eligible");
  check(
      !dxmt9::d3d9::generated::metalFxSpatialEligible(true, true, 1280u, 720u, 1280u, 720u, false),
      "1:1 non-upscaling target falls back cleanly");
  check(
      !dxmt9::d3d9::generated::metalFxSpatialEligible(true, true, 1280u, 720u, 2560u, 1440u, true),
      "non-identity gamma ramp falls back cleanly");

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
    testClockScheduler();
    testFrameDeadline();
    testHudFormattingAndThrottle();
  } catch (const std::exception& ex) {
    std::cerr << "FAIL: " << ex.what() << '\n';
    return 1;
  }
  return 0;
}
