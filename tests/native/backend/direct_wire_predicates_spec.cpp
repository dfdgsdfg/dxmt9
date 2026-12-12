#include "../../../src/dxmt9/metal/dxmt9_direct_wire_predicates.hpp"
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
  static_assert(sizeof(dw::ExecutionLane) == 1);
  static_assert(dw::parseExecutionLane("").lane == dw::ExecutionLane::DirectWireEncode);
  for (auto value :
       {"", "serial", "direct-wire", "DIRECT-WIRE", " direct-wire", "serial ", "0", "unknown"}) {
    const auto parsed = dw::parseExecutionLane(value);
    const std::string_view text(value);
    check(parsed.lane == (text == "direct-wire" ? dw::ExecutionLane::DirectWireEncode
                                                : dw::ExecutionLane::DirectWireEncode),
          "device-scoped fail-closed lane");
    check(parsed.unknown == !(text.empty() || text == "serial" || text == "direct-wire"),
          "unknown lane reported");
  }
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
}  // namespace

int main() {
  laneAndOpcodes();
  lifecycleTruthTables();
  dirtyRefinement();
  clearRefinement();
  hazardRefinement();
  std::cout << "direct-wire predicates: " << checks << " checks passed\n";
}
