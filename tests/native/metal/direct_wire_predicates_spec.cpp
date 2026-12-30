#include "metal/abi/dxmt9_shared_ring_spin_policy.hpp"
#include "metal/abi/dxmt9_zero_work_elision_policy.hpp"
#include "metal/abi/dxmt9_direct_wire_predicates.hpp"
#include "dxmt9/device_c.h"

#include <cstdlib>
#include <iostream>
#include <limits>

namespace dw = dxmt9::direct_wire;
namespace {
unsigned checks = 0;
void check(bool value, const char* invariant) {
  ++checks;
  if (!value) {
    std::cerr << "FAIL: " << invariant << '\n';
    std::exit(1);
  }
}

void laneAndOpcodes() {
  using C = dw::DirectWireOpcodeClass;
  struct Opcode {
    std::uint32_t value;
    C kind;
  };
  constexpr std::array<Opcode, 23> active{{
      {D9C_COMMAND_RECORD_DRAW_PRIMITIVE, C::Draw},
      {D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE, C::Draw},
      {D9C_COMMAND_RECORD_DRAW_PRIMITIVE_UP, C::Draw},
      {D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE_UP, C::Draw},
      {D9C_COMMAND_RECORD_SET_VS_CONST_F, C::ConstantUpload},
      {D9C_COMMAND_RECORD_SET_VS_CONST_I, C::ConstantUpload},
      {D9C_COMMAND_RECORD_SET_VS_CONST_B, C::ConstantUpload},
      {D9C_COMMAND_RECORD_SET_PS_CONST_F, C::ConstantUpload},
      {D9C_COMMAND_RECORD_SET_PS_CONST_I, C::ConstantUpload},
      {D9C_COMMAND_RECORD_SET_PS_CONST_B, C::ConstantUpload},
      {D9C_COMMAND_RECORD_CLEAR, C::Clear},
      {D9C_COMMAND_RECORD_PRESENT, C::Present},
      {D9C_COMMAND_RECORD_STRETCH_RECT, C::SurfaceOp},
      {D9C_COMMAND_RECORD_COLOR_FILL, C::SurfaceOp},
      {D9C_COMMAND_RECORD_UPDATE_TEXTURE, C::SurfaceOp},
      {D9C_COMMAND_RECORD_UPDATE_SURFACE, C::SurfaceOp},
      {D9C_COMMAND_RECORD_QUERY_ISSUE, C::Query},
      {D9C_COMMAND_RECORD_READBACK, C::Readback},
      {D9C_COMMAND_RECORD_APPLY_STATE, C::ApplyState},
      {D9C_COMMAND_RECORD_RESZ_DEPTH_RESOLVE, C::SurfaceOp},
      {D9C_COMMAND_RECORD_GENERATE_MIPMAPS, C::SurfaceOp},
      {D9C_COMMAND_RECORD_COMMIT_SHARED_UPLOAD_RANGES, C::UploadCommit},
      {D9C_COMMAND_RECORD_UPLOAD_TEXTURE_SUBRESOURCE, C::UploadCommit},
  }};
  for (std::uint32_t op = 0; op <= 255; ++op) {
    C expected = C::Invalid;
    for (const auto entry : active)
      if (entry.value == op) expected = entry.kind;
    check(dw::classifyDirectWireOpcode(op) == expected, "all V2 routes and removed 5..13");
    check(dw::isValidDirectWireV2Opcode(op) == (expected != C::Invalid), "V2 admission");
  }
  for (std::size_t i = 0; i < active.size(); ++i)
    check(active[i].value == (i < 4 ? i + 1 : i + 10), "frozen 1..4,14..32 schema");
  check(!dw::isValidDirectWireV2Opcode(std::numeric_limits<std::uint32_t>::max()), "large opcode");
}

void lifecycleTruthTables() {
  // Capture/Admit, RejectNoQueueEffect, SnapshotLeaseSafety.
  for (unsigned bits = 0; bits < 32; ++bits) {
    check(dw::canAdmitDirectWireIngress(bits & 1, bits & 2, bits & 4, bits & 8, bits & 16) ==
              (bits == 7),
          "Admit truth table");
  }
  for (unsigned bits = 0; bits < 4; ++bits)
    check(dw::canReleaseWireSlabAfterDecode(bits & 1, bits & 2) == (bits == 1),
          "SubmitTail/EncodeFailure SlabReadSafety");
  for (std::uint64_t completed = 0; completed < 4; ++completed)
    for (std::uint64_t chunk = 1; chunk < 4; ++chunk)
      for (unsigned bits = 0; bits < 4; ++bits) {
        const bool failed = bits & 1, drained = bits & 2;
        check(dw::canRetireChunkCompletion(completed, chunk, failed, drained) ==
                  (failed ? drained : completed >= chunk),
              "Retire/FailureRelease LeaseRetirementSafety");
      }
  for (unsigned prefix = 0; prefix < 4; ++prefix)
    for (bool failed : {false, true})
      check(dw::requiresPostEffectPrefixDrain(prefix, failed) == (prefix > 0 && failed),
            "EncodeFailure PostEffectDrainSafety");
  for (std::uint64_t p = 0; p < 4; ++p)
    for (std::uint64_t c = 0; c < 4; ++c)
      for (std::uint64_t a = 0; a < 4; ++a)
        check(dw::directWireWaterlinesValid(p, c, a) == (p <= c && c <= a),
              "CompleteTail CompletionSafety/SequenceIdentity");
  constexpr auto max = std::numeric_limits<std::uint64_t>::max();
  check(dw::directWireWaterlinesValid(max, max, max), "waterlines avoid overflow");
  check(dw::canRetireChunkCompletion(max, max, false, false), "retirement avoids overflow");
  for (std::uint64_t head = 0; head < 4; ++head)
    for (std::uint64_t item = 0; item < 4; ++item)
      for (bool stopped : {false, true})
        check(dw::canExecuteDirectWireFifoItem(head, item, stopped) == (!stopped && head == item),
              "ApplyMutation/Dequeue FifoExecution");

  // Explicit distinguishing negative traces: no free-list reuse while reading;
  // mutation at head 0 must execute before chunk at 1; stale snapshot rejects;
  // failed unsubmitted tail settles via drain, NEVER synthetic inline success.
  check(!dw::canReleaseWireSlabAfterDecode(false, true), "premature-slab-reuse");
  check(!dw::canExecuteDirectWireFifoItem(0, 1, false), "mutation-reorder");
  check(dw::canExecuteDirectWireFifoItem(0, 0, false) &&
            dw::canExecuteDirectWireFifoItem(1, 1, false),
        "mutation then chunk");
  check(!dw::canAdmitDirectWireIngress(true, false, true, false, false), "stale-snapshot");
  check(dw::requiresPostEffectPrefixDrain(1, true) &&
            !dw::canRetireChunkCompletion(0, 1, true, false),
        "post-effect-skip-drain");
  check(dw::canRetireChunkCompletion(0, 1, true, true), "FailureRelease separate drained owner");
}

void dirtyRefinement() {
  // Exhaust all two-mask membership combinations for EVERY domain, then all
  // masks at pass-open (2^21). Open must not depend on prior state mutation.
  for (unsigned bit = 0; bit < 21; ++bit) {
    const auto domain = static_cast<dw::DirectDirtyMask>(1u << bit);
    for (unsigned flags = 0; flags < 4; ++flags)
      check(dw::effectiveDrawDirtyMask(flags & 1 ? domain : dw::DirectDirtyMask::None,
                                       flags & 2 ? domain : dw::DirectDirtyMask::None) ==
                (flags ? domain : dw::DirectDirtyMask::None),
            "EmitDraw dirty OR truth table");
    // SetState/EmitDraw: same value A returns with a NEW generation after B.
    unsigned directValue = 0, boundValue = 99, generation = 0, boundGeneration = 99;
    auto stateDirty = domain;
    auto encoderDirty = dw::encoderDirtyAfterPassOpen();
    for (unsigned value : {0u, 1u, 0u}) {
      directValue = value;
      ++generation;
      stateDirty = domain;
      if ((dw::effectiveDrawDirtyMask(stateDirty, encoderDirty) & domain) !=
          dw::DirectDirtyMask::None) {
        boundValue = directValue;
        boundGeneration = generation;
      }
      stateDirty = encoderDirty = dw::DirectDirtyMask::None;
      check(boundValue == value && boundGeneration == generation, "A -> B -> A generations");
    }
    for (unsigned boundary = 0; boundary < 4; ++boundary) {
      // PassSwitch/SubCB/Barrier/PostBlit discard all Metal bindings.
      boundValue = 99;
      encoderDirty = dw::encoderDirtyAfterPassOpen();
      if ((dw::effectiveDrawDirtyMask(stateDirty, encoderDirty) & domain) !=
          dw::DirectDirtyMask::None)
        boundValue = directValue;
      check(boundValue == 0, "missing-reopen-dirty: reopen without mutation");
      encoderDirty = dw::DirectDirtyMask::None;
    }
  }
  for (std::uint32_t mask = 0; mask < (1u << 21); ++mask)
    check(dw::effectiveDrawDirtyMask(static_cast<dw::DirectDirtyMask>(mask),
                                     dw::encoderDirtyAfterPassOpen()) == dw::kAllEncoderDirtyBits,
          "Open full re-emission");
}

void clearRefinement() {
  // Exhaust eligibility facts, requested/backing masks and rect count classes.
  for (unsigned facts = 0; facts < 32; ++facts)
    for (unsigned requested = 0; requested < 16; ++requested)
      for (unsigned backing = 0; backing < 8; ++backing)
        for (unsigned rects = 0; rects < 3; ++rects) {
          dw::PendingClearEligibilityInput f{
              .rectCount = rects,
              .scissorEnabled = bool(facts & 1),
              .scissorCoversAttachment = bool(facts & 2),
              .viewportCoversAttachment = bool(facts & 4),
              .requestedAspects = static_cast<std::uint8_t>(requested),
              .backingPresentAspects = static_cast<std::uint8_t>(backing),
              .activePassOpen = bool(facts & 8),
              .preservesUnclearedAspects = bool(facts & 16)};
          const bool expected = rects == 0 && (!(facts & 1) || (facts & 2)) && (facts & 4) &&
                                !(facts & 8) && (facts & 16) && requested > 0 && requested < 8 &&
                                (requested & backing) == requested;
          check(dw::canCoalescePendingClear(f) == expected, "FullClear six eligibility conditions");
        }
  using R = dw::PendingClearFlushReason;
  for (auto reason :
       {R::CompatibleDraw, R::CompatibleClear, R::RenderTargetSwitch, R::Barrier, R::SurfaceOp,
        R::Readback, R::Present, R::IncompatiblePartialClear, R::ChunkEnd})
    for (bool pending : {false, true})
      for (bool preserved : {false, true}) {
        const bool expected = pending && reason != R::CompatibleDraw &&
                              reason != R::CompatibleClear && (reason != R::ChunkEnd || preserved);
        check(dw::mustFlushPendingClearBefore(reason, pending, preserved) == expected,
              "Incompatible flush truth table");
      }
  // Combined D24S8: overlapping full clears replace ONLY requested aspects.
  for (unsigned mask = 1; mask < 8; ++mask) {
    std::array<unsigned, 3> reference{3, 4, 5}, contents = reference, pending{};
    unsigned pendingMask = 0;
    for (unsigned clearMask : {mask, 2u}) {
      dw::PendingClearEligibilityInput f{.viewportCoversAttachment = true,
                                         .requestedAspects = static_cast<std::uint8_t>(clearMask),
                                         .backingPresentAspects = 7,
                                         .preservesUnclearedAspects = true};
      check(dw::canCoalescePendingClear(f), "aspect-only D24S8 and texture-backed NullRt");
      for (unsigned aspect = 0; aspect < 3; ++aspect)
        if (clearMask & (1u << aspect)) {
          reference[aspect] = pending[aspect] = clearMask;
        }
      pendingMask |= clearMask;
    }
    for (auto reason : {R::RenderTargetSwitch, R::Barrier, R::SurfaceOp, R::Readback, R::Present,
                        R::IncompatiblePartialClear, R::ChunkEnd}) {
      auto observed = contents;
      if (dw::mustFlushPendingClearBefore(reason, true, true))
        for (unsigned aspect = 0; aspect < 3; ++aspect)
          if (pendingMask & (1u << aspect)) observed[aspect] = pending[aspect];
      check(observed == reference, "lost-pending-clear / ObservedAttachmentsMatchReference");
    }
    auto nullTarget = dw::PendingClearEligibilityInput{.viewportCoversAttachment = true,
                                                       .requestedAspects = 1,
                                                       .backingPresentAspects = 0,
                                                       .preservesUnclearedAspects = true};
    check(!dw::canCoalescePendingClear(nullTarget), "storage-free NullRt rejected");
  }
}

void hazardRefinement() {
  // Exhaust all <=5-entry write sets over two model textures, aliases resolved
  // with Owner(alias) == alias % 2; include zero ID and dead array tail entries.
  for (unsigned count = 0; count <= 5; ++count)
    for (unsigned bits = 0; bits < (1u << 5); ++bits) {
      dw::ActivePassWriteTextures writes{};
      writes.count = count;
      for (unsigned i = 0; i < 5; ++i)
        writes.owningTextures[i] = (bits >> i) & 1;
      for (unsigned alias = 0; alias < 6; ++alias) {
        const unsigned owner = alias % 2;
        bool expected = false;
        for (unsigned i = 0; i < count; ++i)
          expected |= ((bits >> i) & 1) == owner;
        check(dw::hasActivePassRawHazard(writes, owner) == expected, "SplitRaw alias membership");
      }
      check(!dw::hasActivePassRawHazard(writes, 99), "unrelated texture no hazard");
    }
  const dw::ActivePassWriteTextures writes{{0, 1, 2, 3, 4}, 5};
  check(dw::hasActivePassRawHazard(writes, (2u % 2)), "missed-raw-hazard canonical surface alias");
  check(!dw::hasActivePassRawHazard({}, 0), "ClosedPassHasNoWrites");
  check(dw::hasActivePassRawHazard({{}, 6}, 99), "invalid count fails closed");
}

void passElisionRulesRefinement() {
  // PassElisionRulesRefinement: exhaustive truth tables for all 6 shared predicates.
  for (unsigned bits = 0; bits < 256u; ++bits) {
    const bool stEn = bits & 1u;
    const std::uint32_t wMask = (bits & 2u) ? 0xffu : 0u;
    const std::uint32_t fail = (bits & 4u) ? 3u : 1u;
    const std::uint32_t zFail = (bits & 8u) ? 3u : 1u;
    const std::uint32_t pass = (bits & 16u) ? 3u : 1u;
    const bool twoSided = bits & 32u;
    const std::uint32_t ccwPass = (bits & 64u) ? 3u : 1u;
    const bool expected =
        stEn && (wMask != 0u) &&
        ((fail != 1u || zFail != 1u || pass != 1u) || (twoSided && ccwPass != 1u));
    check(dw::drawWritesStencilState(stEn, wMask, fail, zFail, pass, twoSided, 1u, 1u, ccwPass) ==
              expected,
          "drawWritesStencilState truth table");
  }

  for (unsigned bound = 0; bound < 16u; ++bound) {
    for (unsigned cweBits = 0; cweBits < 16u; ++cweBits) {
      const auto mask = dw::computeDrawColorWriteMask(
          static_cast<std::uint8_t>(bound), (cweBits & 1u) ? 0xfu : 0u, (cweBits & 2u) ? 0x1u : 0u,
          (cweBits & 4u) ? 0x8u : 0u, (cweBits & 8u) ? 0x3u : 0u);
      check(mask == static_cast<std::uint8_t>(bound & cweBits),
            "computeDrawColorWriteMask bit-exact");
    }
  }

  for (unsigned bits = 0; bits < 256u; ++bits) {
    const bool tbdr = bits & 1u;
    const std::uint8_t boundRt = (bits & 2u) ? 1u : 0u;
    const bool hasDs = bits & 4u;
    const std::uint8_t drawColor = (bits & 8u) ? 1u : 0u;
    const bool zEn = bits & 16u;
    const bool zWr = bits & 32u;
    const bool stWr = bits & 64u;
    const bool occ = bits & 128u;
    const bool expected = tbdr && !occ && (boundRt != 0u || hasDs) && (drawColor == 0u) &&
                          !(hasDs && zEn && zWr) && !(hasDs && stWr);
    check(dw::isDeadDrawState(tbdr, boundRt, hasDs, drawColor, zEn, zWr, stWr, occ) == expected,
          "isDeadDrawState truth table");
  }

  // Rule H/G: color strip never leaves an attachmentless pass when DS is absent.
  for (unsigned present = 0; present < 16u; ++present) {
    for (unsigned written = 0; written < 16u; ++written) {
      for (unsigned cleared = 0; cleared < 16u; ++cleared) {
        for (bool hasDs : {false, true}) {
          const auto strip = dw::computePassColorStripMask(
              true, true, static_cast<std::uint8_t>(present), static_cast<std::uint8_t>(written),
              static_cast<std::uint8_t>(cleared), hasDs);
          // Never strip a written or cleared slot; never strip an absent slot.
          check((strip & ~present) == 0u, "never strip absent color slot");
          check((strip & (written | cleared)) == 0u, "never strip written or cleared color slot");
          // If any attachment existed initially, at least one remains attached.
          if (present != 0u || hasDs) {
            check(((present & ~strip) != 0u) || hasDs, "at least one Metal attachment remains");
          }
        }
      }
    }
  }
  check(dw::computePassColorStripMask(false, true, 0xfu, 0u, 0u, true) == 0u,
        "Conservative never strips color attachments");

  for (unsigned bits = 0; bits < 64u; ++bits) {
    const bool tbdr = bits & 1u;
    const bool undef = bits & 2u;
    const bool clrS = bits & 4u;
    const bool hintsValid = bits & 8u;
    const bool writesS = bits & 16u;
    const bool openEnd = bits & 32u;
    const bool expected = tbdr && undef && !clrS && hintsValid && !writesS && !openEnd;
    check(dw::canElideUnwrittenStencil(tbdr, undef, clrS, hintsValid, writesS, openEnd) == expected,
          "canElideUnwrittenStencil truth table");
  }
  for (unsigned bits = 0; bits < 8u; ++bits) {
    check(dw::canElideDeferredUnwrittenStencil(bits & 1u, bits & 2u, bits & 4u) ==
              ((bits & 1u) && (bits & 2u) && !(bits & 4u)),
          "canElideDeferredUnwrittenStencil truth table");
  }

  for (unsigned req = 0; req < 8u; ++req) {
    for (unsigned live = 0; live < 8u; ++live) {
      check(dw::filterLivePendingClearAspects(true, true, static_cast<std::uint8_t>(req),
                                              static_cast<std::uint8_t>(live)) ==
                static_cast<std::uint8_t>(req & live),
            "filterLivePendingClearAspects TBDR");
      check(dw::filterLivePendingClearAspects(false, true, static_cast<std::uint8_t>(req),
                                              static_cast<std::uint8_t>(live)) ==
                static_cast<std::uint8_t>(req),
            "filterLivePendingClearAspects Conservative");
    }
  }
}

void zeroWorkEventElisionRefinement() {
  for (unsigned bits = 0; bits < (1u << 10); ++bits) {
    const bool isTail = bits & (1u << 0);
    const bool hasPresent = bits & (1u << 1);
    const bool stagedPresentPending = bits & (1u << 2);
    const bool renderPassOpen = bits & (1u << 3);
    const bool activeCbHasEncodedWork = bits & (1u << 4);
    const bool hasPendingCommitBatch = bits & (1u << 5);
    const bool hasDeferredResources = bits & (1u << 6);
    const bool hasPendingInitializerUploads = bits & (1u << 7);
    const bool hasInFlightOrphanBlit = bits & (1u << 8);
    const bool hasPendingRingSpans = bits & (1u << 9);
    const bool expected = isTail && !hasPresent && !stagedPresentPending && !renderPassOpen &&
                          !activeCbHasEncodedWork && !hasPendingCommitBatch &&
                          !hasDeferredResources && !hasPendingInitializerUploads &&
                          !hasInFlightOrphanBlit && !hasPendingRingSpans;
    check(dw::canElideZeroWorkTailCb(isTail, hasPresent, stagedPresentPending, renderPassOpen,
                                     activeCbHasEncodedWork, hasPendingCommitBatch,
                                     hasDeferredResources, hasPendingInitializerUploads,
                                     hasInFlightOrphanBlit, hasPendingRingSpans) == expected,
          "canElideZeroWorkTailCb truth table");
  }

  // resolveZeroWorkWaterlineStep invariants.
  {
    const auto failed = dw::resolveZeroWorkWaterlineStep(10u, 5u, 20u, true);
    check(!failed.canAdvanceNow && failed.nextCompletedSeq == 10u,
          "terminal failure never advances zero-work waterline");
    const auto waiting = dw::resolveZeroWorkWaterlineStep(4u, 5u, 6u, false);
    check(!waiting.canAdvanceNow && waiting.nextCompletedSeq == 4u,
          "never advances before dep completes");
    const auto ready = dw::resolveZeroWorkWaterlineStep(5u, 5u, 6u, false);
    check(ready.canAdvanceNow && ready.nextCompletedSeq == 6u, "advances once dep completes");
    const auto mono = dw::resolveZeroWorkWaterlineStep(9u, 5u, 6u, false);
    check(mono.canAdvanceNow && mono.nextCompletedSeq == 9u, "monotone when completed > target");
    const auto noDep = dw::resolveZeroWorkWaterlineStep(0u, 0u, 3u, false);
    check(noDep.canAdvanceNow && noDep.nextCompletedSeq == 3u, "depSeq=0 advances immediately");
  }

  // ZeroWorkPiggybackQueue invariants.
  {
    dw::ZeroWorkPiggybackQueue q;
    check(q.empty() && q.size() == 0u, "queue starts empty");
    check(!q.tryEnqueue(1u, 0u), "targetSeq=0 rejected");
    check(q.tryEnqueue(5u, 6u) && q.size() == 1u, "enqueue dep=5 target=6");
    check(q.tryEnqueue(5u, 7u) && q.size() == 1u, "coalesce same dep=5");
    check(q.tryEnqueue(3u, 8u) && q.size() == 1u, "coalesce smaller dep=3");
    check(q.drainEligible(4u, false) == 4u && q.size() == 1u, "does not drain before dep=5");
    check(q.drainEligible(5u, false) == 8u && q.empty(), "drains coalesced target=8 at dep=5");

    check(q.tryEnqueue(10u, 11u) && q.tryEnqueue(20u, 21u) && q.size() == 2u,
          "enqueue ascending distinct deps");
    check(q.drainEligible(10u, false) == 11u && q.size() == 1u, "drains first FIFO entry");
    check(q.drainEligible(19u, false) == 19u && q.size() == 1u, "holds second FIFO entry");
    check(q.drainEligible(20u, false) == 21u && q.empty(), "drains second FIFO entry");

    check(q.tryEnqueue(30u, 31u) && q.size() == 1u, "enqueue before terminal failure");
    check(q.drainEligible(35u, true) == 35u && q.empty(), "terminal failure clears queue");

    for (std::size_t i = 0u; i < dw::ZeroWorkPiggybackQueue::kCapacity; ++i) {
      check(q.tryEnqueue(100u + i, 200u + i), "fill queue to capacity");
    }
    check(q.size() == dw::ZeroWorkPiggybackQueue::kCapacity, "queue at capacity");
    check(!q.tryEnqueue(500u, 600u), "capacity+1 distinct dep rejected");
  }

  // Adaptive shared-ring spin backoff invariants.
  {
    std::uint32_t streak = 0u;
    for (std::uint32_t s = 0u; s <= 10u; ++s) {
      check(dw::stepSpinMissStreak(s, true) == 0u, "spin miss streak resets on hit");
      const auto next = dw::stepSpinMissStreak(s, false);
      check(next <= 4u, "spin miss streak bounded at 4");
      check(next == (s < 4u ? s + 1u : 4u), "spin miss streak increments monotonically");
      check(dw::sharedRingSpinWindowUs(s) == (s < 4u ? 25u : 0u),
            "spin window is 25 us before backoff and 0 us after");
    }
    for (int i = 0; i < 4; ++i) {
      check(dw::sharedRingSpinWindowUs(streak) == 25u, "burst spin enabled before streak=4");
      streak = dw::stepSpinMissStreak(streak, false);
    }
    check(streak == 4u && dw::sharedRingSpinWindowUs(streak) == 0u,
          "sustained miss parks immediately");
    streak = dw::stepSpinMissStreak(streak, true);
    check(streak == 0u && dw::sharedRingSpinWindowUs(streak) == 25u,
          "hit restores burst spin window");
  }

  // Occlusion-query visibility-test bounding-box draws (ColorWrite=0, ZWrite=0,
  // ZEnable=1) must remain alive whenever an occlusion query is active.
  check(dw::isDeadDrawState(/*tbdr=*/true, /*rtMask=*/1u, /*hasDs=*/true, /*colorMask=*/0u,
                            /*zEnable=*/true, /*zWrite=*/false, /*writesStencil=*/false,
                            /*hasActiveOcclusionQuery=*/false),
        "color/depth/stencil-silent draw is dead without occlusion query");
  check(!dw::isDeadDrawState(/*tbdr=*/true, /*rtMask=*/1u, /*hasDs=*/true, /*colorMask=*/0u,
                             /*zEnable=*/true, /*zWrite=*/false, /*writesStencil=*/false,
                             /*hasActiveOcclusionQuery=*/true),
        "active occlusion query preserves visibility-test draw");
}
}  // namespace

int main() {
  laneAndOpcodes();
  lifecycleTruthTables();
  dirtyRefinement();
  clearRefinement();
  hazardRefinement();
  passElisionRulesRefinement();
  zeroWorkEventElisionRefinement();
  std::cout << "direct-wire predicates: " << checks << " checks passed\n";
}
