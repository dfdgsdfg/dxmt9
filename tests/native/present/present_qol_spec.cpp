#include "present/policy/dxmt9_async_present_ring.hpp"
#include "present/policy/dxmt9_present_pacer.hpp"
#include "present/policy/dxmt9_present_policy.hpp"
#include "present/hud/dxmt9_hud.hpp"
#include "metal_base/dxmt9_format_convert.hpp"
#include "wire/generated/d3d9_present_params_tables.generated.hpp"

#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>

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
  check(dxmt9::formatHudStatusName(true) == "dxmt9 Metal4/AIR",
        "modern status name must render AIR backend");
  check(dxmt9::formatHudStatusName(false, true, true) == "dxmt9 Metal4/MSL | MetalFX | HDR",
        "modern status name must render MSL backend with active flags");
  check(dxmt9::formatHudVersionValue("") == "0.1.0", "empty version must fall back to 0.1.0");
  check(dxmt9::formatHudVersionValue("v0.2.2") == "v0.2.2", "short version must stay verbatim");
  check(dxmt9::formatHudVersionValue("v0.2.2-72-g3676afb21+") == "v0.2.2-72",
        "long git-describe version must trim commit hash suffix");
  check(dxmt9::formatHudActualFps(0ull) == "0.00", "zero centiFps formatting");
  check(dxmt9::formatHudActualFps(6000ull) == "60.00", "60.00 centiFps formatting");
  check(dxmt9::formatHudActualFps(8307ull) == "83.07", "83.07 centiFps formatting");

  // Pass-lowering env resolver parity with resolvePassLoweringMode.
  check(dxmt9::resolveHudPassLoweringTbdr(nullptr), "nullptr pass lowering must default to TBDR");
  check(dxmt9::resolveHudPassLoweringTbdr(""), "empty pass lowering must default to TBDR");
  check(dxmt9::resolveHudPassLoweringTbdr("tbdr"), "tbdr must resolve true");
  check(dxmt9::resolveHudPassLoweringTbdr("TBDR"), "TBDR must resolve true");
  check(!dxmt9::resolveHudPassLoweringTbdr("conservative"), "conservative must resolve false");
  check(!dxmt9::resolveHudPassLoweringTbdr("Conservative"), "Conservative must resolve false");
  check(!dxmt9::resolveHudPassLoweringTbdr("0"), "0 must resolve false");
  check(!dxmt9::resolveHudPassLoweringTbdr("off"), "off must resolve false");
  check(!dxmt9::resolveHudPassLoweringTbdr("imr"), "imr must resolve false");
  check(!dxmt9::resolveHudPassLoweringTbdr("IMR"), "IMR must resolve false");

  // Live Present mode formatting across all HudPresentKind variants.
  {
    using dxmt9::HudPresentKind;
    using dxmt9::HudPresentSnapshot;
    using dxmt9::util::LowLatencyPacerMode;

    HudPresentSnapshot s{};
    s.kind = HudPresentKind::AsyncDisplaySync;
    s.targetHz = 60u;
    check(dxmt9::formatHudPresentModeValue(s) == "Async+DSync 60Hz", "Async+DSync 60Hz");
    s.targetHz = 120u;
    check(dxmt9::formatHudPresentModeValue(s) == "Async+DSync 120Hz", "Async+DSync 120Hz");
    s.targetHz = 0u;
    check(dxmt9::formatHudPresentModeValue(s) == "Async+DSync", "Async+DSync without Hz");

    s = {};
    s.kind = HudPresentKind::AsyncUnsynced;
    check(dxmt9::formatHudPresentModeValue(s) == "Async Unsynced", "Async Unsynced");

    s = {};
    s.kind = HudPresentKind::Clock;
    s.targetHz = 90u;
    check(dxmt9::formatHudPresentModeValue(s) == "Clock 90Hz", "Clock 90Hz");
    s.targetHz = 0u;
    check(dxmt9::formatHudPresentModeValue(s) == "Clock", "Clock without Hz");

    s = {};
    s.kind = HudPresentKind::VSync;
    check(dxmt9::formatHudPresentModeValue(s) == "VSync", "VSync plain");
    s.lowLatencyPacer = LowLatencyPacerMode::VsyncJit;
    check(dxmt9::formatHudPresentModeValue(s) == "VSync+JIT", "VSync+JIT");
    s.lowLatencyPacer = LowLatencyPacerMode::Ema;
    s.maxFrameRate = 60u;
    s.preAcquire = true;
    check(dxmt9::formatHudPresentModeValue(s) == "VSync+EMA Cap60+Pre", "VSync+EMA Cap60+Pre");

    s = {};
    s.kind = HudPresentKind::MetalCap;
    s.maxFrameRate = 60u;
    check(dxmt9::formatHudPresentModeValue(s) == "Cap 60", "MetalCap 60");
    s.lowLatencyPacer = LowLatencyPacerMode::VsyncJit;
    s.preAcquire = true;
    check(dxmt9::formatHudPresentModeValue(s) == "Cap 60+JIT+Pre", "MetalCap 60+JIT+Pre");
    s = {};
    s.kind = HudPresentKind::MetalCap;
    check(dxmt9::formatHudPresentModeValue(s) == "VSync Paced", "MetalCap without cap");

    s = {};
    s.kind = HudPresentKind::CpuCap;
    s.maxFrameRate = 45u;
    check(dxmt9::formatHudPresentModeValue(s) == "Cap 45 (CPU)", "CpuCap 45");
    s.lowLatencyPacer = LowLatencyPacerMode::Ema;
    check(dxmt9::formatHudPresentModeValue(s) == "Cap 45 (CPU)+EMA", "CpuCap 45+EMA");
    s = {};
    s.kind = HudPresentKind::CpuCap;
    check(dxmt9::formatHudPresentModeValue(s) == "CPU Cap", "CpuCap without cap");

    s = {};
    s.kind = HudPresentKind::Sync;
    check(dxmt9::formatHudPresentModeValue(s) == "Sync", "Sync plain");
    s.preAcquire = true;
    check(dxmt9::formatHudPresentModeValue(s) == "Sync+PreAcq", "Sync+PreAcq");
    s.lowLatencyPacer = LowLatencyPacerMode::Ema;
    check(dxmt9::formatHudPresentModeValue(s) == "Sync+EMA+Pre", "Sync+EMA+Pre");
  }

  // Compact active Options formatting & priority packing within 24 chars.
  {
    using dxmt9::HudPrewarmKind;
    using dxmt9::HudRuntimeOptions;
    using dxmt9::util::FloatEmulationMode;

    HudRuntimeOptions o{};
    check(dxmt9::formatHudOptionsValue(o) == "TBDR | Cache:Full", "default release options");

    o.prewarm = HudPrewarmKind::Lazy;
    check(dxmt9::formatHudOptionsValue(o) == "TBDR | Cache:Lazy", "lazy cache options");
    o.prewarm = HudPrewarmKind::Disabled;
    check(dxmt9::formatHudOptionsValue(o) == "TBDR | Cache:Off", "disabled cache options");

    o = {};
    o.tbdrLowering = false;
    check(dxmt9::formatHudOptionsValue(o) == "Cons | Cache:Full", "conservative lowering");

    o = {};
    o.validationActive = true;
    check(dxmt9::formatHudOptionsValue(o) == "VAL | TBDR | Cache:Full",
          "validation alert takes priority");

    o = {};
    o.hdrActive = true;
    o.metalFxActive = true;
    o.metalFxFactor = 2.0f;
    o.samplerAnisotropy = 16;
    check(dxmt9::formatHudOptionsValue(o) == "TBDR | HDR | FX2x | AF16",
          "HDR+FX2x+AF16 must fit exactly in 24 chars without +1");

    o = {};
    o.metalFxActive = true;
    o.metalFxFactor = 1.5f;
    o.samplerAnisotropy = 0;
    check(dxmt9::formatHudOptionsValue(o) == "TBDR | FX1.5x | AF1",
          "fractional MetalFX factor and AF0 -> AF1");

    o = {};
    o.samplerLodBias = -0.5f;
    o.clampNegativeLodBias = true;
    check(dxmt9::formatHudOptionsValue(o) == "TBDR | LOD-0.5 | LOD>=0",
          "LOD bias and clamp formatting");

    o = {};
    o.shaderModel = 2u;
    o.floatEmulation = FloatEmulationMode::Strict;
    check(dxmt9::formatHudOptionsValue(o) == "TBDR | SM2 | FP:Strict", "SM2 + strict FP");
    o.floatEmulation = FloatEmulationMode::Off;
    check(dxmt9::formatHudOptionsValue(o) == "TBDR | SM2 | FP:Off", "SM2 + FP:Off");

    o = {};
    o.appProfile = "gta-iv";
    check(dxmt9::formatHudOptionsValue(o) == "TBDR | @gta-iv", "profile tag");

    o = {};
    o.aliasSameSizeDepth = true;
    o.drawTimeUpload = true;
    o.lenientClear = true;
    check(dxmt9::formatHudOptionsValue(o).find("DAlias") != std::string::npos, "DAlias tag");
    const std::string packed = dxmt9::formatHudOptionsValue(o);
    check(packed.size() <= 24u && packed.find("+1") != std::string::npos,
          "workaround overflow packs within 24 chars with accurate +N");

    o = {};
    o.allowDiscard = false;
    o.allowDirectBufferMapping = false;
    o.framebufferOnly = false;
    const std::string negFlags = dxmt9::formatHudOptionsValue(o);
    check(negFlags.size() <= 24u && negFlags.find("NoDisc") != std::string::npos &&
              negFlags.find("NoUMA") != std::string::npos &&
              negFlags.find("+1") != std::string::npos,
          "negative workaround flags pack cleanly with +N");

    o = {};
    o.validationActive = true;
    o.hdrActive = true;
    o.metalFxActive = true;
    o.samplerAnisotropy = 16;
    o.samplerLodBias = -1.0f;
    o.clampNegativeLodBias = true;
    o.shaderModel = 2u;
    o.floatEmulation = FloatEmulationMode::Strict;
    o.prewarm = HudPrewarmKind::Lazy;
    o.appProfile = "gta-iv";
    o.aliasSameSizeDepth = true;
    o.drawTimeUpload = true;
    o.lenientClear = true;
    o.allowDiscard = false;
    o.allowDirectBufferMapping = false;
    o.framebufferOnly = false;
    const std::string overflow = dxmt9::formatHudOptionsValue(o);
    check(overflow.size() <= 24u && overflow.rfind("VAL | TBDR", 0) == 0 &&
              overflow.find(" +") != std::string::npos,
          "full overflow must preserve VAL priority and fit within 24 chars");
  }

  // Lean-proved hudActualFpsCenti bounds & rounding checks.
  check(dxmt9::pipeline::generated::hudActualFpsCenti(18ull, 0ull) == 0ull,
        "zero elapsedNs must return 0");
  check(dxmt9::pipeline::generated::hudActualFpsCenti(0ull, 300'000'000ull) == 0ull,
        "zero frames must return 0");
  check(dxmt9::pipeline::generated::hudActualFpsCenti(18ull, 3'600'000'000'001ull) == 0ull,
        "elapsedNs > 3600s must return 0");
  check(dxmt9::pipeline::generated::hudActualFpsCenti(18ull, 300'000'000ull) == 6000ull,
        "18 frames in 300ms must yield 60.00 FPS");
  check(dxmt9::pipeline::generated::hudActualFpsCenti(25ull, 300'000'000ull) == 8333ull,
        "25 frames in 300ms must yield 83.33 FPS");
  check(dxmt9::pipeline::generated::hudActualFpsCenti(99'999'999ull, 1'000'000'000ull) ==
            1'000'000'000ull,
        "huge frame count must clamp safely without uint64 overflow");

  // Exhaustive 16-case truth table for resolvePresentLayerDisplaySync.
  for (unsigned mask = 0u; mask < 16u; ++mask) {
    const bool p = (mask & 1u) != 0u;
    const bool a = (mask & 2u) != 0u;
    const bool o = (mask & 4u) != 0u;
    const bool d = (mask & 8u) != 0u;
    const bool expected = p || (a && !o && d);
    check(dxmt9::pipeline::generated::resolvePresentLayerDisplaySync(p, a, o, d) == expected,
          "resolvePresentLayerDisplaySync truth table mismatch");
  }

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
  check(dxmt9::formatHudDrawPassValue(m) == "400 / 18 / 3",
        "HUD modern Draws / Passes / CB formatting mismatch");
  check(dxmt9::formatHudGpuWaitValue(m) == "8.4ms / 0.3ms",
        "HUD modern GPU / Present Wait formatting mismatch");

  check(dxmt9::shouldRefreshHud(100u, 0u), "initial refresh must run");
  check(!dxmt9::shouldRefreshHud(200'000'000ull, 100'000'000ull, 300'000'000ull),
        "HUD refresh before interval must be throttled");
  check(dxmt9::shouldRefreshHud(450'000'000ull, 100'000'000ull, 300'000'000ull),
        "HUD refresh after interval must run");
}

void testAsyncLatestFrameRingAndJitPacer() {
  using dxmt9::AsyncLatestFrameRingState;
  using dxmt9::LowLatencyFramePacer;
  using dxmt9::pipeline::generated::asyncPresentEligible;
  using dxmt9::util::LowLatencyPacerMode;

  // Strict Lean-proved async eligibility gate (R-BACK-6.17).
  check(asyncPresentEligible(true, true, false, false, false, false, false),
        "opted-in uncapped immediate present must be eligible");
  check(!asyncPresentEligible(false, true, false, false, false, false, false),
        "disabled asyncPresent must never activate async present");
  check(!asyncPresentEligible(true, false, false, false, false, false, false),
        "VSync/paced present must never activate async present");
  check(!asyncPresentEligible(true, true, true, false, false, false, false),
        "frame-limited present must never activate async present");
  check(!asyncPresentEligible(true, true, false, true, false, false, false),
        "clock-paced present must never activate async present");
  check(!asyncPresentEligible(true, true, false, false, true, false, false),
        "headless present must never activate async present");
  check(!asyncPresentEligible(true, true, false, false, false, true, false),
        "capture session must never activate async present");
  check(!asyncPresentEligible(true, true, false, false, false, false, true),
        "mirror reservation must never activate async present");

  AsyncLatestFrameRingState ring;
  std::uint64_t s1 = 0, g1 = 0, s2 = 0, g2 = 0;
  const auto slot1 = ring.acquireFreeSlot(s1, g1);
  const auto slot2 = ring.acquireFreeSlot(s2, g2);
  check(slot1.has_value() && slot2.has_value() && s2 > s1 && g1 == g2,
        "acquireFreeSlot must yield distinct slots with monotonic serials");
  ring.markSubmitted(*slot1);
  ring.markSubmitted(*slot2);

  // TLC-caught regression guard: if frame 2 completes AND is latched before
  // frame 1 completes late, frame 1 MUST be discarded (no backward frame jump!).
  ring.completeSubmitted(*slot2, s2, g2, true);
  std::uint64_t ls = 0, lg = 0;
  const auto latched = ring.claimFreshestReady(ls, lg);
  check(latched.has_value() && *latched == *slot2 && ls == s2, "presenter must latch frame 2");
  ring.completeSubmitted(*slot1, s1, g1, true);
  ring.finishPresenting(*latched);
  std::uint64_t ls2 = 0, lg2 = 0;
  check(!ring.claimFreshestReady(ls2, lg2).has_value(),
        "late frame 1 must be discarded after frame 2 published");
  check(ring.presentedCount() == 1u, "presentedCount must equal 1");

  // F1 regression: waitUntilReadyOrStop() must NOT wake while a prior slot is
  // still Presenting even when a newer slot is ReadyLatest.
  {
    std::uint64_t fa = 0, ga = 0, fb = 0, gb = 0;
    const auto slotA = ring.acquireFreeSlot(fa, ga);
    const auto slotB = ring.acquireFreeSlot(fb, gb);
    check(slotA.has_value() && slotB.has_value(), "F1 acquire A/B");
    ring.markSubmitted(*slotA);
    ring.markSubmitted(*slotB);
    ring.completeSubmitted(*slotA, fa, ga, true);
    std::uint64_t ca = 0, cga = 0;
    const auto claimedA = ring.claimFreshestReady(ca, cga);
    check(claimedA.has_value() && *claimedA == *slotA, "F1 claim A");
    ring.completeSubmitted(*slotB, fb, gb, true);
    std::atomic<bool> woke{false};
    std::atomic<bool> waitResult{false};
    std::thread waiter([&] {
      waitResult.store(ring.waitUntilReadyOrStop(), std::memory_order_release);
      woke.store(true, std::memory_order_release);
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    check(!woke.load(std::memory_order_acquire),
          "F1 waitUntilReadyOrStop must block while slot A is still Presenting");
    ring.finishPresenting(*claimedA);
    waiter.join();
    check(woke.load(std::memory_order_acquire) && waitResult.load(std::memory_order_acquire),
          "F1 waitUntilReadyOrStop must wake once slot A finishes Presenting");
    std::uint64_t cb = 0, cgb = 0;
    const auto claimedB = ring.claimFreshestReady(cb, cgb);
    check(claimedB.has_value() && *claimedB == *slotB, "F1 claim B after A finishes");
    ring.finishPresenting(*claimedB);
  }

  // Supersession test: frame 4 supersedes frame 3 before latch.
  std::uint64_t s3 = 0, g3 = 0, s4 = 0, g4 = 0;
  const auto slot3 = ring.acquireFreeSlot(s3, g3);
  const auto slot4 = ring.acquireFreeSlot(s4, g4);
  ring.markSubmitted(*slot3);
  ring.markSubmitted(*slot4);
  ring.completeSubmitted(*slot3, s3, g3, true);
  ring.completeSubmitted(*slot4, s4, g4, true);
  check(ring.supersededCount() == 1u, "frame 4 must supersede frame 3");
  const auto latched4 = ring.claimFreshestReady(ls, lg);
  check(latched4.has_value() && ls == s4, "late-latch must return frame 4");
  ring.finishPresenting(*latched4);

  // Resize generation bump retires stale ready slot.
  std::uint64_t s5 = 0, g5 = 0;
  const auto slot5 = ring.acquireFreeSlot(s5, g5);
  ring.markSubmitted(*slot5);
  ring.completeSubmitted(*slot5, s5, g5, true);
  ring.bumpGenerationAndRetireReady();
  check(!ring.claimFreshestReady(ls, lg).has_value(),
        "generation bump must retire ready slot from old generation");

  // All-busy skip: filling all 5 slots causes 6th acquire to return nullopt cleanly.
  std::array<std::size_t, AsyncLatestFrameRingState::kSlotCount> held{};
  for (std::size_t i = 0; i < AsyncLatestFrameRingState::kSlotCount; ++i) {
    std::uint64_t sx = 0, gx = 0;
    const auto opt = ring.acquireFreeSlot(sx, gx);
    check(opt.has_value(), "expected free slot while filling ring");
    held[i] = *opt;
  }
  std::uint64_t sx = 0, gx = 0;
  check(!ring.acquireFreeSlot(sx, gx).has_value() && ring.skippedBusyCount() == 1u,
        "full ring must skip cleanly without blocking");
  for (std::size_t slot : held) {
    ring.cancelAcquired(slot);
  }
  ring.requestStop();

  // Closed-loop VSync JIT & EMA pacer tests (R-BACK-6.18).
  LowLatencyFramePacer pacer;
  pacer.configure(LowLatencyPacerMode::VsyncJit);
  pacer.observeFrame(5'000'000ull, 0u, 0u, 0u, /*isFifo=*/true, /*dropped=*/false);
  const auto d1 = pacer.recommendedDelayNs();
  check(d1 == LowLatencyFramePacer::kMaxStepUpNs,
        "first 5ms wait must step up by clamped maxStepUp (1.5ms)");
  for (int i = 0; i < 20; ++i) {
    pacer.observeFrame(12'000'000ull, 0u, 0u, 0u, /*isFifo=*/true, /*dropped=*/false);
  }
  check(pacer.recommendedDelayNs() == LowLatencyFramePacer::kMaxDelayNs,
        "JIT delay must clamp at hard ceiling (15ms)");
  pacer.observeFrame(200'000ull, 0u, 0u, 0u, /*isFifo=*/true, /*dropped=*/false);
  check(pacer.recommendedDelayNs() < LowLatencyFramePacer::kMaxDelayNs,
        "wait below lowGuard (1.2ms) must back off aggressively");
  pacer.observeFrame(5'000'000ull, 0u, 0u, 0u, /*isFifo=*/true, /*dropped=*/true);
  check(pacer.recommendedDelayNs() == 0u, "dropped frame must reset JIT delay to 0");
  pacer.observeFrame(5'000'000ull, 0u, 0u, 0u, /*isFifo=*/false, /*dropped=*/false);
  check(pacer.recommendedDelayNs() == 0u, "non-FIFO mode must hold JIT delay at 0");

  pacer.configure(LowLatencyPacerMode::Ema);
  pacer.observeFrame(0u, 0u, 1'000'000ull, 6'000'000ull, false, false);
  check(pacer.recommendedDelayNs() == 5'000'000ull, "EMA mode must pace CPU by gpuExec - cpuBuild");
}

void testFrameInterpolationRingAndHalfRefreshPacer() {
  using dxmt9::AsyncLatestFrameRingState;
  using dxmt9::LowLatencyFramePacer;
  using dxmt9::resolveDualTickCadenceNs;
  using dxmt9::util::LowLatencyPacerMode;

  // R-BACK-6.19: Two-slot PrevAnchor ring extension.
  AsyncLatestFrameRingState ring;
  check(!ring.anchorPinningEnabled() && !ring.hasPrevAnchor(), "anchor pinning must default off");

  // Default off: promoteToAnchor=true must NOT retain PrevAnchor.
  std::uint64_t s0 = 0, g0 = 0;
  const auto slot0 = ring.acquireFreeSlot(s0, g0);
  check(slot0.has_value(), "expected slot0");
  ring.markSubmitted(*slot0);
  ring.completeSubmitted(*slot0, s0, g0, true);
  const auto p0 = ring.claimFreshestReadyWithAnchor();
  check(p0.has_value() && p0->prevAnchorSlot == AsyncLatestFrameRingState::kInvalidSlot,
        "first claim must have no PrevAnchor");
  ring.finishPresenting(p0->readySlot, /*promoteToAnchor=*/true);
  check(!ring.hasPrevAnchor() && ring.anchorPromotionCount() == 0u,
        "disabled anchor pinning must not promote slot to PrevAnchor");

  // Enable anchor pinning: frame 1 promoted, frame 2 pairs with frame 1,
  // frame 2 promotion retires frame 1.
  ring.setAnchorPinningEnabled(true);
  std::uint64_t s1 = 0, g1 = 0, s2 = 0, g2 = 0;
  const auto slot1 = ring.acquireFreeSlot(s1, g1);
  check(slot1.has_value(), "expected slot1");
  ring.markSubmitted(*slot1);
  ring.completeSubmitted(*slot1, s1, g1, true);
  const auto p1 = ring.claimFreshestReadyWithAnchor();
  check(p1.has_value() && p1->readySlot == *slot1 &&
            p1->prevAnchorSlot == AsyncLatestFrameRingState::kInvalidSlot,
        "first pinned-mode frame has no prior anchor");
  ring.finishPresenting(p1->readySlot, /*promoteToAnchor=*/true);
  check(ring.hasPrevAnchor() && ring.anchorPromotionCount() == 1u,
        "frame 1 must promote to PrevAnchor");

  const auto slot2 = ring.acquireFreeSlot(s2, g2);
  check(slot2.has_value() && *slot2 != *slot1, "PrevAnchor slot must never be re-acquired");
  ring.markSubmitted(*slot2);
  ring.completeSubmitted(*slot2, s2, g2, true);
  const auto p2 = ring.claimFreshestReadyWithAnchor();
  check(p2.has_value() && p2->readySlot == *slot2 && p2->prevAnchorSlot == *slot1 &&
            p2->prevAnchorSerial == s1 && p2->prevAnchorSerial < p2->readySerial,
        "frame 2 must pair with PrevAnchor frame 1 strictly preceding it");
  ring.finishPresenting(p2->readySlot, /*promoteToAnchor=*/true);
  check(ring.hasPrevAnchor() && ring.anchorPromotionCount() == 2u,
        "frame 2 promotion must rotate PrevAnchor");

  // Capacity invariant: with 1 PrevAnchor pinned, only kSlotCount - 1 slots remain.
  std::array<std::size_t, AsyncLatestFrameRingState::kSlotCount - 1u> held{};
  for (std::size_t i = 0u; i < held.size(); ++i) {
    std::uint64_t sx = 0, gx = 0;
    const auto opt = ring.acquireFreeSlot(sx, gx);
    check(opt.has_value() && *opt != *slot2, "pinned PrevAnchor must stay reserved");
    held[i] = *opt;
  }
  std::uint64_t sx = 0, gx = 0;
  check(!ring.acquireFreeSlot(sx, gx).has_value(),
        "only kSlotCount - 1 slots must be acquirable while PrevAnchor is pinned");
  for (std::size_t slot : held) {
    ring.cancelAcquired(slot);
  }

  // Generation bump retires both ReadyLatest and PrevAnchor.
  std::uint64_t s3 = 0, g3 = 0;
  const auto slot3 = ring.acquireFreeSlot(s3, g3);
  check(slot3.has_value(), "expected slot3");
  ring.markSubmitted(*slot3);
  ring.completeSubmitted(*slot3, s3, g3, true);
  ring.bumpGenerationAndRetireReady();
  check(!ring.hasPrevAnchor() && !ring.claimFreshestReadyWithAnchor().has_value(),
        "generation bump must retire both ReadyLatest and PrevAnchor");

  // Disabling anchor pinning and requestStop() must both retire PrevAnchor.
  std::uint64_t s4 = 0, g4 = 0;
  const auto slot4 = ring.acquireFreeSlot(s4, g4);
  ring.markSubmitted(*slot4);
  ring.completeSubmitted(*slot4, s4, g4, true);
  const auto p4 = ring.claimFreshestReadyWithAnchor();
  check(p4.has_value(), "expected frame 4");
  ring.finishPresenting(p4->readySlot, /*promoteToAnchor=*/true);
  check(ring.hasPrevAnchor(), "expected frame 4 pinned");
  ring.setAnchorPinningEnabled(false);
  check(!ring.hasPrevAnchor(), "disabling anchor pinning must retire PrevAnchor");

  ring.setAnchorPinningEnabled(true);
  std::uint64_t s5 = 0, g5 = 0;
  const auto slot5 = ring.acquireFreeSlot(s5, g5);
  ring.markSubmitted(*slot5);
  ring.completeSubmitted(*slot5, s5, g5, true);
  const auto p5 = ring.claimFreshestReadyWithAnchor();
  check(p5.has_value(), "expected frame 5");
  ring.finishPresenting(p5->readySlot, /*promoteToAnchor=*/true);
  check(ring.hasPrevAnchor(), "expected frame 5 pinned");
  ring.requestStop();
  check(!ring.hasPrevAnchor(), "requestStop must retire PrevAnchor");

  // R-BACK-6.20: Half-refresh JIT pacer lock & dual-tick cadence.
  LowLatencyFramePacer pacer;
  pacer.configure(LowLatencyPacerMode::VsyncJit);
  pacer.configureHalfRefreshLock(true, 120.0);
  check(pacer.halfRefreshLocked() && pacer.halfRefreshDisplayPeriodNs() == 8'333'333ull &&
            pacer.halfRefreshProducerPeriodNs() == 16'666'666ull,
        "120 Hz half-refresh lock must target 8.33ms display / 16.67ms producer periods");

  pacer.configureHalfRefreshLock(true, 60.0);
  check(pacer.halfRefreshDisplayPeriodNs() == 16'666'666ull &&
            pacer.halfRefreshProducerPeriodNs() == 33'333'332ull,
        "60 Hz half-refresh lock must target 16.67ms display / 33.33ms producer periods");

  pacer.configureHalfRefreshLock(true, 0.0);
  check(pacer.halfRefreshDisplayPeriodNs() == 16'666'666ull,
        "out-of-range refreshHz=0 must fall back to 60 Hz");
  pacer.configureHalfRefreshLock(true, 999.0);
  check(pacer.halfRefreshDisplayPeriodNs() == 16'666'666ull,
        "out-of-range refreshHz=999 must fall back to 60 Hz");

  pacer.configureHalfRefreshLock(true, 120.0);
  pacer.observeFrame(5'000'000ull, 0u, 0u, 0u, /*isFifo=*/true, /*dropped=*/false,
                     /*frameElapsedNs=*/5'000'000ull);
  check(pacer.recommendedDelayNs() >= 11'666'666ull && pacer.recommendedDelayNs() <= 16'666'666ull,
        "120 Hz half-refresh delay with 5ms elapsed must honor deficit within cap");
  pacer.observeFrame(5'000'000ull, 0u, 0u, 0u, /*isFifo=*/true, /*dropped=*/true,
                     /*frameElapsedNs=*/5'000'000ull);
  check(pacer.recommendedDelayNs() == 0u, "dropped frame must reset half-refresh delay to 0");

  pacer.configureHalfRefreshLock(false, 120.0);
  pacer.observeFrame(5'000'000ull, 0u, 0u, 0u, /*isFifo=*/true, /*dropped=*/false,
                     /*frameElapsedNs=*/5'000'000ull);
  check(pacer.recommendedDelayNs() == LowLatencyFramePacer::kMaxStepUpNs,
        "disabling half-refresh lock must restore normal R-BACK-6.18 JIT behavior");

  const auto cadence = resolveDualTickCadenceNs(100'000'000ull, 120.0, 1'500'000ull);
  check(cadence.displayPeriodNs == 8'333'333ull &&
            cadence.interpolatedPresentNs == 101'500'000ull &&
            cadence.realPresentNs == 109'833'333ull,
        "dual-tick cadence must schedule real frame exactly one display period after F_{n-0.5}");

  // C15/C23: waitIdleForBarrier must return false on timeout while a slot stays Presenting.
  {
    AsyncLatestFrameRingState timeoutRing;
    std::uint64_t ts = 0, tg = 0;
    const auto slot = timeoutRing.acquireFreeSlot(ts, tg);
    check(slot.has_value(), "expected timeout ring slot");
    timeoutRing.markSubmitted(*slot);
    timeoutRing.completeSubmitted(*slot, ts, tg, true);
    const auto claimed = timeoutRing.claimFreshestReadyWithAnchor();
    check(claimed.has_value() && claimed->readySlot == *slot, "expected claimed presenting slot");
    check(!timeoutRing.waitIdleForBarrier(std::chrono::milliseconds(10)),
          "waitIdleForBarrier must time out while a slot is still Presenting");
    timeoutRing.finishPresenting(*slot, /*promoteToAnchor=*/false);
    check(timeoutRing.waitIdleForBarrier(std::chrono::milliseconds(10)),
          "waitIdleForBarrier must succeed once Presenting completes");
  }
}

void testPresentBlitAsyncVsSyncFbOnly() {
  using dxmt9::pipeline::generated::presentBlitFastPathEligible;
  check(!presentBlitFastPathEligible(true, false, /*useAsyncRing=*/false, false, /*fbOnly=*/true,
                                     false, false, true, true, 1280u, 720u, 1280u, 720u, 80u, 80u),
        "sync CAMetalLayer framebufferOnly drawable must reject PresentBlit4");
  check(presentBlitFastPathEligible(true, false, /*useAsyncRing=*/true, false, /*fbOnly=*/true,
                                    false, false, true, true, 1280u, 720u, 1280u, 720u, 80u, 80u),
        "async private ring slot must allow PresentBlit4 even when CAMetalLayer is fbOnly");
  check(!presentBlitFastPathEligible(true, false, /*useAsyncRing=*/true, /*hdrActive=*/true, true,
                                     false, false, true, true, 1280u, 720u, 1280u, 720u, 80u, 80u),
        "async HDR present must still use the shader path");
}

void testAsyncRingZeroSkipsUnderGpuInFlightCap() {
  using dxmt9::AsyncLatestFrameRingState;
  using dxmt9::pipeline::generated::workerGpuInFlightPresentTarget;
  struct Submitted {
    std::uint64_t ordinal = 0u;
    std::size_t slot = 0u;
    std::uint64_t serial = 0u;
    std::uint64_t gen = 0u;
  };
  for (const bool anchorPin : {false, true}) {
    AsyncLatestFrameRingState ring;
    ring.setAnchorPinningEnabled(anchorPin);
    std::vector<Submitted> inFlight;
    std::uint64_t completedOrdinal = 0u;
    std::optional<std::size_t> presentingSlot;
    for (std::uint64_t ord = 1u; ord <= 1000u; ++ord) {
      const std::uint64_t target = workerGpuInFlightPresentTarget(ord, 2u);
      while (completedOrdinal < target) {
        const auto done = inFlight.front();
        inFlight.erase(inFlight.begin());
        ring.completeSubmitted(done.slot, done.serial, done.gen, true);
        completedOrdinal = done.ordinal;
      }
      if (!presentingSlot && (ord % 3u) == 0u) {
        std::uint64_t s = 0u, g = 0u;
        if (const auto claimed = ring.claimFreshestReady(s, g)) {
          presentingSlot = *claimed;
        }
      }
      std::uint64_t serial = 0u, gen = 0u;
      const auto slot = ring.acquireFreeSlot(serial, gen);
      check(slot.has_value(),
            "enforcing workerGpuInFlightPresentTarget(ord, 2) must prevent async ring skips");
      ring.markSubmitted(*slot);
      inFlight.push_back(Submitted{ord, *slot, serial, gen});
      if (presentingSlot && (ord % 5u) == 0u) {
        ring.finishPresenting(*presentingSlot, /*promoteToAnchor=*/anchorPin);
        presentingSlot.reset();
      }
    }
    check(ring.skippedBusyCount() == 0u, "bounded in-flight presents must yield zero ring skips");
  }

  // Negative control: bypassing the cap on prefix-split frames (>= 3 in flight)
  // while 1 Presenting + 1 ReadyLatest are held exhausts the 5-slot ring.
  AsyncLatestFrameRingState overflowRing;
  std::vector<Submitted> held;
  auto acquireSubmit = [&](std::uint64_t ord) {
    std::uint64_t s = 0u, g = 0u;
    const auto slot = overflowRing.acquireFreeSlot(s, g);
    if (!slot) return false;
    overflowRing.markSubmitted(*slot);
    held.push_back(Submitted{ord, *slot, s, g});
    return true;
  };
  check(acquireSubmit(1u) && acquireSubmit(2u), "neg control initial 2");
  overflowRing.completeSubmitted(held[0].slot, held[0].serial, held[0].gen, true);
  std::uint64_t ls = 0u, lg = 0u;
  check(overflowRing.claimFreshestReady(ls, lg).has_value(), "neg control hold Presenting");
  overflowRing.completeSubmitted(held[1].slot, held[1].serial, held[1].gen, true);
  // Now 1 Presenting + 1 ReadyLatest are held; 4 more unpaced submits exceed 5 slots.
  check(acquireSubmit(3u) && acquireSubmit(4u) && acquireSubmit(5u),
        "neg control fill remaining 3 slots");
  check(!acquireSubmit(6u) && overflowRing.skippedBusyCount() == 1u,
        "negative control: bypassing GPU in-flight cap must trigger async ring skip");
}

void testAsyncPresentDeadlineController() {
  using dxmt9::AsyncLatestFrameRingState;
  using dxmt9::AsyncPresentDeadlineController;

  // 60 Hz steady-state phase lock, adaptive lead bump, and decay.
  AsyncPresentDeadlineController ctl;
  ctl.updateRefreshHz(60.0);
  check(ctl.effectivePeriodNs() == 16'666'666ull, "60 Hz nominal period must be 16.666ms");
  const auto pBoot = ctl.planNextPresent(1'000'000'000ull);
  check(pBoot.targetVsyncNs == 0u && pBoot.sleepNs == 0u,
        "unanchored bootstrap must not sleep before first presentedTime");

  const std::uint64_t baseVsync = 1'000'000'000ull;
  ctl.observePresented(baseVsync, 0u);
  ctl.observeBlitCompleted(800'000ull);
  const auto pEarly = ctl.planNextPresent(baseVsync + 2'000'000ull);
  check(pEarly.targetVsyncNs == baseVsync + 16'666'666ull && pEarly.sleepNs > 8'000'000ull &&
            pEarly.sleepNs <= 16'666'666ull,
        "early 60 Hz completion must sleep until target - lead");

  // Below-refresh rendering (past target - lead, before commit) must have zero sleep.
  const auto pLate = ctl.planNextPresent(baseVsync + 13'000'000ull);
  check(pLate.targetVsyncNs == pEarly.targetVsyncNs && pLate.sleepNs == 0u,
        "late arrival past deadline must not add sleep latency");
  ctl.markCommitted(pEarly.targetVsyncNs);

  // Missed deadline bumps leadNs within [5.0 ms, 12.5 ms]; on-time frames decay back.
  const std::uint64_t leadBeforeMiss = ctl.leadNs();
  ctl.observePresented(pEarly.targetVsyncNs + 16'666'666ull, pEarly.targetVsyncNs);
  check(ctl.missedDeadlineCount() == 1u && ctl.leadNs() > leadBeforeMiss &&
            ctl.leadNs() <= 12'499'999ull,
        "missed deadline must bump leadNs within 60 Hz bounds");
  const std::uint64_t leadAfterMiss = ctl.leadNs();
  std::uint64_t prevPt = ctl.lastPresentedNs();
  for (int i = 0; i < 16; ++i) {
    const std::uint64_t nextTgt = prevPt + 16'666'666ull;
    ctl.observePresented(nextTgt, nextTgt);
    prevPt = nextTgt;
  }
  check(ctl.leadNs() < leadAfterMiss && ctl.leadNs() >= 5'000'000ull,
        "consecutive on-time frames must decay leadNs toward blit floor");

  // Outlier rejection: 2x skipped-frame delta updates anchor without corrupting period.
  const std::uint64_t periodBeforeOutlier = ctl.effectivePeriodNs();
  ctl.observePresented(prevPt + 33'333'332ull, 0u);
  check(ctl.effectivePeriodNs() == periodBeforeOutlier,
        "2x skipped-frame presentedTime delta must not corrupt effectivePeriodNs");

  // Dynamic refresh switch: 60 Hz -> 120 Hz ProMotion -> 60 Hz.
  ctl.updateRefreshHz(120.0);
  check(ctl.effectivePeriodNs() == 8'333'333ull && ctl.lastPresentedNs() == 0u,
        "switching to 120 Hz must reset stale phase and set 8.333ms period");
  ctl.observePresented(2'000'000'000ull, 0u);
  ctl.observeBlitCompleted(400'000ull);
  const auto p120 = ctl.planNextPresent(2'001'000'000ull);
  check(p120.targetVsyncNs == 2'008'333'333ull && p120.sleepNs <= 8'333'333ull &&
            ctl.leadNs() >= 2'777'777ull && ctl.leadNs() <= 6'249'999ull,
        "120 Hz ProMotion must lock onto 8.333ms grid with scaled lead bounds");
  ctl.updateRefreshHz(60.0);
  check(ctl.effectivePeriodNs() == 16'666'666ull && ctl.lastPresentedNs() == 0u,
        "switching back to 60 Hz must reset phase and restore 16.666ms period");

  // Shared PresentFramePlan SSOT checks (canCoalesce + prepareCommands parity).
  const auto immPlan = dxmt9::resolvePresentFramePlan(
      /*pacingDisplaySync=*/false, 0.0, 0u, false,
      /*asyncPresentEnabled=*/true, /*asyncPresentDisplaySync=*/true,
      /*hasFrameLimit=*/false, /*hasClockHz=*/false, /*isOffscreen=*/false,
      /*hasCapture=*/false, /*hasPendingMirror=*/false,
      /*hdrCfg=*/false, /*supportsEdr=*/true, 1280u, 720u);
  check(immPlan.isImmediatePresent && immPlan.asyncEligible && immPlan.layerDisplaySyncEnabled &&
            !immPlan.hdrActive && immPlan.layerPixelFormatRaw == 80u,
        "ImmediateUnlocked plan must enable async + displaySync on SDR BGRA8");
  const auto vsyncPlan = dxmt9::resolvePresentFramePlan(
      /*pacingDisplaySync=*/true, 0.0, 0u, false, true, true, false, false, false, false, false,
      true, true, 1280u, 720u);
  check(!vsyncPlan.isImmediatePresent && !vsyncPlan.asyncEligible &&
            vsyncPlan.layerDisplaySyncEnabled && vsyncPlan.hdrActive &&
            vsyncPlan.layerPixelFormatRaw == 115u,
        "VSync HDR plan must disable async and select RGBA16Float");
  const auto offscreenPlan = dxmt9::resolvePresentFramePlan(
      /*pacingDisplaySync=*/false, 0.0, 0u, false, true, true, false, false, /*isOffscreen=*/true,
      false, false, true, true, 1280u, 720u);
  check(!offscreenPlan.asyncEligible && !offscreenPlan.layerDisplaySyncEnabled &&
            !offscreenPlan.hdrActive,
        "offscreen plan must disable async, displaySync, and HDR");
  const auto capturePlan = dxmt9::resolvePresentFramePlan(
      /*pacingDisplaySync=*/false, 0.0, 0u, false, true, true, false, false, false,
      /*hasCapture=*/true, false, false, false, 1280u, 720u);
  const auto mirrorPlan = dxmt9::resolvePresentFramePlan(
      /*pacingDisplaySync=*/false, 0.0, 0u, false, true, true, false, false, false, false,
      /*hasPendingMirror=*/true, false, false, 1280u, 720u);
  check(!capturePlan.asyncEligible && !capturePlan.layerDisplaySyncEnabled &&
            !mirrorPlan.asyncEligible && !mirrorPlan.layerDisplaySyncEnabled,
        "capture/mirror plans must bypass async and displaySync");

  // Interruptible waitUntilDeadlineOrStop wakes immediately on gen bump and stop.
  {
    AsyncLatestFrameRingState ring;
    const std::uint64_t gen0 = ring.generation();
    const auto t0 = std::chrono::steady_clock::now();
    std::atomic<bool> ok{true};
    std::thread waiter([&] {
      ok.store(ring.waitUntilDeadlineOrStop(gen0, std::chrono::milliseconds(500)),
               std::memory_order_release);
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    ring.bumpGenerationAndRetireReady();
    waiter.join();
    const auto elapsedGen =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0)
            .count();
    check(!ok.load(std::memory_order_acquire) && elapsedGen < 200,
          "generation bump must wake waitUntilDeadlineOrStop immediately");
  }
  {
    AsyncLatestFrameRingState ring;
    const std::uint64_t gen0 = ring.generation();
    const auto t0 = std::chrono::steady_clock::now();
    std::atomic<bool> ok{true};
    std::thread waiter([&] {
      ok.store(ring.waitUntilDeadlineOrStop(gen0, std::chrono::milliseconds(500)),
               std::memory_order_release);
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    ring.requestStop();
    waiter.join();
    const auto elapsedStop =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0)
            .count();
    check(!ok.load(std::memory_order_acquire) && elapsedStop < 200,
          "requestStop must wake waitUntilDeadlineOrStop immediately");
  }
}

void testAsyncPresentHitchClassification() {
  using dxmt9::AsyncLatestFrameRingState;
  using dxmt9::AsyncPresentDeadlineController;
  using dxmt9::AsyncPresentHitchCause;
  using dxmt9::AsyncPresentHitchSample;
  using dxmt9::classifyAsyncPresentHitch;
  using dxmt9::packHitchPairU32;
  using dxmt9::packHitchWorkload;

  constexpr std::uint64_t kPeriod60 = 16'666'666ull;
  constexpr std::uint64_t kPeriod120 = 8'333'333ull;

  // Normal on-time frames at 60 Hz and 120 Hz must report None.
  check(classifyAsyncPresentHitch(AsyncPresentHitchSample{
            .periodNs = kPeriod60,
            .presentedDeltaNs = kPeriod60,
            .waitReadyNs = 4'000'000ull,
            .sleepNs = 6'000'000ull,
            .gpuExecNs = 5'000'000ull,
        }) == AsyncPresentHitchCause::None,
        "on-time 60 Hz frame must classify as None");
  check(classifyAsyncPresentHitch(AsyncPresentHitchSample{
            .periodNs = kPeriod120,
            .presentedDeltaNs = kPeriod120,
            .waitReadyNs = 2'000'000ull,
            .sleepNs = 3'000'000ull,
            .gpuExecNs = 3'000'000ull,
        }) == AsyncPresentHitchCause::None,
        "on-time 120 Hz frame must classify as None");
  check(classifyAsyncPresentHitch(AsyncPresentHitchSample{
            .periodNs = 0u,
            .presentedDeltaNs = 40'000'000ull,
        }) == AsyncPresentHitchCause::None,
        "zero period must classify as None");

  // DrawableNil takes highest priority.
  check(classifyAsyncPresentHitch(AsyncPresentHitchSample{
            .periodNs = kPeriod60,
            .psoBuildDelta = 2u,
            .drawableNil = true,
        }) == AsyncPresentHitchCause::DrawableNil,
        "drawableNil must classify as DrawableNil");

  // PsoCompile takes precedence over GpuBound / CpuStarved.
  check(classifyAsyncPresentHitch(AsyncPresentHitchSample{
            .periodNs = kPeriod60,
            .presentedDeltaNs = kPeriod60 * 2u,
            .waitReadyNs = 25'000'000ull,
            .gpuExecNs = 22'000'000ull,
            .psoBuildDelta = 1u,
        }) == AsyncPresentHitchCause::PsoCompile,
        "psoBuildDelta > 0 on hitch must classify as PsoCompile");

  // GpuBound at both 60 Hz and 120 Hz.
  check(classifyAsyncPresentHitch(AsyncPresentHitchSample{
            .periodNs = kPeriod60,
            .presentedDeltaNs = kPeriod60 * 2u,
            .waitReadyNs = 20'000'000ull,
            .gpuExecNs = 18'000'000ull,
        }) == AsyncPresentHitchCause::GpuBound,
        "gpuExecNs >= 60 Hz period must classify as GpuBound");
  check(classifyAsyncPresentHitch(AsyncPresentHitchSample{
            .periodNs = kPeriod120,
            .presentedDeltaNs = kPeriod120 * 2u,
            .waitReadyNs = 10'000'000ull,
            .gpuExecNs = 9'000'000ull,
        }) == AsyncPresentHitchCause::GpuBound,
        "gpuExecNs >= 120 Hz period must classify as GpuBound");

  // CpuStarved when arrival exceeds period or refresh skipped with sleepNs == 0.
  check(classifyAsyncPresentHitch(AsyncPresentHitchSample{
            .periodNs = kPeriod60,
            .presentedDeltaNs = kPeriod60 * 2u,
            .waitReadyNs = 19'000'000ull,
            .sleepNs = 0u,
            .gpuExecNs = 4'000'000ull,
        }) == AsyncPresentHitchCause::CpuStarved,
        "slow CPU arrival must classify as CpuStarved");
  check(classifyAsyncPresentHitch(AsyncPresentHitchSample{
            .periodNs = kPeriod60,
            .presentedDeltaNs = kPeriod60 * 2u,
            .waitReadyNs = 5'000'000ull,
            .sleepNs = 0u,
            .gpuExecNs = 4'000'000ull,
        }) == AsyncPresentHitchCause::CpuStarved,
        "skipped refresh with zero deadline sleep must classify as CpuStarved");

  // CompositorMiss when frame arrived in time with sleep > 0 yet missed VSync.
  check(classifyAsyncPresentHitch(AsyncPresentHitchSample{
            .periodNs = kPeriod60,
            .presentedDeltaNs = kPeriod60 * 2u,
            .waitReadyNs = 2'000'000ull,
            .sleepNs = 5'000'000ull,
            .gpuExecNs = 4'000'000ull,
            .missedDeadline = true,
        }) == AsyncPresentHitchCause::CompositorMiss,
        "late presentation after on-time deadline sleep must classify as CompositorMiss");

  // PresentedObservation returns anchor flag, delta, blitNs, and missedDeadline.
  AsyncPresentDeadlineController ctrl;
  ctrl.updateRefreshHz(60.0);
  ctrl.observeBlitCompleted(1'250'000ull);
  const auto firstObs = ctrl.observePresented(1'000'000'000ull, 1'000'000'000ull);
  check(!firstObs.hadAnchor && firstObs.presentedDeltaNs == 0u && firstObs.blitNs == 1'250'000ull &&
            !firstObs.missedDeadline,
        "first observePresented must report hadAnchor=false and capture lastBlitNs");
  const auto secondObs = ctrl.observePresented(1'033'333'332ull, 1'016'666'666ull);
  check(secondObs.hadAnchor && secondObs.presentedDeltaNs == 33'333'332ull &&
            secondObs.missedDeadline && secondObs.periodNs == kPeriod60,
        "second observePresented must report delta and missedDeadline");

  // Steady 60 Hz & 120 Hz WindowServer composited cadence (presentedTime = target + period,
  // presentedDeltaNs = period) must NOT trigger missedDeadline, leadNs_ saturation, or
  // false CompositorMiss hitches.
  {
    AsyncPresentDeadlineController comp60;
    comp60.updateRefreshHz(60.0);
    comp60.observeBlitCompleted(800'000ull);
    std::uint64_t tgt60 = 1'000'000'000ull;
    comp60.observePresented(tgt60 + kPeriod60, tgt60);
    for (int i = 1; i <= 32; ++i) {
      tgt60 += kPeriod60;
      const auto obs = comp60.observePresented(tgt60 + kPeriod60, tgt60);
      const auto cause = classifyAsyncPresentHitch(AsyncPresentHitchSample{
          .periodNs = obs.periodNs,
          .presentedDeltaNs = obs.presentedDeltaNs,
          .waitReadyNs = 2'000'000ull,
          .sleepNs = 5'000'000ull,
          .gpuExecNs = 4'000'000ull,
          .blitNs = obs.blitNs,
          .missedDeadline = obs.missedDeadline,
      });
      check(obs.hadAnchor && !obs.missedDeadline && cause == AsyncPresentHitchCause::None,
            "steady 60 Hz composited cadence must not report missedDeadline or CompositorMiss");
    }
    check(comp60.missedDeadlineCount() == 0u && comp60.leadNs() < 12'499'999ull,
          "steady 60 Hz composited cadence must keep missedDeadlineCount==0 and leadNs below max");

    // Genuine composited slip (presentedTime = target + 2*period, delta = 2*period) must trigger.
    const std::uint64_t leadBeforeSlip60 = comp60.leadNs();
    const std::uint64_t slipTgt60 = tgt60 + kPeriod60;
    const auto slipObs60 = comp60.observePresented(slipTgt60 + kPeriod60 * 2u, slipTgt60);
    const auto slipCause60 = classifyAsyncPresentHitch(AsyncPresentHitchSample{
        .periodNs = slipObs60.periodNs,
        .presentedDeltaNs = slipObs60.presentedDeltaNs,
        .waitReadyNs = 2'000'000ull,
        .sleepNs = 5'000'000ull,
        .gpuExecNs = 4'000'000ull,
        .blitNs = slipObs60.blitNs,
        .missedDeadline = slipObs60.missedDeadline,
    });
    check(slipObs60.missedDeadline && comp60.missedDeadlineCount() == 1u &&
              comp60.leadNs() > leadBeforeSlip60 &&
              slipCause60 == AsyncPresentHitchCause::CompositorMiss,
          "genuine 60 Hz composited slip must bump leadNs and classify as CompositorMiss");
  }
  {
    AsyncPresentDeadlineController comp120;
    comp120.updateRefreshHz(120.0);
    comp120.observeBlitCompleted(400'000ull);
    std::uint64_t tgt120 = 2'000'000'000ull;
    comp120.observePresented(tgt120 + kPeriod120, tgt120);
    for (int i = 1; i <= 32; ++i) {
      tgt120 += kPeriod120;
      const auto obs = comp120.observePresented(tgt120 + kPeriod120, tgt120);
      const auto cause = classifyAsyncPresentHitch(AsyncPresentHitchSample{
          .periodNs = obs.periodNs,
          .presentedDeltaNs = obs.presentedDeltaNs,
          .waitReadyNs = 1'000'000ull,
          .sleepNs = 2'500'000ull,
          .gpuExecNs = 2'000'000ull,
          .blitNs = obs.blitNs,
          .missedDeadline = obs.missedDeadline,
      });
      check(obs.hadAnchor && !obs.missedDeadline && cause == AsyncPresentHitchCause::None,
            "steady 120 Hz composited cadence must not report missedDeadline or CompositorMiss");
    }
    check(comp120.missedDeadlineCount() == 0u && comp120.leadNs() < 6'249'999ull,
          "steady 120 Hz composited cadence must keep missedDeadlineCount==0 and leadNs below max");
  }

  // AsyncLatestFrameRingState propagates gpuExecNs through ReadyLatest -> Presenting.
  AsyncLatestFrameRingState ring;
  std::uint64_t serial = 0u;
  std::uint64_t gen = 0u;
  const auto slot = ring.acquireFreeSlot(serial, gen);
  check(slot.has_value(), "acquireFreeSlot must succeed");
  ring.markSubmitted(*slot);
  ring.completeSubmitted(*slot, serial, gen, true, 12'345'678ull);
  std::uint64_t outSerial = 0u;
  std::uint64_t outGen = 0u;
  std::uint64_t outGpuNs = 0u;
  const auto claimed = ring.claimFreshestReady(outSerial, outGen, &outGpuNs);
  check(claimed.has_value() && outGpuNs == 12'345'678ull,
        "claimFreshestReady must propagate gpuExecNs");
  ring.finishPresenting(*claimed);

  // Bit-packing helpers clamp overflow safely.
  check(packHitchPairU32(0x1234ull, 0x5678ull) == 0x0000123400005678ull,
        "packHitchPairU32 mismatch");
  check(packHitchPairU32(0x1'0000'0005ull, 0x1'0000'0009ull) == 0xFFFFFFFFFFFFFFFFull,
        "packHitchPairU32 must clamp values > u32 max");
  check(packHitchWorkload(500u, 12u, 3u) == ((500ull << 32u) | (12ull << 16u) | 3ull),
        "packHitchWorkload mismatch");
  check(packHitchWorkload(0x1'0000'0000ull, 0x20000ull, 0x30000ull) == 0xFFFFFFFFFFFFFFFFull,
        "packHitchWorkload must clamp field overflows");
}

}  // namespace

int main() {
  try {
    testPresentPacingAndIntervals();
    testClockScheduler();
    testFrameDeadline();
    testHudFormattingAndThrottle();
    testAsyncLatestFrameRingAndJitPacer();
    testFrameInterpolationRingAndHalfRefreshPacer();
    testPresentBlitAsyncVsSyncFbOnly();
    testAsyncRingZeroSkipsUnderGpuInFlightCap();
    testAsyncPresentDeadlineController();
    testAsyncPresentHitchClassification();
  } catch (const std::exception& ex) {
    std::cerr << "FAIL: " << ex.what() << '\n';
    return 1;
  }
  return 0;
}
