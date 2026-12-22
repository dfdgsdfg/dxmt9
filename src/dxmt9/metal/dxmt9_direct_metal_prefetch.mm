// @formal-binding: domain=pass_lowering lean=Dxmt9TbdrValidator.GeomAlignValidator
#import <Metal/Metal.h>
#import <objc/runtime.h>

#include "dxmt9_direct_metal_backend_internal.hpp"
#include "dxmt9_direct_metal_draw_internal.hpp"
#include "metal_base/dxmt9_metal_direct.hpp"
#include "dxmt9_direct_wire_error.hpp"
#include "dxmt9_direct_wire_draw_adapter.hpp"
#include "shader/dxmt9_draw_state.hpp"
#include "shader/dxmt9_ffp_shaders.hpp"
#include "perf/dxmt9_debug_trace.hpp"
#include "shader/dxmt9_shader_decoder.hpp"
#include "shader/dxmt9_shader_translator.hpp"
#include "shader/dxmt9_draw_shader.hpp"
#include "shader/generated/dxmt9_shader_semantics_tables.generated.hpp"
#include "shader/dxmt9_shader_sources.hpp"
#include "shader/dxmt9_shader_varying_linkage.hpp"
#include "shader/dxmt9_vs_const_banks.hpp"
#include "d3d9_uma_const_ring.hpp"
#include "perf/dxmt9_perf_counters.hpp"
#include "metal_base/dxmt9_metal_labels.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <limits>

namespace dxmt9::direct_wire {

using namespace core;
using draw_detail::mix;
using draw_detail::rows;
using draw_detail::setFloatMaskPrefix;
using draw_detail::vertexCount;

const MetalDirectBackendOps::CachedShaderUsage& MetalDirectBackendOps::resolveShaderUsage(
    const core::ShaderRef& ref, bool vertex) {
  constexpr std::uint32_t kAllFragmentMask = (1u << kMaxFragmentSamplers) - 1u;
  constexpr std::uint32_t kAllVertexMask = ((1u << kMaxVertexTextureSamplers) - 1u)
                                           << kVertexTextureSampler0;
  if (!ref.isBytecode()) {
    static const CachedShaderUsage kNonBytecodeFallback = [] {
      CachedShaderUsage fallback{};
      fallback.constants.unknown = false;
      return fallback;
    }();
    return kNonBytecodeFallback;
  }
  const auto key = ref.hash ^ (vertex ? 0x5653ull : 0x5053ull);
  if (const auto* hit = shaderUsageCache_.find(key)) return *hit;
  CachedShaderUsage result{};
  auto& bounds = result.constants;
  result.allowsFfpFog = !vertex && state::pixelShaderAllowsFfpFog(ref);
  result.samplerMask = vertex ? kAllVertexMask : kAllFragmentMask;
  const auto module = translator::detail_::translateD3DBytecodeToShaderIR(ref, vertex, {});
  if (const auto* bc = ref.bytecode(); bc && !bc->bytes.empty() && !module.instructions.empty()) {
    const auto usage = translator::detail_::collectConstantUsage(module);
    bounds.floatCount = static_cast<std::uint16_t>(std::min(usage.floatCount, 65535u));
    bounds.intCount = static_cast<std::uint16_t>(std::min(usage.intCount, 65535u));
    bounds.boolCount = static_cast<std::uint16_t>(std::min(usage.boolCount, 65535u));
    bounds.unknown = false;
    bounds.indexedFloat |= usage.hasIndexedFloat;
    bounds.indexedInt |= usage.hasIndexedInt;
    bounds.indexedBool |= usage.hasIndexedBool;
    using namespace translator::detail_;
    using namespace d3d9bc;
    std::uint32_t samplerMask = 0;
    if (!vertex) {
      const auto samplers = collectPixelSamplerUsage(module, {});
      const std::size_t limit = std::min<std::size_t>(samplers.size(), kMaxFragmentSamplers);
      for (std::size_t s = 0; s < limit; ++s) {
        if (!samplers[s]) continue;
        samplerMask |= (1u << s);
      }
      std::array<std::uint8_t, 4> writtenColorChans{};
      std::uint32_t cfDepth = 0u;
      for (const auto& instruction : module.instructions) {
        if (instruction.opcode == kD3DSIO_IF || instruction.opcode == kD3DSIO_IFC ||
            instruction.opcode == kD3DSIO_LOOP || instruction.opcode == kD3DSIO_REP ||
            instruction.opcode == kD3DSIO_CALL || instruction.opcode == kD3DSIO_CALLNZ) {
          ++cfDepth;
        } else if (instruction.opcode == kD3DSIO_ENDIF || instruction.opcode == kD3DSIO_ENDLOOP ||
                   instruction.opcode == kD3DSIO_ENDREP) {
          if (cfDepth > 0u) --cfDepth;
        }
        if (instruction.opcode == kD3DSIO_TEXBEM || instruction.opcode == kD3DSIO_TEXBEML ||
            instruction.opcode == kD3DSIO_BEM) {
          result.readsFfpPs = true;
        }
        if (instruction.opcode == kD3DSIO_TEXKILL) {
          result.psUsesDiscard = true;
        }
        if (opcodeWritesFirstOperand(instruction.opcode) && !instruction.operands.empty()) {
          const auto dst = decodeRegisterRef(instruction.operands[0], module.stage);
          if (dst.kind == D3DRegisterKind::DepthOut) {
            result.psWritesDepth = true;
          } else if (cfDepth == 0u && dst.kind == D3DRegisterKind::ColorOut && dst.index < 4u) {
            writtenColorChans[dst.index] |=
                static_cast<std::uint8_t>(decodeWriteMask(instruction.operands[0]) & 0xfu);
          }
        }
      }
      if (module.major <= 1u) {
        result.psWrittenColorMask = 1u;
      } else {
        for (std::uint8_t c = 0u; c < 4u; ++c) {
          if (writtenColorChans[c] == 0xfu) {
            result.psWrittenColorMask |= static_cast<std::uint8_t>(1u << c);
          }
        }
      }
      result.psTileCoordProofs = analyzePixelShaderTileCoords(module);
      result.psLivenessNoFog = translator::collectTranslatedFragmentVaryingLiveness(module, false);
      result.psLivenessWithFog = translator::collectTranslatedFragmentVaryingLiveness(module, true);
      result.hasPsLiveness = true;
    } else {
      std::array<std::int8_t, 16> vsOutSemantic{};
      vsOutSemantic.fill(-1);  // -2 = POSITION, 0..7 = TEXCOORD[k]
      bool vsHasControlFlow = false;
      bool vsPosDirectOk = false;
      bool vsPosTouched = false;
      std::array<std::int8_t, 8> vsPassTc{};
      vsPassTc.fill(-1);  // -1 = unseen, 0..7 = direct input TC, -2 = disqualified
      for (const auto& instruction : module.instructions) {
        if (instruction.opcode == kD3DSIO_DCL && instruction.operands.size() >= 2) {
          const u32 semanticToken = instruction.operands[0];
          const auto dst = decodeRegisterRef(instruction.operands[1], module.stage);
          const u32 usage = (semanticToken & kD3DSP_DCL_USAGE_MASK) >> kD3DSP_DCL_USAGE_SHIFT;
          const u32 usageIdx =
              (semanticToken & kD3DSP_DCL_USAGEINDEX_MASK) >> kD3DSP_DCL_USAGEINDEX_SHIFT;
          if (dst.kind == D3DRegisterKind::Input && dst.index < 16u) {
            result.vertexInputs.dclMask |= static_cast<std::uint16_t>(1u << dst.index);
            result.vertexInputs.usage[dst.index] = static_cast<std::uint8_t>(usage);
            result.vertexInputs.usageIndex[dst.index] = static_cast<std::uint8_t>(usageIdx);
            result.vertexInputs.valid = true;
          } else if (module.major >= 3u && dst.kind == D3DRegisterKind::TexCoordOut &&
                     dst.index < 16u) {
            if (usage == kD3DDeclUsagePosition && usageIdx == 0u) {
              vsOutSemantic[dst.index] = -2;
            } else if (usage == kD3DDeclUsageTexcoord && usageIdx < 8u) {
              vsOutSemantic[dst.index] = static_cast<std::int8_t>(usageIdx);
            }
          }
          continue;
        }
        if (instruction.opcode == kD3DSIO_IF || instruction.opcode == kD3DSIO_IFC ||
            instruction.opcode == kD3DSIO_LOOP || instruction.opcode == kD3DSIO_REP ||
            instruction.opcode == kD3DSIO_CALL || instruction.opcode == kD3DSIO_CALLNZ) {
          vsHasControlFlow = true;
        }
        if (instruction.opcode != kD3DSIO_COMMENT && instruction.opcode != kD3DSIO_PHASE &&
            instruction.opcode != kD3DSIO_DEF && instruction.opcode != kD3DSIO_DEFI &&
            instruction.opcode != kD3DSIO_DEFB) {
          const size_t firstSrc = opcodeWritesFirstOperand(instruction.opcode) ? 1u : 0u;
          for (size_t i = firstSrc; i < instruction.operands.size(); ++i) {
            const auto reg = decodeRegisterRef(instruction.operands[i], module.stage);
            if (reg.kind != D3DRegisterKind::Input) continue;
            if (i < instruction.relAddrTokens.size() && instruction.relAddrTokens[i] != 0u) {
              result.vertexInputs.indexedInputRead = true;
            }
            if (reg.index < 16u) {
              result.vertexInputs.readMask |= static_cast<std::uint16_t>(1u << reg.index);
            }
          }
          if (opcodeWritesFirstOperand(instruction.opcode) && !instruction.operands.empty()) {
            const u32 dstTok = instruction.operands[0];
            const auto dst = decodeRegisterRef(dstTok, module.stage);
            const bool isPosOut = (dst.kind == D3DRegisterKind::RastOut && dst.index == 0u) ||
                                  (module.major >= 3u && dst.kind == D3DRegisterKind::TexCoordOut &&
                                   dst.index < 16u && vsOutSemantic[dst.index] == -2);
            std::int8_t outTc = -1;
            if (module.major < 3u && dst.kind == D3DRegisterKind::TexCoordOut && dst.index < 8u) {
              outTc = static_cast<std::int8_t>(dst.index);
            } else if (module.major >= 3u && dst.kind == D3DRegisterKind::TexCoordOut &&
                       dst.index < 16u && vsOutSemantic[dst.index] >= 0) {
              outTc = vsOutSemantic[dst.index];
            }
            if (isPosOut) {
              bool ok = false;
              if (!vsPosTouched && instruction.opcode == kD3DSIO_MOV &&
                  instruction.operands.size() >= 2u && decodeDestModifier(dstTok) == 0u &&
                  (decodeWriteMask(dstTok) & 0xfu) == 0xfu) {
                const u32 srcTok = instruction.operands[1];
                const auto src = decodeRegisterRef(srcTok, module.stage);
                const auto swiz = decodeSwizzle(srcTok);
                if (src.kind == D3DRegisterKind::Input && src.index < 16u &&
                    (result.vertexInputs.dclMask & (1u << src.index)) != 0u &&
                    result.vertexInputs.usage[src.index] == kD3DDeclUsagePosition &&
                    result.vertexInputs.usageIndex[src.index] == 0u &&
                    decodeSourceModifier(srcTok) == 0u && swiz[0] == 0u && swiz[1] == 1u &&
                    swiz[2] == 2u && swiz[3] == 3u) {
                  ok = true;
                }
              }
              vsPosTouched = true;
              vsPosDirectOk = ok;
            } else if (outTc >= 0 && outTc < 8) {
              bool ok = false;
              std::int8_t srcTc = -1;
              if (vsPassTc[outTc] == -1 && instruction.opcode == kD3DSIO_MOV &&
                  instruction.operands.size() >= 2u && decodeDestModifier(dstTok) == 0u &&
                  (decodeWriteMask(dstTok) & 0x3u) == 0x3u) {
                const u32 srcTok = instruction.operands[1];
                const auto src = decodeRegisterRef(srcTok, module.stage);
                const auto swiz = decodeSwizzle(srcTok);
                if (src.kind == D3DRegisterKind::Input && src.index < 16u &&
                    (result.vertexInputs.dclMask & (1u << src.index)) != 0u &&
                    result.vertexInputs.usage[src.index] == kD3DDeclUsageTexcoord &&
                    result.vertexInputs.usageIndex[src.index] < 8u &&
                    decodeSourceModifier(srcTok) == 0u && swiz[0] == 0u && swiz[1] == 1u) {
                  srcTc = static_cast<std::int8_t>(result.vertexInputs.usageIndex[src.index]);
                  ok = true;
                }
              }
              vsPassTc[outTc] = ok ? srcTc : static_cast<std::int8_t>(-2);
            }
          }
        }
        if (!isTextureSampleOpcode(instruction.opcode)) continue;
        const u32 s = textureSamplerIndex(instruction, module.stage);
        if (s < kMaxVertexTextureSamplers) samplerMask |= (1u << (kVertexTextureSampler0 + s));
      }
      if (!vsHasControlFlow && !result.vertexInputs.indexedInputRead && samplerMask == 0u &&
          vsPosDirectOk) {
        result.vsIsDirectNdcPassThrough = true;
        for (std::size_t t = 0u; t < 8u; ++t) {
          result.vsPassthroughTexcoord[t] =
              (vsPassTc[t] >= 0) ? vsPassTc[t] : static_cast<std::int8_t>(-1);
        }
      }
    }
    result.samplerMask = samplerMask;
    std::array<bool, 256> defFloat{};
    std::array<bool, 16> defInt{};
    std::array<bool, 16> defBool{};
    for (const auto& instruction : module.instructions) {
      if (instruction.operands.empty()) continue;
      const auto dst = decodeRegisterRef(instruction.operands[0], module.stage);
      // Match the emitter's indexed-destination promotion, not just indexed reads.
      if (opcodeWritesFirstOperand(instruction.opcode) && !instruction.relAddrTokens.empty() &&
          instruction.relAddrTokens[0] != 0u) {
        switch (dst.kind) {
          case D3DRegisterKind::ConstFloat:
            bounds.indexedFloat = true;
            break;
          case D3DRegisterKind::ConstInt:
            bounds.indexedInt = true;
            break;
          case D3DRegisterKind::ConstBool:
            bounds.indexedBool = true;
            break;
          default:
            break;
        }
      }
      if (instruction.opcode == kD3DSIO_DEF && instruction.operands.size() >= 5 &&
          dst.kind == D3DRegisterKind::ConstFloat && dst.index < defFloat.size())
        defFloat[dst.index] = true;
      if (instruction.opcode == kD3DSIO_DEFI && instruction.operands.size() >= 5 &&
          dst.kind == D3DRegisterKind::ConstInt && dst.index < defInt.size())
        defInt[dst.index] = true;
      if (instruction.opcode == kD3DSIO_DEFB && instruction.operands.size() >= 2 &&
          dst.kind == D3DRegisterKind::ConstBool && dst.index < defBool.size())
        defBool[dst.index] = true;
    }
    ConstantUsage hostReads;
    const auto noteHostRead = [&](D3DRegisterKind kind, u32 index) {
      switch (kind) {
        case D3DRegisterKind::ConstFloat:
          if (index < defFloat.size() && defFloat[index]) return;
          if (index < 256u) {
            result.usedFloatMask[index >> 6] |= (1ull << (index & 63u));
          }
          break;
        case D3DRegisterKind::ConstInt:
          if (index < defInt.size() && defInt[index]) return;
          break;
        case D3DRegisterKind::ConstBool:
          if (index < defBool.size() && defBool[index]) return;
          break;
        default:
          return;
      }
      noteConstantUsage(hostReads, kind, index);
    };
    for (const auto& instruction : module.instructions) {
      // Keep source classification identical to collectConstantUsage: control
      // flow can read operand zero, while DEF operands are literal bits.
      std::size_t sourceBegin = 1;
      switch (instruction.opcode) {
        case kD3DSIO_IF:
        case kD3DSIO_IFC:
        case kD3DSIO_BREAKP:
        case kD3DSIO_TEXDEPTH:
        case kD3DSIO_REP:
          sourceBegin = 0;
          break;
        case kD3DSIO_LOOP:
          sourceBegin = instruction.operands.size() > 1 ? 1u : 0u;
          break;
        case kD3DSIO_DEF:
        case kD3DSIO_DEFI:
        case kD3DSIO_DEFB:
        case kD3DSIO_DCL:
        case kD3DSIO_LABEL:
        case kD3DSIO_CALL:
          sourceBegin = instruction.operands.size();
          break;
        default:
          break;
      }
      for (std::size_t i = sourceBegin; i < instruction.operands.size(); ++i) {
        const auto src = decodeRegisterRef(instruction.operands[i], module.stage);
        noteHostRead(src.kind, src.index);
      }
      const auto rows = matrixConstantRows(instruction.opcode);
      if (rows > 1 && instruction.operands.size() > 2) {
        const auto base = decodeRegisterRef(instruction.operands[2], module.stage);
        if (base.kind == D3DRegisterKind::ConstFloat)
          for (u32 r = 0; r < rows; ++r)
            noteHostRead(base.kind, base.index + r);
      }
    }
    // H226 hoists DEF-only banks into immutable locals. Runtime-written banks
    // still copy the entire usage prefix from the host buffer before execution.
    if (!bounds.indexedFloat && !usage.floatRuntimeWrite)
      bounds.floatCount = static_cast<std::uint16_t>(std::min(hostReads.floatCount, 65535u));
    if (!bounds.indexedInt && !usage.intRuntimeWrite)
      bounds.intCount = static_cast<std::uint16_t>(std::min(hostReads.intCount, 65535u));
    if (!bounds.indexedBool && !usage.boolRuntimeWrite)
      bounds.boolCount = static_cast<std::uint16_t>(std::min(hostReads.boolCount, 65535u));
    if (bounds.indexedFloat || bounds.unknown) {
      result.usedFloatMask.fill(~0ull);
    } else if (usage.floatRuntimeWrite) {
      setFloatMaskPrefix(result.usedFloatMask, std::min<std::size_t>(bounds.floatCount, 256u));
    }
  } else {
    result.usedFloatMask.fill(~0ull);
  }
  std::uint16_t bankBits = 0u;
  if (vertex) {
    for (u32 b = 0u; b < uniform::kVsDirectBankCount; ++b) {
      if (uniform::extractVsDirectBankMask(result.usedFloatMask, b) != 0u) {
        bankBits |= static_cast<std::uint16_t>(1u << b);
      }
    }
  } else {
    for (u32 b = 0u; b < uniform::kPsConstBankCount; ++b) {
      if (uniform::extractVsBankMask(result.usedFloatMask, b) != 0u) {
        bankBits |= static_cast<std::uint16_t>(1u << b);
      }
    }
  }
  result.usedDirectBankMask = bankBits;
  if (shaderUsageCache_.size() > 4096) shaderUsageCache_.clear();
  return shaderUsageCache_.emplace(key, std::move(result));
}

core::ShaderConstantUsageBounds MetalDirectBackendOps::resolveShaderConstantUsage(
    const core::ShaderRef& ref, bool vertex) {
  return resolveShaderUsage(ref, vertex).constants;
}

std::uint32_t MetalDirectBackendOps::resolveSampledTextureMaskForShaders(
    core::Handle vs, core::Handle ps, std::uint32_t ffpStageMask) {
  constexpr std::uint32_t kAllFragmentMask = (1u << kMaxFragmentSamplers) - 1u;
  constexpr std::uint32_t kAllVertexMask = ((1u << kMaxVertexTextureSamplers) - 1u)
                                           << kVertexTextureSampler0;
  // Query a small direct-mapped cache keyed by (handle, isVs) so ChunkPassDag
  // lookahead scans never clobber the hot draw-path cachedVsHandle_/cachedPsHandle_.
  const bool usageCacheCurrent = (cachedShaderUsageGen_ == shaderUsageCache_.generation());
  auto lookupMask = [&](core::Handle h, bool isVs, std::uint32_t fallbackMask) -> std::uint32_t {
    if (!h) return 0u;
    if (usageCacheCurrent && isVs && h == cachedVsHandle_ && cachedVsUsage_) {
      return cachedVsUsage_->samplerMask;
    }
    if (usageCacheCurrent && !isVs && h == cachedPsHandle_ && cachedPsUsage_) {
      return cachedPsUsage_->samplerMask;
    }
    const std::uint64_t tagged = (h.value << 1u) | (isVs ? 1ull : 0ull);
    auto& slot = shaderSamplerMaskCache_[tagged & (kSamplerMaskCacheSize - 1u)];
    if (slot.taggedHandle == tagged) {
      return slot.samplerMask;
    }
    ShaderRef ref;
    const bool ok =
        isVs ? (cachedDrawAdapter_.resolveVertexShader &&
                cachedDrawAdapter_.resolveVertexShader(cachedDrawAdapter_.userdata, h, ref))
             : (cachedDrawAdapter_.resolvePixelShader &&
                cachedDrawAdapter_.resolvePixelShader(cachedDrawAdapter_.userdata, h, ref));
    if (!ok) {
      return fallbackMask;
    }
    const std::uint32_t mask = resolveShaderUsage(ref, isVs).samplerMask;
    slot.taggedHandle = tagged;
    slot.samplerMask = mask;
    return mask;
  };
  const std::uint32_t fragMask = ps ? lookupMask(ps, false, kAllFragmentMask) : ffpStageMask;
  const std::uint32_t vertMask = vs ? lookupMask(vs, true, kAllVertexMask) : 0u;
  return fragMask | vertMask;
}

std::uint32_t MetalDirectBackendOps::resolveSampledTextureMask(const DirectEncodeState& s) {
  std::uint32_t ffpStageMask = 0;
  if (!s.pixelShader) {
    for (unsigned stage = 0; stage < kMaxTextureStages; ++stage) {
      if (s.textureStageStates[stage][TSS_COLOR_OP] == static_cast<u32>(TextureOp::Disable)) {
        break;
      }
      ffpStageMask |= (1u << stage);
    }
  }
  return resolveSampledTextureMaskForShaders(s.vertexShader, s.pixelShader, ffpStageMask);
}

SubpassDrawFusionCheck MetalDirectBackendOps::inspectSubpassDrawFusion(
    const DirectEncodeState& s, std::uint32_t recordType,
    const D9CCommandChunkWireDrawHeader& drawHeader,
    std::span<const DirectWireHandleRef> resolvedHandles,
    std::span<const DirectWireBufferSnapshot> bufferSnapshots,
    std::span<const std::byte> upVertexBytes, std::span<const std::byte> upIndexBytes,
    std::span<const std::uint64_t> earlierWrittenOwningIds, std::uint32_t rtWidth,
    std::uint32_t rtHeight) {
  (void)resolvedHandles;
  SubpassDrawFusionCheck out{};
  auto reject = [&](SubpassFusionDiagReason r) noexcept -> SubpassDrawFusionCheck {
    out.eligible = false;
    out.rejectReason = r;
    return out;
  };
  if (passLoweringMode_ != PassLoweringMode::Tbdr || rtWidth == 0u || rtHeight == 0u ||
      earlierWrittenOwningIds.empty()) {
    return reject(SubpassFusionDiagReason::RejectSurfaceIneligible);
  }
  const bool isFfpPs = !s.pixelShader;
  if (isFfpPs && debugFragmentModeEnabled_) {
    return reject(SubpassFusionDiagReason::RejectNoPs);
  }
  if (debug::forcePixelVFlip() || debug::forceTextureWhite() ||
      debug::forceFullscreenVertexShader() || debug::forceFragmentShaderColor()) {
    return reject(SubpassFusionDiagReason::RejectSurfaceIneligible);
  }
  if (s.viewport.x != 0u || s.viewport.y != 0u || s.viewport.width != rtWidth ||
      s.viewport.height != rtHeight) {
    return reject(SubpassFusionDiagReason::RejectViewport);
  }
  if (s.renderStates[RS_SRGB_WRITE_ENABLE] != 0u) {
    return reject(SubpassFusionDiagReason::RejectSrgb);
  }
  const bool isIndexed = (recordType == D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE ||
                          recordType == D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE_UP);
  const bool isUp = (recordType == D9C_COMMAND_RECORD_DRAW_PRIMITIVE_UP ||
                     recordType == D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE_UP);
  if (!isIndexed && recordType != D9C_COMMAND_RECORD_DRAW_PRIMITIVE_UP &&
      recordType != D9C_COMMAND_RECORD_DRAW_PRIMITIVE) {
    return reject(SubpassFusionDiagReason::RejectSurfaceIneligible);
  }

  auto adapter = cachedDrawAdapter_;
  if (!adapter.resolvePixelShader) {
    DirectQueryIssueAdapter qTmp{};
    DirectPresentDescAdapter pTmp{};
    queue_.copyDirectAdapters(adapter, qTmp, pTmp);
    cachedDrawAdapter_ = adapter;
  }

  const CachedShaderUsage* psUsagePtr = nullptr;
  ShaderRef psRef{};
  std::uint32_t genAfterPs = 0u;
  if (!isFfpPs) {
    if (!adapter.resolvePixelShader) return reject(SubpassFusionDiagReason::RejectNoPs);
    if (!adapter.resolvePixelShader(adapter.userdata, s.pixelShader, psRef)) {
      return reject(SubpassFusionDiagReason::RejectNoPs);
    }
    psUsagePtr = &resolveShaderUsage(psRef, false);
    genAfterPs = shaderUsageCache_.generation();
  }

  const CachedShaderUsage* vsUsagePtr = nullptr;
  bool hasResolvedVs = false;
  if (s.vertexShader) {
    if (!adapter.resolveVertexShader)
      return reject(SubpassFusionDiagReason::RejectVsNotPassthrough);
    ShaderRef vsRef{};
    if (!adapter.resolveVertexShader(adapter.userdata, s.vertexShader, vsRef)) {
      return reject(SubpassFusionDiagReason::RejectVsNotPassthrough);
    }
    vsUsagePtr = &resolveShaderUsage(vsRef, true);
    if (!isFfpPs && shaderUsageCache_.generation() != genAfterPs) {
      psUsagePtr = &resolveShaderUsage(psRef, false);
    }
    hasResolvedVs = true;
  }

  auto isEarlierWritten = [&](std::uint64_t owningId) noexcept -> bool {
    if (owningId == 0u) return false;
    for (std::uint64_t id : earlierWrittenOwningIds) {
      if (id == owningId) return true;
    }
    return false;
  };

  // Refuse if vertex stage samples any texture produced by an earlier subpass.
  if (hasResolvedVs) {
    const std::uint32_t vsSamp = vsUsagePtr->samplerMask >> kVertexTextureSampler0;
    for (std::uint32_t v = 0u; v < kMaxVertexTextureSamplers; ++v) {
      if ((vsSamp & (1u << v)) == 0u) continue;
      const core::Handle texH = s.textures[kVertexTextureSampler0 + v];
      if (texH && isEarlierWritten(resolveSampledTextureOwningId(texH))) {
        return reject(SubpassFusionDiagReason::RejectVsNotPassthrough);
      }
    }
  }

  struct RequiredTcInput {
    bool isTexcoord = false;
    bool isZW = false;
    std::int8_t tcIdx = -1;
    float scaleU = 1.0f;
    float biasU = 0.0f;
    float scaleV = 1.0f;
    float biasV = 0.0f;
  };
  std::array<RequiredTcInput, kMaxTileReadsPerSubpass> requiredInputs{};
  bool needsTexcoordGeometryProof = false;
  const std::span<const float> psConstF(&s.psConstF[0][0], s.psConstF.size() * 4u);

  auto validateTileSamplerResource = [&](std::uint32_t stage,
                                         std::uint64_t owningId) -> SubpassFusionDiagReason {
    if (s.samplerStates[stage][SAMP_SRGB_TEXTURE] != 0u) {
      return SubpassFusionDiagReason::RejectSrgb;
    }
    if (s.samplerStates[stage][SAMP_MIPMAP_LOD_BIAS] == kFourCcGet4) {
      return SubpassFusionDiagReason::RejectTexFormat;
    }
    const auto* texRec = findCachedTexture(s.textures[stage].value);
    if (!texRec || !texRec->texture) return SubpassFusionDiagReason::RejectTexFormat;
    if (texRec->desc.type != TextureType::TwoD || texRec->desc.width != rtWidth ||
        texRec->desc.height != rtHeight || texRec->desc.levels > 1u) {
      return SubpassFusionDiagReason::RejectTexFormat;
    }
    if ((texRec->desc.usage & core::UsageDepthStencil) != 0u) {
      return SubpassFusionDiagReason::RejectTexFormat;
    }
    if (texRec->desc.format == Format::X8R8G8B8 || texRec->desc.format == Format::X8B8G8R8) {
      return SubpassFusionDiagReason::RejectTexFormat;
    }
    for (std::uint8_t r = 0u; r < out.tileInputCount; ++r) {
      if (out.tileInputOwningIds[r] == owningId) {
        return SubpassFusionDiagReason::RejectPlannerOther;
      }
    }
    if (out.tileInputCount >= kMaxTileReadsPerSubpass) {
      return SubpassFusionDiagReason::RejectPlannerOther;
    }
    return SubpassFusionDiagReason::None;
  };

  if (isFfpPs) {
    const bool pointSprite = (s.renderStates[RS_POINT_SPRITE_ENABLE] != 0u);
    for (std::uint32_t stage = 0u; stage < kMaxTextureStages; ++stage) {
      const std::uint32_t colorOp = s.textureStageStates[stage][TSS_COLOR_OP];
      if (colorOp == static_cast<std::uint32_t>(TextureOp::Disable)) {
        break;
      }
      const core::Handle texH = s.textures[stage];
      if (!texH) continue;
      const std::uint64_t owningId = resolveSampledTextureOwningId(texH);
      if (!isEarlierWritten(owningId)) continue;

      const auto tcIdx =
          ffpStageTileInputTexcoordIndex(colorOp, s.textureStageStates[stage][TSS_TEXCOORD_INDEX],
                                         s.textureStageStates[stage][TSS_TEXTURE_TRANSFORM_FLAGS],
                                         pointSprite, hasResolvedVs, stage);
      if (!tcIdx.has_value()) {
        return reject(SubpassFusionDiagReason::RejectPsCoord);
      }
      if (const auto resErr = validateTileSamplerResource(stage, owningId);
          resErr != SubpassFusionDiagReason::None) {
        return reject(resErr);
      }
      const std::uint8_t slot = out.tileInputCount;
      requiredInputs[slot].isTexcoord = true;
      requiredInputs[slot].isZW = false;
      requiredInputs[slot].tcIdx = *tcIdx;
      requiredInputs[slot].scaleU = 1.0f;
      requiredInputs[slot].biasU = 0.0f;
      requiredInputs[slot].scaleV = 1.0f;
      requiredInputs[slot].biasV = 0.0f;
      needsTexcoordGeometryProof = true;
      out.tileInputSamplers[slot] = static_cast<std::uint8_t>(stage);
      out.tileInputOwningIds[slot] = owningId;
      ++out.tileInputCount;
    }
  } else {
    const std::uint32_t psSamp = psUsagePtr->samplerMask & 0xffffu;
    for (std::uint32_t stage = 0u; stage < kMaxFragmentSamplers; ++stage) {
      if ((psSamp & (1u << stage)) == 0u) continue;
      const core::Handle texH = s.textures[stage];
      if (!texH) continue;
      const std::uint64_t owningId = resolveSampledTextureOwningId(texH);
      if (!isEarlierWritten(owningId)) continue;

      // This sampler reads an earlier subpass RT -> MUST satisfy strict 1:1 tile-read proof.
      const auto& proof = psUsagePtr->psTileCoordProofs[stage];
      if (!proof.isValid()) return reject(SubpassFusionDiagReason::RejectPsCoord);
      if (const auto resErr = validateTileSamplerResource(stage, owningId);
          resErr != SubpassFusionDiagReason::None) {
        return reject(resErr);
      }
      const std::uint8_t slot = out.tileInputCount;
      if (proof.isVPos()) {
        const bool pointFilter = (s.samplerStates[stage][SAMP_MIN_FILTER] <= 1u &&
                                  s.samplerStates[stage][SAMP_MAG_FILTER] <= 1u);
        if (!evaluatePsVPosPixelAligned1To1(proof, psConstF, rtWidth, rtHeight, pointFilter)) {
          return reject(SubpassFusionDiagReason::RejectPsCoord);
        }
        requiredInputs[slot].isTexcoord = false;
      } else {
        float su = 1.0f, bu = 0.0f, sv = 1.0f, bv = 0.0f;
        if (!evaluatePsTexcoordAffine(proof, psConstF, su, bu, sv, bv)) {
          return reject(SubpassFusionDiagReason::RejectPsCoord);
        }
        requiredInputs[slot].isTexcoord = true;
        requiredInputs[slot].isZW = (proof.kind == PsSamplerTileCoordProof::Kind::TexcoordZW);
        requiredInputs[slot].tcIdx = static_cast<std::int8_t>(proof.tcIndex);
        requiredInputs[slot].scaleU = su;
        requiredInputs[slot].biasU = bu;
        requiredInputs[slot].scaleV = sv;
        requiredInputs[slot].biasV = bv;
        needsTexcoordGeometryProof = true;
      }
      out.tileInputSamplers[slot] = static_cast<std::uint8_t>(stage);
      out.tileInputOwningIds[slot] = owningId;
      ++out.tileInputCount;
    }
  }

  if (out.tileInputCount == 0u) return reject(SubpassFusionDiagReason::RejectSurfaceIneligible);

  // If EVERY fused tile input is proven 1:1 via screen-space VPOS (with full RT viewport),
  // every rasterized pixel (px, py) reads its own tile pixel regardless of VS or mesh geometry.
  if (!needsTexcoordGeometryProof) {
    out.eligible = true;
    out.rejectReason = SubpassFusionDiagReason::None;
    return out;
  }

  if (hasResolvedVs && !vsUsagePtr->vsIsDirectNdcPassThrough) {
    return reject(SubpassFusionDiagReason::RejectVsNotPassthrough);
  }

  const auto topology = static_cast<PrimitiveType>(drawHeader.primitiveType);
  std::uint32_t vertexCount = 0u;
  if (topology == PrimitiveType::TriangleList) {
    if (drawHeader.primitiveCount < 1u || drawHeader.primitiveCount > 2u) {
      return reject(SubpassFusionDiagReason::RejectPrimCount);
    }
    vertexCount = drawHeader.primitiveCount * 3u;
  } else if (topology == PrimitiveType::TriangleStrip) {
    if (drawHeader.primitiveCount < 1u || drawHeader.primitiveCount > 2u) {
      return reject(SubpassFusionDiagReason::RejectPrimCount);
    }
    vertexCount = drawHeader.primitiveCount + 2u;
  } else {
    return reject(SubpassFusionDiagReason::RejectPrimCount);
  }

  // Resolve readable buffer slice helper (snapshot first, then live UMA pool record).
  auto resolveReadableBuffer = [&](core::Handle h, std::uint64_t byteOffset,
                                   const std::byte*& outPtr, std::size_t& outSize) noexcept {
    outPtr = nullptr;
    outSize = 0u;
    if (!h) return;
    for (const auto& snap : bufferSnapshots) {
      if (snap.buffer == h && snap.contentsAddress != 0u && snap.size >= byteOffset) {
        outPtr =
            reinterpret_cast<const std::byte*>(static_cast<std::uintptr_t>(snap.contentsAddress)) +
            byteOffset;
        outSize = static_cast<std::size_t>(snap.size - byteOffset);
        return;
      }
    }
    const auto* bufRec = findCachedBuffer(h.value);
    if (bufRec && bufRec->contents != nullptr && bufRec->desc.size >= byteOffset) {
      outPtr = static_cast<const std::byte*>(bufRec->contents) + byteOffset;
      outSize = static_cast<std::size_t>(bufRec->desc.size - byteOffset);
    }
  };

  // Resolve stream-0 vertex bytes and optional index bytes for geometry 1:1 proof.
  const std::byte* vertexBytes = nullptr;
  std::size_t vertexByteSize = 0u;
  std::uint32_t stride = 0u;
  const std::byte* indexBytes = nullptr;
  std::size_t indexByteSize = 0u;
  bool indexIs32Bit = false;
  std::int32_t baseVertex = 0;
  std::uint32_t startIndex = 0u;

  if (isUp) {
    vertexBytes = upVertexBytes.data();
    vertexByteSize = upVertexBytes.size();
    stride = drawHeader.stride;
    if (isIndexed) {
      indexBytes = upIndexBytes.data();
      indexByteSize = upIndexBytes.size();
      indexIs32Bit = (drawHeader.indexFormat == 102u /* D3DFMT_INDEX32 */);
      baseVertex = 0;
      startIndex = 0u;
    }
  } else {
    const auto& st0 = s.streams[0];
    if (!st0.handle || st0.stride == 0u) {
      return reject(SubpassFusionDiagReason::RejectUnreadableBuffer);
    }
    stride = st0.stride;
    const std::uint64_t vbBase =
        isIndexed ? static_cast<std::uint64_t>(st0.offset)
                  : (static_cast<std::uint64_t>(st0.offset) +
                     static_cast<std::uint64_t>(drawHeader.startVertex) * stride);
    resolveReadableBuffer(st0.handle, vbBase, vertexBytes, vertexByteSize);
    if (isIndexed) {
      if (!s.indexBuffer || !adapter.resolveIndexType) {
        return reject(SubpassFusionDiagReason::RejectUnreadableBuffer);
      }
      IndexType idxType = IndexType::UInt16;
      if (!adapter.resolveIndexType(adapter.userdata, s.indexBuffer, idxType)) {
        return reject(SubpassFusionDiagReason::RejectUnreadableBuffer);
      }
      indexIs32Bit = (idxType == IndexType::UInt32);
      resolveReadableBuffer(s.indexBuffer, 0u, indexBytes, indexByteSize);
      baseVertex = drawHeader.baseVertex;
      startIndex = drawHeader.startIndex;
    }
  }
  if (!vertexBytes || stride == 0u || (isIndexed && !indexBytes)) {
    return reject(SubpassFusionDiagReason::RejectUnreadableBuffer);
  }

  // Resolve stream-0 Position / Texcoord byte offsets from VertexDecl or FVF.
  bool foundPos = false;
  bool posIsPretransformed = false;
  bool posHasW = false;
  std::uint32_t posOffset = 0u;
  std::array<std::int32_t, 8> uvOffsets{};
  std::array<std::uint8_t, 8> uvComps{};
  uvOffsets.fill(-1);

  if (s.vertexDeclaration && adapter.resolveVertexDecl) {
    VertexDeclSnapshot decl{};
    if (!adapter.resolveVertexDecl(adapter.userdata, s.vertexDeclaration, decl)) {
      return reject(SubpassFusionDiagReason::RejectVertexData);
    }
    for (std::uint32_t e = 0u; e < decl.elements.count && e < decl.elements.data.size(); ++e) {
      const auto& el = decl.elements.data[e];
      if (el.stream != 0u || el.method != 0u) continue;
      if (el.usage == ffp::kD3DDeclUsagePositionT && el.usageIndex == 0u && el.type == 3u) {
        foundPos = true;
        posIsPretransformed = true;
        posHasW = true;
        posOffset = el.offset;
      } else if (el.usage == ffp::kD3DDeclUsagePosition && el.usageIndex == 0u &&
                 (el.type == 2u || el.type == 3u)) {
        foundPos = true;
        posIsPretransformed = false;
        posHasW = (el.type == 3u);
        posOffset = el.offset;
      } else if (el.usage == ffp::kD3DDeclUsageTexcoord && el.usageIndex < 8u &&
                 (el.type == 1u || el.type == 2u || el.type == 3u)) {
        uvOffsets[el.usageIndex] = static_cast<std::int32_t>(el.offset);
        uvComps[el.usageIndex] = static_cast<std::uint8_t>(el.type + 1u);  // 1->2, 2->3, 3->4
      }
    }
  } else if (s.fvf != 0u) {
    // R-VERIF-30.1 (fvf_position_mask_distinguishes_xyzw_from_xyz): use exact
    // 0x400E mask so D3DFVF_XYZW (0x4002) is never misclassified as D3DFVF_XYZ.
    const auto posInfo = shaders::generated::lookupFvfPosition(s.fvf);
    if (!posInfo || (posInfo->kind != shaders::generated::FvfPositionKind::Xyz &&
                     posInfo->kind != shaders::generated::FvfPositionKind::XyzRhw &&
                     posInfo->kind != shaders::generated::FvfPositionKind::Xyzw)) {
      return reject(SubpassFusionDiagReason::RejectVertexData);
    }
    foundPos = true;
    posIsPretransformed = posInfo->pretransformed;
    posHasW = posInfo->hasW;
    posOffset = 0u;
    std::uint32_t off = posInfo->byteSize;
    if ((s.fvf & 0x0010u) != 0u) off += 12u;  // D3DFVF_NORMAL
    if ((s.fvf & 0x0020u) != 0u) off += 4u;   // D3DFVF_PSIZE
    if ((s.fvf & 0x0040u) != 0u) off += 4u;   // D3DFVF_DIFFUSE
    if ((s.fvf & 0x0080u) != 0u) off += 4u;   // D3DFVF_SPECULAR
    const std::uint32_t texCount = (s.fvf >> 8u) & 0xfu;
    for (std::uint32_t t = 0u; t < texCount && t < 8u; ++t) {
      const auto tcFmt = shaders::generated::lookupFvfTexcoordFormat(s.fvf, t);
      if (tcFmt.components >= 2u) {
        uvOffsets[t] = static_cast<std::int32_t>(off);
        uvComps[t] = tcFmt.components;
      }
      off += tcFmt.byteSize;
    }
  }

  if (!foundPos) return reject(SubpassFusionDiagReason::RejectVertexData);
  if (!s.vertexShader) {
    if (!posIsPretransformed) return reject(SubpassFusionDiagReason::RejectVertexData);
    for (std::uint8_t r = 0u; r < out.tileInputCount; ++r) {
      if (!requiredInputs[r].isTexcoord) continue;
      const std::int8_t tc = requiredInputs[r].tcIdx;
      const bool needZW = requiredInputs[r].isZW;
      if (tc < 0 || tc >= 8 || uvOffsets[tc] < 0 || (needZW && uvComps[tc] < 4u)) {
        return reject(SubpassFusionDiagReason::RejectVertexData);
      }
      const std::uint32_t uvOff = static_cast<std::uint32_t>(uvOffsets[tc]) + (needZW ? 8u : 0u);
      const bool aligned =
          isIndexed ? isIndexedPositionTQuadPixelAligned1To1(
                          vertexBytes, vertexByteSize, stride, baseVertex, indexBytes,
                          indexByteSize, indexIs32Bit, startIndex, vertexCount, posOffset, uvOff,
                          rtWidth, rtHeight, requiredInputs[r].scaleU, requiredInputs[r].biasU,
                          requiredInputs[r].scaleV, requiredInputs[r].biasV)
                    : isPositionTQuadPixelAligned1To1(
                          vertexBytes, vertexByteSize, stride, vertexCount, posOffset, uvOff,
                          rtWidth, rtHeight, requiredInputs[r].scaleU, requiredInputs[r].biasU,
                          requiredInputs[r].scaleV, requiredInputs[r].biasV);
      if (!aligned) {
        return reject(SubpassFusionDiagReason::RejectVertexData);
      }
    }
  } else {
    if (posIsPretransformed) return reject(SubpassFusionDiagReason::RejectVertexData);
    for (std::uint8_t r = 0u; r < out.tileInputCount; ++r) {
      if (!requiredInputs[r].isTexcoord) continue;
      const std::int8_t outTc = requiredInputs[r].tcIdx;
      const bool needZW = requiredInputs[r].isZW;
      if (outTc < 0 || outTc >= 8) return reject(SubpassFusionDiagReason::RejectVertexData);
      const std::int8_t inTc = vsUsagePtr->vsPassthroughTexcoord[outTc];
      if (inTc < 0 || inTc >= 8 || uvOffsets[inTc] < 0 || (needZW && uvComps[inTc] < 4u)) {
        return reject(SubpassFusionDiagReason::RejectVsNotPassthrough);
      }
      const std::uint32_t uvOff = static_cast<std::uint32_t>(uvOffsets[inTc]) + (needZW ? 8u : 0u);
      const bool aligned =
          isIndexed
              ? isIndexedNdcPassThroughQuadPixelAligned1To1(
                    vertexBytes, vertexByteSize, stride, baseVertex, indexBytes, indexByteSize,
                    indexIs32Bit, startIndex, vertexCount, posOffset, posHasW, uvOff, rtWidth,
                    rtHeight, requiredInputs[r].scaleU, requiredInputs[r].biasU,
                    requiredInputs[r].scaleV, requiredInputs[r].biasV)
              : isNdcPassThroughQuadPixelAligned1To1(
                    vertexBytes, vertexByteSize, stride, vertexCount, posOffset, posHasW, uvOff,
                    rtWidth, rtHeight, requiredInputs[r].scaleU, requiredInputs[r].biasU,
                    requiredInputs[r].scaleV, requiredInputs[r].biasV);
      if (!aligned) {
        return reject(SubpassFusionDiagReason::RejectVertexData);
      }
    }
  }

  out.eligible = true;
  out.rejectReason = SubpassFusionDiagReason::None;
  return out;
}

std::uint8_t MetalDirectBackendOps::computeFullscreenOpaqueOverwriteMask(
    const DirectEncodeState& s, std::uint32_t recordType,
    const D9CCommandChunkWireDrawHeader& drawHeader,
    std::span<const DirectWireBufferSnapshot> bufferSnapshots,
    std::span<const std::byte> upVertexBytes, std::span<const std::byte> upIndexBytes,
    const PendingClearState* pendingClear) {
  return computeFullscreenOpaqueOverwriteMaskImpl(s, recordType, drawHeader, bufferSnapshots,
                                                  upVertexBytes, upIndexBytes, pendingClear,
                                                  nullptr);
}

std::uint8_t MetalDirectBackendOps::computeFullscreenOpaqueOverwriteMaskWithWitness(
    const DirectEncodeState& s, std::uint32_t recordType,
    const D9CCommandChunkWireDrawHeader& drawHeader,
    std::span<const DirectWireBufferSnapshot> bufferSnapshots,
    std::span<const std::byte> upVertexBytes, std::span<const std::byte> upIndexBytes,
    const PendingClearState* pendingClear, TbdrFullscreenWitness* outWitness) {
  return computeFullscreenOpaqueOverwriteMaskImpl(s, recordType, drawHeader, bufferSnapshots,
                                                  upVertexBytes, upIndexBytes, pendingClear,
                                                  outWitness);
}

std::uint8_t MetalDirectBackendOps::computeFullscreenOpaqueOverwriteMaskImpl(
    const DirectEncodeState& s, std::uint32_t recordType,
    const D9CCommandChunkWireDrawHeader& drawHeader,
    std::span<const DirectWireBufferSnapshot> bufferSnapshots,
    std::span<const std::byte> upVertexBytes, std::span<const std::byte> upIndexBytes,
    const PendingClearState* pendingClear, TbdrFullscreenWitness* outWitness) {
  if (outWitness) *outWitness = {};
  if (passLoweringMode_ != PassLoweringMode::Tbdr) return 0u;
  // Fast O(1) render-state rejection delegated to Lean-extracted SSOT kernel.
  // Alpha blend blocks Color overwrite (bits 0..3) but NOT Depth overwrite (bit 4).
  const std::uint32_t cullMode = s.renderStates[RS_CULL_MODE];
  const bool stateEligible = generated::tbdrDrawFullscreenStateEligible(
      s.renderStates[RS_ALPHA_TEST_ENABLE], s.renderStates[RS_ALPHA_FUNC],
      s.renderStates[RS_STENCIL_ENABLE], s.renderStates[RS_STENCIL_FUNC],
      s.renderStates[RS_TWO_SIDED_STENCIL_MODE], s.renderStates[RS_STENCIL_CCW_FUNC], cullMode,
      s.renderStates[RS_CLIP_PLANE_ENABLE], s.renderStates[RS_FILL_MODE],
      s.renderStates[RS_Z_ENABLE], s.renderStates[RS_Z_FUNC]);
  if (!stateEligible) {
    return 0u;
  }

  // Wire primitiveType is 1-based D3DPRIMITIVETYPE (4=TRIANGLELIST, 5=TRIANGLESTRIP).
  const bool isTriList = (drawHeader.primitiveType == 4u /* D3DPT_TRIANGLELIST */);
  const bool isStrip = (drawHeader.primitiveType == 5u /* D3DPT_TRIANGLESTRIP */);
  if ((!isTriList && !isStrip) || drawHeader.primitiveCount == 0u ||
      drawHeader.primitiveCount > 2u || (isStrip && drawHeader.primitiveCount != 2u)) {
    return 0u;
  }
  const std::uint32_t vertexCount =
      isStrip ? (drawHeader.primitiveCount + 2u) : (drawHeader.primitiveCount * 3u);

  const bool isIndexed = (recordType == D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE ||
                          recordType == D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE_UP);
  const bool isUp = (recordType == D9C_COMMAND_RECORD_DRAW_PRIMITIVE_UP ||
                     recordType == D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE_UP);
  if (!isIndexed && recordType != D9C_COMMAND_RECORD_DRAW_PRIMITIVE_UP &&
      recordType != D9C_COMMAND_RECORD_DRAW_PRIMITIVE) {
    return 0u;
  }

  // Determine common RT dimensions & candidate RT/Depth mask (bits 0..3 = RT0..3, bit 4 = Depth).
  const bool alphaBlendOff = blendIsOpaqueOverwrite(
      s.renderStates[RS_ALPHABLEND_ENABLE], s.renderStates[RS_SRC_BLEND],
      s.renderStates[RS_DEST_BLEND], s.renderStates[RS_BLEND_OP],
      s.renderStates[RS_SEPARATE_ALPHA_BLEND_ENABLE], s.renderStates[RS_SRC_BLEND_ALPHA],
      s.renderStates[RS_DEST_BLEND_ALPHA], s.renderStates[RS_BLEND_OP_ALPHA]);
  std::uint32_t rtW = 0u, rtH = 0u;
  std::uint8_t eligibleRtMask = 0u;
  for (std::uint8_t i = 0u; i < 4u; ++i) {
    const core::Handle rtHdl = s.renderTargets[i];
    if (!rtHdl) continue;
    const auto* surf = findCachedSurface(rtHdl.value);
    if (!surf || !surf->texture || surf->desc.depthStencil) continue;
    if (rtW == 0u) {
      rtW = surf->desc.width;
      rtH = surf->desc.height;
    } else if (surf->desc.width != rtW || surf->desc.height != rtH) {
      return 0u;
    }
    const bool alreadyCleared = pendingClear && (pendingClear->aspects & 1u) != 0u &&
                                pendingClear->renderTargets[i] == rtHdl;
    if (alreadyCleared) continue;
    eligibleRtMask |= static_cast<std::uint8_t>(1u << i);
  }
  bool hasDepthSurface = false;
  bool depthCandidate = false;
  if (s.depthStencil) {
    const auto* dsSurf = findCachedSurface(s.depthStencil.value);
    if (dsSurf && dsSurf->texture && dsSurf->desc.depthStencil &&
        convert::formatHasDepthAspect(dsSurf->desc.format)) {
      hasDepthSurface = true;
      const bool writesDepthAlways = generated::tbdrDrawFullscreenDepthEligible(
          stateEligible, true, s.renderStates[RS_Z_ENABLE], s.renderStates[RS_Z_WRITE_ENABLE],
          s.renderStates[RS_Z_FUNC]);
      if (writesDepthAlways) {
        const bool dsAlreadyCleared = pendingClear && (pendingClear->aspects & 2u) != 0u &&
                                      pendingClear->depthStencil == s.depthStencil;
        if (!dsAlreadyCleared) {
          if (rtW == 0u) {
            rtW = dsSurf->desc.width;
            rtH = dsSurf->desc.height;
            depthCandidate = true;
          } else if (dsSurf->desc.width == rtW && dsSurf->desc.height == rtH) {
            // Only mark depthLoadDontCare when DS matches the render area exactly
            // (never for an oversized depth buffer attached to a smaller RT).
            depthCandidate = true;
          }
        }
      }
    }
  }
  std::uint8_t candidateMask = static_cast<std::uint8_t>(
      generated::tbdrDrawFullscreenColorMask(
          stateEligible, alphaBlendOff, eligibleRtMask, s.renderStates[RS_COLOR_WRITE_ENABLE],
          s.renderStates[RS_COLOR_WRITE_ENABLE1], s.renderStates[RS_COLOR_WRITE_ENABLE2],
          s.renderStates[RS_COLOR_WRITE_ENABLE3], 0xfu) |
      (depthCandidate ? 0x10u : 0u));
  if (candidateMask == 0u || rtW == 0u || rtH == 0u) return 0u;

  // Viewport & scissor must cover the full RT.
  if (s.viewport.x != 0u || s.viewport.y != 0u || s.viewport.width < rtW ||
      s.viewport.height < rtH) {
    return 0u;
  }
  if (s.renderStates[RS_SCISSOR_TEST_ENABLE] != 0u) {
    if (s.scissorRect.left > 0 || s.scissorRect.top > 0 ||
        s.scissorRect.right < static_cast<std::int32_t>(rtW) ||
        s.scissorRect.bottom < static_cast<std::int32_t>(rtH)) {
      return 0u;
    }
  }

  auto adapter = cachedDrawAdapter_;
  if (!adapter.resolvePixelShader) {
    DirectQueryIssueAdapter qTmp{};
    DirectPresentDescAdapter pTmp{};
    queue_.copyDirectAdapters(adapter, qTmp, pTmp);
    cachedDrawAdapter_ = adapter;
  }

  // Pixel shader proof: must not discard (`texkill`), and only RTs unconditionally
  // written with full `xyzw` mask qualify. Depth overwrite (bit 4) is preserved
  // whenever `!psUsesDiscard` since fixed-function or oDepth unconditionally writes
  // depth for every rasterized pixel when ZWRITEENABLE=TRUE and ZFUNC=ALWAYS.
  bool psUsesDiscard = false;
  std::uint8_t psWrittenMask = 0x01u;
  if (s.pixelShader) {
    if (!adapter.resolvePixelShader) return 0u;
    ShaderRef psRef{};
    if (!adapter.resolvePixelShader(adapter.userdata, s.pixelShader, psRef)) return 0u;
    const CachedShaderUsage& psUsage = resolveShaderUsage(psRef, false);
    psUsesDiscard = psUsage.psUsesDiscard;
    if (psUsesDiscard) return 0u;
    psWrittenMask = psUsage.psWrittenColorMask;
  }
  candidateMask = static_cast<std::uint8_t>(
      generated::tbdrDrawFullscreenColorMask(
          stateEligible, alphaBlendOff, eligibleRtMask, s.renderStates[RS_COLOR_WRITE_ENABLE],
          s.renderStates[RS_COLOR_WRITE_ENABLE1], s.renderStates[RS_COLOR_WRITE_ENABLE2],
          s.renderStates[RS_COLOR_WRITE_ENABLE3], psWrittenMask) |
      (depthCandidate ? 0x10u : 0u));
  if (candidateMask == 0u) return 0u;

  // Vertex shader proof: either pre-transformed POSITIONT (`!s.vertexShader`) OR
  // direct unmodified NDC passthrough VS.
  if (s.vertexShader) {
    if (!adapter.resolveVertexShader) return 0u;
    ShaderRef vsRef{};
    if (!adapter.resolveVertexShader(adapter.userdata, s.vertexShader, vsRef)) return 0u;
    const CachedShaderUsage& vsUsage = resolveShaderUsage(vsRef, true);
    if (!vsUsage.vsIsDirectNdcPassThrough) return 0u;
  }

  // Resolve readable vertex/index bytes.
  auto resolveReadableBuffer = [&](core::Handle h, std::uint64_t byteOffset,
                                   const std::byte*& outPtr, std::size_t& outSize) noexcept {
    outPtr = nullptr;
    outSize = 0u;
    if (!h) return;
    for (const auto& snap : bufferSnapshots) {
      if (snap.buffer == h && snap.contentsAddress != 0u && snap.size >= byteOffset) {
        outPtr =
            reinterpret_cast<const std::byte*>(static_cast<std::uintptr_t>(snap.contentsAddress)) +
            byteOffset;
        outSize = static_cast<std::size_t>(snap.size - byteOffset);
        return;
      }
    }
    const auto* bufRec = findCachedBuffer(h.value);
    if (bufRec && bufRec->contents != nullptr && bufRec->desc.size >= byteOffset) {
      outPtr = static_cast<const std::byte*>(bufRec->contents) + byteOffset;
      outSize = static_cast<std::size_t>(bufRec->desc.size - byteOffset);
    }
  };

  const std::byte* vertexBytes = nullptr;
  std::size_t vertexByteSize = 0u;
  std::uint32_t stride = 0u;
  const std::byte* indexBytes = nullptr;
  std::size_t indexByteSize = 0u;
  bool indexIs32Bit = false;
  std::int32_t baseVertex = 0;
  std::uint32_t startIndex = 0u;

  if (isUp) {
    vertexBytes = upVertexBytes.data();
    vertexByteSize = upVertexBytes.size();
    stride = drawHeader.stride;
    if (isIndexed) {
      indexBytes = upIndexBytes.data();
      indexByteSize = upIndexBytes.size();
      indexIs32Bit = (drawHeader.indexFormat == 102u /* D3DFMT_INDEX32 */);
    }
  } else {
    const auto& stream0 = s.streams[0];
    if (!stream0.handle || stream0.stride == 0u) return 0u;
    if (stream0.frequency != 0u && stream0.frequency != 1u) return 0u;
    stride = stream0.stride;
    if (isIndexed) {
      if (!s.indexBuffer || !adapter.resolveIndexType) return 0u;
      IndexType idxType = IndexType::UInt16;
      if (!adapter.resolveIndexType(adapter.userdata, s.indexBuffer, idxType)) return 0u;
      indexIs32Bit = (idxType == IndexType::UInt32);
      resolveReadableBuffer(s.indexBuffer, 0u, indexBytes, indexByteSize);
      resolveReadableBuffer(stream0.handle, stream0.offset, vertexBytes, vertexByteSize);
      baseVertex = drawHeader.baseVertex;
      startIndex = drawHeader.startIndex;
    } else {
      const std::uint64_t startByte = static_cast<std::uint64_t>(stream0.offset) +
                                      static_cast<std::uint64_t>(drawHeader.startVertex) * stride;
      resolveReadableBuffer(stream0.handle, startByte, vertexBytes, vertexByteSize);
    }
  }
  if (!vertexBytes || stride < 12u || (isIndexed && !indexBytes)) return 0u;

  // Locate POSITION / POSITIONT element on stream 0.
  bool foundPos = false;
  bool posIsPretransformed = false;
  bool posHasW = false;
  std::uint32_t posOffset = 0u;
  if (s.vertexDeclaration) {
    if (!adapter.resolveVertexDecl) return 0u;
    VertexDeclSnapshot decl{};
    if (!adapter.resolveVertexDecl(adapter.userdata, s.vertexDeclaration, decl)) return 0u;
    for (std::uint32_t e = 0u; e < decl.elements.count && e < decl.elements.data.size(); ++e) {
      const auto& el = decl.elements.data[e];
      if (el.stream != 0u || el.method != 0u) continue;
      if (el.usage == ffp::kD3DDeclUsagePositionT && el.usageIndex == 0u && el.type == 3u) {
        foundPos = true;
        posIsPretransformed = true;
        posHasW = true;
        posOffset = el.offset;
        break;
      }
      if (el.usage == ffp::kD3DDeclUsagePosition && el.usageIndex == 0u &&
          (el.type == 2u || el.type == 3u)) {
        foundPos = true;
        posIsPretransformed = false;
        posHasW = (el.type == 3u);
        posOffset = el.offset;
        break;
      }
    }
  } else if (s.fvf != 0u) {
    if (const auto posInfo = shaders::generated::lookupFvfPosition(s.fvf);
        posInfo && (posInfo->kind == shaders::generated::FvfPositionKind::Xyz ||
                    posInfo->kind == shaders::generated::FvfPositionKind::XyzRhw ||
                    posInfo->kind == shaders::generated::FvfPositionKind::Xyzw)) {
      foundPos = true;
      posIsPretransformed = posInfo->pretransformed;
      posHasW = posInfo->hasW;
      posOffset = 0u;
    }
  }
  if (!foundPos) return 0u;
  if (!s.vertexShader && !posIsPretransformed) return 0u;
  if (s.vertexShader && posIsPretransformed) return 0u;
  const std::uint32_t posBytes = posHasW ? 16u : 12u;
  if (stride < posOffset + posBytes) return 0u;

  // Extract 2D pixel coordinates for the 3..6 vertices and verify convex fullscreen coverage.
  std::array<std::array<float, 2>, 6> pts{};
  const std::size_t idxElemSize = indexIs32Bit ? 4u : 2u;
  if (isIndexed) {
    const std::uint64_t endIdx =
        static_cast<std::uint64_t>(startIndex) + static_cast<std::uint64_t>(vertexCount);
    if (endIdx * idxElemSize > indexByteSize) return 0u;
  } else if (static_cast<std::uint64_t>(vertexCount) * stride > vertexByteSize) {
    return 0u;
  }

  for (std::uint32_t k = 0u; k < vertexCount; ++k) {
    std::int64_t vertIdx = static_cast<std::int64_t>(k);
    if (isIndexed) {
      const std::byte* idxPtr =
          indexBytes + (static_cast<std::size_t>(startIndex) + k) * idxElemSize;
      std::uint32_t rawIdx = 0u;
      if (indexIs32Bit) {
        std::memcpy(&rawIdx, idxPtr, 4u);
      } else {
        std::uint16_t raw16 = 0u;
        std::memcpy(&raw16, idxPtr, 2u);
        rawIdx = raw16;
      }
      vertIdx = static_cast<std::int64_t>(baseVertex) + static_cast<std::int64_t>(rawIdx);
      if (vertIdx < 0) return 0u;
    }
    const std::uint64_t vertOff = static_cast<std::uint64_t>(vertIdx) * stride;
    if (vertOff + stride > vertexByteSize) return 0u;
    float pos[4]{0.0f, 0.0f, 0.0f, 1.0f};
    std::memcpy(pos, vertexBytes + vertOff + posOffset, posBytes);
    if (!std::isfinite(pos[0]) || !std::isfinite(pos[1]) || !std::isfinite(pos[2]) ||
        !std::isfinite(pos[3])) {
      return 0u;
    }
    if (pos[2] < 0.0f || pos[2] > 1.0f) return 0u;  // Guard against near/far clip plane clipping!
    if (posIsPretransformed) {
      if (pos[3] <= 1.0e-6f) return 0u;
      pts[k] = {pos[0] + 0.5f, pos[1] + 0.5f};
    } else {
      if (std::fabs(pos[3] - 1.0f) > 1.0e-5f) return 0u;
      pts[k] = {(pos[0] * 0.5f + 0.5f) * static_cast<float>(rtW) + 0.5f,
                (-pos[1] * 0.5f + 0.5f) * static_cast<float>(rtH) - 0.5f};
    }
  }

  if (!isFullscreenRectCoveredByPixels(
          std::span<const std::array<float, 2>>(pts.data(), vertexCount), isStrip, rtW, rtH,
          cullMode)) {
    return 0u;
  }
  if (outWitness) {
    TbdrFullscreenWitness w{};
    w.alphaTestEnable = s.renderStates[RS_ALPHA_TEST_ENABLE];
    w.alphaFunc = s.renderStates[RS_ALPHA_FUNC];
    w.stencilEnable = s.renderStates[RS_STENCIL_ENABLE];
    w.stencilFunc = s.renderStates[RS_STENCIL_FUNC];
    w.twoSided = s.renderStates[RS_TWO_SIDED_STENCIL_MODE];
    w.stencilCcwFunc = s.renderStates[RS_STENCIL_CCW_FUNC];
    w.clipPlaneEnable = s.renderStates[RS_CLIP_PLANE_ENABLE];
    w.fillMode = s.renderStates[RS_FILL_MODE];
    w.cullMode = cullMode;
    w.zEnable = s.renderStates[RS_Z_ENABLE];
    w.zWriteEnable = s.renderStates[RS_Z_WRITE_ENABLE];
    w.zFunc = s.renderStates[RS_Z_FUNC];
    w.blendEnable = s.renderStates[RS_ALPHABLEND_ENABLE];
    w.srcBlend = s.renderStates[RS_SRC_BLEND];
    w.dstBlend = s.renderStates[RS_DEST_BLEND];
    w.blendOp = s.renderStates[RS_BLEND_OP];
    w.sepAlpha = s.renderStates[RS_SEPARATE_ALPHA_BLEND_ENABLE];
    w.srcBlendAlpha = s.renderStates[RS_SRC_BLEND_ALPHA];
    w.dstBlendAlpha = s.renderStates[RS_DEST_BLEND_ALPHA];
    w.blendOpAlpha = s.renderStates[RS_BLEND_OP_ALPHA];
    w.cwe = {s.renderStates[RS_COLOR_WRITE_ENABLE], s.renderStates[RS_COLOR_WRITE_ENABLE1],
             s.renderStates[RS_COLOR_WRITE_ENABLE2], s.renderStates[RS_COLOR_WRITE_ENABLE3]};
    w.psUsesDiscard = psUsesDiscard;
    w.psWrittenMask = psWrittenMask;
    w.vsPassThroughOrPosT = true;
    w.hasDepth = hasDepthSurface;
    w.rtW = rtW;
    w.rtH = rtH;
    w.vpX = s.viewport.x;
    w.vpY = s.viewport.y;
    w.vpW = s.viewport.width;
    w.vpH = s.viewport.height;
    w.scEnable = s.renderStates[RS_SCISSOR_TEST_ENABLE];
    w.scLeft = s.scissorRect.left;
    w.scTop = s.scissorRect.top;
    w.scRight = s.scissorRect.right;
    w.scBottom = s.scissorRect.bottom;
    w.isStrip = isStrip;
    if (populateTbdrWitnessPts(w, std::span<const std::array<float, 2>>(pts.data(), vertexCount))) {
      w.valid = true;
      *outWitness = w;
    }
  }
  return candidateMask;
}

void MetalDirectBackendOps::prefetchLookaheadShaders(
    std::span<const std::byte> currentSlab, std::span<const DirectWireHandleRef> currentHandles,
    std::uint32_t currentRecordCount, const DirectEncodeState& currentState,
    std::span<const ChunkLookaheadView> lookaheadChunks) {
  if (!cachedDrawAdapter_.resolveVertexShader || !cachedDrawAdapter_.resolvePixelShader) {
    return;
  }
  if (prefetchedShaderHandles_.size() > 4096u) {
    prefetchedShaderHandles_.clear();
    prefetchedShaderL0_.fill(0ull);
  }
  if (prefetchedPsoKeys_.size() > 4096u) {
    prefetchedPsoKeys_.clear();
  }

  // Steady-state O(handles) skip: when every shader handle in the current chunk
  // and queued lookahead chunks is already warm in `prefetchedShaderHandles_`,
  // avoid re-parsing up to 32*(1+L) chunk records on every chunk replay.
  auto hasUnseenShaderHandle = [&](std::span<const DirectWireHandleRef> handles) -> bool {
    for (const auto& h : handles) {
      if (h.kind == D9C_CHUNK_HANDLE_KIND_SHADER && h.handle) {
        const u64 hv = h.handle.value;
        if (prefetchedShaderL0_[hv & 255u] == hv) continue;
        const u64 vsTag = hv << 1u;
        const u64 psTag = vsTag | 1ull;
        if (!prefetchedShaderHandles_.contains(vsTag) &&
            !prefetchedShaderHandles_.contains(psTag)) {
          return true;
        }
        prefetchedShaderL0_[hv & 255u] = hv;
      }
    }
    return false;
  };
  bool anyUnseenShader = hasUnseenShaderHandle(currentHandles);
  for (std::size_t idx = 0u; !anyUnseenShader && idx < lookaheadChunks.size(); ++idx) {
    anyUnseenShader = hasUnseenShaderHandle(lookaheadChunks[idx].handles);
  }
  if (!anyUnseenShader) {
    return;
  }

  constexpr u32 kMaxNewShadersPerChunk = 8u;
  constexpr u32 kMaxPrefetchedPsosPerChunk = 4u;
  constexpr u32 kMaxRecordsPerChunk = 32u;
  u32 newShadersResolved = 0u;
  u32 prefetchedPsos = 0u;

  auto& pool = queue_.pool();
  auto& cache = queue_.pipelineCache();

  auto scanChunkForPrefetch = [&](std::span<const std::byte> slab,
                                  std::span<const DirectWireHandleRef> handles, u32 recordCount,
                                  bool allowSpeculativePso) {
    if (slab.size() < sizeof(D9CCommandChunkWireHeader) || recordCount == 0u) {
      return;
    }
    D9CCommandChunkWireHeader header{};
    std::memcpy(&header, slab.data(), sizeof(header));
    const u32 limit = std::min(recordCount, std::min(header.recordCount, kMaxRecordsPerChunk));

    bool canBuildPso = allowSpeculativePso && renderPassOpen_ &&
                       currentState.vertexDeclaration == cachedDeclHandle_;
    Handle specVs = currentState.vertexShader;
    Handle specPs = currentState.pixelShader;

    for (u32 recIdx = 0u; recIdx < limit; ++recIdx) {
      if (newShadersResolved >= kMaxNewShadersPerChunk && !canBuildPso) {
        return;
      }
      const std::size_t recOff =
          static_cast<std::size_t>(header.recordTableOffset) +
          static_cast<std::size_t>(recIdx) * sizeof(D9CCommandChunkWireRecordHeader);
      if (recOff + sizeof(D9CCommandChunkWireRecordHeader) > slab.size()) {
        return;
      }
      D9CCommandChunkWireRecordHeader rec{};
      std::memcpy(&rec, slab.data() + recOff, sizeof(rec));
      const std::size_t payOff =
          static_cast<std::size_t>(header.payloadArenaOffset) + rec.payloadOffset;
      if (payOff > slab.size() || rec.payloadSize > slab.size() - payOff) {
        return;
      }
      const auto kind = classifyDirectWireOpcode(rec.type);
      if (kind != DirectWireOpcodeClass::ApplyState && kind != DirectWireOpcodeClass::Draw) {
        if (kind != DirectWireOpcodeClass::ConstantUpload &&
            kind != DirectWireOpcodeClass::UploadCommit) {
          canBuildPso = false;
        }
        continue;
      }
      const std::span<const std::byte> payload(slab.data() + payOff, rec.payloadSize);
      if (payload.size() < sizeof(D9CCommandChunkWireDrawHeader)) {
        return;
      }
      D9CCommandChunkWireDrawHeader drawHdr{};
      std::memcpy(&drawHdr, payload.data(), sizeof(drawHdr));
      const std::uint64_t tableEnd =
          static_cast<std::uint64_t>(drawHdr.sectionTableOffset) +
          static_cast<std::uint64_t>(drawHdr.sectionCount) * sizeof(D9CCommandChunkWireSectionDesc);
      if (drawHdr.reserved0 || drawHdr.sectionCount > D9C_COMMAND_CHUNK_SECTION_COUNT ||
          drawHdr.sectionTableOffset < sizeof(drawHdr) || (drawHdr.sectionTableOffset % 4u) != 0u ||
          tableEnd > payload.size() || drawHdr.sectionPayloadOffset < tableEnd ||
          drawHdr.sectionPayloadOffset > payload.size()) {
        return;
      }

      bool shaderChangedThisRecord = false;
      for (u32 sec = 0u; sec < drawHdr.sectionCount; ++sec) {
        const std::size_t descOff =
            static_cast<std::size_t>(drawHdr.sectionTableOffset) +
            static_cast<std::size_t>(sec) * sizeof(D9CCommandChunkWireSectionDesc);
        D9CCommandChunkWireSectionDesc desc{};
        std::memcpy(&desc, payload.data() + descOff, sizeof(desc));
        if (desc.payloadOffset < drawHdr.sectionPayloadOffset ||
            desc.payloadOffset > payload.size() ||
            desc.byteSize > payload.size() - desc.payloadOffset) {
          return;
        }
        // Any RT/DS/RS/texture/stream/vertex-input/UP mutation stops speculative
        // PSO guessing for later records while still decoding cold shader IR.
        if (desc.kind == 1u || desc.kind == 2u || desc.kind == 3u || desc.kind == 5u ||
            desc.kind == 7u || desc.kind == 8u || desc.kind == 12u || desc.kind == 13u ||
            desc.kind == 14u || desc.kind == 24u || desc.kind == 25u) {
          canBuildPso = false;
        }
        if (desc.kind != 4u) {
          continue;
        }
        const std::size_t count = desc.byteSize / sizeof(D9CCommandChunkWireShaderBinding);
        for (std::size_t b = 0u; b < count; ++b) {
          D9CCommandChunkWireShaderBinding binding{};
          std::memcpy(
              &binding,
              payload.data() + desc.payloadOffset + b * sizeof(D9CCommandChunkWireShaderBinding),
              sizeof(binding));
          Handle h{};
          if (binding.valid && binding.handleIndex != D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX &&
              binding.handleIndex < handles.size()) {
            h = handles[binding.handleIndex].handle;
          }
          if (binding.stage == 0u) {
            specVs = h;
            shaderChangedThisRecord = true;
          } else if (binding.stage == 1u) {
            specPs = h;
            shaderChangedThisRecord = true;
          }
          if (!h) continue;
          const u64 tagged = (h.value << 1u) | (binding.stage == 0u ? 0ull : 1ull);
          if (newShadersResolved < kMaxNewShadersPerChunk &&
              prefetchedShaderHandles_.insert(tagged)) {
            prefetchedShaderL0_[h.value & 255u] = h.value;
            ShaderRef ref;
            const bool isVs = (binding.stage == 0u);
            const bool ok =
                isVs ? cachedDrawAdapter_.resolveVertexShader(cachedDrawAdapter_.userdata, h, ref)
                     : cachedDrawAdapter_.resolvePixelShader(cachedDrawAdapter_.userdata, h, ref);
            if (ok) {
              (void)resolveShaderUsage(ref, isVs);
              ++newShadersResolved;
            }
          }
        }
      }

      if (canBuildPso && shaderChangedThisRecord && specVs && specPs &&
          prefetchedPsos < kMaxPrefetchedPsosPerChunk && drawHdr.primitiveCount != 0u &&
          kind == DirectWireOpcodeClass::Draw && (drawHdr.flags & 1u) == 0u) {
        ShaderRef vsRef, psRef;
        if (!cachedDrawAdapter_.resolveVertexShader(cachedDrawAdapter_.userdata, specVs, vsRef) ||
            !cachedDrawAdapter_.resolvePixelShader(cachedDrawAdapter_.userdata, specPs, psRef)) {
          continue;
        }
        const CachedShaderUsage* vsUsagePtr = &resolveShaderUsage(vsRef, true);
        const std::uint32_t genAfterVs = shaderUsageCache_.generation();
        const CachedShaderUsage* psUsagePtr = &resolveShaderUsage(psRef, false);
        if (shaderUsageCache_.generation() != genAfterVs) {
          vsUsagePtr = &resolveShaderUsage(vsRef, true);
        }
        shaders::VertexDescriptorSpec prefetchStageInSpec{};
        bool prefetchUseStageIn = false;
        if (!debug::forceFullscreenVertexShader()) {
          shaders::VertexStreamRuntimeFacts pfFacts{};
          pfFacts.nonNullMask = 0u;
          pfFacts.validOffsetMask = 0xffffu;
          for (unsigned i = 0; i < kMaxStreams; ++i) {
            pfFacts.strides[i] = currentState.streams[i].stride;
            pfFacts.frequencies[i] = currentState.streams[i].frequency;
            if (currentState.streams[i].handle) pfFacts.nonNullMask |= (1u << i);
          }
          std::optional<shaders::VertexDescriptorSpec> prefetchStageInOpt;
          std::optional<ffp::FixedFunctionVertexLayout> prefetchFfpLayout;
          if (vsRef.isBytecode()) {
            prefetchStageInOpt = shaders::buildProgrammableVertexDescriptorSpec(
                cachedDeclSnapshot_, vsUsagePtr->vertexInputs, pfFacts, false, 0);
          } else {
            VertexDeclSnapshot ffpDecl = cachedDeclSnapshot_;
            for (unsigned i = 0; i < kMaxStreams; ++i) {
              ffpDecl.streams[i].stride = currentState.streams[i].stride;
            }
            prefetchFfpLayout = ffp::decodeFixedFunctionVertexLayout(ffpDecl);
            if (prefetchFfpLayout) {
              if (pfFacts.strides[0] == 0u) pfFacts.strides[0] = prefetchFfpLayout->stride;
              prefetchStageInOpt = ffp::buildFfpVertexDescriptorSpec(*prefetchFfpLayout, pfFacts);
            }
          }
          if (prefetchStageInOpt) {
            prefetchStageInSpec = *prefetchStageInOpt;
            prefetchUseStageIn = true;
            prefetchStageInSpec.enableDynamicStrides();
          }
        }
        // Match live draw declHash canonicalization: StageIn zeroes stream
        // strides in declHash because dynamic vertex strides decouple PSOs.
        u64 declHash = 0u;
        if (vsRef.isBytecode()) {
          VertexDeclSnapshot pfDecl = cachedDeclSnapshot_;
          for (unsigned i = 0; i < kMaxStreams; ++i) {
            pfDecl.streams[i].stride = prefetchUseStageIn ? 0u : currentState.streams[i].stride;
          }
          declHash = ffp::hashVertexDeclaration(pfDecl);
        } else {
          VertexDeclSnapshot pfDecl = cachedDeclSnapshot_;
          for (unsigned i = 0; i < kMaxStreams; ++i) {
            pfDecl.streams[i].stride = currentState.streams[i].stride;
          }
          const auto fixedLayout = ffp::decodeFixedFunctionVertexLayout(pfDecl);
          declHash = fixedLayout ? (prefetchUseStageIn
                                        ? ffp::hashFixedFunctionLayoutForStageIn(*fixedLayout)
                                        : fixedLayout->hash)
                                 : ffp::hashVertexDeclaration(pfDecl);
        }
        const auto clipMask = currentState.renderStates[RS_CLIPPING]
                                  ? currentState.renderStates[RS_CLIP_PLANE_ENABLE]
                                  : 0u;
        std::array<u32, 4> formats{
            std::to_underlying(activeColorFormat(0)), std::to_underlying(activeColorFormat(1)),
            std::to_underlying(activeColorFormat(2)), std::to_underlying(activeColorFormat(3))};
        pipeline::DirectShaderVariantKeyInput keyInput{};
        keyInput.renderStates = currentState.renderStates;
        keyInput.samplerStates = &currentState.samplerStates;
        keyInput.boundTexShapes = &boundTexShapes_;
        keyInput.nonNullTextureMask = currentState.nonNullTextureMask;
        keyInput.vertexShader = vsRef;
        keyInput.pixelShader = psRef;
        keyInput.declLayoutHash = declHash;
        keyInput.fvf = cachedDeclSnapshot_.fvf;
        keyInput.clipPlaneMask = clipMask;
        // Metal 4 MTL4RenderPipelineDescriptor decouples depth/stencil pixel
        // formats from PSOs, collapsing depth/stencil format PSO duplicates.
        keyInput.depthFormat = 0u;
        keyInput.stencilFormat = 0u;
        keyInput.sampleCount = activeSampleCount();
        keyInput.colorFormats = formats;
        keyInput.useStageInVertexFetch = prefetchUseStageIn;
        keyInput.vertexDescriptorHash = prefetchUseStageIn ? prefetchStageInSpec.hash() : 0ull;
        keyInput.psUsedSamplerMask = psUsagePtr->samplerMask & 0xffffu;
        {
          bool usesTypes = true;
          if (const auto* bc = psRef.bytecode(); bc && bc->bytes.size() >= 4u) {
            std::uint32_t ver = 0u;
            std::memcpy(&ver, bc->bytes.data(), sizeof(ver));
            usesTypes = (ver & 0xffffu) < 0x0200u;
          }
          keyInput.psUsesTextureTypes = usesTypes;
        }
        keyInput.airBackendOverride = airBackendEnabled_;
        auto key = pipeline::makeDirectShaderVariantKey(keyInput);
        const bool isPointPrim = (drawHdr.primitiveType == 1u);
        shaders::VSOutLayout resolvedVsOut = shaders::fullVSOutLayout();
        if (shouldTrimVsOut(vsRef.hash, psRef.hash) && psUsagePtr->hasPsLiveness) {
          resolvedVsOut = (key.fogActive && key.fogConfig == 4u && !debug::disableFog())
                              ? psUsagePtr->psLivenessWithFog
                              : psUsagePtr->psLivenessNoFog;
          resolvedVsOut.pointSize = isPointPrim;
        } else if (psUsagePtr->hasPsLiveness) {
          resolvedVsOut = shaders::mergeUntrimmedVsOutLayout(psUsagePtr->psLivenessNoFog);
        }
        key.vsOutLayoutKey = shaders::vsoutLayoutKey(resolvedVsOut);
        key.pointSpriteActive =
            isPointPrim && (currentState.renderStates[RS_POINT_SPRITE_ENABLE] != 0u);
        if (key.pointSpriteActive) {
          key.hash = mix(key.hash, 0x70737072697465ull);
        }
        u32 fetch4Mask = 0u;
        u32 depthMask = 0u;
        u16 shadowMask = 0u;
        for (u32 stage = 0; stage < core::kMaxFragmentSamplers; ++stage) {
          const u32 bit = 1u << stage;
          if ((key.textureMask & bit) == 0u) continue;
          const std::uint8_t shape = boundTexShapes_[stage];
          if ((shape & 1u) == 0u) continue;
          const auto type = static_cast<TextureType>((shape >> 1) & 0x7u);
          const bool isFetch4 =
              (shape & 0x80u) != 0u &&
              (type == TextureType::TwoD || type == TextureType::Array2D) &&
              currentState.samplerStates[stage][SAMP_MIPMAP_LOD_BIAS] == kFourCcGet4 &&
              currentState.samplerStates[stage][SAMP_MAG_FILTER] == 1u;
          if (isFetch4) {
            fetch4Mask |= bit;
          }
          if ((shape & 0x40u) != 0u && type == TextureType::TwoD) {
            depthMask |= bit;
            if (!isFetch4 && (shape & 0x10u) != 0u) shadowMask |= static_cast<u16>(bit);
          }
        }
        key.fetch4SamplerMask = fetch4Mask;
        if (key.fetch4SamplerMask)
          key.hash = mix(mix(key.hash, 0x666574636834ull), key.fetch4SamplerMask);
        key.sampledDepthTextureMask = depthMask;
        if (key.sampledDepthTextureMask)
          key.hash = mix(mix(key.hash, 0x64657074685f6d61ull), key.sampledDepthTextureMask);
        key.shadowCompareMask = shadowMask;
        if (key.shadowCompareMask) {
          key.hash = mix(mix(key.hash, 0x736861646f77636dull), key.shadowCompareMask);
          for (u32 tc = 0u; tc < shaders::kMaxVsOutTexcoords; ++tc) {
            if ((resolvedVsOut.texcoordMask & (1u << tc)) != 0u &&
                resolvedVsOut.texcoordWidth[tc] < 3u) {
              resolvedVsOut.texcoordWidth[tc] = 3u;
            }
          }
          key.vsOutLayoutKey = shaders::vsoutLayoutKey(resolvedVsOut);
        }
        key.vsDirectBankedFloat = !vsUsagePtr->constants.indexedFloat &&
                                  !vsUsagePtr->constants.unknown && ensureDirectVsBankDummy();
        key.psDirectBankedFloat = !psUsagePtr->constants.indexedFloat &&
                                  !psUsagePtr->constants.unknown && ensureDirectVsBankDummy();
        if (currentState.pixelShader.value != 0u) {
          u16 halfMask = 0u;
          u32 psSamp = psUsagePtr->samplerMask & 0xffffu;
          while (psSamp != 0u) {
            const u32 st = std::countr_zero(psSamp);
            psSamp &= psSamp - 1u;
            const std::uint8_t shape = boundTexShapes_[st];
            if ((shape & 0x20u) != 0u && (shape & 0x40u) == 0u &&
                (key.fetch4SamplerMask & (1u << st)) == 0u) {
              halfMask |= static_cast<u16>(1u << st);
            }
          }
          key.halfSampleSafeMask = halfMask;
        }
        bool allColorWritesMasked = true;
        for (unsigned ci = 0u; ci < core::kMaxRenderTargets; ++ci) {
          if (formats[ci] != 0u && (key.blend[ci].colorWriteMask & 0xfu) != 0u) {
            allColorWritesMasked = false;
            break;
          }
        }
        const bool psSideEffectFree = !key.alphaTestActive && !key.alphaToCoverage &&
                                      !key.multisampleMaskActive &&
                                      !debug::forceFragmentShaderColor() &&
                                      (!psUsagePtr->psWritesDepth && !psUsagePtr->psUsesDiscard);
        if (allColorWritesMasked && psSideEffectFree &&
            (activeDepthFormat() != metal_base::PixelFormat::Invalid ||
             activeStencilFormat() != metal_base::PixelFormat::Invalid)) {
          key.fragmentlessDepthOnly = true;
          resolvedVsOut = shaders::positionOnlyVSOutLayout();
          resolvedVsOut.pointSize = isPointPrim;
          key.vsOutLayoutKey = shaders::vsoutLayoutKey(resolvedVsOut);
        }
        const auto probeKey = pipeline::makeShaderVariantProbeKey(key);
        if (!localPsoCache_.find(probeKey) && !cache.findCachedDrawPipeline(key) &&
            prefetchedPsoKeys_.insert(probeKey)) {
          (void)pool;
          DrawShaderLayoutContext layout{};
          layout.vertexDecl = cachedDeclSnapshot_;
          layout.vertexShader = vsRef;
          layout.pixelShader = psRef;
          layout.clipPlaneMask = clipMask;
          for (unsigned sidx = 0; sidx < kMaxStreams; ++sidx) {
            layout.vertexDecl.streams[sidx].offset = currentState.streams[sidx].offset;
            layout.vertexDecl.streams[sidx].stride = currentState.streams[sidx].stride;
          }
          FlatDrawStateRecord hot{};
          for (u32 rs : std::array<u32, 13>{7, 9, 14, 15, 22, 23, 24, 25, 27, 28, 35, 137, 140}) {
            hot.renderStates.entries[hot.renderStates.count++] = {rs,
                                                                  currentState.renderStates[rs]};
          }
          hot.colorAttachments[0].sampleCount = activeSampleCount();
          for (unsigned t = 0; t < kMaxTextureStages; ++t) {
            const std::uint8_t shape = boundTexShapes_[t];
            const auto texType = (shape & 1u) != 0u ? static_cast<TextureType>((shape >> 1) & 0x7u)
                                                    : TextureType::TwoD;
            hot.textureStageStates[t].entries[hot.textureStageStates[t].count++] = {
                TSS_TEXTURE_TYPE, static_cast<u32>(texType)};
          }
          for (unsigned t = 0; t < kMaxTextures; ++t) {
            hot.textures[t] = currentState.textures[t];
            if (currentState.textures[t]) hot.textureMask |= 1u << t;
            const u32 rawBias = currentState.samplerStates[t][SAMP_MIPMAP_LOD_BIAS];
            if (rawBias != 0u) {
              hot.samplerStates[t].entries[hot.samplerStates[t].count++] = {SAMP_MIPMAP_LOD_BIAS,
                                                                            rawBias};
            }
          }
          auto source = drawshader::makeShaderSourceContext(layout, hot);
          source.vsOutLayout = resolvedVsOut;
          source.isPointPrimitive = isPointPrim;
          source.pointSpriteEnable = key.pointSpriteActive;
          source.flatShading = key.flatShading;
          source.useStageInVertexFetch = key.useStageInVertexFetch;
          if (key.useStageInVertexFetch) {
            source.vertexDescriptor = prefetchStageInSpec;
          }
          source.fetch4SamplerMask = key.fetch4SamplerMask;
          source.sampledDepthTextureMask = key.sampledDepthTextureMask;
          source.shadowCompareMask = key.shadowCompareMask;
          source.samplerLodBias = key.samplerLodBias;
          source.vsDirectBankedFloat = key.vsDirectBankedFloat;
          source.psDirectBankedFloat = key.psDirectBankedFloat;
          source.halfSampleSafeMask = key.halfSampleSafeMask;
          source.fragmentlessDepthOnly = key.fragmentlessDepthOnly;
          source.multisampleMaskActive = key.multisampleMaskActive;
          auto& archive = queue_.shaderArchive();
          auto dev = metal_base::MtlDeviceHandle(queue_.device());
          if (cache.prefetchDrawPipeline(dev, key, std::move(source), &archive.reference())) {
            ++prefetchedPsos;
          }
        }
      }
    }
  };

  scanChunkForPrefetch(currentSlab, currentHandles, currentRecordCount,
                       /*allowSpeculativePso=*/true);
  if (activeSeqId_ > lastPrefetchedChunkSeq_) {
    lastPrefetchedChunkSeq_ = activeSeqId_;
  }
  for (const auto& la : lookaheadChunks) {
    if (newShadersResolved >= kMaxNewShadersPerChunk) break;
    if (la.chunkSeqId != 0u && la.chunkSeqId <= lastPrefetchedChunkSeq_) {
      continue;
    }
    scanChunkForPrefetch(la.slab, la.handles, la.recordCount, /*allowSpeculativePso=*/false);
    if (la.chunkSeqId > lastPrefetchedChunkSeq_) {
      lastPrefetchedChunkSeq_ = la.chunkSeqId;
    }
  }
}

void MetalDirectBackendOps::applyInStreamBufferOverrides(
    std::span<const DirectBufferUploadOverride> overrides, DirectEncodeState& state) {
  if (overrides.empty()) return;
  bool anyIbMatched = false;
  std::uint16_t matchedStreamMask = 0u;
  for (const auto& ov : overrides) {
    if (!ov.isSliceOverride || ov.isDiscard) {
      // Full backing replacement / DISCARD supersedes all prior overrides & slices for this buffer.
      std::erase_if(inStreamBufferOverrides_, [&](const DirectBufferUploadOverride& existing) {
        return existing.buffer == ov.buffer;
      });
      inStreamBufferOverrides_.push_back(ov);
    } else {
      // NOOVERWRITE range slice: append alongside earlier slices of the same generation.
      inStreamBufferOverrides_.push_back(ov);
      hasAnySliceOverride_ = true;
      const std::uint64_t h = ov.buffer.value * 0x9e3779b97f4a7c15ull;
      sliceOverrideBloomMask_ |= (1ull << (h & 63u)) | (1ull << ((h >> 32u) & 63u));
    }
    if (state.indexBuffer == ov.buffer) {
      anyIbMatched = true;
    }
    for (std::size_t slot = 0u; slot < state.streams.size(); ++slot) {
      if (state.streams[slot].handle == ov.buffer) {
        matchedStreamMask |= static_cast<std::uint16_t>(1u << slot);
      }
    }
  }
  if (anyIbMatched) {
    cachedIbViewValid_ = false;
    state.encoderDirty = state.encoderDirty | DirectDirtyMask::IndexBuffer;
  }
  if (matchedStreamMask != 0u) {
    cachedStageInValid_ = false;
    state.encoderDirty = state.encoderDirty | DirectDirtyMask::Streams;
    state.dirtyStreamMask |= matchedStreamMask;
  }
}

}  // namespace dxmt9::direct_wire
