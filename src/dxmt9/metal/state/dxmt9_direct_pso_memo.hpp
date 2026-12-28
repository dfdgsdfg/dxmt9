#pragma once

// @formal-binding: domain=pipeline lean=Dxmt9State.PsoMemo tla=formal/tla/pipeline/DirectPsoMemo.tla

#include "dxmt9/assert.hpp"
#include "metal/state/dxmt9_direct_encode_state.hpp"
#include "metal_base/dxmt9_format_convert.hpp"
#include "metal_base/generated/dxmt9_state_tables.generated.hpp"
#include "metal_base/generated/dxmt9_pipeline_policy_tables.generated.hpp"
#include "shader/service/dxmt9_draw_shader.hpp"
#include "shader/generated/dxmt9_shader_semantics_tables.generated.hpp"

#include <array>
#include <bit>
#include <cstdint>
#include <cstring>

namespace dxmt9::direct_wire {

inline constexpr std::uint32_t kDirectPsoMemoCoveredEmitterVersion = 28u;

// Programmable shader usage, bytecode versions and declaration elements are
// immutable within an adapter metadata epoch. The backend discards all ways
// and FFP key caches on metadata invalidation. Fused subpasses and diagnostic
// projections have additional inputs and use the canonical path.
struct DirectPsoDrawContext {
  std::array<std::uint32_t, core::kMaxRenderTargets> formats{};
  std::uint64_t descriptorHash = 0u;
  std::uint64_t ffpDeclLayoutHash = 0u;
  std::uint32_t sampleCount = 1u;
  std::uint32_t declFvf = 0u;
  std::uint32_t usedSamplers = 0u;
  bool stageIn = false;
  bool point = false;
  bool depthOrStencil = false;
  bool vsBanks = false;
  bool psBanks = false;

  bool operator==(const DirectPsoDrawContext&) const = default;
};

[[nodiscard]] inline std::uint16_t computePs1ProjectedDivisorPackedForVs(
    const DirectEncodeState& s, bool programmableVs, std::uint32_t textureMask,
    const std::array<std::uint8_t, core::kMaxTextures>& boundShapes) noexcept {
  std::uint16_t projPacked = 0u;
  for (std::uint32_t st = 0u; st < 8u; ++st) {
    if ((textureMask & (1u << st)) == 0u) continue;
    const std::uint32_t tf = s.textureStageStates[st][core::TSS_TEXTURE_TRANSFORM_FLAGS];
    if ((tf & 0x100u) == 0u) continue;
    const std::uint8_t shape = boundShapes[st];
    const std::uint32_t rawType =
        (shape & 1u) != 0u ? static_cast<std::uint32_t>((shape >> 1) & 0x7u) : 0u;
    const std::uint32_t lane = drawshader::resolveProjectedDivisorLane(programmableVs, tf, rawType);
    projPacked |= static_cast<std::uint16_t>((lane & 0x3u) << (st * 2u));
  }
  return projPacked;
}

[[nodiscard]] inline std::uint16_t computePs1ProjectedDivisorPacked(
    const DirectEncodeState& s, std::uint32_t textureMask,
    const std::array<std::uint8_t, core::kMaxTextures>& boundShapes) noexcept {
  return computePs1ProjectedDivisorPackedForVs(s, static_cast<bool>(s.vertexShader), textureMask,
                                               boundShapes);
}

struct DirectPsoInputs {
  // Raw dependencies of makeDirectShaderVariantKey and its draw-time
  // refinements. Unrelated state, resource offsets and sampler contents
  // remain the responsibility of the ordinary binding paths.
  static constexpr std::array kRenderSlots{core::RS_ALPHA_TEST_ENABLE,
                                           core::RS_ALPHA_FUNC,
                                           core::RS_FOG_ENABLE,
                                           core::RS_FOG_TABLE_MODE,
                                           core::RS_FOG_FROM_VERTEX,
                                           core::RS_ALPHABLEND_ENABLE,
                                           core::RS_SEPARATE_ALPHA_BLEND_ENABLE,
                                           core::RS_BLEND_OP,
                                           core::RS_BLEND_OP_ALPHA,
                                           core::RS_SRC_BLEND,
                                           core::RS_DEST_BLEND,
                                           core::RS_SRC_BLEND_ALPHA,
                                           core::RS_DEST_BLEND_ALPHA,
                                           core::RS_COLOR_WRITE_ENABLE,
                                           core::RS_COLOR_WRITE_ENABLE1,
                                           core::RS_COLOR_WRITE_ENABLE2,
                                           core::RS_COLOR_WRITE_ENABLE3,
                                           core::RS_ADAPTIVETESS_Y,
                                           core::RS_POINTSIZE,
                                           core::RS_MULTISAMPLE_MASK,
                                           core::RS_CLIPPING,
                                           core::RS_CLIP_PLANE_ENABLE,
                                           core::RS_POINT_SPRITE_ENABLE,
                                           core::RS_SHADE_MODE,
                                           core::RS_DITHER_ENABLE};

  core::Handle vs{}, ps{}, decl{};
  std::uint64_t resetGeneration = 0u;
  DirectPsoDrawContext context{};
  static constexpr std::uint32_t kFlagBlendEnable = 1u << 7u;
  std::uint32_t packedFlags = 0u;
  std::uint32_t clipMask = 0u;
  std::uint32_t textures = 0u;
  std::uint16_t fetch4BiasMask = 0u;
  std::uint16_t pointFilters = 0u;
  std::uint16_t ps1ProjectedDivisorPacked = 0u;
  std::uint8_t ditherTargetPacked = 0u;
  std::uint64_t suppressedSwizzlePacked = 0ull;
  std::array<std::uint32_t, core::kMaxRenderTargets> colorWrite{};
  std::array<std::uint8_t, core::kMaxFragmentSamplers> shapes{};
  // Populated/compared only when (packedFlags & kFlagBlendEnable) != 0.
  std::array<std::uint32_t, 6> blendOpsAndFactors;
  // Populated/compared only when !context.stageIn.
  std::array<std::uint16_t, core::kMaxStreams> strides;
  // Populated/compared only when !vs / !ps respectively.
  core::FfpVertexKey ffpVsKey{};
  core::FfpPixelKey ffpPsKey{};

  bool operator==(const DirectPsoInputs& rhs) const noexcept {
    if (vs != rhs.vs || ps != rhs.ps || decl != rhs.decl || packedFlags != rhs.packedFlags ||
        textures != rhs.textures || fetch4BiasMask != rhs.fetch4BiasMask ||
        pointFilters != rhs.pointFilters ||
        ps1ProjectedDivisorPacked != rhs.ps1ProjectedDivisorPacked ||
        ditherTargetPacked != rhs.ditherTargetPacked ||
        suppressedSwizzlePacked != rhs.suppressedSwizzlePacked || clipMask != rhs.clipMask ||
        resetGeneration != rhs.resetGeneration || context != rhs.context) {
      return false;
    }
    if (std::memcmp(colorWrite.data(), rhs.colorWrite.data(), sizeof(colorWrite)) != 0 ||
        std::memcmp(shapes.data(), rhs.shapes.data(), sizeof(shapes)) != 0) {
      return false;
    }
    if ((packedFlags & kFlagBlendEnable) != 0u &&
        std::memcmp(blendOpsAndFactors.data(), rhs.blendOpsAndFactors.data(),
                    sizeof(blendOpsAndFactors)) != 0) {
      return false;
    }
    if (!context.stageIn && std::memcmp(strides.data(), rhs.strides.data(), sizeof(strides)) != 0) {
      return false;
    }
    if (!vs && (ffpVsKey.hash != rhs.ffpVsKey.hash || ffpVsKey != rhs.ffpVsKey)) {
      return false;
    }
    if (!ps && (ffpPsKey.hash != rhs.ffpPsKey.hash || ffpPsKey != rhs.ffpPsKey)) {
      return false;
    }
    return true;
  }

  DirectPsoInputs() noexcept : blendOpsAndFactors{}, strides{} {}

  DirectPsoInputs(const DirectPsoInputs& o) noexcept
      : vs(o.vs),
        ps(o.ps),
        decl(o.decl),
        resetGeneration(o.resetGeneration),
        context(o.context),
        packedFlags(o.packedFlags),
        clipMask(o.clipMask),
        textures(o.textures),
        fetch4BiasMask(o.fetch4BiasMask),
        pointFilters(o.pointFilters),
        ps1ProjectedDivisorPacked(o.ps1ProjectedDivisorPacked),
        ditherTargetPacked(o.ditherTargetPacked),
        suppressedSwizzlePacked(o.suppressedSwizzlePacked),
        colorWrite(o.colorWrite),
        shapes(o.shapes) {
    if ((o.packedFlags & kFlagBlendEnable) != 0u) {
      blendOpsAndFactors = o.blendOpsAndFactors;
    }
    if (!o.context.stageIn) {
      strides = o.strides;
    }
    if (!o.vs) {
      ffpVsKey = o.ffpVsKey;
    }
    if (!o.ps) {
      ffpPsKey = o.ffpPsKey;
    }
  }

  DirectPsoInputs& operator=(const DirectPsoInputs& o) noexcept {
    vs = o.vs;
    ps = o.ps;
    decl = o.decl;
    resetGeneration = o.resetGeneration;
    context = o.context;
    packedFlags = o.packedFlags;
    clipMask = o.clipMask;
    textures = o.textures;
    fetch4BiasMask = o.fetch4BiasMask;
    pointFilters = o.pointFilters;
    ps1ProjectedDivisorPacked = o.ps1ProjectedDivisorPacked;
    ditherTargetPacked = o.ditherTargetPacked;
    suppressedSwizzlePacked = o.suppressedSwizzlePacked;
    colorWrite = o.colorWrite;
    shapes = o.shapes;
    if ((o.packedFlags & kFlagBlendEnable) != 0u) {
      blendOpsAndFactors = o.blendOpsAndFactors;
    }
    if (!o.context.stageIn) {
      strides = o.strides;
    }
    if (!o.vs) {
      ffpVsKey = o.ffpVsKey;
    }
    if (!o.ps) {
      ffpPsKey = o.ffpPsKey;
    }
    return *this;
  }

  DirectPsoInputs(
      const DirectEncodeState& s, const DirectPsoDrawContext& draw,
      const std::array<std::uint8_t, core::kMaxTextures>& boundShapes, bool up,
      std::uint32_t upStride, float globalLodBias = 0.0f, bool clampNegativeLodBias = false,
      const std::array<std::uint8_t, core::kMaxTextures>* boundSuppressedSwizzle = nullptr,
      const core::FfpVertexKey* ffpVs = nullptr,
      const core::FfpPixelKey* ffpPs = nullptr) noexcept
      : vs(s.vertexShader),
        ps(s.pixelShader),
        decl(s.vertexDeclaration),
        resetGeneration(s.resetGeneration),
        context(draw),
        textures(s.nonNullTextureMask & draw.usedSamplers) {
    const auto& rs = s.renderStates;
    std::uint32_t flags = 0u;
    if (rs[core::RS_ALPHA_TEST_ENABLE] != 0u) {
      const auto func = rs[core::RS_ALPHA_FUNC];
      if (func >= 1u && func <= 7u) {
        flags |= func;
      }
    }
    const auto fogSel = shaders::generated::resolveFfpFogSelection(
        rs[core::RS_FOG_ENABLE] != 0u, rs[core::RS_FOG_TABLE_MODE], rs[core::RS_FOG_FROM_VERTEX]);
    if (const auto* tf = std::get_if<shaders::generated::FfpTableFog>(&fogSel)) {
      flags |= (1u << 3u);
      flags |= (static_cast<std::uint32_t>(tf->mode) << 4u);
    } else if (std::holds_alternative<shaders::generated::FfpVertexFog>(fogSel)) {
      flags |= (1u << 3u);
      flags |= (4u << 4u);
    }
    if (rs[core::RS_ALPHABLEND_ENABLE] != 0u) {
      bool anyBlendable = false;
      for (std::size_t i = 0u; i < core::kMaxRenderTargets; ++i) {
        if (convert::generated::metalPixelFormatIsBlendable(context.formats[i])) {
          anyBlendable = true;
          break;
        }
      }
      if (anyBlendable) {
        const auto resolved = convert::generated::resolveBlendKey(
            80u, /*blendEnabled=*/true, rs[core::RS_SEPARATE_ALPHA_BLEND_ENABLE] != 0u,
            rs[core::RS_BLEND_OP], rs[core::RS_BLEND_OP_ALPHA], rs[core::RS_SRC_BLEND],
            rs[core::RS_DEST_BLEND], rs[core::RS_SRC_BLEND_ALPHA], rs[core::RS_DEST_BLEND_ALPHA],
            0xfu);
        flags |= kFlagBlendEnable;
        blendOpsAndFactors[0] = resolved.rgbBlendOperation;
        blendOpsAndFactors[1] = resolved.alphaBlendOperation;
        blendOpsAndFactors[2] = resolved.sourceRGBBlendFactor;
        blendOpsAndFactors[3] = resolved.destinationRGBBlendFactor;
        blendOpsAndFactors[4] = resolved.sourceAlphaBlendFactor;
        blendOpsAndFactors[5] = resolved.destinationAlphaBlendFactor;
      }
    }
    if (convert::generated::alphaToCoverageEnabled(rs[core::RS_ADAPTIVETESS_Y],
                                                   rs[core::RS_POINTSIZE])) {
      flags |= (1u << 8u);
    }
    if (convert::generated::multisampleMaskActive(context.sampleCount,
                                                  rs[core::RS_MULTISAMPLE_MASK])) {
      flags |= (1u << 9u);
    }
    if (shaders::generated::pointSpriteActive(context.point,
                                              rs[core::RS_POINT_SPRITE_ENABLE] != 0u)) {
      flags |= (1u << 10u);
    }
    if (rs[core::RS_SHADE_MODE] == static_cast<std::uint32_t>(core::ShadeMode::Flat)) {
      flags |= (1u << 12u);
    }
    clipMask = rs[core::RS_CLIPPING] != 0u ? rs[core::RS_CLIP_PLANE_ENABLE] : 0u;
    constexpr std::array<std::uint32_t, core::kMaxRenderTargets> kColorWriteSlots{
        core::RS_COLOR_WRITE_ENABLE,
        core::RS_COLOR_WRITE_ENABLE1,
        core::RS_COLOR_WRITE_ENABLE2,
        core::RS_COLOR_WRITE_ENABLE3,
    };
    for (std::size_t i = 0u; i < core::kMaxRenderTargets; ++i) {
      colorWrite[i] = context.formats[i] != 0u ? (rs[kColorWriteSlots[i]] & 0xfu) : 0u;
    }
    if (!context.stageIn) {
      for (std::size_t i = 0; i < strides.size(); ++i) {
        const std::uint32_t st = up && i == 0 ? upStride : s.streams[i].stride;
        strides[i] =
            st < 0xffffu ? static_cast<std::uint16_t>(st) : static_cast<std::uint16_t>(0xffffu);
      }
    }
    auto active = context.usedSamplers & 0xffffu;
    while (active) {
      const unsigned i = std::countr_zero(active);
      active &= active - 1u;
      shapes[i] = boundShapes[i];
      const std::uint32_t rawBias = s.samplerStates[i][core::SAMP_MIPMAP_LOD_BIAS];
      if (rawBias == core::kFourCcGet4) {
        fetch4BiasMask |= static_cast<std::uint16_t>(1u << i);
      } else if (convert::computeEffectiveSamplerLodBias(rawBias, globalLodBias,
                                                         clampNegativeLodBias) != 0.0f) {
        flags |= (1u << 11u);
      }
      if (s.samplerStates[i][core::SAMP_MAG_FILTER] == 1u) {
        pointFilters |= static_cast<std::uint16_t>(1u << i);
      }
      if (boundSuppressedSwizzle && ((textures & (1u << i)) != 0u)) {
        suppressedSwizzlePacked |=
            (static_cast<std::uint64_t>((*boundSuppressedSwizzle)[i] & 0x3u) << (i * 2u));
      }
    }
    if (boundSuppressedSwizzle) {
      for (std::uint32_t i = core::kMaxFragmentSamplers; i < core::kMaxSamplers; ++i) {
        if (s.textures[i]) {
          suppressedSwizzlePacked |=
              (static_cast<std::uint64_t>((*boundSuppressedSwizzle)[i] & 0x3u) << (i * 2u));
        }
      }
    }
    ps1ProjectedDivisorPacked =
        ps ? computePs1ProjectedDivisorPacked(s, textures, boundShapes) : 0u;
    ditherTargetPacked =
        convert::packDitherTargetKinds(rs[core::RS_DITHER_ENABLE] != 0u, context.formats);
    packedFlags = flags;
    if (!vs && ffpVs) {
      ffpVsKey = *ffpVs;
    }
    if (!ps && ffpPs) {
      ffpPsKey = *ffpPs;
    }
  }
};

struct DirectPsoReady {
  std::uint64_t handle = 0u;
  bool samplerLodBias = false;
  bool fragmentlessDepthOnly = false;
};

// DirectPsoMemo.tla models a single colliding set. Handles are non-owning,
// exactly like the existing L0. localPsoCache_ owns every admitted pipeline
// for this backend's lifetime. No slot or reference escapes the encode thread.
class DirectPsoMemo {
public:
  static constexpr std::size_t kSets = 128u;
  static constexpr std::size_t kWays = 2u;
  static_assert(std::has_single_bit(kSets) && kWays == 2u);

  static constexpr std::uint64_t computeTag(const DirectPsoInputs& input) noexcept {
    const bool blendOn = (input.packedFlags & DirectPsoInputs::kFlagBlendEnable) != 0u;
    const std::uint64_t blendWord =
        blendOn ? ((static_cast<std::uint64_t>(input.blendOpsAndFactors[0]) & 0xfu) |
                   ((static_cast<std::uint64_t>(input.blendOpsAndFactors[1]) & 0xfu) << 4u) |
                   ((static_cast<std::uint64_t>(input.blendOpsAndFactors[2]) & 0x1fu) << 8u) |
                   ((static_cast<std::uint64_t>(input.blendOpsAndFactors[3]) & 0x1fu) << 13u) |
                   ((static_cast<std::uint64_t>(input.blendOpsAndFactors[4]) & 0x1fu) << 18u) |
                   ((static_cast<std::uint64_t>(input.blendOpsAndFactors[5]) & 0x1fu) << 23u))
                : 0ull;
    const std::uint64_t cwWord = static_cast<std::uint64_t>(input.colorWrite[0]) |
                                 (static_cast<std::uint64_t>(input.colorWrite[1]) << 4u);
    const std::uint64_t stateWord =
        cwWord | (blendWord << 8u) | (static_cast<std::uint64_t>(input.context.formats[0]) << 40u);
    const std::uint64_t ffpVsHash = !input.vs ? input.ffpVsKey.hash : 0ull;
    const std::uint64_t ffpPsHash = !input.ps ? input.ffpPsKey.hash : 0ull;
    const std::uint64_t raw =
        input.vs.value ^ std::rotl(input.ps.value, 17) ^ std::rotl(input.decl.value, 33) ^
        input.textures ^ std::rotl(static_cast<std::uint64_t>(input.packedFlags), 7) ^
        std::rotl(static_cast<std::uint64_t>(input.ps1ProjectedDivisorPacked), 41) ^
        std::rotl(static_cast<std::uint64_t>(input.ditherTargetPacked), 53) ^
        std::rotl(input.suppressedSwizzlePacked, 11) ^ std::rotl(stateWord, 23) ^ ffpVsHash ^
        std::rotl(ffpPsHash, 29) ^ std::rotl(input.context.ffpDeclLayoutHash, 13) ^
        input.context.descriptorHash;
    return raw * 0x9e3779b97f4a7c15ull;
  }

  static constexpr std::size_t setIndex(const DirectPsoInputs& input) noexcept {
    return computeTag(input) >> (64u - std::countr_zero(kSets));
  }

  [[nodiscard]] const DirectPsoReady* find(const DirectPsoInputs& input) const noexcept {
    const std::uint64_t tag = computeTag(input);
    const std::size_t idx = tag >> (64u - std::countr_zero(kSets));
    const auto& ways = sets_[idx].ways;
    const bool m0 = pipeline::generated::snapshotCacheEntryValid(
                        ways[0].pso.handle ? 1u : 0u, 1u, ways[0].tag, tag, /*dirty=*/false) &&
                    ways[0].inputs == input;
    const bool m1 = pipeline::generated::snapshotCacheEntryValid(
                        ways[1].pso.handle ? 1u : 0u, 1u, ways[1].tag, tag, /*dirty=*/false) &&
                    ways[1].inputs == input;
    const std::uint8_t hit =
        pipeline::generated::psoMemoLookupWay(ways[0].pso.handle, m0, ways[1].pso.handle, m1);
    if (hit == 1u) return &ways[0].pso;
    if (hit == 2u) return &ways[1].pso;
    return nullptr;
  }

  void insert(const DirectPsoInputs& input, DirectPsoReady ready) noexcept {
    const std::uint64_t tag = computeTag(input);
    const std::size_t idx = tag >> (64u - std::countr_zero(kSets));
    auto& set = sets_[idx];
    const std::uint8_t target =
        pipeline::generated::psoMemoInsertTargetWay(ready.handle, set.next != 0u);
    if (target == 0u) return;
    const std::size_t wayIdx = target - 1u;
    auto& way = set.ways[wayIdx];
    set.next = wayIdx ^ 1u;
    way.tag = tag;
    way.pso = ready;
    way.inputs = input;
    // DirectPsoMemo.OnlyReadyEntries
    DXMT9_ASSERT(way.pso.handle != 0u && way.inputs == input);
  }

  void clear() noexcept {
    for (auto& set : sets_) {
      set.next = 0;
      for (auto& way : set.ways) {
        way.tag = 0u;
        way.pso = {};
      }
    }
  }

private:
  struct Way {
    std::uint64_t tag = 0u;
    DirectPsoReady pso{};
    DirectPsoInputs inputs{};
  };
  struct Set {
    std::array<Way, kWays> ways{};
    std::size_t next = 0;
  };
  std::array<Set, kSets> sets_{};
};

}  // namespace dxmt9::direct_wire
