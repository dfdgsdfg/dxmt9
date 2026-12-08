// SPDX-License-Identifier: MIT
#include "queue_mipmap_tracing_abi.h"

#include "d3d9_pe_autogen_mipmap.hpp"
#include "dxmt9_direct_encode_queue.hpp"
#include "dxmt9_direct_wire_predicates.hpp"
#include "tracing/gpu_retirement_state.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <vector>

namespace {

using namespace dxmt9::direct_wire;
using namespace dxmt9::d3d9::pe;
using namespace dxmt9::trace::gpu::retirement;

struct OwnerContext {
  std::atomic<int64_t> aliveOwners{0};
  std::atomic<uint64_t> mutationCalls{0};
};

void releaseDummyOwner(void* raw) noexcept {
  auto* ctx = static_cast<OwnerContext*>(raw);
  if (ctx) {
    ctx->aliveOwners.fetch_sub(1, std::memory_order_acq_rel);
  }
}

bool applyDummyMutation(void* raw,
                        const DirectManagedMutationTask&) noexcept {
  auto* ctx = static_cast<OwnerContext*>(raw);
  if (ctx) {
    ctx->mutationCalls.fetch_add(1u, std::memory_order_acq_rel);
  }
  return true;
}

struct TracingModel {
  bool sessionOpen = false;
  uint64_t currentSessionId = 0u;
  uint32_t pendingSamples = 0u;
  uint32_t readers = 0u;
  uint32_t activeObservers = 0u;
  static constexpr size_t kSlots = 4u;
  std::array<SlotState, kSlots> states{};
  std::array<uint64_t, kSlots> generations{};

  uint32_t activeReservations() const noexcept {
    uint32_t n = 0u;
    for (auto s : states) {
      if (s != SlotState::Free) ++n;
    }
    return n;
  }

  bool allFree() const noexcept { return activeReservations() == 0u; }
};

}  // namespace

Dxmt9QueueMipmapTracingResult dxmt9_ephyra_queue_mipmap_tracing(
    const Dxmt9QueueMipmapTracingCommand* commands, size_t count) {
  Dxmt9QueueMipmapTracingResult res{};
  OwnerContext ctx{};

  // Pool MUST outlive DirectEncodeQueue and any DirectWireSlab / records.
  DirectWireSlabPool pool(32u);
  auto sharedProgress = std::make_shared<D9CSharedQueueProgress>();
  D9CSharedQueueProgress snapshotAtStop{};
  {
    DirectEncodeQueue queue(16u, 64u * 1024u);
    queue.setSharedProgress(sharedProgress.get(), sharedProgress);

    std::deque<DirectWireCompletionRecord> awaitingSubmit;
    std::vector<uint64_t> presentSeqs;
    uint64_t expectedAdmittedOrdinal = 0u;
    uint64_t expectedAdmittedSeq = 0u;
    uint64_t expectedEncodedOrdinal = 0u;
    uint64_t firstFailedSeq = 0u;
    uint64_t committedWaterline = 0u;
    uint64_t maxQueuedSeqPending = 0u;

    BoundAutogenTextureSlots boundAutogen{};
    std::array<AutogenMipmapState, BoundAutogenTextureSlots::kSlotCount>
        mipStates{};
    for (auto& st : mipStates) {
      st.enabled = true;
      st.dirty = false;
    }

    TracingModel tracing{};

    auto fail = [&](uint32_t err, size_t step) {
      // Drain completions cleanly before destructors run so Debug asserts don't abort.
      const auto p = queue.progress();
      if (firstFailedSeq == 0u && awaitingSubmit.empty() &&
          p.pendingCompletions > 0u) {
        queue.advanceWaterlineAndRetire(p.lastAdmittedSeqId,
                                        p.lastAdmittedSeqId);
      } else if (firstFailedSeq != 0u) {
        queue.markFailedPrefixDrainedFrom(firstFailedSeq);
        queue.advanceWaterlineAndRetire(p.completedSeqId,
                                        p.presentCompletedSeqId);
      }
      for (auto& c : awaitingSubmit) {
        c.terminalFailure = true;
        c.prefixDrained = true;
        (void)c.retire(0u);
      }
      awaitingSubmit.clear();
      res.error = err;
      res.failed_step = static_cast<uint32_t>(step);
      res.leaked_owners =
          static_cast<uint64_t>(ctx.aliveOwners.load(std::memory_order_acquire));
      return res;
    };

    for (size_t i = 0; i < count; ++i) {
      const auto& cmd = commands[i];
      res.steps += 1u;

      switch (cmd.op) {
        case 0u: {
          // Enqueue ValidatedWireChunk
          const size_t bytes =
              std::clamp<size_t>(cmd.size, 16u, 512u);
          DirectWireSlab slab;
          if (pool.tryAcquire(bytes, slab) != SlabAcquireStatus::Acquired) {
            res.rejected_enqueues += 1u;
            break;
          }
          ValidatedWireChunk chunk{};
          chunk.slab = std::move(slab);
          chunk.hasPresent = (cmd.flags & 1u) != 0u;
          chunk.recordCount = 1u;
          if ((cmd.flags & 2u) != 0u) {
            DirectWireHandleRef href{};
            href.handle = dxmt9::core::Handle{i + 1u};
            ctx.aliveOwners.fetch_add(1, std::memory_order_acq_rel);
            href.retainedOwner = DirectWireOwner(&ctx, &releaseDummyOwner);
            chunk.handles.push_back(std::move(href));
            chunk.handleCount = 1u;
          }

          uint64_t presentOrd = 0u;
          uint64_t fifoOrd = 0u;
          const bool admitted = queue.enqueueWireChunk(
              std::move(chunk), false, &presentOrd, &fifoOrd);
          if (admitted) {
            expectedAdmittedOrdinal += 1u;
            expectedAdmittedSeq += 1u;
            if (fifoOrd != expectedAdmittedOrdinal) return fail(2u, i);
            if ((cmd.flags & 1u) != 0u) {
              presentSeqs.push_back(expectedAdmittedSeq);
            }
            if (queue.lastAdmittedOrdinalFast() != expectedAdmittedOrdinal ||
                queue.lastAdmittedSeqFast() != expectedAdmittedSeq) {
              return fail(2u, i);
            }
            res.chunks_enqueued += 1u;
          } else {
            res.rejected_enqueues += 1u;
          }
          break;
        }
        case 1u: {
          // Enqueue DirectManagedMutationTask
          DirectManagedMutationTask task{};
          const size_t n = std::clamp<size_t>(cmd.size, 8u, 128u);
          task.stagedBytes.resize(n, std::byte{0x5au});
          task.offset = 0u;
          task.size = n;
          task.applyFn = &applyDummyMutation;
          task.applyCtx = &ctx;
          ctx.aliveOwners.fetch_add(1, std::memory_order_acq_rel);
          task.residencyLease = DirectWireOwner(&ctx, &releaseDummyOwner);
          if (queue.enqueueManagedMutation(std::move(task), false)) {
            expectedAdmittedOrdinal += 1u;
            res.mutations_enqueued += 1u;
          } else {
            res.rejected_enqueues += 1u;
          }
          break;
        }
        case 2u: {
          // Dequeue FIFO item, read/decode slab or apply mutation, mark encoded
          DirectQueueItem item{};
          if (!queue.dequeueNext(item, false)) break;
          expectedEncodedOrdinal += 1u;
          if (item.fifoOrdinal != expectedEncodedOrdinal) return fail(3u, i);

          if (auto* wire = std::get_if<ValidatedWireChunk>(&item.payload)) {
            if (!wire->slab.beginRead() || !wire->slab.endRead()) {
              return fail(3u, i);
            }
            if (!canReleaseWireSlabAfterDecode(true, false)) return fail(3u, i);
            auto comp = wire->splitForCompletion();
            if (!comp.has_value() || comp->empty()) return fail(3u, i);
            if ((cmd.flags & 1u) != 0u && awaitingSubmit.empty() &&
                firstFailedSeq == 0u && queue.progress().pendingCompletions == 0u) {
              // Optional flush-through check while in flight
              queue.requestFlushThroughSeq(comp->chunkSeqId);
            }
            maxQueuedSeqPending = std::max(maxQueuedSeqPending, comp->chunkSeqId);
            awaitingSubmit.push_back(std::move(*comp));
          } else if (auto* mut =
                         std::get_if<DirectManagedMutationTask>(&item.payload)) {
            (void)mut->applyFn(mut->applyCtx, *mut);
          }

          if (!queue.markItemEncoded(item.fifoOrdinal)) return fail(3u, i);
          if (queue.encodedOrdinalFast() != expectedEncodedOrdinal) {
            return fail(3u, i);
          }
          res.items_encoded += 1u;
          break;
        }
        case 3u: {
          // Submit awaiting completion record & advance completion waterline
          if (!awaitingSubmit.empty()) {
            DirectWireCompletionRecord rec = std::move(awaitingSubmit.front());
            awaitingSubmit.pop_front();
            const uint64_t seq = rec.chunkSeqId;
            const bool makeFail =
                (cmd.flags & 1u) != 0u && firstFailedSeq == 0u &&
                seq > queue.progress().completedSeqId;
            if (makeFail) {
              rec.terminalFailure = true;
              firstFailedSeq = seq;
            }
            if (!queue.recordPendingCompletion(std::move(rec))) {
              return fail(4u, i);
            }
            if (makeFail && (cmd.flags & 2u) != 0u) {
              if (!queue.markFailedPrefixDrained(seq)) return fail(4u, i);
            }
          }

          const auto prog = queue.progress();
          const uint64_t maxSafeSeq =
              firstFailedSeq != 0u ? (firstFailedSeq - 1u)
                                   : prog.lastAdmittedSeqId;
          if (maxSafeSeq > prog.completedSeqId && awaitingSubmit.empty()) {
            const uint64_t targetCompleted = maxSafeSeq;
            uint64_t targetPresentCompleted = prog.presentCompletedSeqId;
            for (const uint64_t ps : presentSeqs) {
              if (ps <= targetCompleted && ps > targetPresentCompleted) {
                targetPresentCompleted = ps;
              }
            }
            if (!directWireWaterlinesValid(targetPresentCompleted, targetCompleted,
                                           prog.lastAdmittedSeqId)) {
              return fail(4u, i);
            }
            const size_t beforePending = prog.pendingCompletions;
            if (!queue.advanceWaterlineAndRetire(targetCompleted,
                                                 targetPresentCompleted)) {
              return fail(4u, i);
            }
            queue.markSeqCommitted(targetCompleted);
            committedWaterline = std::max(committedWaterline, targetCompleted);
            const auto afterProg = queue.progress();
            if (beforePending > afterProg.pendingCompletions) {
              res.completions_retired +=
                  beforePending - afterProg.pendingCompletions;
            }
          }

          // Verify crossing failedSeqId is always rejected!
          if (firstFailedSeq != 0u) {
            if (queue.advanceWaterlineAndRetire(firstFailedSeq,
                                                prog.presentCompletedSeqId)) {
              return fail(4u, i);
            }
          }
          break;
        }
        case 4u: {
          // ConcurrentProgressSignals epoch bump / failStop / shutdown
          if ((cmd.flags & 4u) != 0u) {
            const uint32_t beforeEpoch = queue.sharedProgressEpochFast();
            queue.bumpSharedProgressEpoch();
            if (queue.sharedProgressEpochFast() != beforeEpoch + 1u ||
                __atomic_load_n(&sharedProgress->deviceEpoch, __ATOMIC_ACQUIRE) !=
                    beforeEpoch + 1u) {
              return fail(5u, i);
            }
          }
          if ((cmd.flags & 1u) != 0u) {
            queue.enterFailStop();
            if (!queue.isStoppedOrFailStopped() ||
                __atomic_load_n(&sharedProgress->failStopOrLost,
                                __ATOMIC_ACQUIRE) != 1u) {
              return fail(5u, i);
            }
          }
          if ((cmd.flags & 2u) != 0u) {
            queue.requestShutdown();
            if (!queue.isStoppedOrFailStoppedFast()) return fail(5u, i);
          }
          break;
        }
        case 5u: {
          // Verify fast progress mirrors authoritative queue progress
          const auto p = queue.progress();
          const auto fast = queue.queryProgressFast();
          if (fast.lastAdmittedSeqId != p.lastAdmittedSeqId ||
              fast.completedSeqId != p.completedSeqId ||
              fast.failStop != p.failStop) {
            return fail(5u, i);
          }
          if (!directWireWaterlinesValid(p.presentCompletedSeqId, p.completedSeqId,
                                         p.lastAdmittedSeqId)) {
            return fail(5u, i);
          }
          break;
        }
        case 6u: {
          // AutogenMipGeneration transitions across BoundAutogenTextureSlots
          const uint32_t s = cmd.slot;
          const bool enable = (cmd.flags & 1u) != 0u;
          boundAutogen.publish(s, enable);
          if (s >= BoundAutogenTextureSlots::kSlotCount) {
            // OOB slot publish must not mutate bitmask
            const uint32_t before = boundAutogen.mask();
            boundAutogen.publish(s, !enable);
            if (boundAutogen.mask() != before) return fail(6u, i);
          } else {
            const bool bit =
                (boundAutogen.mask() & (uint32_t{1u} << s)) != 0u;
            if (bit != enable) return fail(6u, i);
            const auto ev = static_cast<AutogenMipmapEvent>(cmd.flags % 3u);
            mipStates[s] = transitionAutogenMipmap(mipStates[s], ev);
            if (ev == AutogenMipmapEvent::GenerationFailed &&
                mipStates[s].enabled && !mipStates[s].dirty) {
              return fail(6u, i);
            }
            if (ev == AutogenMipmapEvent::GenerationSucceeded &&
                mipStates[s].generationRequired()) {
              return fail(6u, i);
            }
          }
          res.mipmap_transitions += 1u;
          break;
        }
        case 7u: {
          // TracingGpuRetirement / TracingSessionLifecycle / TracingBatchTransport
          const uint32_t s = cmd.slot % TracingModel::kSlots;
          if (!tracing.sessionOpen) {
            if (canBeginSession(tracing.sessionOpen,
                                tracing.activeReservations(),
                                tracing.allFree())) {
              tracing.sessionOpen = true;
              tracing.currentSessionId += 1u;
              tracing.activeObservers += 1u;
              res.tracing_transitions += 1u;
            }
          } else {
            // Cycle slot s through Initializing -> Reserved -> Completing -> Ready -> Draining -> Free
            auto& st = tracing.states[s];
            switch (st) {
              case SlotState::Free:
                st = SlotState::Initializing;
                tracing.generations[s] += 1u;
                tracing.pendingSamples += 1u;
                break;
              case SlotState::Initializing:
                st = SlotState::Reserved;
                break;
              case SlotState::Reserved:
                st = SlotState::Completing;
                // Stale ticket mismatch must return false
                if (completionTicketMatches(tracing.currentSessionId, s,
                                            tracing.generations[s],
                                            tracing.currentSessionId + 1u, s,
                                            tracing.generations[s])) {
                  return fail(7u, i);
                }
                if (!completionTicketMatches(tracing.currentSessionId, s,
                                             tracing.generations[s],
                                             tracing.currentSessionId, s,
                                             tracing.generations[s])) {
                  return fail(7u, i);
                }
                break;
              case SlotState::Completing:
                st = SlotState::Ready;
                if (tracing.pendingSamples > 0u) tracing.pendingSamples -= 1u;
                break;
              case SlotState::Ready:
                st = SlotState::Draining;
                tracing.readers += 1u;
                // Cannot retire while open & reader > 0
                if (mayRetireStorage(tracing.sessionOpen,
                                     tracing.activeObservers,
                                     tracing.pendingSamples, tracing.allFree(),
                                     tracing.readers)) {
                  return fail(7u, i);
                }
                tracing.readers -= 1u;
                st = SlotState::Free;
                break;
              case SlotState::Draining:
                st = SlotState::Free;
                break;
            }
            if ((cmd.flags & 1u) != 0u) {
              // Close session and drain remaining slots to test mayRetireStorage
              for (size_t k = 0; k < TracingModel::kSlots; ++k) {
                tracing.states[k] = SlotState::Free;
              }
              tracing.pendingSamples = 0u;
              tracing.readers = 0u;
              tracing.activeObservers = 0u;
              tracing.sessionOpen = false;
              if (!mayRetireStorage(tracing.sessionOpen,
                                    tracing.activeObservers,
                                    tracing.pendingSamples, tracing.allFree(),
                                    tracing.readers)) {
                return fail(7u, i);
              }
            }
            res.tracing_transitions += 1u;
          }
          break;
        }
        default:
          return fail(1u, i);
      }
    }

    // Drain all decoded-but-unrecorded completion records and remaining pending_
    // records BEFORE ~DirectEncodeQueue() so zero unreleased GPU leases exist.
    while (!awaitingSubmit.empty()) {
      DirectWireCompletionRecord rec = std::move(awaitingSubmit.front());
      awaitingSubmit.pop_front();
      if (firstFailedSeq != 0u && rec.chunkSeqId >= firstFailedSeq) {
        rec.terminalFailure = true;
        rec.prefixDrained = true;
      }
      if (!queue.recordPendingCompletion(std::move(rec))) {
        return fail(8u, count);
      }
    }

    // Any queued WireChunks not yet decoded stay in queue.ring_; drain them only if
    // not failStopped, OR let ~DirectEncodeQueue release them cleanly because
    // ring_ holds ValidatedWireChunk (NOT pending_ DirectWireCompletionRecord).
    while (!queue.isStoppedOrFailStoppedFast()) {
      DirectQueueItem rem{};
      if (!queue.dequeueNext(rem, false)) break;
      if (auto* wire = std::get_if<ValidatedWireChunk>(&rem.payload)) {
        (void)wire->slab.beginRead();
        (void)wire->slab.endRead();
        auto comp = wire->splitForCompletion();
        if (comp.has_value()) {
          if (firstFailedSeq != 0u && comp->chunkSeqId >= firstFailedSeq) {
            comp->terminalFailure = true;
            comp->prefixDrained = true;
          }
          if (!queue.recordPendingCompletion(std::move(*comp))) {
            return fail(8u, count);
          }
        }
      } else if (auto* mut =
                     std::get_if<DirectManagedMutationTask>(&rem.payload)) {
        (void)mut->applyFn(mut->applyCtx, *mut);
      }
      (void)queue.markItemEncoded(rem.fifoOrdinal);
    }

    const auto pEnd = queue.progress();
    const uint64_t finalCompleted =
        firstFailedSeq != 0u ? (firstFailedSeq - 1u) : pEnd.lastAdmittedSeqId;
    uint64_t finalPresent = pEnd.presentCompletedSeqId;
    for (const uint64_t ps : presentSeqs) {
      if (ps <= finalCompleted && ps > finalPresent) {
        finalPresent = ps;
      }
    }
    if (firstFailedSeq != 0u) {
      queue.markFailedPrefixDrainedFrom(firstFailedSeq);
    }
    if (pEnd.pendingCompletions > 0u || finalCompleted > pEnd.completedSeqId) {
      const size_t beforeRetire = pEnd.pendingCompletions;
      if (!queue.advanceWaterlineAndRetire(finalCompleted, finalPresent)) {
        return fail(8u, count);
      }
      const size_t afterRetire = queue.progress().pendingCompletions;
      if (beforeRetire > afterRetire) {
        res.completions_retired += beforeRetire - afterRetire;
      }
    }

    if (queue.progress().pendingCompletions != 0u) return fail(8u, count);
    snapshotAtStop = *sharedProgress;
    (void)snapshotAtStop;
  }

  res.leaked_owners =
      static_cast<uint64_t>(ctx.aliveOwners.load(std::memory_order_acquire));
  if (res.leaked_owners != 0u || pool.inUseCount() != 0u) {
    res.error = 9u;
    res.failed_step = static_cast<uint32_t>(count);
  }
  return res;
}
