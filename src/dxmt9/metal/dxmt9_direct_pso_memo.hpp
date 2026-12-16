#pragma once

#include "dxmt9/assert.hpp"
#include "dxmt9_direct_encode_state.hpp"

#include <array>
#include <bit>
#include <cstdint>

namespace dxmt9::direct_wire {

// Programmable shader usage, bytecode versions and declaration elements are
// immutable within an adapter metadata epoch. The backend discards all ways
// on metadata invalidation. FFP, diagnostic projections and fused subpasses
// have additional inputs and use the canonical path.
struct DirectPsoDrawContext {
  std::array<std::uint32_t, core::kMaxRenderTargets> formats{};
  std::uint64_t descriptorHash = 0u;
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
                                           core::RS_MULTISAMPLE_MASK,
                                           core::RS_CLIPPING,
                                           core::RS_CLIP_PLANE_ENABLE,
                                           core::RS_POINT_SPRITE_ENABLE};

  core::Handle vs{}, ps{}, decl{};
  std::uint64_t resetGeneration = 0u;
  DirectPsoDrawContext context{};
  std::array<std::uint32_t, kRenderSlots.size()> render{};
  std::array<std::uint32_t, core::kMaxStreams> strides{};
  std::uint32_t textures = 0u;
  std::array<std::uint8_t, core::kMaxFragmentSamplers> shapes{};
  std::array<std::uint32_t, core::kMaxFragmentSamplers> biases{};
  std::uint32_t pointFilters = 0u;

  bool operator==(const DirectPsoInputs&) const = default;

  DirectPsoInputs() = default;
  DirectPsoInputs(const DirectEncodeState& s, const DirectPsoDrawContext& draw,
                  const std::array<std::uint8_t, core::kMaxTextures>& boundShapes, bool up,
                  std::uint32_t upStride) noexcept
      : vs(s.vertexShader),
        ps(s.pixelShader),
        decl(s.vertexDeclaration),
        resetGeneration(s.resetGeneration),
        context(draw),
        textures(s.nonNullTextureMask & draw.usedSamplers) {
    for (std::size_t i = 0; i < kRenderSlots.size(); ++i)
      render[i] = s.renderStates[kRenderSlots[i]];
    if (!context.stageIn) {
      for (std::size_t i = 0; i < strides.size(); ++i)
        strides[i] = up && i == 0 ? upStride : s.streams[i].stride;
    }
    auto active = context.usedSamplers & 0xffffu;
    while (active) {
      const unsigned i = std::countr_zero(active);
      active &= active - 1u;
      shapes[i] = boundShapes[i];
      biases[i] = s.samplerStates[i][core::SAMP_MIPMAP_LOD_BIAS];
      if (s.samplerStates[i][core::SAMP_MAG_FILTER] == 1u) pointFilters |= 1u << i;
    }
  }
};

struct DirectPsoReady {
  std::uint64_t handle = 0u;
  bool samplerLodBias = false;
};

// DirectPsoMemo.tla models a single colliding set. Handles are non-owning,
// exactly like the existing L0. localPsoCache_ owns every admitted pipeline
// for this backend's lifetime. No slot or reference escapes the encode thread.
class DirectPsoMemo {
public:
  static constexpr std::size_t kSets = 16u;
  static constexpr std::size_t kWays = 2u;
  static_assert(std::has_single_bit(kSets) && kWays == 2u);

  static constexpr std::size_t setIndex(const DirectPsoInputs& input) noexcept {
    const auto tag = input.vs.value ^ std::rotl(input.ps.value, 17) ^
                     std::rotl(input.decl.value, 33) ^ input.textures;
    return (tag * 0x9e3779b97f4a7c15ull) >> (64u - std::countr_zero(kSets));
  }

  [[nodiscard]] const DirectPsoReady* find(const DirectPsoInputs& input) const noexcept {
    for (const auto& way : sets_[setIndex(input)].ways) {
      if (way.pso.handle && way.inputs == input) return &way.pso;
    }
    return nullptr;
  }

  void insert(const DirectPsoInputs& input, DirectPsoReady ready) noexcept {
    if (!ready.handle) return;
    auto& set = sets_[setIndex(input)];
    auto& way = set.ways[set.next];
    set.next ^= 1u;
    way.inputs = input;
    way.pso = ready;
    // DirectPsoMemo.OnlyReadyEntries
    DXMT9_ASSERT(way.pso.handle != 0u && way.inputs == input);
  }

  void clear() noexcept {
    for (auto& set : sets_) {
      set.next = 0;
      for (auto& way : set.ways)
        way.pso = {};
    }
  }

private:
  struct Way {
    DirectPsoInputs inputs{};
    DirectPsoReady pso{};
  };
  struct Set {
    std::array<Way, kWays> ways{};
    std::size_t next = 0;
  };
  std::array<Set, kSets> sets_{};
};

}  // namespace dxmt9::direct_wire
