#pragma once

// @formal-binding: domain=pe lean=Dxmt9Semantics.FfpLightingSemantics

#include "pe/abi/d3d9_pe_volatile_section.hpp"
#include "dxmt9/device_c.h"

#include <array>
#include <cstdint>
#include <cstring>
#include <optional>
#include <unordered_map>

namespace dxmt9::d3d9::pe {

// PE-side logical D3D9 light bank projecting arbitrary DWORD light indices
// (0..UINT32_MAX, e.g. 3DMark2001 SE's global monotonic P_VirtualLight IDs) onto
// the D9C_DRAW_PACKET_MAX_LIGHTS (8) active hardware slots without widening the
// wire ABI. Slot allocation/release invariants are proved in
// `formal/lean/Dxmt9Semantics/FfpLightingSemantics.lean` (R-VERIF-32.5).
class PeLightBank {
public:
  enum class LightEnableOp : std::uint8_t {
    Noop = 0u,
    BindSlot = 1u,
    UnbindSlot = 2u,
  };

  struct SetLightResult {
    bool hwDirty = false;
    std::uint32_t hwSlot = 0u;
  };

  struct LightEnableResult {
    LightEnableOp op = LightEnableOp::Noop;
    std::uint32_t hwSlot = 0u;
    D9CLight light{};
  };

  static constexpr D9CLight defaultLight() noexcept {
    // D3D9 spec default light created by LightEnable(idx, ...) on an unset slot:
    // Type = D3DLIGHT_DIRECTIONAL (3), Diffuse = (1, 1, 1, 0), Direction = (0, 0, 1).
    D9CLight l{};
    l.type = 3u;
    l.diffuse = D9CColorRGBA{1.0f, 1.0f, 1.0f, 0.0f};
    l.direction[2] = 1.0f;
    return l;
  }

  std::optional<std::uint32_t> findActiveSlot(std::uint32_t logicalIdx) const noexcept {
    for (std::uint32_t hw = 0u; hw < D9C_DRAW_PACKET_MAX_LIGHTS; ++hw) {
      if (activeSlots_[hw].has_value() && *activeSlots_[hw] == logicalIdx) {
        return hw;
      }
    }
    return std::nullopt;
  }

  std::optional<std::uint32_t> findFreeSlot() const noexcept {
    for (std::uint32_t hw = 0u; hw < D9C_DRAW_PACKET_MAX_LIGHTS; ++hw) {
      if (!activeSlots_[hw].has_value()) {
        return hw;
      }
    }
    return std::nullopt;
  }

  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR SetLightResult setLight(std::uint32_t logicalIdx,
                                                            const D9CLight& light) noexcept {
    auto it = lights_.find(logicalIdx);
    const bool unchanged =
        (it != lights_.end() && std::memcmp(&it->second, &light, sizeof(D9CLight)) == 0);
    if (!unchanged) {
      lights_[logicalIdx] = light;
    }
    const auto hw = findActiveSlot(logicalIdx);
    if (hw.has_value() && !unchanged) {
      return SetLightResult{.hwDirty = true, .hwSlot = *hw};
    }
    return SetLightResult{};
  }

  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR LightEnableResult setLightEnable(std::uint32_t logicalIdx,
                                                                     bool enable) noexcept {
    auto it = lights_.find(logicalIdx);
    if (it == lights_.end()) {
      it = lights_.emplace(logicalIdx, defaultLight()).first;
    }
    const auto activeHw = findActiveSlot(logicalIdx);
    if (enable) {
      if (activeHw.has_value()) {
        return LightEnableResult{.op = LightEnableOp::Noop};
      }
      const auto freeHw = findFreeSlot();
      if (!freeHw.has_value()) {
        // MaxActiveLights (8) already occupied: preserve existing active lights.
        return LightEnableResult{.op = LightEnableOp::Noop};
      }
      activeSlots_[*freeHw] = logicalIdx;
      return LightEnableResult{
          .op = LightEnableOp::BindSlot,
          .hwSlot = *freeHw,
          .light = it->second,
      };
    }
    if (!activeHw.has_value()) {
      return LightEnableResult{.op = LightEnableOp::Noop};
    }
    activeSlots_[*activeHw].reset();
    return LightEnableResult{
        .op = LightEnableOp::UnbindSlot,
        .hwSlot = *activeHw,
    };
  }

  bool getLight(std::uint32_t logicalIdx, D9CLight& out) const noexcept {
    const auto it = lights_.find(logicalIdx);
    if (it == lights_.end() || it->second.type == 0u) {
      return false;
    }
    out = it->second;
    return true;
  }

  D9CLight getLightOrZero(std::uint32_t logicalIdx) const noexcept {
    const auto it = lights_.find(logicalIdx);
    return it != lights_.end() ? it->second : D9CLight{};
  }

  bool isEnabled(std::uint32_t logicalIdx) const noexcept {
    return findActiveSlot(logicalIdx).has_value();
  }

  template <typename Fn>
  void forEachLight(Fn&& fn) const {
    for (const auto& [idx, light] : lights_) {
      fn(idx, light);
    }
  }

  void clear() noexcept {
    lights_.clear();
    activeSlots_.fill(std::nullopt);
  }

private:
  std::unordered_map<std::uint32_t, D9CLight> lights_{};
  std::array<std::optional<std::uint32_t>, D9C_DRAW_PACKET_MAX_LIGHTS> activeSlots_{};
};

}  // namespace dxmt9::d3d9::pe
