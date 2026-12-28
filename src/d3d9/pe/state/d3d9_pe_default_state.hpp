#pragma once

// @formal-binding: domain=pe lean=Dxmt9Semantics.StateBlockSemantics tla=formal/tla/pe/PeStateBlockValues.tla

// Pure dependency-free D3D9 initial-state default tables shared between the PE
// frontend and the Unix core layer. Reflected directly from the proved Lean 4
// model in `formal/lean/Dxmt9Semantics/StateBlockSemantics.lean`
// (R-VERIF-29.2). Keeps PE GetRenderState / GetTextureStageState /
// GetSamplerState / GetTransform 100% local with zero PE->Unix bridge calls.

#include "wire/generated/d3d9_stateblock_tables.generated.hpp"

#include <bit>
#include <cstdint>

namespace dxmt9::d3d9 {

inline constexpr std::uint32_t defaultRenderStateValue(std::uint32_t key,
                                                       bool enableAutoDepthStencil,
                                                       float maxPointSize = 64.0f) noexcept {
  return generated::lookupDefaultRenderState(key, enableAutoDepthStencil,
                                             std::bit_cast<std::uint32_t>(maxPointSize));
}

inline constexpr std::uint32_t defaultTextureStageStateValue(std::uint32_t stage,
                                                             std::uint32_t key) noexcept {
  return generated::lookupDefaultTextureStageState(stage, key);
}

inline constexpr std::uint32_t defaultSamplerStateValue(std::uint32_t sampler,
                                                        std::uint32_t key) noexcept {
  return generated::lookupDefaultSamplerState(sampler, key);
}

}  // namespace dxmt9::d3d9
