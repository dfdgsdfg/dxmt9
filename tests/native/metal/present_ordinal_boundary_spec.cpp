// Pure spec for dxmt9::presentOrdinalBoundaryTarget and present frame-latency
// resolution helpers in dxmt9_present_policy.hpp.
#include "metal/hal/dxmt9_command_queue.hpp"

#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>

namespace {
struct TestFailure : std::runtime_error {
  using std::runtime_error::runtime_error;
};
void check(bool c, std::string_view m) {
  if (!c) throw TestFailure(std::string(m));
}

void testOrdinalTargetMath() {
  using dxmt9::kMaxQueuedChunks;
  using dxmt9::presentOrdinalBoundaryTarget;
  check(presentOrdinalBoundaryTarget(0, 3) == 0, "ordinal 0 never waits");
  check(presentOrdinalBoundaryTarget(3, 3) == 0, "inside latency window");
  check(presentOrdinalBoundaryTarget(4, 3) == 1, "first past-window waits on 1");
  check(presentOrdinalBoundaryTarget(2, 0) == 1, "latency clamps up to 1");
  check(
      presentOrdinalBoundaryTarget(1000, 64) == 1000 - static_cast<std::uint64_t>(kMaxQueuedChunks),
      "latency clamps down to kMaxQueuedChunks");
}

void testOrdinalTargetMatchesSeqIdShape() {
  using dxmt9::presentOrdinalBoundaryTarget;
  for (std::uint64_t n : {1ull, 2ull, 5ull, 31ull, 32ull, 100ull}) {
    const auto t = presentOrdinalBoundaryTarget(n, 3);
    check(t == (n <= 3 ? 0 : n - 3), "target follows n - latency with floor");
  }
}

void testBackBufferLatencyCapMath() {
  using dxmt9::backBufferLatencyCap;
  using dxmt9::core::kMaxFrameLatency;
  check(backBufferLatencyCap(0) == 2, "backBufferCount=0 normalizes to 1, cap = 1+1 = 2");
  check(backBufferLatencyCap(1) == 2, "backBufferCount=1 -> cap = 1+1 = 2");
  check(backBufferLatencyCap(2) == 3, "backBufferCount=2 -> cap = 2+1 = 3");
  check(backBufferLatencyCap(static_cast<std::uint32_t>(kMaxFrameLatency)) ==
            static_cast<std::uint32_t>(kMaxFrameLatency),
        "backBufferCount >= kMaxFrameLatency clamps to kMaxFrameLatency");
  check(backBufferLatencyCap(static_cast<std::uint32_t>(kMaxFrameLatency) + 10) ==
            static_cast<std::uint32_t>(kMaxFrameLatency),
        "backBufferCount far past kMaxFrameLatency still clamps to kMaxFrameLatency");
}

void testCappedFrameLatencyHonorsEnabledBit() {
  using dxmt9::cappedFrameLatency;
  check(cappedFrameLatency(30, 1, /*capEnabled=*/false) == 30,
        "cap disabled returns maxFrameLatency unchanged regardless of backBufferCount");
  check(cappedFrameLatency(30, 1, /*capEnabled=*/true) == 2,
        "cap enabled clamps a larger maxFrameLatency down to backBufferLatencyCap(1) == 2");
  check(cappedFrameLatency(1, 8, /*capEnabled=*/true) == 1,
        "cap enabled never raises a smaller maxFrameLatency up to the cap");
  check(cappedFrameLatency(0, 0, /*capEnabled=*/true) == 0,
        "cap enabled with maxFrameLatency=0 stays 0 (min() floor, not the cap)");
}

void testImmediateDefaultFrameLatencyResolution() {
  using dxmt9::effectivePresentFrameLatency;
  using dxmt9::core::kDefaultFrameLatency;
  check(effectivePresentFrameLatency(kDefaultFrameLatency,
                                     /*displaySyncEnabled=*/false) == 1,
        "Immediate present with engine-default maximum resolves to one frame");
  check(effectivePresentFrameLatency(kDefaultFrameLatency,
                                     /*displaySyncEnabled=*/true) == kDefaultFrameLatency,
        "synchronized present retains the engine-default maximum");
  check(effectivePresentFrameLatency(2, /*displaySyncEnabled=*/false) == 2,
        "non-default Immediate maximum remains an explicit wider window");
  check(effectivePresentFrameLatency(1, /*displaySyncEnabled=*/false) == 1,
        "explicit one-frame Immediate maximum remains one");
}

void testResolvedPresentFrameLatencyComposition() {
  using dxmt9::resolvedPresentFrameLatency;
  using dxmt9::core::kDefaultFrameLatency;
  check(resolvedPresentFrameLatency(kDefaultFrameLatency, 1, /*displaySyncEnabled=*/false,
                                    /*capEnabled=*/false) == 1,
        "Immediate default resolves to one without the back-buffer cap");
  check(resolvedPresentFrameLatency(kDefaultFrameLatency, 1, /*displaySyncEnabled=*/false,
                                    /*capEnabled=*/true) == 1,
        "back-buffer cap never raises the Immediate one-frame default");
  check(resolvedPresentFrameLatency(kDefaultFrameLatency, 1, /*displaySyncEnabled=*/true,
                                    /*capEnabled=*/true) == 2,
        "synchronized default still composes with the one-backbuffer cap");
  check(resolvedPresentFrameLatency(3, 1, /*displaySyncEnabled=*/false,
                                    /*capEnabled=*/true) == 2,
        "non-default Immediate window still composes with the back-buffer cap");
}
}  // namespace

int main() {
  try {
    testOrdinalTargetMath();
    testOrdinalTargetMatchesSeqIdShape();
    testBackBufferLatencyCapMath();
    testCappedFrameLatencyHonorsEnabledBit();
    testImmediateDefaultFrameLatencyResolution();
    testResolvedPresentFrameLatencyComposition();
  } catch (const TestFailure& e) {
    std::cerr << "present_ordinal_boundary_spec failed: " << e.what() << '\n';
    return 1;
  }
  std::cout << "present_ordinal_boundary_spec passed\n";
  return 0;
}
