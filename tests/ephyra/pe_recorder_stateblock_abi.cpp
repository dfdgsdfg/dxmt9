// SPDX-License-Identifier: MIT
#define DXMT9_STATEBLOCK_TEST_SEAM 1
#include "pe_recorder_stateblock_abi.h"
#include "../../src/d3d9/pe/d3d9_pe_commit_transition.hpp"
#include "../../src/d3d9/pe/d3d9_pe_const_shadow.hpp"
#include "../../src/d3d9/pe/d3d9_pe_stateblock_transaction.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <new>

namespace {
thread_local bool measuring = false;
thread_local uint64_t allocations = 0;
}  // namespace

void* operator new(size_t n) {
  if (measuring) ++allocations;
  if (void* p = std::malloc(n ? n : 1)) return p;
  throw std::bad_alloc{};
}
void* operator new[](size_t n) {
  return ::operator new(n);
}
void operator delete(void* p) noexcept {
  std::free(p);
}
void operator delete[](void* p) noexcept {
  std::free(p);
}
void* operator new(size_t n, std::align_val_t a) {
  if (measuring) ++allocations;
  void* p = nullptr;
  if (!posix_memalign(&p, static_cast<size_t>(a), n ? n : 1)) return p;
  throw std::bad_alloc{};
}
void* operator new[](size_t n, std::align_val_t a) {
  return ::operator new(n, a);
}
void operator delete(void* p, std::align_val_t) noexcept {
  std::free(p);
}
void operator delete[](void* p, std::align_val_t) noexcept {
  std::free(p);
}

namespace {
using namespace dxmt9::d3d9::pe;

constexpr std::array<uint32_t, 6> kBankMax{256u, 16u, 16u, 224u, 16u, 16u};
constexpr std::array<size_t, 6> kBankElemSize{16u, 16u, 4u, 16u, 16u, 4u};

struct RefConstBanks {
  std::array<std::array<uint8_t, 256u * 16u>, 6> mem{};
};

struct RefCounterTracker {
  int64_t retained = 0;
  int64_t transferred = 0;

  void retain() noexcept { ++retained; }
  void release() noexcept { --retained; }
  void transfer() noexcept {
    --retained;
    ++transferred;
  }
};

struct ReleaseAdapter {
  RefCounterTracker* tracker;
  template <typename Ref>
  void operator()(Ref r) const noexcept {
    if (r.raw() != nullptr) tracker->release();
  }
};

struct RetainAdapter {
  RefCounterTracker* tracker;
  template <typename Ref>
  void operator()(Ref r) const noexcept {
    if (r.raw() != nullptr) tracker->retain();
  }
};

ConstShadow& shadowForBank(PeConstShadowBlock& block, uint32_t bank) noexcept {
  switch (bank) {
    case 0u:
      return block.vsConstF;
    case 1u:
      return block.vsConstI;
    case 2u:
      return block.vsConstB;
    case 3u:
      return block.psConstF;
    case 4u:
      return block.psConstI;
    default:
      return block.psConstB;
  }
}

bool verifyCommitCycle(uint32_t mode, Dxmt9PeStateBlockResult& res) noexcept {
  // mode: 0=clean+capture+drain, 1=pre-effect retry then accept,
  //       2=bridge-effect-unknown poison, 3=parent-drain guard + reset
  RecorderCommitPhase phase = RecorderCommitPhase::Unsealed;
  auto step = [&](RecorderCommitEvent ev, bool aliases, bool parent, RecorderCommitPhase expPhase,
                  RecorderCommitAction expAct) {
    const auto plan = settleRecorderCommit({phase, ev, aliases, parent});
    ++res.commit_transitions;
    if (!plan.valid() || plan.next() != expPhase || plan.action() != expAct) {
      return false;
    }
    phase = plan.next();
    return true;
  };

  if (mode == 1u) {
    if (!step(RecorderCommitEvent::SealFailed, false, false, RecorderCommitPhase::Unsealed,
              RecorderCommitAction::Retry))
      return false;
  }
  if (!step(RecorderCommitEvent::SealAccepted, false, false, RecorderCommitPhase::Sealed,
            RecorderCommitAction::Seal))
    return false;
  if (mode == 1u) {
    const auto p =
        settleRecorderCommit({phase, RecorderCommitEvent::BridgePreEffectFailed, false, false});
    ++res.commit_transitions;
    if (!p.valid() || !p.preserveRetryBytes() || p.next() != RecorderCommitPhase::Sealed)
      return false;
  }
  if (mode == 2u) {
    if (!step(RecorderCommitEvent::BridgeEffectUnknown, false, false, RecorderCommitPhase::Poisoned,
              RecorderCommitAction::FailStop))
      return false;
    // Retry/accept MUST remain forbidden once Poisoned.
    const auto illegal =
        settleRecorderCommit({phase, RecorderCommitEvent::BridgeAccepted, false, false});
    ++res.commit_transitions;
    if (illegal.valid()) return false;
    return step(RecorderCommitEvent::DeviceReset, false, false, RecorderCommitPhase::Discarded,
                RecorderCommitAction::DiscardAll);
  }
  if (!step(RecorderCommitEvent::BridgeAccepted, false, false, RecorderCommitPhase::Accepted,
            RecorderCommitAction::AcceptCommand))
    return false;
  if (!step(RecorderCommitEvent::CaptureMaterialized, false, false,
            RecorderCommitPhase::CaptureSettled, RecorderCommitAction::CaptureCommit))
    return false;
  if (!step(RecorderCommitEvent::DrainPending, true, true, RecorderCommitPhase::Draining,
            RecorderCommitAction::BeginDrain))
    return false;
  // Parent destruction MUST fail while aliasesRemain==true.
  const auto blocked = settleRecorderCommit({phase, RecorderCommitEvent::DrainParent, true, true});
  ++res.commit_transitions;
  if (blocked.valid()) return false;
  if (!step(RecorderCommitEvent::DrainAlias, true, true, RecorderCommitPhase::Draining,
            RecorderCommitAction::DestroyAlias))
    return false;
  if (mode == 3u) {
    if (!step(RecorderCommitEvent::DrainParent, false, true, RecorderCommitPhase::Drained,
              RecorderCommitAction::DestroyParent))
      return false;
  } else {
    if (!step(RecorderCommitEvent::DrainComplete, false, false, RecorderCommitPhase::Drained,
              RecorderCommitAction::FinishDrain))
      return false;
  }
  if (!step(RecorderCommitEvent::BuilderReset, false, false, RecorderCommitPhase::Reset,
            RecorderCommitAction::ResetBuilder))
    return false;
  if (!step(RecorderCommitEvent::WarmEpochAdvance, false, false, RecorderCommitPhase::WarmAdvanced,
            RecorderCommitAction::AdvanceWarmEpoch))
    return false;
  return step(RecorderCommitEvent::DrainComplete, false, false, RecorderCommitPhase::Unsealed,
              RecorderCommitAction::NoOp);
}
}  // namespace

extern "C" Dxmt9PeStateBlockResult dxmt9_ephyra_pe_recorder_stateblock(
    const Dxmt9PeStateBlockCommand* commands, size_t count) {
  Dxmt9PeStateBlockResult res{};
  if (count > 0 && commands == nullptr) {
    res.error = 1u;
    return res;
  }

  PeConstShadowBlock consts{};
  RefConstBanks refBanks{};
  PeStateBlockTransactionState tx{};
  RefCounterTracker tracker{};
  StateBlockConstShadow sbConsts{};

  struct AllocGuard {
    bool prev;
    AllocGuard() : prev(measuring) {
      allocations = 0;
      measuring = true;
    }
    ~AllocGuard() { measuring = prev; }
  } guard;

  std::array<uint8_t, 64u * 16u> scratch{};

  for (size_t i = 0; i < count; ++i) {
    const auto& cmd = commands[i];
    ++res.steps;
    auto fail = [&](uint32_t e) {
      res.error = e;
      res.failed_step = static_cast<uint32_t>(i);
      res.leaked_refs =
          static_cast<uint64_t>(tracker.retained < 0 ? -tracker.retained : tracker.retained);
      res.warm_heap_allocs = allocations;
      return res;
    };

    switch (cmd.op) {
      case 0u: {  // Write constants to shadow + reference
        const uint32_t bank = cmd.bank % 6u;
        const uint32_t start = cmd.start % kBankMax[bank];
        const uint32_t maxLen = std::min<uint32_t>(4u, kBankMax[bank] - start);
        const uint32_t cnt = (cmd.count % maxLen) + 1u;
        const size_t elemSz = kBankElemSize[bank];
        for (uint32_t k = 0; k < cnt * elemSz; k += 4u) {
          const uint32_t v = cmd.value ^ (k * 0x9e3779b1u);
          std::memcpy(scratch.data() + k, &v, 4u);
        }
        std::memcpy(refBanks.mem[bank].data() + start * elemSz, scratch.data(), cnt * elemSz);
        auto& shadow = shadowForBank(consts, bank);
        if (elemSz == 4u) {
          applyConstShadowLiveFixedWidth<4u>(shadow, start, cnt, scratch.data());
        } else {
          applyConstShadowLiveFixedWidth<16u>(shadow, start, cnt, scratch.data());
        }
        if (bank == 0u) sbConsts.record(start, cnt, scratch.data(), elemSz);
        ++res.const_writes;
        break;
      }
      case 1u: {  // Flush const shadows and check exact byte parity against reference
        const bool ok = dispatchPeConstFlushes(
            consts, /*observeEmpty=*/false,
            [&](ConstShadow& sh, size_t family) -> int32_t {
              const size_t elemSz = kBankElemSize[family];
              for (uint32_t reg = sh.dirtyStart; reg < sh.dirtyEnd; ++reg) {
                if (!sh.isDirty(reg)) continue;
                const size_t off = reg * elemSz;
                if (sh.values.size() < off + elemSz ||
                    std::memcmp(sh.values.data() + off, refBanks.mem[family].data() + off,
                                elemSz) != 0) {
                  return -1;
                }
              }
              sh.clear();
              ++res.const_flushes;
              return 0;
            },
            [](int32_t r) { return r != 0; });
        if (ok != 0) return fail(2u);
        // Verify all materialized bytes across all 6 banks match reference.
        for (uint32_t b = 0; b < 6u; ++b) {
          const auto& sh = shadowForBank(consts, b);
          if (sh.values.empty()) continue;
          if (sh.values.size() > refBanks.mem[b].size() ||
              std::memcmp(sh.values.data(), refBanks.mem[b].data(), sh.values.size()) != 0) {
            return fail(2u);
          }
        }
        break;
      }
      case 2u: {  // StateBlock Begin (fails cleanly if already recording/poisoned)
        if (!tx.isRecording() && !tx.isPoisoned() && !tx.hasPreparedApply()) {
          if (tx.beginAccepted(ReleaseAdapter{&tracker})) ++res.stateblock_transitions;
        } else {
          tx.beginFailed();
          ++res.stateblock_transitions;
        }
        break;
      }
      case 3u: {  // StateBlock record/stage ref or writer op
        const uint64_t priorEpoch = tx.capabilityEpoch();
        auto cap = tx.recordingCapability();
        const bool wrote = cap.withWriter([&](StateBlockRecorded::Writer& w) noexcept {
          w.constants().vsConstF.clear();
          if (cmd.value & 1u) {
            w.renderStates().set(RenderStateSlot::fromRaw(7u), cmd.value);
          }
        });
        if (wrote != tx.isRecording()) return fail(3u);
        if (tx.phase() == PeStateBlockPhase::Idle && !tx.isPoisoned()) {
          // Stage a texture/stream singleton ref when Idle (Apply preparation pattern).
          const auto tex = StateBlockComTestFactory<StateBlockTextureTag>::fromFake(
              static_cast<std::uintptr_t>(100u + (cmd.value % 8u)));
          (void)tx.stageTexture(StateBlockTextureSlot::fromRaw(cmd.start % 4u), tex,
                                RetainAdapter{&tracker});
          ++res.stateblock_transitions;
        }
        (void)priorEpoch;
        break;
      }
      case 4u: {  // StateBlock End (success vs failure)
        if (tx.isRecording()) {
          if (cmd.value & 1u) {
            tx.enterEndPublication();
            tx.finishEndPublication(true, ReleaseAdapter{&tracker});
          } else {
            tx.failEnd(ReleaseAdapter{&tracker});
          }
          ++res.stateblock_transitions;
        }
        break;
      }
      case 5u: {  // StateBlock Apply (Prepare + Commit/Fail + Reset recovery)
        if (tx.phase() == PeStateBlockPhase::Idle) {
          tx.markApplyPrepared();
          ++res.stateblock_transitions;
          if (cmd.value & 1u) {
            for (uint32_t s = 0u; s < 4u; ++s) {
              const auto taken = tx.takeTexture(StateBlockTextureSlot::fromRaw(s));
              if (taken.raw() != nullptr) tracker.transfer();
            }
            if (tx.hasPreparedApply()) return fail(4u);
            tx.finishPreparedApply();
          } else {
            tx.failPreparedApply(ReleaseAdapter{&tracker});
          }
          ++res.stateblock_transitions;
          if (tracker.retained != 0 || tx.hasPreparedApply()) return fail(4u);
        }
        if (cmd.flags & 1u) {
          tx.poison(ReleaseAdapter{&tracker});
          tx.resetSucceeded(ReleaseAdapter{&tracker});
          ++res.stateblock_transitions;
          if (tracker.retained != 0 || tx.isPoisoned()) return fail(4u);
        }
        break;
      }
      case 6u: {  // Recorder commit transition FSM check
        if (!verifyCommitCycle(cmd.value % 4u, res)) return fail(5u);
        break;
      }
      default:
        return fail(1u);
    }
  }

  if (tx.phase() == PeStateBlockPhase::Idle && tx.hasPreparedApply()) {
    tx.markApplyPrepared();
    tx.failPreparedApply(ReleaseAdapter{&tracker});
  }
  tx.discardAll(ReleaseAdapter{&tracker});
  ++res.stateblock_transitions;
  if (tracker.retained != 0) {
    res.error = 4u;
    res.leaked_refs = static_cast<uint64_t>(tracker.retained);
  }
  res.warm_heap_allocs = allocations;
  return res;
}
