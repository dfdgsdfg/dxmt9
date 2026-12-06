#include "dxmt9_direct_metal_encoder.hpp"

#include <cstring>
#include <source_location>
#include "../util/log/log.hpp"

namespace dxmt9::direct_wire {
namespace {
template<class T> T load(const std::byte* bytes) {
  T value;
  std::memcpy(&value, bytes, sizeof(value));
  return value;
}
} // namespace

DirectEncodeChunkResult DirectMetalEncoder::encodeWireChunk(ValidatedWireChunk& chunk,
    DirectMetalBackendOps& ops, const DirectEncodeChunkOptions& options) {
  const bool countersEnabled = options.countersEnabled;
  const bool signpostsEnabled = options.signpostsEnabled;
  (void)countersEnabled;
  (void)signpostsEnabled;
  DirectEncodeChunkResult result;
  // This ownership-checked transition also asserts affinity for empty chunks.
  state_.onRenderPassClosed();
  std::uint32_t recordsInWindow = 0;
  auto close = [&] {
    if (state_.passOpen) ops.closeRenderPass();
    state_.onRenderPassClosed();
    state_.encoderDirty = kAllEncoderDirtyBits;
  };
  std::uint32_t i = 0;
  auto fail = [&](std::source_location where = std::source_location::current()) {
    // Decode diagnostic context only on failure; no observer state per record.
    std::uint32_t opcode = 0;
    if (chunk.slab.size() >= sizeof(D9CCommandChunkWireHeader)) {
      const auto h = load<D9CCommandChunkWireHeader>(chunk.slab.data());
      if (i < h.recordCount)
        opcode = load<D9CCommandChunkWireRecordHeader>(chunk.slab.data() +
            h.recordTableOffset + i * sizeof(D9CCommandChunkWireRecordHeader)).type;
    }
    util::logf(util::LogLevel::Error, "dxmt9-direct-wire",
        "encode failed seq=%llu record=%u opcode=%u reason=%s:%u committed=%u",
        static_cast<unsigned long long>(chunk.chunkSeqId), i, opcode,
        where.file_name(), where.line(), result.committedSubCbs);
    close();
    state_.pendingClear.reset();
    result.terminalFailure = true;
    if (requiresPostEffectPrefixDrain(result.committedSubCbs, true))
      result.prefixDrained = ops.drainCommittedPrefixFence();
    return result;
  };
  auto flushClear = [&] {
    auto& pending = state_.pendingClear;
    if (!pending.aspects) return true;
    ActivePassWriteTextures writes;
    if (!ops.openRenderPass(pending.renderTargets, pending.depthStencil, &pending, writes))
      return false;
    ++result.openedPasses;
    ++result.pendingClearsFlushed;
    ops.closeRenderPass();
    pending.reset();
    state_.encoderDirty = kAllEncoderDirtyBits;
    return true;
  };
  auto split = [&](bool more, bool passBoundary) {
    const bool perPass = options.midChunkPolicy == MidChunkCommitPolicy::PerRenderPass &&
        passBoundary && result.committedSubCbs < options.midChunkCap;
    const bool perN = options.midChunkPolicy == MidChunkCommitPolicy::PerNRecords &&
        options.midChunkCap && recordsInWindow >= options.midChunkCap;
    if (!more || (!perPass && !perN)) return true;
    close();
    if (!flushClear()) return false;
    if (!ops.commitSubCommandBuffer(false, chunk.chunkSeqId, false, 0)) return false;
    ++result.committedSubCbs;
    recordsInWindow = 0;
    return true;
  };
  if (chunk.slab.size() < sizeof(D9CCommandChunkWireHeader)) return fail();
  const auto header = load<D9CCommandChunkWireHeader>(chunk.slab.data());
  for (; i < header.recordCount; ++i) {
    const auto record = load<D9CCommandChunkWireRecordHeader>(chunk.slab.data() +
        header.recordTableOffset + i * sizeof(D9CCommandChunkWireRecordHeader));
    const std::span<const std::byte> payload(chunk.slab.data() + header.payloadArenaOffset + record.payloadOffset,
        record.payloadSize);
    const bool more = i + 1 < header.recordCount;
    const auto kind = classifyDirectWireOpcode(record.type);
    if (kind == DirectWireOpcodeClass::ConstantUpload) {
      if (!state_.applyConstantRecord(record.type, payload)) return fail();
    } else if (kind == DirectWireOpcodeClass::ApplyState || kind == DirectWireOpcodeClass::Draw) {
      const auto draw = load<D9CCommandChunkWireDrawHeader>(payload.data());
      const auto oldVs = state_.vertexShader, oldPs = state_.pixelShader;
      const auto oldDecl = state_.vertexDeclaration;
      const auto oldFvf = state_.fvf;
      if (!state_.applySparseSections(payload, std::span<const DirectWireHandleRef>(chunk.handles),
          (draw.flags & D9C_COMMAND_CHUNK_DRAW_FLAG_FULL_SNAPSHOT) != 0)) return fail();
      // Shader/layout metadata belongs to the sink. Conservatively invalidate
      // every potentially newly consumed slot/bank on a program/layout change.
      if (oldVs != state_.vertexShader || oldPs != state_.pixelShader ||
          oldDecl != state_.vertexDeclaration || oldFvf != state_.fvf ||
          (state_.stateDirty & DirectDirtyMask::Pipeline) != DirectDirtyMask::None) {
        state_.stateDirty = state_.stateDirty | DirectDirtyMask::Streams |
            DirectDirtyMask::Textures | DirectDirtyMask::Samplers |
            DirectDirtyMask::VsConstF | DirectDirtyMask::VsConstI | DirectDirtyMask::VsConstB |
            DirectDirtyMask::PsConstF | DirectDirtyMask::PsConstI | DirectDirtyMask::PsConstB;
        state_.dirtyStreamMask = 0xffff;
        state_.dirtyTextureMask = state_.dirtySamplerMask = 0xfffff;
        constexpr std::array<unsigned, 6> capacities{256, 16, 16, 224, 16, 16};
        for (unsigned bank = 0; bank < 6; ++bank)
          state_.constDirtyRanges[bank].include(0, capacities[bank]);
      }
      if (kind == DirectWireOpcodeClass::Draw) {
        bool hazard = false;
        // No active-use mask is exposed by the portable sink contract. Testing
        // every bound slot is conservative (extra splits, never missed aliases).
        for (const auto texture : state_.textures)
          if (texture && state_.checkActivePassRawHazard(ops.resolveOwningTextureId(texture)))
            hazard = true;
        const bool changed = state_.passOpen &&
            (state_.openRts != state_.renderTargets || state_.openDs != state_.depthStencil);
        if (hazard || changed) {
          close();
          if (hazard) ++result.rawHazardSplits;
          if (!split(true, true)) return fail();
        }
        if (state_.pendingClear.aspects &&
            (state_.pendingClear.renderTargets != state_.renderTargets ||
             state_.pendingClear.depthStencil != state_.depthStencil))
          if (!flushClear()) return fail();
        if (!state_.passOpen) {
          ActivePassWriteTextures writes;
          auto* pending = state_.pendingClear.aspects ? &state_.pendingClear : nullptr;
          if (!ops.openRenderPass(state_.renderTargets, state_.depthStencil, pending, writes))
            return fail();
          if (pending) ++result.pendingClearsFlushed;
          state_.pendingClear.reset();
          state_.onRenderPassOpened(state_.renderTargets, state_.depthStencil, writes);
          ++result.openedPasses;
        }
        std::span<const std::byte> vertex, index;
        for (unsigned section = 0; section < draw.sectionCount; ++section) {
          const auto desc = load<D9CCommandChunkWireSectionDesc>(payload.data() +
              draw.sectionTableOffset + section * sizeof(D9CCommandChunkWireSectionDesc));
          if (desc.kind == D9C_COMMAND_CHUNK_SECTION_UP_VERTEX_DATA)
            vertex = payload.subspan(desc.payloadOffset, desc.byteSize);
          if (desc.kind == D9C_COMMAND_CHUNK_SECTION_UP_INDEX_DATA)
            index = payload.subspan(desc.payloadOffset, desc.byteSize);
        }
        if (!ops.flushDirtyBindingsAndDraw(state_, record.type, draw, chunk.handles,
            chunk.bufferSnapshots, vertex, index)) return fail();
        ++result.encodedDraws;
        ++recordsInWindow;
        if (record.type == D9C_COMMAND_RECORD_DRAW_PRIMITIVE_UP ||
            record.type == D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE_UP) {
          state_.encoderDirty = state_.encoderDirty | DirectDirtyMask::Streams;
          state_.dirtyStreamMask |= 1;
          if (record.type == D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE_UP)
            state_.encoderDirty = state_.encoderDirty | DirectDirtyMask::IndexBuffer;
        }
        if (!split(more, false)) return fail();
      }
    } else if (kind == DirectWireOpcodeClass::Clear) {
      const auto clear = load<D9CCommandChunkWireClear>(payload.data());
      const bool wasOpen = state_.passOpen;
      close();
      if (wasOpen && !split(more, true)) return fail();
      if (clear.rectOffset > payload.size() ||
          clear.rectCount > (payload.size() - clear.rectOffset) / sizeof(D9CRect)) return fail();
      const std::span<const D9CRect> clearRects(
          reinterpret_cast<const D9CRect*>(payload.data() + clear.rectOffset), clear.rectCount);
      const bool scissorEnabled = state_.renderStates[core::RS_SCISSOR_TEST_ENABLE] != 0;
      auto facts = ops.resolveAttachmentClearFacts(state_.renderTargets,
          state_.depthStencil, clear.flags, state_.viewport, state_.scissorRect, scissorEnabled);
      facts.rectCount = clear.rectCount;
      facts.activePassOpen = false;
      if (canCoalescePendingClear(facts)) {
        if (!state_.pendingClear.canCoalesce(facts, state_.renderTargets, state_.depthStencil))
          if (!flushClear()) return fail();
        if (!state_.pendingClear.coalesce(facts, clear, state_.renderTargets, state_.depthStencil))
          return fail();
        ++result.pendingClearsFused;
      } else {
        if (!flushClear() || !ops.emitImmediateClear(clear, clearRects, state_.renderTargets,
            state_.depthStencil, state_.viewport, state_.scissorRect, scissorEnabled)) return fail();
      }
    } else {
      const bool boundary = state_.passOpen || state_.pendingClear.aspects;
      close();
      if (!flushClear()) return fail();
      if (!split(more, boundary)) return fail();
      bool ok = false;
      switch (kind) {
        case DirectWireOpcodeClass::SurfaceOp:
          ok = ops.emitSurfaceOp(record.type, payload, chunk.handles); break;
        case DirectWireOpcodeClass::Query:
          ok = ops.emitQueryIssue(payload, chunk.handles, chunk.chunkSeqId); break;
        case DirectWireOpcodeClass::Readback:
          ok = ops.emitReadback(payload, chunk.handles); break;
        case DirectWireOpcodeClass::Present:
          ok = ops.emitPresentTail(payload, chunk.handles, chunk.chunkSeqId, chunk.presentOrdinal);
          break;
        default: break;
      }
      if (!ok) return fail();
    }
  }
  close();
  if (!flushClear()) return fail();
  if (!ops.commitSubCommandBuffer(true, chunk.chunkSeqId, chunk.hasPresent, chunk.presentOrdinal))
    return fail();
  ++result.committedSubCbs;
  result.succeeded = true;
  return result;
}

} // namespace dxmt9::direct_wire
