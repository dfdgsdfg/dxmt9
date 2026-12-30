#pragma once

// @formal-binding: domain=direct_wire lean=Dxmt9State.BindingShadow tla=formal/tla/direct_wire/DirectWireStateRefinement.tla

#include "dxmt9/core_constants.hpp"
#include "dxmt9/device_c.h"
#include "dxmt9/thread_ownership.hpp"
#include "metal/abi/dxmt9_direct_wire_predicates.hpp"

#include <array>
#include <cstddef>
#include <span>

namespace dxmt9::direct_wire {

struct DirectWireHandleRef;

// A format can lack an aspect altogether. Only a supported aspect that
// was omitted from this encoder can require a later draw to reopen it.
struct OpenedPassAttachments {
  bool depth = false;
  bool stencil = false;
  std::uint8_t eagerColorMask = 0u;
  std::uint8_t pendingColorMask = 0u;
  std::uint8_t supportedDsMask = 6u;
  std::uint8_t omittedColorMask = 0u;
  bool unwrittenStencilElided = false;
  bool dsHazardReadOnly = false;
  bool colorHasMixedSrgb = false;

  constexpr std::uint8_t attachedDsMask() const noexcept {
    return (depth ? 2u : 0u) | (stencil ? 4u : 0u);
  }
};

struct DirectEncodeDefaults {
  core::Handle renderTarget0{};
  core::Handle depthStencil{};
  D9CViewport viewport{0, 0, 0, 0, 0.0f, 1.0f};
  D9CRect scissorRect{0, 0, 0, 0};
  bool zEnable = true;
  bool discardDepthStencilOnPresent = false;
  bool discardBackbufferOnPresent = true;
  bool preserveNonTargetState = false;
};

struct DirectConstBankRange {
  std::uint32_t minDirtyReg = 0;
  std::uint32_t maxDirtyReg = 0;
  void include(std::uint32_t start, std::uint32_t count) noexcept;
  void clear() noexcept { minDirtyReg = maxDirtyReg = 0; }
};

struct DirectUmaConstBankSlot {
  bool live = false;
  std::uint64_t cursor = 0u;
  std::uint64_t endCursor = 0u;
  std::uint32_t physOffset = 0u;
  std::uint32_t bytes = 0u;
};

struct DirectStreamBinding {
  core::Handle handle{};
  std::uint32_t handleIndex = D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX;
  std::uint32_t offset = 0, stride = 0, frequency = 1;
};
struct DirectLightSlot {
  D9CLight light{};
  bool enabled = false;
};

struct PendingClearState {
  std::uint8_t aspects = 0;
  std::uint32_t colorARGB = 0;
  float z = 1.0f;
  std::uint32_t stencil = 0;
  std::uint64_t colorClearOpId = 0u;
  std::uint64_t depthClearOpId = 0u;
  std::uint64_t stencilClearOpId = 0u;
  std::array<core::Handle, 4> renderTargets{};
  core::Handle depthStencil{};
  core::Handle defaultBackbufferHandle{};
  core::Handle autoDepthStencilHandle{};
  bool discardDepthStencilOnPresent = false;
  bool discardBackbufferOnPresent = true;
  bool canCoalesce(const PendingClearEligibilityInput& input,
                   const std::array<core::Handle, 4>& rts, core::Handle ds) const noexcept;
  bool coalesce(const PendingClearEligibilityInput& input, const D9CCommandChunkWireClear& clear,
                const std::array<core::Handle, 4>& rts, core::Handle ds,
                std::uint64_t opId = 0u) noexcept;
  bool mustFlushBefore(PendingClearFlushReason reason,
                       bool preservedAttachment = true) const noexcept;
  void reset() noexcept { *this = {}; }
};

// R-BACK-43.4: worker-owned. Values never borrow wire storage. The queue
// explicitly binds ownership after construction/bootstrap and before use.
struct DirectEncodeState {
  DirectEncodeState() { reset(); }
  std::array<std::uint32_t, 256> renderStates{};
  std::uint32_t wrapMaskLo = 0u;
  std::uint32_t wrapMaskHi = 0u;
  D9CViewport viewport{};
  D9CRect scissorRect{};
  std::array<DirectStreamBinding, 16> streams{};
  core::Handle indexBuffer{}, vertexShader{}, pixelShader{}, vertexDeclaration{};
  std::uint32_t indexBufferIndex = D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX;
  std::uint32_t fvf = 0;
  std::array<core::Handle, 20> textures{};
  std::uint32_t nonNullTextureMask = 0;
  std::array<std::array<std::uint32_t, 14>, 20> samplerStates{};
  std::array<std::array<std::uint32_t, 33>, 8> textureStageStates{};
  // Identity indexed directly by raw D3DTRANSFORMSTATETYPE (not core::XFORM_*);
  // includes all 256 world matrices (D3DTS_WORLD..D3DTS_WORLDMATRIX(255)).
  static constexpr std::uint32_t kTransformView = 2u;
  static constexpr std::uint32_t kTransformProjection = 3u;
  static constexpr std::uint32_t kTransformTextureBase = 16u;
  static constexpr std::uint32_t kTransformWorldBase = 256u;
  std::array<D9CMatrix, 512> transforms{};
  D9CMaterial material{};
  std::array<DirectLightSlot, 8> lights{};
  std::array<std::array<float, 4>, 6> clipPlanes{};
  std::array<core::Handle, 4> renderTargets{};
  core::Handle depthStencil{};
  core::Handle defaultBackbufferHandle{};
  core::Handle autoDepthStencilHandle{};
  bool discardDepthStencilOnPresent = false;
  bool discardBackbufferOnPresent = true;
  std::array<std::array<float, 4>, 256> vsConstF{};
  std::array<std::array<std::int32_t, 4>, 16> vsConstI{};
  std::array<std::uint32_t, 16> vsConstB{};
  std::array<std::array<float, 4>, 224> psConstF{};
  std::array<std::array<std::int32_t, 4>, 16> psConstI{};
  std::array<std::uint32_t, 16> psConstB{};
  // Wire order: VS F/I/B, PS F/I/B.
  std::array<DirectConstBankRange, 6> constDirtyRanges{};
  std::array<std::array<std::uint64_t, 4>, 2> dirtyConstFloatMask{};
  std::array<bool, 2> dirtyConstInt{};
  std::array<DirectUmaConstBankSlot, 11> umaVsBanks{};
  std::array<DirectUmaConstBankSlot, 7> umaPsBanks{};
  std::array<DirectUmaConstBankSlot, 2> umaFlat{};
  // Persistent ownership, independent of dirty masks consumed by each draw.
  // The stage shadow supplies [minDirtyReg, maxDirtyReg), the live slot the rest.
  std::array<DirectConstBankRange, 2> umaFlatOverlay{};
  const std::byte* umaConstRingCpuData = nullptr;
  std::uint32_t umaConstRingCapacity = 0u;
  std::uint64_t umaConstRingHighWater = 0u;
  // Encode-thread diagnostics only. Logical state copies never inherit them.
  bool countConstCopies = false;
  std::uint64_t flatShadowBytes = 0u, bankShadowBytes = 0u;
  std::uint64_t vsConstVersion = 1, psConstVersion = 1, renderPassGeneration = 0;
  std::uint64_t resetGeneration = 0;
  std::uint64_t vsBufferConstVersion = 1, psBufferConstVersion = 1;
  // Monotonic block tokens (0 == canonical reset defaults) let planning/replay snapshots
  // skip redundant copies of untouched cold FFP/constant tables in copyLogicalStateFrom().
  std::uint64_t transformsBlockVersion = 0u;
  std::uint64_t ffpColdBlockVersion = 0u;
  std::uint64_t tssBlockVersion = 0u;
  std::uint64_t samplerBlockVersion = 0u;
  std::uint64_t vsConstBlockVersion = 0u;
  std::uint64_t psConstBlockVersion = 0u;
  std::uint64_t ffpVsKeyVersion = 0u;
  std::uint64_t ffpPsKeyVersion = 0u;
  std::uint64_t ffpLightKeyVersion = 0u;
  std::uint64_t coldBlockVersionCursor_ = 0u;
  std::uint64_t allocColdBlockVersion() noexcept;
  DirectDirtyMask stateDirty = kAllEncoderDirtyBits;
  DirectDirtyMask encoderDirty = kAllEncoderDirtyBits;
  std::uint16_t dirtyStreamMask = 0xffff;
  bool streamFreqDirty = true;
  bool drawPredicatesDirty = true;
  std::uint32_t dirtyTextureMask = 0xfffff, dirtySamplerMask = 0xfffff,
                dirtySamplerStateOnlyMask = 0xfffff;
  PendingClearState pendingClear{};
  bool passOpen = false;
  bool openDsHasDepth = false;
  bool openDsHasStencil = false;
  std::uint8_t openDsOmittedMask = 0u;
  std::uint8_t openColorOmittedMask = 0u;
  bool openPassSrgbWrite = false;
  bool openUnwrittenStencilElided = false;
  bool openDsHazardReadOnly = false;
  bool openColorHasMixedSrgb = false;
  // Pending Unknown actions belong to the physical pass across chunk boundaries.
  std::uint8_t pendingDsStoreMask = 0u;
  std::uint8_t pendingColorStoreMask = 0u;
  std::array<core::Handle, 4> openRts{};
  core::Handle openDs{};
  ActivePassWriteTextures activeWriteTextures{};

  void bindToCurrentThread() noexcept { ownership_.bindToCurrentThread(); }
  void setUmaConstRing(const std::byte* cpuData, std::uint32_t capacity) noexcept;
  bool copyUmaFlatTo(std::uint32_t stage, std::span<std::byte> dst) const noexcept;
  bool materializeUmaBankToShadow(std::uint32_t stage, std::uint32_t bank) noexcept;
  bool materializeUmaFlatToShadow(std::uint32_t stage) noexcept;
  bool materializeAllUmaBanksToShadow(std::uint32_t stage) noexcept;
  void reset() noexcept;
  void copyLogicalStateFrom(const DirectEncodeState& src) noexcept;
  void applyDefaults(const DirectEncodeDefaults& defaults) noexcept;
  void applyResetExDefaults(const DirectEncodeDefaults& defaults) noexcept;
  void onRenderPassOpened(const std::array<core::Handle, 4>& rts, core::Handle ds,
                          const ActivePassWriteTextures& writes,
                          const OpenedPassAttachments& attached = {.depth = true, .stencil = true},
                          bool preserveMetal4Tables = false, bool srgbWriteEnable = false) noexcept;
  // PhysicalPassHints.Boundary and ReattachOmittedStencil.
  bool needsDsReopen(bool usesDepth, bool usesStencil) const noexcept {
    return (openDsOmittedMask & ((usesDepth ? 2u : 0u) | (usesStencil ? 4u : 0u))) != 0u;
  }
  // PassElisionRulesRefinement.NoLostColorWrite: reopen if a stripped color
  // slot is now written by a subsequent draw in the same logical pass.
  bool needsColorReopen(std::uint8_t drawColorWriteMask) const noexcept {
    return (openColorOmittedMask & drawColorWriteMask) != 0u;
  }
  void onRenderPassClosed() noexcept;
  bool checkActivePassRawHazard(std::uint64_t sampledOwningTex) const noexcept;
  // payload is the entire record payload beginning with WireDrawHeader.
  // Both APIs validate before mutating.
  bool applySparseSections(std::span<const std::byte> payload,
                           std::span<const core::Handle> resolvedHandles);
  bool applySparseSections(std::span<const std::byte> payload,
                           std::span<const DirectWireHandleRef> resolvedHandles);
  bool applyValidatedSparseSections(std::span<const std::byte> payload,
                                    std::span<const DirectWireHandleRef> resolvedHandles);
  bool applyConstantRecord(std::uint32_t recordType, std::span<const std::byte> payload);

private:
  template <class HandleEntry, bool Validated = false>
  bool sparse(std::span<const std::byte>, std::span<const HandleEntry>, bool apply);
  bool constants(unsigned bank, std::span<const std::byte>, bool apply);
  [[no_unique_address]] core::ThreadOwnershipToken ownership_{core::deferThreadOwnership};
};

}  // namespace dxmt9::direct_wire
