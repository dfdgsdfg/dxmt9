#include <atomic>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

void check(bool cond, const char* msg) {
  if (!cond) {
    throw std::runtime_error(msg);
  }
}

struct SplitCbModel {
  struct PrefixCb {
    bool completed = false;
    bool ok = true;
    bool retainedReleased = false;
  };
  bool useLatch = true;
  bool drawableAcquired = false;
  bool offscreenCommittedBeforeAcquire = false;
  std::vector<PrefixCb> prefixes;
  bool presentSubmitted = false;
  bool presentCompleted = false;
  bool presentOk = true;
  bool presentRetainedReleased = false;
  std::shared_ptr<std::atomic<bool>> prefixFailedLatch =
      std::make_shared<std::atomic<bool>>(false);
  bool finalReported = false;
  bool finalOk = false;

  void addMidPrefix(bool succeeds) {
    prefixes.push_back(PrefixCb{false, succeeds, false});
  }

  void commitOffscreenAndPresent(bool offscreenOk, bool presentSucceeds) {
    // Model PresentCbSplit contract: offscreen CB committed strictly before drawable acquire.
    prefixes.push_back(PrefixCb{false, offscreenOk, false});
    offscreenCommittedBeforeAcquire = !drawableAcquired;
    check(offscreenCommittedBeforeAcquire, "offscreen CB committed before nextDrawable");
    drawableAcquired = true;
    presentSubmitted = true;
    presentOk = presentSucceeds;
  }

  void completePrefixesInOrder() {
    for (auto& p : prefixes) {
      check(!presentCompleted, "prefix CB must finish before present CB tail completes");
      p.completed = true;
      p.retainedReleased = true;
      if (!p.ok && useLatch) {
        prefixFailedLatch->store(true, std::memory_order_release);
      }
    }
  }

  void completePresentTail() {
    presentCompleted = true;
    presentRetainedReleased = true;
    finalReported = true;
    const bool lastPrefixOk = prefixes.empty() || (prefixes.back().completed && prefixes.back().ok);
    const bool latchOk = !useLatch || !prefixFailedLatch->load(std::memory_order_acquire);
    finalOk = presentOk && latchOk && lastPrefixOk;
  }
};

void testMultiPrefixErrorLatchMatchesGroundTruth() {
  std::mt19937 rng(20261211u);
  for (int trial = 0; trial < 500; ++trial) {
    SplitCbModel m;
    m.useLatch = true;
    const std::size_t midCount = rng() % 4u;
    bool allPrefixesActuallyOk = true;
    for (std::size_t i = 0; i < midCount; ++i) {
      const bool ok = (rng() % 4u) != 0u;
      allPrefixesActuallyOk &= ok;
      m.addMidPrefix(ok);
    }
    const bool offscreenOk = (rng() % 4u) != 0u;
    allPrefixesActuallyOk &= offscreenOk;
    const bool presentOk = (rng() % 4u) != 0u;

    m.commitOffscreenAndPresent(offscreenOk, presentOk);
    m.completePrefixesInOrder();
    m.completePresentTail();

    check(m.offscreenCommittedBeforeAcquire, "offscreen committed before acquire");
    check(m.finalReported, "final completion reported");
    check(m.finalOk == (allPrefixesActuallyOk && presentOk),
          "prefixFailedLatch preserves exact conjunction across arbitrary mid-chunk prefixes");
    for (const auto& p : m.prefixes) {
      check(p.retainedReleased, "prefix staging/visibility retained until own completion");
    }
    check(m.presentRetainedReleased, "present resources released on tail completion");
  }
}

void testMissingLatchNegativeControlDropsEarlierPrefixFailure() {
  SplitCbModel buggy;
  buggy.useLatch = false;
  buggy.addMidPrefix(/*succeeds=*/false);
  buggy.commitOffscreenAndPresent(/*offscreenOk=*/true, /*presentSucceeds=*/true);
  buggy.completePrefixesInOrder();
  buggy.completePresentTail();
  check(buggy.finalOk == true,
        "negative control: without chunkPrefixFailed_ latch, failing mid-prefix is dropped when last prefix + present succeed");
}

}  // namespace

int main() {
  try {
    testMultiPrefixErrorLatchMatchesGroundTruth();
    testMissingLatchNegativeControlDropsEarlierPrefixFailure();
    std::printf("PASS: dxmt9-present-cb-split-prop-spec\n");
    return 0;
  } catch (const std::exception& e) {
    std::fprintf(stderr, "FAIL: %s\n", e.what());
    return 1;
  }
}
