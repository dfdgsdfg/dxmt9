#include "metal/abi/dxmt9_progress_ledger.hpp"

#include <cstdint>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>

namespace {

using namespace dxmt9::direct_wire;

void check(bool cond, std::string_view msg) {
  if (!cond) throw std::runtime_error(std::string(msg));
}

void testAdvanceWatermarkEdgeValues() {
  constexpr std::uint64_t kMax = std::numeric_limits<std::uint64_t>::max();
  check(advanceWatermark(ChunkSeqId{0u}, ChunkSeqId{0u}).value == 0u, "0/0");
  check(advanceWatermark(ChunkSeqId{3u}, ChunkSeqId{9u}).value == 9u, "advance forward");
  check(advanceWatermark(ChunkSeqId{12u}, ChunkSeqId{5u}).value == 12u, "never regress");
  check(advanceWatermark(PresentOrdinal{kMax}, PresentOrdinal{1u}).value == kMax, "max stays max");
  check(advanceWatermark(FifoOrdinal{7u}, FifoOrdinal{kMax}).value == kMax, "advance to max");
  const auto once = advanceWatermark(ProducerSeq{4u}, ProducerSeq{10u});
  const auto twice = advanceWatermark(once, ProducerSeq{10u});
  check(once == twice, "advanceWatermark idempotent");
}

void testFailStopRebaseMonotonicAndIdempotent() {
  // Prior watermarks behind admitted floor advance up to admitted floor.
  const auto r1 =
      planFailStopRebase(ChunkSeqId{2u}, ChunkSeqId{1u}, ChunkSeqId{3u}, PresentOrdinal{4u},
                         ChunkSeqId{10u}, FifoOrdinal{20u}, PresentOrdinal{8u});
  check(r1.completedSeq.value == 10u, "completedSeq advances to admitted");
  check(r1.presentCompletedSeq.value == 10u, "presentCompletedSeq advances to admitted");
  check(r1.directEncodedSeq.value == 10u, "directEncodedSeq advances to admitted");
  check(r1.completedPresentOrdinal.value == 8u, "present ordinal advances to floor");
  check(r1.spscHead == r1.spscTail && r1.spscHead.value == 20u, "spsc drained at lastAdmittedOrd");
  check(r1.encodedOrdinal.value == 20u, "encodedOrdinal == lastAdmittedOrd");
  check(r1.nextExecuteOrdinal.value == 21u, "nextExecuteOrdinal == lastAdmittedOrd + 1");

  // Re-running with rebased watermarks and same admitted values is idempotent.
  const auto r2 = planFailStopRebase(r1.completedSeq, r1.presentCompletedSeq, r1.directEncodedSeq,
                                     r1.completedPresentOrdinal, ChunkSeqId{10u}, FifoOrdinal{20u},
                                     PresentOrdinal{8u});
  check(r2.completedSeq == r1.completedSeq && r2.presentCompletedSeq == r1.presentCompletedSeq &&
            r2.directEncodedSeq == r1.directEncodedSeq &&
            r2.completedPresentOrdinal == r1.completedPresentOrdinal &&
            r2.encodedOrdinal == r1.encodedOrdinal &&
            r2.nextExecuteOrdinal == r1.nextExecuteOrdinal && r2.spscHead == r1.spscHead &&
            r2.spscTail == r1.spscTail,
        "repeated rebase idempotent");

  // Prior watermarks ahead of admitted floor never regress.
  const auto r3 =
      planFailStopRebase(ChunkSeqId{50u}, ChunkSeqId{40u}, ChunkSeqId{60u}, PresentOrdinal{30u},
                         ChunkSeqId{10u}, FifoOrdinal{20u}, PresentOrdinal{8u});
  check(r3.completedSeq.value == 50u && r3.presentCompletedSeq.value == 40u &&
            r3.directEncodedSeq.value == 60u && r3.completedPresentOrdinal.value == 30u,
        "ahead watermarks never regress");
}

void testSharedRingRebaseAndPublish() {
  D9CSharedQueueProgress sp{};
  publishToSharedProgress(&sp, ChunkSeqId{17u}, FifoOrdinal{23u}, FifoOrdinal{29u});
  check(sp.completedSeqId == 17u && sp.encodedOrdinal == 23u && sp.lastAdmittedOrdinal == 29u,
        "publishToSharedProgress writes expected fields");

  const auto rebase = planSharedRingRebase(ProducerSeq{101u}, PresentOrdinal{42u}, 8192u, 4096u);
  check(rebase.newConsumerSeq == 101u && rebase.newCompletedProducerSeq == 101u &&
            rebase.newRequestedFlushSeq == 101u && rebase.newCompletedPresentOrdinal == 42u &&
            rebase.newUploadConsumerCursor == 8192u && rebase.newConstGpuCompletedCursor == 4096u,
        "planSharedRingRebase drains all cursors to producer values");

  D9CSharedCommandRingHeader cmd{};
  cmd.slotCount = 4u;
  cmd.failStop = 1u;
  for (std::uint32_t i = 0u; i < 4u; ++i)
    cmd.slots[i].state = 2u;
  cmd.producerSeq = 101u;
  cmd.producerPresentOrdinal = 42u;
  rebaseSharedCommandRing(&cmd, rebase);
  check(cmd.failStop == 0u && cmd.consumerSeq == 101u && cmd.completedProducerSeq == 101u &&
            cmd.requestedFlushProducerSeq == 101u && cmd.completedPresentOrdinal == 42u,
        "rebaseSharedCommandRing updates cursors and clears failStop");
  for (std::uint32_t i = 0u; i < 4u; ++i) {
    check(cmd.slots[i].state == 0u, "slot state cleared");
  }

  D9CSharedUploadRingHeader up{};
  up.failStop = 1u;
  up.producerCursor = 8192u;
  D9CSharedConstRingHeader cst{};
  cst.failStop = 1u;
  cst.producerCursor = 4096u;
  rebaseSharedUploadAndConstRings(&up, &cst, rebase);
  check(up.failStop == 0u && up.consumerCursor == 8192u && cst.failStop == 0u &&
            cst.gpuCompletedCursor == 4096u,
        "rebaseSharedUploadAndConstRings updates cursors and clears failStop");
}

}  // namespace

int main() {
  try {
    testAdvanceWatermarkEdgeValues();
    testFailStopRebaseMonotonicAndIdempotent();
    testSharedRingRebaseAndPublish();
    std::cout << "PASS: progress_ledger_spec\n";
    return 0;
  } catch (const std::exception& e) {
    std::cerr << "FAIL: " << e.what() << "\n";
    return 1;
  }
}
