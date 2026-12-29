#include "present/policy/dxmt9_async_present_ring.hpp"
#include "present/wsi/dxmt9_hud.hpp"
#include "present/policy/dxmt9_present_policy.hpp"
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
  } catch (const std::exception& ex) {
    std::cerr << "FAIL: " << ex.what() << '\n';
    return 1;
  }
  return 0;
}
