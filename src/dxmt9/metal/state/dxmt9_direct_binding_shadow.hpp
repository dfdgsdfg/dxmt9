#pragma once

// @formal-binding: domain=direct_wire lean=Dxmt9State.BindingShadow tla=formal/tla/direct_wire/DirectWireEncodeLifecycle.tla

// Pure C++20 per-pass Metal encoder binding shadow and deduplication predicates.
// Must remain free of Metal / Objective-C linkage so both runtime
// encoding (`MetalDirectBackendOps`) and verification harnesses (native tests,
// Ephyra PBT, TLA+ bindings) execute identical decision logic.

#include "dxmt9/core_constants.hpp"
#include "metal/generated/dxmt9_tbdr_pass_tables.generated.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace dxmt9::direct_wire {

enum class BufferBindAction : std::uint8_t {
  Skip = 0,
  SetBuffer = 1,
  SetOffset = 2,
};

struct DirectBindingShadow {
  static constexpr std::size_t kConstStages = 2u;
  static constexpr std::size_t kVsBankCount = 11u;
  static constexpr std::size_t kPsBankCount = 7u;
  static constexpr std::size_t kMaxStreams = core::kMaxStreams;
  static constexpr std::size_t kMaxFragSamplers = core::kMaxFragmentSamplers;
  static constexpr std::size_t kMaxVertSamplers = core::kMaxTextures - core::kMaxFragmentSamplers;

  std::uint64_t lastBoundPsoHandle = 0;
  std::array<std::uint64_t, kConstStages> boundConstBufferHandle{};
  std::array<std::uint64_t, kConstStages> boundConstOffset{};
  std::array<std::uint64_t, kVsBankCount> boundVsBankGpuAddr{};
  std::array<bool, kVsBankCount> boundVsBankValid{};
  std::array<std::uint64_t, kPsBankCount> boundPsBankGpuAddr{};
  std::array<bool, kPsBankCount> boundPsBankValid{};
  bool auxTouchedTexSamp0 = false;
  std::array<std::uint64_t, kMaxStreams> boundStreamBufferHandle{};
  std::array<std::uint64_t, kMaxStreams> boundStreamOffset{};
  std::array<std::uint32_t, kMaxStreams> boundStreamStride{};
  std::array<bool, kMaxStreams> boundStreamValid{};
  std::array<std::uint64_t, kMaxFragSamplers> boundFragTexHandle{};
  std::array<bool, kMaxFragSamplers> boundFragTexValid{};
  std::array<std::uint64_t, kMaxVertSamplers> boundVertTexHandle{};
  std::array<bool, kMaxVertSamplers> boundVertTexValid{};
  std::array<std::uint64_t, kMaxFragSamplers> boundFragSampHandle{};
  std::array<bool, kMaxFragSamplers> boundFragSampValid{};
  std::array<std::uint64_t, kMaxVertSamplers> boundVertSampHandle{};
  std::array<bool, kMaxVertSamplers> boundVertSampValid{};
  bool hasBoundRasterizer = false;
  std::uint32_t lastFillMode = 0;
  std::uint32_t lastCullMode = 0;
  std::uint32_t lastDepthBiasBits = 0;
  std::uint32_t lastSlopeBiasBits = 0;
  std::uint32_t lastDepthClipMode = 0;
  bool hasBoundViewport = false;
  std::array<double, 6> lastViewport{};
  bool hasBoundScissor = false;
  std::array<std::uint64_t, 4> lastScissor{};
  bool hasBoundStencilRef = false;
  std::uint8_t lastStencilRef = 0;
  bool hasBoundBlendColor = false;
  std::uint32_t lastBlendColorRaw = 0;

  void resetPass() noexcept { *this = {}; }

  // Metal 4 argument tables (`vsTable` / `fsTable`) persist across render
  // passes within a CB. Reset only per-encoder render state while preserving
  // table slots (constants, VS banks, textures, samplers, vertex streams);
  // CB boundaries call invalidateAllConsts() and aux passes call invalidateAuxFsSlot0().
  void resetPassPreserveMetal4Tables() noexcept {
    lastBoundPsoHandle = 0;
    hasBoundRasterizer = false;
    lastFillMode = 0;
    lastCullMode = 0;
    lastDepthBiasBits = 0;
    lastSlopeBiasBits = 0;
    lastDepthClipMode = 0;
    hasBoundViewport = false;
    lastViewport = {};
    hasBoundScissor = false;
    lastScissor = {};
    hasBoundStencilRef = false;
    lastStencilRef = 0;
    hasBoundBlendColor = false;
    lastBlendColorRaw = 0;
  }

  void invalidateVsBank(std::uint32_t bank) noexcept {
    if (bank >= kVsBankCount) return;
    boundVsBankGpuAddr[bank] = 0;
    boundVsBankValid[bank] = false;
  }

  void invalidateAllConsts() noexcept {
    boundConstBufferHandle = {};
    boundConstOffset = {};
    boundVsBankGpuAddr.fill(0);
    boundVsBankValid.fill(false);
    boundPsBankGpuAddr.fill(0);
    boundPsBankValid.fill(false);
  }

  void invalidateAuxFsSlot0(bool touchedTexSamp0) noexcept {
    boundConstBufferHandle[1] = 0;
    boundConstOffset[1] = 0;
    if (touchedTexSamp0) {
      boundFragTexValid[0] = false;
      boundFragTexHandle[0] = 0;
      boundFragSampValid[0] = false;
      boundFragSampHandle[0] = 0;
      auxTouchedTexSamp0 = true;
    }
  }

  [[nodiscard]] bool decideVsBankBind(unsigned bank, std::uint64_t gpuAddr) noexcept {
    if (bank >= kVsBankCount) return true;
    if (!generated::shadowDecideSimpleHandleBind(boundVsBankValid[bank], boundVsBankGpuAddr[bank],
                                                 gpuAddr)) {
      return false;
    }
    boundVsBankGpuAddr[bank] = gpuAddr;
    boundVsBankValid[bank] = true;
    return true;
  }

  [[nodiscard]] bool decidePsBankBind(unsigned bank, std::uint64_t gpuAddr) noexcept {
    if (bank >= kPsBankCount) return true;
    if (!generated::shadowDecideSimpleHandleBind(boundPsBankValid[bank], boundPsBankGpuAddr[bank],
                                                 gpuAddr)) {
      return false;
    }
    boundPsBankGpuAddr[bank] = gpuAddr;
    boundPsBankValid[bank] = true;
    return true;
  }

  void invalidateAllTextures() noexcept {
    boundFragTexValid.fill(false);
    boundFragTexHandle.fill(0);
    boundVertTexValid.fill(false);
    boundVertTexHandle.fill(0);
  }

  void invalidateAllStreams() noexcept {
    boundStreamValid.fill(false);
    boundStreamBufferHandle.fill(0);
    boundStreamOffset.fill(0);
    boundStreamStride.fill(0);
  }

  [[nodiscard]] bool decidePsoBind(std::uint64_t psoHandle) noexcept {
    if (!generated::shadowDecidePsoBind(lastBoundPsoHandle, psoHandle)) {
      return false;
    }
    lastBoundPsoHandle = psoHandle;
    return true;
  }

  [[nodiscard]] BufferBindAction decideConstBind(unsigned stage, std::uint64_t handle,
                                                 std::uint64_t offset) noexcept {
    if (stage >= kConstStages) return BufferBindAction::SetBuffer;
    const auto action = static_cast<BufferBindAction>(generated::shadowDecideConstBind(
        boundConstBufferHandle[stage], boundConstOffset[stage], handle, offset));
    if (action != BufferBindAction::Skip) {
      boundConstBufferHandle[stage] = handle;
      boundConstOffset[stage] = offset;
    }
    return action;
  }

  [[nodiscard]] BufferBindAction decideStreamBind(unsigned slot, std::uint64_t handle,
                                                  std::uint64_t offset,
                                                  std::uint32_t stride = 0u) noexcept {
    if (slot >= kMaxStreams) return BufferBindAction::SetBuffer;
    const auto action = static_cast<BufferBindAction>(generated::shadowDecideStreamBind(
        boundStreamValid[slot], boundStreamBufferHandle[slot], boundStreamOffset[slot],
        boundStreamStride[slot], handle, offset, stride));
    if (action != BufferBindAction::Skip) {
      boundStreamBufferHandle[slot] = handle;
      boundStreamOffset[slot] = offset;
      boundStreamStride[slot] = stride;
      boundStreamValid[slot] = true;
    }
    return action;
  }

  [[nodiscard]] bool decideFragTexBind(unsigned slot, std::uint64_t handle) noexcept {
    if (slot >= kMaxFragSamplers) return true;
    if (!generated::shadowDecideSimpleHandleBind(boundFragTexValid[slot], boundFragTexHandle[slot],
                                                 handle)) {
      return false;
    }
    boundFragTexHandle[slot] = handle;
    boundFragTexValid[slot] = true;
    return true;
  }

  [[nodiscard]] bool decideVertTexBind(unsigned slot, std::uint64_t handle) noexcept {
    if (slot >= kMaxVertSamplers) return true;
    if (!generated::shadowDecideSimpleHandleBind(boundVertTexValid[slot], boundVertTexHandle[slot],
                                                 handle)) {
      return false;
    }
    boundVertTexHandle[slot] = handle;
    boundVertTexValid[slot] = true;
    return true;
  }

  [[nodiscard]] bool decideFragSampBind(unsigned slot, std::uint64_t handle) noexcept {
    if (slot >= kMaxFragSamplers) return true;
    if (!generated::shadowDecideSimpleHandleBind(boundFragSampValid[slot],
                                                 boundFragSampHandle[slot], handle)) {
      return false;
    }
    boundFragSampHandle[slot] = handle;
    boundFragSampValid[slot] = true;
    return true;
  }

  [[nodiscard]] bool decideVertSampBind(unsigned slot, std::uint64_t handle) noexcept {
    if (slot >= kMaxVertSamplers) return true;
    if (!generated::shadowDecideSimpleHandleBind(boundVertSampValid[slot],
                                                 boundVertSampHandle[slot], handle)) {
      return false;
    }
    boundVertSampHandle[slot] = handle;
    boundVertSampValid[slot] = true;
    return true;
  }

  struct RasterizerBindDelta {
    bool initClipWinding = false;
    bool fillChanged = false;
    bool cullChanged = false;
    bool biasChanged = false;
    bool depthClipChanged = false;
    [[nodiscard]] bool any() const noexcept {
      return initClipWinding || fillChanged || cullChanged || biasChanged || depthClipChanged;
    }
  };

  [[nodiscard]] RasterizerBindDelta decideRasterizerBindDelta(
      std::uint32_t fillMode, std::uint32_t cullMode, std::uint32_t depthBiasBits,
      std::uint32_t slopeBiasBits, std::uint32_t depthClipMode = 0u) noexcept {
    const auto d = generated::shadowDecideRasterizerDelta(
        hasBoundRasterizer, lastFillMode, lastCullMode, lastDepthBiasBits, lastSlopeBiasBits,
        lastDepthClipMode, fillMode, cullMode, depthBiasBits, slopeBiasBits, depthClipMode);
    const RasterizerBindDelta delta{d.initClipWinding, d.fillChanged, d.cullChanged, d.biasChanged,
                                    d.depthClipChanged};
    lastFillMode = fillMode;
    lastCullMode = cullMode;
    lastDepthBiasBits = depthBiasBits;
    lastSlopeBiasBits = slopeBiasBits;
    lastDepthClipMode = depthClipMode;
    hasBoundRasterizer = true;
    return delta;
  }

  [[nodiscard]] bool decideRasterizerBind(std::uint32_t fillMode, std::uint32_t cullMode,
                                          std::uint32_t depthBiasBits, std::uint32_t slopeBiasBits,
                                          std::uint32_t depthClipMode = 0u) noexcept {
    return decideRasterizerBindDelta(fillMode, cullMode, depthBiasBits, slopeBiasBits,
                                     depthClipMode)
        .any();
  }

  [[nodiscard]] bool decideViewportBind(double originX, double originY, double width, double height,
                                        double znear, double zfar) noexcept {
    const std::array<double, 6> next{originX, originY, width, height, znear, zfar};
    if (hasBoundViewport && std::memcmp(lastViewport.data(), next.data(), sizeof(next)) == 0) {
      return false;
    }
    lastViewport = next;
    hasBoundViewport = true;
    return true;
  }

  [[nodiscard]] bool decideScissorBind(std::uint64_t x, std::uint64_t y, std::uint64_t width,
                                       std::uint64_t height) noexcept {
    const std::array<std::uint64_t, 4> next{x, y, width, height};
    if (hasBoundScissor && std::memcmp(lastScissor.data(), next.data(), sizeof(next)) == 0) {
      return false;
    }
    lastScissor = next;
    hasBoundScissor = true;
    return true;
  }

  [[nodiscard]] bool decideStencilRefBind(std::uint8_t stencilRef) noexcept {
    if (hasBoundStencilRef && lastStencilRef == stencilRef) {
      return false;
    }
    lastStencilRef = stencilRef;
    hasBoundStencilRef = true;
    return true;
  }

  [[nodiscard]] bool decideBlendColorBind(std::uint32_t rawArgb) noexcept {
    if (hasBoundBlendColor && lastBlendColorRaw == rawArgb) {
      return false;
    }
    lastBlendColorRaw = rawArgb;
    hasBoundBlendColor = true;
    return true;
  }
};

}  // namespace dxmt9::direct_wire
