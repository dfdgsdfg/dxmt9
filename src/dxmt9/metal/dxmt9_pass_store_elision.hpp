#pragma once

#include "../../d3d9/provider/device_c_chunk_schema.hpp"
#include "dxmt9_direct_encode_state.hpp"
#include "dxmt9_direct_wire_predicates.hpp"
#include "dxmt9_direct_wire_storage.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>

namespace dxmt9::direct_wire {

inline constexpr std::uint32_t kMaxPassStoreElisionLookahead = 512u;

enum class LookaheadOpKind : std::uint8_t {
  Continue = 0,
  Draw = 1,
  Clear = 2,
  Stop = 3,
  Query = 4,
};

struct EagerDsElisionPrediction {
  std::uint8_t discardMask = 0u;
  bool undecided = false;
};

struct LookaheadEvent {
  LookaheadOpKind kind = LookaheadOpKind::Stop;
  bool bindingConflict = false;
  PendingClearEligibilityInput clearFacts{};
  std::uint32_t clearRectCount = 0;
  std::uint64_t clearDsHandle = 0;
};

// Pure structured-event evaluator shared between production chunk lookahead,
// native tests, and Ephyra PBT: given sequential events starting immediately
// after opening a pass on `openDsHandle`, returns the mask of depth/stencil
// aspects (bit 1 = Depth, bit 2 = Stencil) safe to emit with eager
// MTLStoreActionDontCare. Never speculates past bounded lookahead or chunk end.
constexpr EagerDsElisionPrediction predictDiscardStatusFromLookaheadOps(
    std::uint64_t openDsHandle, std::span<const LookaheadEvent> events,
    bool perNRecordsEnabled = false, std::uint32_t perNRemainingBeforeSplit = 0u,
    bool truncatedAtCap = false, bool chunkEndCanDefer = true) noexcept {
  if (openDsHandle == 0u) {
    return {};
  }
  std::uint32_t drawsIncludingCurrent = 1u;
  const std::size_t limit = events.size() < kMaxPassStoreElisionLookahead
                                ? events.size()
                                : static_cast<std::size_t>(kMaxPassStoreElisionLookahead);
  for (std::size_t idx = 0; idx < limit; ++idx) {
    if (perNRecordsEnabled && drawsIncludingCurrent >= perNRemainingBeforeSplit) {
      return {};
    }
    const auto& ev = events[idx];
    if (ev.kind == LookaheadOpKind::Query) {
      return {0u, !ev.bindingConflict};
    }
    if (ev.bindingConflict || ev.kind == LookaheadOpKind::Stop) {
      return {};
    }
    if (ev.kind == LookaheadOpKind::Clear) {
      return {computePassCloseDiscardAspects(openDsHandle, ev.clearDsHandle, ev.clearFacts,
                                             ev.clearRectCount),
              false};
    }
    if (ev.kind == LookaheadOpKind::Draw) {
      ++drawsIncludingCurrent;
    }
  }
  if (limit < events.size() || truncatedAtCap) {
    return {0u, true};
  }
  return {0u, chunkEndCanDefer};
}

constexpr std::uint8_t predictDiscardFromLookaheadOps(
    std::uint64_t openDsHandle, std::span<const LookaheadEvent> events,
    bool perNRecordsEnabled = false, std::uint32_t perNRemainingBeforeSplit = 0u) noexcept {
  return predictDiscardStatusFromLookaheadOps(openDsHandle, events, perNRecordsEnabled,
                                              perNRemainingBeforeSplit, false, false)
      .discardMask;
}

template <typename ResolveOwningTexIdFn, typename ResolveClearFactsFn>
inline EagerDsElisionPrediction predictEagerDsDiscardWithStatus(
    std::span<const std::byte> slab, std::span<const DirectWireHandleRef> handles,
    std::uint32_t recordCount, std::uint32_t nextRecordIndex,
    const std::array<core::Handle, 4>& openRts, core::Handle openDs,
    const D9CViewport& initialViewport, const D9CRect& initialScissor, bool initialScissorEnabled,
    const std::array<core::Handle, 20>& initialTextures, bool perNRecordsEnabled,
    std::uint32_t perNRemainingBeforeSplit, bool chunkEndCanDefer,
    ResolveOwningTexIdFn&& resolveOwningTexId, ResolveClearFactsFn&& resolveClearFacts) noexcept {
  if (!openDs || slab.size() < sizeof(D9CCommandChunkWireHeader)) {
    return {};
  }
  D9CCommandChunkWireHeader header{};
  std::memcpy(&header, slab.data(), sizeof(header));
  if (recordCount > header.recordCount) {
    return {};
  }
  if (nextRecordIndex >= recordCount) {
    if (perNRecordsEnabled && 1u >= perNRemainingBeforeSplit) {
      return {};
    }
    return {0u, chunkEndCanDefer};
  }
  const std::uint64_t dsOwningTexId = resolveOwningTexId(openDs);
  std::uint32_t dsAliasedTexMask = 0u;
  if (dsOwningTexId != 0u) {
    for (unsigned slot = 0; slot < 20u; ++slot) {
      if (initialTextures[slot] && resolveOwningTexId(initialTextures[slot]) == dsOwningTexId) {
        dsAliasedTexMask |= (1u << slot);
      }
    }
  }

  D9CViewport vp = initialViewport;
  D9CRect sc = initialScissor;
  bool scissorEnabled = initialScissorEnabled;
  std::array<core::Handle, 4> currentRts = openRts;

  auto decodeHandle = [&](unsigned valid, unsigned index) noexcept -> core::Handle {
    if (valid > 1u || (index != D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX && index >= handles.size()) ||
        (!valid && index != D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX)) {
      return {};
    }
    if (index == D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX) {
      return {};
    }
    return handles[index].handle;
  };

  auto validHandleEntry = [&](unsigned valid, unsigned index) noexcept -> bool {
    return valid <= 1u &&
           (index == D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX || index < handles.size()) &&
           (valid || index == D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX);
  };

  const std::uint32_t lookaheadEnd = (recordCount - nextRecordIndex > kMaxPassStoreElisionLookahead)
                                         ? (nextRecordIndex + kMaxPassStoreElisionLookahead)
                                         : recordCount;

  std::array<LookaheadEvent, kMaxPassStoreElisionLookahead> events{};
  std::size_t eventCount = 0u;
  bool decodeAborted = false;

  for (std::uint32_t j = nextRecordIndex; j < lookaheadEnd; ++j) {
    const std::size_t recOff =
        static_cast<std::size_t>(header.recordTableOffset) +
        static_cast<std::size_t>(j) * sizeof(D9CCommandChunkWireRecordHeader);
    if (recOff + sizeof(D9CCommandChunkWireRecordHeader) > slab.size()) {
      decodeAborted = true;
      break;
    }
    D9CCommandChunkWireRecordHeader rec{};
    std::memcpy(&rec, slab.data() + recOff, sizeof(rec));
    const std::size_t payOff =
        static_cast<std::size_t>(header.payloadArenaOffset) + rec.payloadOffset;
    if (payOff > slab.size() || rec.payloadSize > slab.size() - payOff) {
      decodeAborted = true;
      break;
    }
    const std::span<const std::byte> payload(slab.data() + payOff, rec.payloadSize);
    const auto opClass = classifyDirectWireOpcode(rec.type);

    if (opClass == DirectWireOpcodeClass::ConstantUpload ||
        (opClass == DirectWireOpcodeClass::UploadCommit &&
         rec.type != D9C_COMMAND_RECORD_UPLOAD_TEXTURE_SUBRESOURCE)) {
      events[eventCount++] = LookaheadEvent{LookaheadOpKind::Continue, false, {}, 0u, 0u};
      continue;
    }

    if (opClass == DirectWireOpcodeClass::ApplyState || opClass == DirectWireOpcodeClass::Draw) {
      if (payload.size() < sizeof(D9CCommandChunkWireDrawHeader)) {
        decodeAborted = true;
        break;
      }
      D9CCommandChunkWireDrawHeader drawHdr{};
      std::memcpy(&drawHdr, payload.data(), sizeof(drawHdr));
      const std::uint64_t tableEnd =
          static_cast<std::uint64_t>(drawHdr.sectionTableOffset) +
          static_cast<std::uint64_t>(drawHdr.sectionCount) * sizeof(D9CCommandChunkWireSectionDesc);
      if (drawHdr.reserved0 || drawHdr.sectionCount > D9C_COMMAND_CHUNK_SECTION_COUNT ||
          drawHdr.sectionTableOffset < sizeof(drawHdr) || drawHdr.sectionTableOffset % 4u ||
          tableEnd > payload.size() || drawHdr.sectionPayloadOffset < tableEnd ||
          drawHdr.sectionPayloadOffset % 4u || drawHdr.sectionPayloadOffset > payload.size()) {
        decodeAborted = true;
        break;
      }

      bool conflict = false;
      for (unsigned sec = 0; sec < drawHdr.sectionCount && !conflict; ++sec) {
        D9CCommandChunkWireSectionDesc desc{};
        std::memcpy(&desc, payload.data() + drawHdr.sectionTableOffset + sec * sizeof(desc),
                    sizeof(desc));
        const auto* rule = d3d9::sectionRule(desc.kind);
        if (!rule || desc.elementSize != rule->elementSize || desc.count > rule->maxCount ||
            !desc.count || desc.payloadOffset > payload.size() ||
            desc.byteSize > payload.size() - desc.payloadOffset) {
          conflict = true;
          break;
        }
        if (rule->ruleFlags & (d3d9::SectionRuleConstantRange | d3d9::SectionRuleRawBytes)) {
          continue;
        }
        if (desc.byteSize != static_cast<std::uint64_t>(desc.count) * desc.elementSize) {
          conflict = true;
          break;
        }
        const auto secBytes = payload.subspan(desc.payloadOffset, desc.byteSize);
        if (desc.kind == D9C_COMMAND_CHUNK_SECTION_RENDER_TARGET) {
          for (unsigned e = 0; e < desc.count; ++e) {
            D9CCommandChunkWireRenderTargetBinding rt{};
            std::memcpy(&rt, secBytes.data() + e * desc.elementSize, sizeof(rt));
            if (rt.slot >= 4u || !validHandleEntry(rt.valid, rt.handleIndex)) {
              conflict = true;
              break;
            }
            if (rt.valid) {
              currentRts[rt.slot] = decodeHandle(rt.valid, rt.handleIndex);
            }
          }
        } else if (desc.kind == D9C_COMMAND_CHUNK_SECTION_DEPTH_STENCIL) {
          for (unsigned e = 0; e < desc.count; ++e) {
            D9CCommandChunkWireDepthStencilBinding dsBind{};
            std::memcpy(&dsBind, secBytes.data() + e * desc.elementSize, sizeof(dsBind));
            if (!validHandleEntry(dsBind.valid, dsBind.handleIndex)) {
              conflict = true;
              break;
            }
            if (dsBind.valid && decodeHandle(dsBind.valid, dsBind.handleIndex) != openDs) {
              conflict = true;
              break;
            }
          }
        } else if (desc.kind == D9C_COMMAND_CHUNK_SECTION_TEXTURE && dsOwningTexId != 0u) {
          for (unsigned e = 0; e < desc.count; ++e) {
            D9CCommandChunkWireTextureBinding tex{};
            std::memcpy(&tex, secBytes.data() + e * desc.elementSize, sizeof(tex));
            if (tex.slot >= 20u || !validHandleEntry(tex.valid, tex.handleIndex)) {
              conflict = true;
              break;
            }
            if (tex.valid) {
              const auto h = decodeHandle(tex.valid, tex.handleIndex);
              if (h && resolveOwningTexId(h) == dsOwningTexId) {
                dsAliasedTexMask |= (1u << tex.slot);
                conflict = true;
                break;
              } else {
                dsAliasedTexMask &= ~(1u << tex.slot);
              }
            }
          }
        } else if (desc.kind == D9C_COMMAND_CHUNK_SECTION_VIEWPORT) {
          std::memcpy(&vp, secBytes.data() + (desc.count - 1u) * desc.elementSize, sizeof(vp));
        } else if (desc.kind == D9C_COMMAND_CHUNK_SECTION_SCISSOR) {
          std::memcpy(&sc, secBytes.data() + (desc.count - 1u) * desc.elementSize, sizeof(sc));
        } else if (desc.kind == D9C_COMMAND_CHUNK_SECTION_RENDER_STATE) {
          for (unsigned e = 0; e < desc.count; ++e) {
            D9CCommandChunkWireRenderState rs{};
            std::memcpy(&rs, secBytes.data() + e * desc.elementSize, sizeof(rs));
            if (rs.state == core::RS_SCISSOR_TEST_ENABLE) {
              scissorEnabled = (rs.value != 0u);
            }
          }
        }
      }

      if (opClass == DirectWireOpcodeClass::Draw &&
          (currentRts != openRts || dsAliasedTexMask != 0u)) {
        conflict = true;
      }
      events[eventCount++] =
          LookaheadEvent{opClass == DirectWireOpcodeClass::Draw ? LookaheadOpKind::Draw
                                                                : LookaheadOpKind::Continue,
                         conflict,
                         {},
                         0u,
                         0u};
      if (conflict) {
        break;
      }
      continue;
    }

    if (opClass == DirectWireOpcodeClass::Clear) {
      if (payload.size() < sizeof(D9CCommandChunkWireClear)) {
        decodeAborted = true;
        break;
      }
      D9CCommandChunkWireClear clear{};
      std::memcpy(&clear, payload.data(), sizeof(clear));
      if (clear.rectOffset > payload.size() ||
          clear.rectCount > (payload.size() - clear.rectOffset) / sizeof(D9CRect)) {
        decodeAborted = true;
        break;
      }
      auto facts = resolveClearFacts(currentRts, openDs, clear.flags, vp, sc, scissorEnabled);
      facts.rectCount = clear.rectCount;
      facts.activePassOpen = false;
      events[eventCount++] =
          LookaheadEvent{LookaheadOpKind::Clear, false, facts, clear.rectCount, openDs.value};
      break;
    }

    if (opClass == DirectWireOpcodeClass::Query) {
      events[eventCount++] = LookaheadEvent{LookaheadOpKind::Query, false, {}, 0u, 0u};
      break;
    }

    events[eventCount++] = LookaheadEvent{LookaheadOpKind::Stop, true, {}, 0u, 0u};
    break;
  }

  if (decodeAborted) {
    return {};
  }

  return predictDiscardStatusFromLookaheadOps(
      openDs.value, std::span<const LookaheadEvent>(events.data(), eventCount), perNRecordsEnabled,
      perNRemainingBeforeSplit, lookaheadEnd < recordCount, chunkEndCanDefer);
}

template <typename ResolveOwningTexIdFn, typename ResolveClearFactsFn>
inline std::uint8_t predictEagerDsDiscardAspects(
    std::span<const std::byte> slab, std::span<const DirectWireHandleRef> handles,
    std::uint32_t recordCount, std::uint32_t nextRecordIndex,
    const std::array<core::Handle, 4>& openRts, core::Handle openDs,
    const D9CViewport& initialViewport, const D9CRect& initialScissor, bool initialScissorEnabled,
    const std::array<core::Handle, 20>& initialTextures, bool perNRecordsEnabled,
    std::uint32_t perNRemainingBeforeSplit, ResolveOwningTexIdFn&& resolveOwningTexId,
    ResolveClearFactsFn&& resolveClearFacts) noexcept {
  return predictEagerDsDiscardWithStatus(slab, handles, recordCount, nextRecordIndex, openRts,
                                         openDs, initialViewport, initialScissor,
                                         initialScissorEnabled, initialTextures, perNRecordsEnabled,
                                         perNRemainingBeforeSplit, false,
                                         std::forward<ResolveOwningTexIdFn>(resolveOwningTexId),
                                         std::forward<ResolveClearFactsFn>(resolveClearFacts))
      .discardMask;
}

}  // namespace dxmt9::direct_wire
