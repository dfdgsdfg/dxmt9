#pragma once

#include "device_c_chunk_schema.hpp"
#include "metal/state/dxmt9_direct_encode_state.hpp"
#include "metal/abi/dxmt9_direct_wire_predicates.hpp"
#include "metal/state/dxmt9_direct_wire_storage.hpp"

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>

namespace dxmt9::direct_wire {

inline constexpr std::uint32_t kMaxPassStoreElisionLookahead = 512u;

struct EagerDsElisionPrediction {
  std::uint8_t discardMask = 0u;
  bool undecided = false;
};

// PassStoreElisionRefinement.PredictDiscard. When the physical opener has
// no DAG event, stream a bounded local prefix until the first decisive
// operation. A clear beyond a possible reload cannot kill this pass's DS.
template <typename ResolveOwningTexIdFn, typename ResolveSampledTexIdFn,
          typename ResolveClearFactsFn>
inline EagerDsElisionPrediction predictEagerDsDiscardWithStatus(
    std::span<const std::byte> slab, std::span<const DirectWireHandleRef> handles,
    std::uint32_t recordCount, std::uint32_t nextRecordIndex,
    const std::array<core::Handle, 4>& openRts, core::Handle openDs,
    const D9CViewport& initialViewport, const D9CRect& initialScissor, bool initialScissorEnabled,
    bool openSrgbWrite, const std::array<core::Handle, 20>& initialTextures,
    std::uint32_t inheritedSlots, bool perNRecordsEnabled, std::uint32_t perNRemainingBeforeSplit,
    bool chunkEndCanDefer, ResolveOwningTexIdFn&& resolveOwningTexId,
    ResolveSampledTexIdFn&& resolveSampledTexId, ResolveClearFactsFn&& resolveClearFacts) noexcept {
  if (!openDs || slab.size() < sizeof(D9CCommandChunkWireHeader)) {
    return {};
  }
  D9CCommandChunkWireHeader header{};
  std::memcpy(&header, slab.data(), sizeof(header));
  if (recordCount > header.recordCount || (perNRecordsEnabled && perNRemainingBeforeSplit <= 1u)) {
    return {};
  }
  if (nextRecordIndex >= recordCount) {
    return {0u, chunkEndCanDefer};
  }
  // The fallback has no per-draw sampler proof. Track every bound
  // texture against all open attachments, including inherited bindings.
  // Avoid resolving any owners when no texture is bound.
  ActivePassWriteTextures writes{};
  auto aliasesAttachment = [&](core::Handle tex) {
    if (!tex) return false;
    if (!writes.count) {
      writes.owningTextures[writes.count++] = resolveOwningTexId(openDs);
      for (auto rt : openRts) {
        if (rt) writes.owningTextures[writes.count++] = resolveOwningTexId(rt);
      }
    }
    return hasActivePassRawHazard(writes, resolveSampledTexId(tex));
  };
  std::uint32_t aliasMask = 0u;
  if (inheritedSlots >> initialTextures.size()) return {};

  bool srgbWrite = openSrgbWrite;
  D9CViewport vp = initialViewport;
  D9CRect sc = initialScissor;
  bool scissorEnabled = initialScissorEnabled;
  std::array<core::Handle, 4> currentRts = openRts;

  auto validHandleEntry = [&](unsigned valid, unsigned index) noexcept -> bool {
    return valid <= 1u &&
           (index == D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX || (valid && index < handles.size()));
  };
  auto decodeHandle = [&](unsigned index) noexcept -> core::Handle {
    return index == D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX ? core::Handle{} : handles[index].handle;
  };

  const std::uint32_t lookaheadEnd = (recordCount - nextRecordIndex > kMaxPassStoreElisionLookahead)
                                         ? (nextRecordIndex + kMaxPassStoreElisionLookahead)
                                         : recordCount;

  std::uint32_t drawsIncludingCurrent = 1u;
  for (std::uint32_t j = nextRecordIndex; j < lookaheadEnd; ++j) {
    if (perNRecordsEnabled && drawsIncludingCurrent >= perNRemainingBeforeSplit) return {};
    const std::size_t recOff =
        static_cast<std::size_t>(header.recordTableOffset) +
        static_cast<std::size_t>(j) * sizeof(D9CCommandChunkWireRecordHeader);
    if (recOff + sizeof(D9CCommandChunkWireRecordHeader) > slab.size()) {
      return {};
    }
    D9CCommandChunkWireRecordHeader rec{};
    std::memcpy(&rec, slab.data() + recOff, sizeof(rec));
    const std::size_t payOff =
        static_cast<std::size_t>(header.payloadArenaOffset) + rec.payloadOffset;
    if (payOff > slab.size() || rec.payloadSize > slab.size() - payOff) {
      return {};
    }
    const std::span<const std::byte> payload(slab.data() + payOff, rec.payloadSize);
    const auto opClass = classifyDirectWireOpcode(rec.type);

    if (opClass == DirectWireOpcodeClass::ConstantUpload ||
        (opClass == DirectWireOpcodeClass::UploadCommit &&
         rec.type != D9C_COMMAND_RECORD_UPLOAD_TEXTURE_SUBRESOURCE)) {
      continue;
    }

    if (opClass == DirectWireOpcodeClass::ApplyState || opClass == DirectWireOpcodeClass::Draw) {
      if (payload.size() < sizeof(D9CCommandChunkWireDrawHeader)) {
        return {};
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
        return {};
      }

      for (unsigned sec = 0; sec < drawHdr.sectionCount; ++sec) {
        D9CCommandChunkWireSectionDesc desc{};
        std::memcpy(&desc, payload.data() + drawHdr.sectionTableOffset + sec * sizeof(desc),
                    sizeof(desc));
        const auto* rule = d3d9::sectionRule(desc.kind);
        if (!rule || desc.elementSize != rule->elementSize || desc.count > rule->maxCount ||
            !desc.count || desc.payloadOffset > payload.size() ||
            desc.byteSize > payload.size() - desc.payloadOffset) {
          return {};
        }
        if (rule->ruleFlags & (d3d9::SectionRuleConstantRange | d3d9::SectionRuleRawBytes)) {
          continue;
        }
        if (desc.byteSize != static_cast<std::uint64_t>(desc.count) * desc.elementSize) {
          return {};
        }
        const auto secBytes = payload.subspan(desc.payloadOffset, desc.byteSize);
        if (desc.kind == D9C_COMMAND_CHUNK_SECTION_RENDER_TARGET) {
          for (unsigned e = 0; e < desc.count; ++e) {
            D9CCommandChunkWireRenderTargetBinding rt{};
            std::memcpy(&rt, secBytes.data() + e * desc.elementSize, sizeof(rt));
            if (rt.slot >= 4u || !validHandleEntry(rt.valid, rt.handleIndex)) {
              return {};
            }
            if (rt.valid) {
              currentRts[rt.slot] = decodeHandle(rt.handleIndex);
            }
          }
        } else if (desc.kind == D9C_COMMAND_CHUNK_SECTION_DEPTH_STENCIL) {
          for (unsigned e = 0; e < desc.count; ++e) {
            D9CCommandChunkWireDepthStencilBinding dsBind{};
            std::memcpy(&dsBind, secBytes.data() + e * desc.elementSize, sizeof(dsBind));
            if (!validHandleEntry(dsBind.valid, dsBind.handleIndex)) {
              return {};
            }
            if (dsBind.valid && decodeHandle(dsBind.handleIndex) != openDs) {
              return {};
            }
          }
        } else if (desc.kind == D9C_COMMAND_CHUNK_SECTION_TEXTURE) {
          for (unsigned e = 0; e < desc.count; ++e) {
            D9CCommandChunkWireTextureBinding tex{};
            std::memcpy(&tex, secBytes.data() + e * desc.elementSize, sizeof(tex));
            if (tex.slot >= 20u || !validHandleEntry(tex.valid, tex.handleIndex)) {
              return {};
            }
            if (tex.valid) {
              const auto bit = 1u << tex.slot;
              inheritedSlots &= ~bit;
              if (aliasesAttachment(decodeHandle(tex.handleIndex)))
                aliasMask |= bit;
              else
                aliasMask &= ~bit;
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
            } else if (rs.state == core::RS_SRGB_WRITE_ENABLE) {
              srgbWrite = (rs.value != 0u);
            }
          }
        }
      }

      if (opClass == DirectWireOpcodeClass::Draw) {
        if (currentRts != openRts || srgbWrite != openSrgbWrite || aliasMask) return {};
        // A clear or query before the first draw never consumes the old
        // bindings. Check each inherited texture at most once and ignore
        // slots replaced before that first compatible draw.
        while (inheritedSlots) {
          const auto slot = std::countr_zero(inheritedSlots);
          inheritedSlots &= inheritedSlots - 1u;
          if (aliasesAttachment(initialTextures[slot])) return {};
        }
        ++drawsIncludingCurrent;
      }
      continue;
    }

    if (opClass == DirectWireOpcodeClass::Clear) {
      if (payload.size() < sizeof(D9CCommandChunkWireClear)) {
        return {};
      }
      D9CCommandChunkWireClear clear{};
      std::memcpy(&clear, payload.data(), sizeof(clear));
      if (clear.rectOffset > payload.size() ||
          clear.rectCount > (payload.size() - clear.rectOffset) / sizeof(D9CRect)) {
        return {};
      }
      auto facts = resolveClearFacts(currentRts, openDs, clear.flags, vp, sc, scissorEnabled);
      facts.rectCount = clear.rectCount;
      facts.activePassOpen = false;
      return {computePassCloseDiscardAspects(openDs.value, openDs.value, facts, clear.rectCount),
              false};
    }

    // A handled query may leave this encoder open until a clear. Allow
    // its actual close to resolve the store, including a visibility split.
    if (opClass == DirectWireOpcodeClass::Query) return {0u, true};
    return {};
  }
  return {0u, lookaheadEnd < recordCount || chunkEndCanDefer};
}

}  // namespace dxmt9::direct_wire
