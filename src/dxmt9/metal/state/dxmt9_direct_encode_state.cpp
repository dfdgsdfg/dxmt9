// @formal-binding: domain=direct_wire lean=Dxmt9Semantics.TbdrPassKernelSemantics tla=formal/tla/direct_wire/DirectWireStateRefinement.tla
#include "metal/state/dxmt9_direct_encode_state.hpp"
#include "metal/state/dxmt9_direct_wire_storage.hpp"
#include "device_c_chunk_schema.hpp"
#include "d3d9_uma_const_ring.hpp"

#include <algorithm>
#include <atomic>
#include <bit>
#include <cstring>
#include <type_traits>
#if defined(__SSE2__)
#include <emmintrin.h>
#endif

namespace dxmt9::direct_wire {
namespace {
template <class T>
T load(std::span<const std::byte> bytes, std::size_t offset = 0) {
  T value;
  std::memcpy(&value, bytes.data() + offset, sizeof(value));
  return value;
}
bool fits(std::size_t size, std::uint64_t offset, std::uint64_t count) {
  return offset <= size && count <= size - offset;
}
std::uint64_t nextColdInstanceBase() noexcept {
  static std::atomic<std::uint64_t> nextInstanceSlot{1u};
  return nextInstanceSlot.fetch_add(1u, std::memory_order_relaxed) << 40u;
}
template <std::size_t N>
bool anyUmaBankLive(const std::array<DirectUmaConstBankSlot, N>& banks) noexcept {
  for (const auto& slot : banks) {
    if (slot.live) return true;
  }
  return false;
}
constexpr std::array<unsigned, 6> capacities{256, 16, 16, 224, 16, 16};
constexpr std::array<DirectDirtyMask, 6> constBits{
    DirectDirtyMask::VsConstF, DirectDirtyMask::VsConstI, DirectDirtyMask::VsConstB,
    DirectDirtyMask::PsConstF, DirectDirtyMask::PsConstI, DirectDirtyMask::PsConstB};
inline constexpr std::uint32_t kRenderStateFfpVsKeyBit = 1u << 29u;
inline constexpr std::uint32_t kRenderStateFfpPsKeyBit = 1u << 30u;
inline constexpr std::uint32_t kRenderStateDrawPredBit = 1u << 31u;
inline constexpr std::uint32_t kRenderStateMetaBits =
    kRenderStateFfpVsKeyBit | kRenderStateFfpPsKeyBit | kRenderStateDrawPredBit;

consteval std::array<std::uint32_t, 256> makeRenderStateDirtyTable() noexcept {
  std::array<std::uint32_t, 256> tbl{};
  for (unsigned s = 0u; s < 256u; ++s) {
    tbl[s] = generated::renderStateDirtyBits(s);
  }
  return tbl;
}

// Lean-extracted SSOT LUT (`Dxmt9Semantics.TbdrPassKernel.renderStateDirtyBits`)
// with FFP key-version bits (29/30) and `kRenderStateDrawPredBit` (31) across `Fin 256`.
inline constexpr std::array<std::uint32_t, 256> kRenderStateDirtyTable =
    makeRenderStateDirtyTable();
}  // namespace

void DirectConstBankRange::include(std::uint32_t start, std::uint32_t count) noexcept {
  if (!count) return;
  minDirtyReg = generated::constRangeIncludeMin(minDirtyReg, maxDirtyReg, start, count);
  maxDirtyReg = generated::constRangeIncludeMax(maxDirtyReg, start, count);
}

bool DirectEncodeState::materializeUmaBankToShadow(std::uint32_t stage,
                                                   std::uint32_t bank) noexcept {
  if (stage > 1u || bank >= d3d9::umaBankCount(stage)) return false;
  auto& slot = (stage == 0u) ? umaVsBanks[bank] : umaPsBanks[bank];
  if (!slot.live) return false;
  const std::uint32_t startReg = d3d9::umaBankStartReg(stage, bank);
  const std::uint32_t regCount = d3d9::umaBankRegCount(stage, bank);
  if (umaConstRingCpuData != nullptr && umaConstRingCapacity != 0u &&
      slot.physOffset <= umaConstRingCapacity &&
      slot.bytes <= umaConstRingCapacity - slot.physOffset) {
    void* dst = (stage == 0u) ? static_cast<void*>(&vsConstF[startReg])
                              : static_cast<void*>(&psConstF[startReg]);
    std::memcpy(dst, umaConstRingCpuData + slot.physOffset, slot.bytes);
    if (countConstCopies) bankShadowBytes += slot.bytes;
  }
  slot.live = false;
  for (std::uint32_t r = 0u; r < regCount; ++r) {
    const std::uint32_t reg = startReg + r;
    dirtyConstFloatMask[stage][reg >> 6u] |= (1ull << (reg & 63u));
  }
  constDirtyRanges[stage == 0u ? 0u : 3u].include(startReg, regCount);
  (stage == 0u ? vsConstBlockVersion : psConstBlockVersion) = allocColdBlockVersion();
  return true;
}

void DirectEncodeState::setUmaConstRing(const std::byte* cpuData, std::uint32_t capacity) noexcept {
  if (umaConstRingCpuData == cpuData && umaConstRingCapacity == capacity) return;
  // The caller still owns the old mapping until this returns.
  for (unsigned stage = 0; stage < 2u; ++stage) {
    if (materializeAllUmaBanksToShadow(stage)) {
      ++(stage == 0u ? vsBufferConstVersion : psBufferConstVersion);
      ++(stage == 0u ? vsConstVersion : psConstVersion);
      stateDirty = stateDirty | constBits[static_cast<std::size_t>(stage * 3u)];
    }
  }
  umaConstRingHighWater = 0u;
  umaConstRingCpuData = cpuData;
  umaConstRingCapacity = capacity;
}

// IndexedConstTransport.File. The destination is a fresh GPU slice, a planning
// copy or the shadow itself. Never write to a previously submitted GPU slice.
bool DirectEncodeState::copyUmaFlatTo(std::uint32_t stage,
                                      std::span<std::byte> dst) const noexcept {
  if (stage > 1u) return false;
  const auto& slot = umaFlat[stage];
  if (!slot.live || !umaConstRingCpuData || slot.bytes != dst.size() ||
      !fits(umaConstRingCapacity, slot.physOffset, slot.bytes))
    return false;
  const auto* base = umaConstRingCpuData + slot.physOffset;
  const auto& range = umaFlatOverlay[stage];
  if (!generated::umaFlatOverlayBoundsValid(range.minDirtyReg, range.maxDirtyReg, slot.bytes)) {
    return false;
  }
  const auto begin = range.minDirtyReg * 16u;
  const auto end = range.maxDirtyReg * 16u;
  if (begin) std::memcpy(dst.data(), base, begin);
  if (end > begin) {
    const auto* shadow = stage == 0u ? std::as_bytes(std::span(vsConstF)).data()
                                     : std::as_bytes(std::span(psConstF)).data();
    if (dst.data() != shadow) std::memcpy(dst.data() + begin, shadow + begin, end - begin);
  }
  if (end < slot.bytes) std::memcpy(dst.data() + end, base + end, slot.bytes - end);
  return true;
}

bool DirectEncodeState::materializeUmaFlatToShadow(std::uint32_t stage) noexcept {
  if (stage > 1u) return false;
  auto& slot = umaFlat[stage];
  if (!slot.live) return false;
  const std::uint32_t regCount = d3d9::umaBankRegCount(stage, d3d9::kUmaFlatBank);
  std::span<std::byte> shadow =
      stage == 0u ? std::span<std::byte>(std::as_writable_bytes(std::span(vsConstF)))
                  : std::span<std::byte>(std::as_writable_bytes(std::span(psConstF)));
  if (!copyUmaFlatTo(stage, shadow)) return false;
  auto& overlay = umaFlatOverlay[stage];
  if (countConstCopies) {
    flatShadowBytes += slot.bytes - (overlay.maxDirtyReg - overlay.minDirtyReg) * 16u;
  }
  overlay.clear();
  slot.live = false;
  if (stage == 0u) {
    dirtyConstFloatMask[0].fill(~0ull);
  } else {
    dirtyConstFloatMask[1] = {~0ull, ~0ull, ~0ull, 0x00000000ffffffffull};
  }
  constDirtyRanges[stage == 0u ? 0u : 3u].include(0u, regCount);
  (stage == 0u ? vsConstBlockVersion : psConstBlockVersion) = allocColdBlockVersion();
  return true;
}

bool DirectEncodeState::materializeAllUmaBanksToShadow(std::uint32_t stage) noexcept {
  if (stage > 1u) return false;
  bool any = materializeUmaFlatToShadow(stage);
  const std::uint32_t count = d3d9::umaBankCount(stage);
  for (std::uint32_t b = 0u; b < count; ++b) {
    if (materializeUmaBankToShadow(stage, b)) any = true;
  }
  return any;
}

void DirectEncodeState::copyLogicalStateFrom(const DirectEncodeState& src) noexcept {
  renderStates = src.renderStates;
  wrapMaskLo = src.wrapMaskLo;
  wrapMaskHi = src.wrapMaskHi;
  viewport = src.viewport;
  scissorRect = src.scissorRect;
  streams = src.streams;
  indexBuffer = src.indexBuffer;
  vertexShader = src.vertexShader;
  pixelShader = src.pixelShader;
  vertexDeclaration = src.vertexDeclaration;
  indexBufferIndex = src.indexBufferIndex;
  fvf = src.fvf;
  textures = src.textures;
  nonNullTextureMask = src.nonNullTextureMask;
  if (generated::coldBlockNeedsCopy(samplerBlockVersion, src.samplerBlockVersion)) {
    samplerStates = src.samplerStates;
    samplerBlockVersion = src.samplerBlockVersion;
  }
  if (generated::coldBlockNeedsCopy(tssBlockVersion, src.tssBlockVersion)) {
    textureStageStates = src.textureStageStates;
    tssBlockVersion = src.tssBlockVersion;
  }
  if (generated::coldBlockNeedsCopy(transformsBlockVersion, src.transformsBlockVersion)) {
    transforms = src.transforms;
    transformsBlockVersion = src.transformsBlockVersion;
  }
  if (generated::coldBlockNeedsCopy(ffpColdBlockVersion, src.ffpColdBlockVersion)) {
    material = src.material;
    lights = src.lights;
    clipPlanes = src.clipPlanes;
    ffpColdBlockVersion = src.ffpColdBlockVersion;
  }
  renderTargets = src.renderTargets;
  depthStencil = src.depthStencil;
  defaultBackbufferHandle = src.defaultBackbufferHandle;
  autoDepthStencilHandle = src.autoDepthStencilHandle;
  discardDepthStencilOnPresent = src.discardDepthStencilOnPresent;
  discardBackbufferOnPresent = src.discardBackbufferOnPresent;
  const bool srcHasUmaVs = src.umaFlat[0].live || anyUmaBankLive(src.umaVsBanks);
  const bool srcHasUmaPs = src.umaFlat[1].live || anyUmaBankLive(src.umaPsBanks);
  if (generated::coldBlockNeedsUmaConstCopy(srcHasUmaVs, vsConstBlockVersion,
                                            src.vsConstBlockVersion)) {
    if (!src.copyUmaFlatTo(0u, std::as_writable_bytes(std::span(vsConstF))))
      vsConstF = src.vsConstF;
    if (srcHasUmaVs && src.umaConstRingCpuData != nullptr && src.umaConstRingCapacity != 0u) {
      for (std::uint32_t b = 0u; b < d3d9::kUmaVsBankCount; ++b) {
        const auto& slot = src.umaVsBanks[b];
        if (slot.live && slot.physOffset <= src.umaConstRingCapacity &&
            slot.bytes <= src.umaConstRingCapacity - slot.physOffset) {
          std::memcpy(&vsConstF[d3d9::umaBankStartReg(0u, b)],
                      src.umaConstRingCpuData + slot.physOffset, slot.bytes);
        }
      }
    }
    vsConstI = src.vsConstI;
    vsConstB = src.vsConstB;
    vsConstBlockVersion = srcHasUmaVs ? allocColdBlockVersion() : src.vsConstBlockVersion;
  }
  if (generated::coldBlockNeedsUmaConstCopy(srcHasUmaPs, psConstBlockVersion,
                                            src.psConstBlockVersion)) {
    if (!src.copyUmaFlatTo(1u, std::as_writable_bytes(std::span(psConstF))))
      psConstF = src.psConstF;
    if (srcHasUmaPs && src.umaConstRingCpuData != nullptr && src.umaConstRingCapacity != 0u) {
      for (std::uint32_t b = 0u; b < d3d9::kUmaPsBankCount; ++b) {
        const auto& slot = src.umaPsBanks[b];
        if (slot.live && slot.physOffset <= src.umaConstRingCapacity &&
            slot.bytes <= src.umaConstRingCapacity - slot.physOffset) {
          std::memcpy(&psConstF[d3d9::umaBankStartReg(1u, b)],
                      src.umaConstRingCpuData + slot.physOffset, slot.bytes);
        }
      }
    }
    psConstI = src.psConstI;
    psConstB = src.psConstB;
    psConstBlockVersion = srcHasUmaPs ? allocColdBlockVersion() : src.psConstBlockVersion;
  }
  umaVsBanks = {};
  umaPsBanks = {};
  umaFlat = {};
  umaFlatOverlay = {};
  ++vsConstVersion;
  ++psConstVersion;
  ++vsBufferConstVersion;
  ++psBufferConstVersion;
  ++ffpVsKeyVersion;
  ++ffpPsKeyVersion;
  ++ffpLightKeyVersion;
  stateDirty = kAllEncoderDirtyBits;
  dirtyStreamMask = 0xffffu;
  streamFreqDirty = true;
  drawPredicatesDirty = true;
  dirtyTextureMask = 0xfffffu;
  dirtySamplerMask = 0xfffffu;
  dirtySamplerStateOnlyMask = 0xfffffu;
  dirtyConstFloatMask[0].fill(~0ull);
  dirtyConstFloatMask[1].fill(~0ull);
  dirtyConstInt = {true, true};
  constDirtyRanges[0] = {0u, 256u};
  constDirtyRanges[1] = {0u, 16u};
  constDirtyRanges[2] = {0u, 16u};
  constDirtyRanges[3] = {0u, 224u};
  constDirtyRanges[4] = {0u, 16u};
  constDirtyRanges[5] = {0u, 16u};
}

bool PendingClearState::canCoalesce(const PendingClearEligibilityInput& input,
                                    const std::array<core::Handle, 4>& rts,
                                    core::Handle ds) const noexcept {
  return generated::pendingClearCanCoalesceTargets(
      aspects, renderTargets == rts && depthStencil == ds, canCoalescePendingClear(input));
}
bool PendingClearState::coalesce(const PendingClearEligibilityInput& input,
                                 const D9CCommandChunkWireClear& clear,
                                 const std::array<core::Handle, 4>& rts, core::Handle ds,
                                 std::uint64_t opId) noexcept {
  if (clear.rectCount != input.rectCount || clear.flags != input.requestedAspects ||
      !canCoalesce(input, rts, ds))
    return false;
  if (input.requestedAspects & 1) {
    colorARGB = clear.colorARGB;
    colorClearOpId = opId;
  }
  if (input.requestedAspects & 2) {
    z = clear.z;
    depthClearOpId = opId;
  }
  if (input.requestedAspects & 4) {
    stencil = clear.stencil;
    stencilClearOpId = opId;
  }
  aspects |= input.requestedAspects;
  renderTargets = rts;
  depthStencil = ds;
  return true;
}
bool PendingClearState::mustFlushBefore(PendingClearFlushReason reason,
                                        bool preservedAttachment) const noexcept {
  return mustFlushPendingClearBefore(reason, aspects != 0, preservedAttachment);
}

void DirectEncodeState::applyDefaults(const DirectEncodeDefaults& defaults) noexcept {
  drawPredicatesDirty = true;
  streamFreqDirty = true;
  renderTargets[0] = defaults.renderTarget0;
  depthStencil = defaults.depthStencil;
  defaultBackbufferHandle = defaults.renderTarget0;
  autoDepthStencilHandle = defaults.depthStencil;
  discardDepthStencilOnPresent = defaults.discardDepthStencilOnPresent;
  discardBackbufferOnPresent = defaults.discardBackbufferOnPresent;
  viewport = defaults.viewport;
  scissorRect = defaults.scissorRect;
  renderStates[core::RS_Z_ENABLE] = defaults.zEnable ? 1u : 0u;
  ++ffpVsKeyVersion;
  ++ffpPsKeyVersion;
  ++ffpLightKeyVersion;
  stateDirty = encoderDirty = kAllEncoderDirtyBits;
}

void DirectEncodeState::applyResetExDefaults(const DirectEncodeDefaults& defaults) noexcept {
  DXMT9_ASSERT_OWNED_BY(ownership_);
  ++renderPassGeneration;
  ++resetGeneration;
  ++ffpVsKeyVersion;
  ++ffpPsKeyVersion;
  ++ffpLightKeyVersion;
  passOpen = false;
  openRts = {};
  openDs = {};
  openDsOmittedMask = 0u;
  openColorOmittedMask = 0u;
  openPassSrgbWrite = false;
  openUnwrittenStencilElided = false;
  openDsHazardReadOnly = false;
  openColorHasMixedSrgb = false;
  pendingDsStoreMask = 0u;
  pendingColorStoreMask = 0u;
  activeWriteTextures = {};
  pendingClear.reset();
  renderTargets = {defaults.renderTarget0, {}, {}, {}};
  depthStencil = defaults.depthStencil;
  defaultBackbufferHandle = defaults.renderTarget0;
  autoDepthStencilHandle = defaults.depthStencil;
  discardDepthStencilOnPresent = defaults.discardDepthStencilOnPresent;
  discardBackbufferOnPresent = defaults.discardBackbufferOnPresent;
  viewport = D9CViewport{
      0, 0, defaults.viewport.width, defaults.viewport.height, viewport.minZ, viewport.maxZ};
  scissorRect = defaults.scissorRect;
  const auto bits = DirectDirtyMask::RenderTargets | DirectDirtyMask::Viewport |
                    DirectDirtyMask::Scissor | DirectDirtyMask::FfpVs |
                    DirectDirtyMask::DrawVolatile | DirectDirtyMask::Pipeline;
  stateDirty = stateDirty | bits;
  encoderDirty = encoderDirty | bits;
}

void DirectEncodeState::reset() noexcept {
  DXMT9_ASSERT_OWNED_BY(ownership_);
  ++vsConstVersion;
  ++psConstVersion;
  ++vsBufferConstVersion;
  ++psBufferConstVersion;
  ++renderPassGeneration;
  ++resetGeneration;
  transformsBlockVersion = 0u;
  ffpColdBlockVersion = 0u;
  tssBlockVersion = 0u;
  samplerBlockVersion = 0u;
  vsConstBlockVersion = 0u;
  psConstBlockVersion = 0u;
  ++ffpVsKeyVersion;
  ++ffpPsKeyVersion;
  ++ffpLightKeyVersion;
  renderStates = {};
  wrapMaskLo = 0u;
  wrapMaskHi = 0u;
  // Canonical D3D9 scalar defaults, including float-valued states as raw bits.
  for (unsigned state : {7u, 14u, 16u, 136u, 137u, 141u, 142u, 161u})
    renderStates[state] = 1;
  for (unsigned state : {9u, 19u, 146u, 207u})
    renderStates[state] = 2;
  renderStates[8] = renderStates[22] = 3;
  renderStates[23] = 4;
  renderStates[20] = renderStates[145] = renderStates[208] = 1;
  renderStates[25] = renderStates[56] = renderStates[189] = 8;
  for (unsigned state : {53u, 54u, 55u, 171u, 186u, 187u, 188u, 209u})
    renderStates[state] = 1;
  for (unsigned state : {58u, 59u, 60u, 162u, 193u})
    renderStates[state] = 0xffffffffu;
  for (unsigned state : {168u, 190u, 191u, 192u})
    renderStates[state] = 15;
  for (unsigned state : {37u, 38u, 154u, 155u, 158u})
    renderStates[state] = std::bit_cast<std::uint32_t>(1.0f);
  renderStates[166] = std::bit_cast<std::uint32_t>(64.0f);
  renderStates[163] = 0;  // D3DPATCHEDGE_DISCRETE
  renderStates[148] = 0;
  renderStates[170] = 0;  // indexed vertex blend
  renderStates[172] = 3;  // D3DDEGREE_CUBIC
  renderStates[173] = 1;  // D3DDEGREE_LINEAR
  renderStates[178] = std::bit_cast<std::uint32_t>(1.0f);
  renderStates[179] = std::bit_cast<std::uint32_t>(1.0f);
  renderStates[182] = std::bit_cast<std::uint32_t>(1.0f);
  viewport = {};
  viewport.maxZ = 1.0f;
  scissorRect = {};
  streams = {};
  indexBuffer = vertexShader = pixelShader = vertexDeclaration = {};
  indexBufferIndex = D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX;
  fvf = 0;
  textures = {};
  nonNullTextureMask = 0;
  samplerStates = {};
  for (auto& sampler : samplerStates) {
    for (unsigned type : {1u, 2u, 3u, 5u, 6u, 10u})
      sampler[type] = 1;
  }
  textureStageStates = {};
  for (unsigned i = 0; i < textureStageStates.size(); ++i) {
    auto& stage = textureStageStates[i];
    stage[1] = i == 0 ? 4 : 1;
    stage[4] = i == 0 ? 2 : 1;
    stage[2] = stage[5] = 2;
    stage[3] = stage[6] = stage[26] = stage[27] = stage[28] = 1;
    stage[11] = i;
  }
  transforms = {};
  for (auto& matrix : transforms)
    for (unsigned i = 0; i < 4; ++i)
      matrix.m[i * 5] = 1.0f;
  material = {};
  material.diffuse = material.ambient = {1, 1, 1, 1};
  lights = {};
  clipPlanes = {};
  renderTargets = {};
  depthStencil = {};
  defaultBackbufferHandle = {};
  autoDepthStencilHandle = {};
  discardDepthStencilOnPresent = false;
  discardBackbufferOnPresent = true;
  vsConstF = {};
  vsConstI = {};
  vsConstB = {};
  umaVsBanks = {};
  umaPsBanks = {};
  umaFlat = {};
  umaFlatOverlay = {};
  psConstF = {};
  psConstI = {};
  psConstB = {};
  constDirtyRanges = {};
  for (unsigned bank = 0; bank < 6; ++bank)
    constDirtyRanges[bank].include(0, capacities[bank]);
  dirtyConstFloatMask[0].fill(~0ull);
  dirtyConstFloatMask[1] = {~0ull, ~0ull, ~0ull, 0x00000000ffffffffull};
  dirtyConstInt = {true, true};
  stateDirty = encoderDirty = kAllEncoderDirtyBits;
  dirtyStreamMask = 0xffff;
  streamFreqDirty = true;
  drawPredicatesDirty = true;
  dirtyTextureMask = dirtySamplerMask = dirtySamplerStateOnlyMask = 0xfffff;
  pendingClear.reset();
  onRenderPassClosed();
}

void DirectEncodeState::onRenderPassOpened(const std::array<core::Handle, 4>& rts, core::Handle ds,
                                           const ActivePassWriteTextures& writes,
                                           const OpenedPassAttachments& attached,
                                           bool preserveMetal4Tables,
                                           bool srgbWriteEnable) noexcept {
  DXMT9_ASSERT_OWNED_BY(ownership_);
  ++renderPassGeneration;
  passOpen = true;
  openDsHasDepth = static_cast<bool>(ds) && attached.depth;
  openDsHasStencil = static_cast<bool>(ds) && attached.stencil;
  openDsOmittedMask = ds ? (attached.supportedDsMask & ~attached.attachedDsMask()) : 0u;
  openColorOmittedMask = static_cast<std::uint8_t>(attached.omittedColorMask & 0xfu);
  openPassSrgbWrite = srgbWriteEnable;
  openUnwrittenStencilElided = attached.unwrittenStencilElided;
  openDsHazardReadOnly = attached.dsHazardReadOnly;
  openColorHasMixedSrgb = attached.colorHasMixedSrgb;
  pendingDsStoreMask = 0u;
  pendingColorStoreMask = 0u;
  openRts = rts;
  openDs = ds;
  activeWriteTextures = writes;
  if (preserveMetal4Tables) {
    // Metal 4 argument tables persist Streams, IndexBuffer, Textures, Samplers,
    // and Constants across render passes; preserve existing dirty bits while
    // re-dirtying per-encoder render-pass state.
    encoderDirty = encoderDirty | encoderDirtyAfterMetal4PassClose();
  } else {
    encoderDirty = encoderDirtyAfterPassOpen();
    dirtyStreamMask = 0xffff;
    dirtyTextureMask = dirtySamplerMask = dirtySamplerStateOnlyMask = 0xfffff;
    for (unsigned bank = 0; bank < 6; ++bank)
      constDirtyRanges[bank].include(0, capacities[bank]);
  }
}
void DirectEncodeState::onRenderPassClosed() noexcept {
  DXMT9_ASSERT_OWNED_BY(ownership_);
  passOpen = false;
  openDsHasDepth = false;
  openDsHasStencil = false;
  openDsOmittedMask = 0u;
  openColorOmittedMask = 0u;
  openPassSrgbWrite = false;
  openUnwrittenStencilElided = false;
  openDsHazardReadOnly = false;
  openColorHasMixedSrgb = false;
  pendingDsStoreMask = 0u;
  pendingColorStoreMask = 0u;
  openRts = {};
  openDs = {};
  activeWriteTextures = {};
}
bool DirectEncodeState::checkActivePassRawHazard(std::uint64_t sampledOwningTex) const noexcept {
  DXMT9_ASSERT_OWNED_BY(ownership_);
  return passOpen && hasActivePassRawHazard(activeWriteTextures, sampledOwningTex);
}

bool DirectEncodeState::constants(unsigned bank, std::span<const std::byte> bytes, bool apply) {
  if (bank >= 6 || bytes.size() < sizeof(D9CCommandChunkWireConstantRange)) return false;
  const auto range = load<D9CCommandChunkWireConstantRange>(bytes);
  const unsigned width = bank % 3 == 2 ? 4 : 16;
  if (range.startRegister > capacities[bank] ||
      range.registerCount > capacities[bank] - range.startRegister ||
      bytes.size() != sizeof(range) + std::uint64_t(range.registerCount) * width)
    return false;
  if (!apply || !range.registerCount) return true;
  std::array<void*, 6> files{vsConstF.data(), vsConstI.data(), vsConstB.data(),
                             psConstF.data(), psConstI.data(), psConstB.data()};
  auto* dst = static_cast<std::byte*>(files[bank]) + range.startRegister * width;
  const auto* srcBytes = bytes.data() + sizeof(range);
  bool anyChanged = false;
  const auto floatStage = bank / 3u;
  if ((bank == 0 || bank == 3) && umaFlat[floatStage].live &&
      range.registerCount <= d3d9::kUmaInlineFloatRegisters) {
    // IndexedConstTransport.Indexed. Gap bytes become shadow-owned before
    // widening. A covering bit-exact restore can bind the original file again.
    const auto& slot = umaFlat[floatStage];
    const auto* base = umaConstRingCpuData + slot.physOffset;
    auto& overlay = umaFlatOverlay[floatStage];
    const auto first = range.startRegister;
    const auto end = first + range.registerCount;
    const auto len = range.registerCount * 16u;
    const bool empty = overlay.maxDirtyReg == 0u;
    const bool disjoint = empty || first >= overlay.maxDirtyReg || end <= overlay.minDirtyReg;
    const bool covers = empty || (first <= overlay.minDirtyReg && end >= overlay.maxDirtyReg);
    const bool matchesBase =
        (disjoint || covers) &&
        !std::memcmp(base + static_cast<std::size_t>(first * 16u), srcBytes, len);
    if ((disjoint && matchesBase) ||
        (!empty && first >= overlay.minDirtyReg && end <= overlay.maxDirtyReg &&
         !std::memcmp(dst, srcBytes, len)))
      return true;
    if (covers && matchesBase) {
      overlay.clear();
    } else {
      if (!empty && disjoint) {
        const auto gapFirst = std::min(end, overlay.maxDirtyReg);
        const auto gapEnd = std::max(first, overlay.minDirtyReg);
        if (gapFirst < gapEnd) {
          const auto gapBytes = (gapEnd - gapFirst) * 16u;
          auto* shadow = static_cast<std::byte*>(files[bank]);
          const auto offset = static_cast<std::size_t>(gapFirst * 16u);
          std::memcpy(shadow + offset, base + offset, gapBytes);
          if (countConstCopies) flatShadowBytes += gapBytes;
        }
      }
      std::memcpy(dst, srcBytes, len);
      overlay.include(first, range.registerCount);
    }
    for (auto reg = first; reg < end; ++reg)
      dirtyConstFloatMask[floatStage][reg >> 6u] |= 1ull << (reg & 63u);
    anyChanged = true;
  } else if (bank == 0 || bank == 3) {
    const unsigned stage = bank == 0 ? 0u : 1u;
    if (materializeUmaFlatToShadow(stage)) {
      anyChanged = true;
    }
    const std::uint32_t firstBank = d3d9::umaBankForReg(stage, range.startRegister);
    const std::uint32_t lastBank =
        d3d9::umaBankForReg(stage, range.startRegister + range.registerCount - 1u);
    for (std::uint32_t b = firstBank; b <= lastBank; ++b) {
      if (materializeUmaBankToShadow(stage, b)) {
        anyChanged = true;
      }
    }
#if defined(__aarch64__)
    for (std::uint32_t r = 0; r < range.registerCount; ++r) {
      std::uint64_t a0, a1, b0, b1;
      std::memcpy(&a0, dst + r * 16u, 8u);
      std::memcpy(&a1, dst + r * 16u + 8u, 8u);
      std::memcpy(&b0, srcBytes + r * 16u, 8u);
      std::memcpy(&b1, srcBytes + r * 16u + 8u, 8u);
      if (((a0 ^ b0) | (a1 ^ b1)) != 0ull) {
        std::memcpy(dst + r * 16u, &b0, 8u);
        std::memcpy(dst + r * 16u + 8u, &b1, 8u);
        const std::uint32_t reg = range.startRegister + r;
        dirtyConstFloatMask[stage][reg >> 6] |= (1ull << (reg & 63u));
        anyChanged = true;
      }
    }
#elif defined(__SSE2__)
    for (std::uint32_t r = 0; r < range.registerCount; ++r) {
      const __m128i cur = _mm_loadu_si128(reinterpret_cast<const __m128i*>(dst + r * 16u));
      const __m128i nxt = _mm_loadu_si128(reinterpret_cast<const __m128i*>(srcBytes + r * 16u));
      if (_mm_movemask_epi8(_mm_cmpeq_epi32(cur, nxt)) != 0xffff) {
        _mm_storeu_si128(reinterpret_cast<__m128i*>(dst + r * 16u), nxt);
        const std::uint32_t reg = range.startRegister + r;
        dirtyConstFloatMask[stage][reg >> 6] |= (1ull << (reg & 63u));
        anyChanged = true;
      }
    }
#else
    for (std::uint32_t r = 0; r < range.registerCount; ++r) {
      std::uint64_t a0, a1, b0, b1;
      std::memcpy(&a0, dst + r * 16u, 8u);
      std::memcpy(&a1, dst + r * 16u + 8u, 8u);
      std::memcpy(&b0, srcBytes + r * 16u, 8u);
      std::memcpy(&b1, srcBytes + r * 16u + 8u, 8u);
      if (a0 != b0 || a1 != b1) {
        std::memcpy(dst + r * 16u, &b0, 8u);
        std::memcpy(dst + r * 16u + 8u, &b1, 8u);
        const std::uint32_t reg = range.startRegister + r;
        dirtyConstFloatMask[stage][reg >> 6] |= (1ull << (reg & 63u));
        anyChanged = true;
      }
    }
#endif
  } else {
    const std::size_t totalBytes = static_cast<std::size_t>(range.registerCount) * width;
    if (std::memcmp(dst, srcBytes, totalBytes) != 0) {
      std::memcpy(dst, srcBytes, totalBytes);
      anyChanged = true;
      if (bank == 1 || bank == 4) {
        dirtyConstInt[bank == 1 ? 0u : 1u] = true;
      }
    }
  }
  if (!anyChanged) return true;
  constDirtyRanges[bank].include(range.startRegister, range.registerCount);
  stateDirty = stateDirty | constBits[bank];
  if (bank < 3) {
    ++vsConstVersion;
    vsConstBlockVersion = allocColdBlockVersion();
  } else {
    ++psConstVersion;
    psConstBlockVersion = allocColdBlockVersion();
  }
  if (bank == 0 || bank == 1)
    ++vsBufferConstVersion;
  else if (bank == 3 || bank == 4)
    ++psBufferConstVersion;
  return true;
}
bool DirectEncodeState::applyConstantRecord(std::uint32_t type,
                                            std::span<const std::byte> payload) {
  DXMT9_ASSERT_OWNED_BY(ownership_);
  if (type < D9C_COMMAND_RECORD_SET_VS_CONST_F || type > D9C_COMMAND_RECORD_SET_PS_CONST_B)
    return false;
  return constants(type - D9C_COMMAND_RECORD_SET_VS_CONST_F, payload, true);
}

bool DirectEncodeState::applySparseSections(std::span<const std::byte> payload,
                                            std::span<const core::Handle> handles) {
  DXMT9_ASSERT_OWNED_BY(ownership_);
  return sparse(payload, handles, false) && sparse(payload, handles, true);
}

bool DirectEncodeState::applySparseSections(std::span<const std::byte> payload,
                                            std::span<const DirectWireHandleRef> handles) {
  DXMT9_ASSERT_OWNED_BY(ownership_);
  return sparse(payload, handles, false) && sparse(payload, handles, true);
}

bool DirectEncodeState::applyValidatedSparseSections(std::span<const std::byte> payload,
                                                     std::span<const DirectWireHandleRef> handles) {
  DXMT9_ASSERT_OWNED_BY(ownership_);
  return sparse<DirectWireHandleRef, true>(payload, handles, true);
}

std::uint64_t DirectEncodeState::allocColdBlockVersion() noexcept {
  if (coldBlockVersionCursor_ == 0u) [[unlikely]] {
    coldBlockVersionCursor_ = nextColdInstanceBase();
  }
  return ++coldBlockVersionCursor_;
}

template <class HandleEntry, bool Validated>
bool DirectEncodeState::sparse(std::span<const std::byte> payload,
                               std::span<const HandleEntry> handles, bool apply) {
  using D = DirectDirtyMask;
  if constexpr (!Validated) {
    if (payload.size() < sizeof(D9CCommandChunkWireDrawHeader)) return false;
  }
  const auto header = load<D9CCommandChunkWireDrawHeader>(payload);
  if constexpr (!Validated) {
    const auto tableEnd =
        std::uint64_t(header.sectionTableOffset) +
        std::uint64_t(header.sectionCount) * sizeof(D9CCommandChunkWireSectionDesc);
    if (header.reserved0 || header.sectionCount > D9C_COMMAND_CHUNK_SECTION_COUNT ||
        header.sectionTableOffset < sizeof(header) || header.sectionTableOffset % 4 ||
        !fits(payload.size(), header.sectionTableOffset,
              std::uint64_t(header.sectionCount) * sizeof(D9CCommandChunkWireSectionDesc)) ||
        header.sectionPayloadOffset < tableEnd || header.sectionPayloadOffset % 4 ||
        header.sectionPayloadOffset > payload.size())
      return false;
  }
  std::uint16_t previousKind = 0;
  std::uint64_t previousEnd = header.sectionPayloadOffset;
  (void)previousKind;
  (void)previousEnd;
  auto validHandle = [&](unsigned valid, unsigned index) noexcept -> bool {
    if constexpr (Validated) {
      (void)valid;
      (void)index;
      return true;
    } else {
      return valid <= 1 &&
             (index == D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX || index < handles.size()) &&
             (valid || index == D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX);
    }
  };
  auto handle = [&](unsigned index) noexcept -> core::Handle {
    if (index == D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX) return {};
    if constexpr (std::is_same_v<HandleEntry, core::Handle>)
      return handles[index];
    else
      return handles[index].handle;
  };
  const auto* const secDescs = reinterpret_cast<const D9CCommandChunkWireSectionDesc*>(
      payload.data() + header.sectionTableOffset);
  for (unsigned section = 0; section < header.sectionCount; ++section) {
    D9CCommandChunkWireSectionDesc desc;
    if constexpr (Validated) {
      desc = secDescs[section];
    } else {
      std::memcpy(&desc, secDescs + section, sizeof(desc));
      const auto* rule = d3d9::sectionRule(desc.kind);
      if (!rule || desc.kind <= previousKind || desc.elementSize != rule->elementSize ||
          desc.count > rule->maxCount || !desc.count || desc.payloadOffset < previousEnd ||
          desc.payloadOffset % rule->payloadAlignment ||
          !fits(payload.size(), desc.payloadOffset, desc.byteSize))
        return false;
      previousKind = desc.kind;
      previousEnd = std::uint64_t(desc.payloadOffset) + desc.byteSize;
    }
    if (desc.kind >= D9C_COMMAND_CHUNK_SECTION_VS_CONST_F &&
        desc.kind <= D9C_COMMAND_CHUNK_SECTION_PS_CONST_B) {
      const auto bytes = payload.subspan(desc.payloadOffset, desc.byteSize);
      if constexpr (!Validated) {
        if (bytes.size() < sizeof(D9CCommandChunkWireConstantRange) ||
            load<D9CCommandChunkWireConstantRange>(bytes).registerCount != desc.count)
          return false;
      }
      if (!constants(desc.kind - D9C_COMMAND_CHUNK_SECTION_VS_CONST_F, bytes, apply)) return false;
      continue;
    }
    const std::byte* const secData = payload.data() + desc.payloadOffset;
    if constexpr (!Validated) {
      if (desc.byteSize != std::uint64_t(desc.count) * desc.elementSize) return false;
    }
    if (desc.kind == D9C_COMMAND_CHUNK_SECTION_UMA_UP) [[unlikely]] {
      if constexpr (!Validated) {
        D9CCommandChunkWireUmaUp up;
        std::memcpy(&up, secData, sizeof(up));
        if (!d3d9::umaUpLayout(up.vertexBytes, up.indexBytes)
                 .fits(up.ringCursor, d3d9::kUmaConstRingDefaultCapacity))
          return false;
      }
      continue;
    }
    if (desc.kind == D9C_COMMAND_CHUNK_SECTION_UP_VERTEX_DATA ||
        desc.kind == D9C_COMMAND_CHUNK_SECTION_UP_INDEX_DATA) [[unlikely]] {
      continue;
    }

    D dirty = D::None;
    std::uint32_t previousSlot = 0;
    (void)previousSlot;
    switch (desc.kind) {
      case D9C_COMMAND_CHUNK_SECTION_RENDER_STATE: {
        for (unsigned i = 0; i < desc.count; ++i) {
          D9CCommandChunkWireRenderState v;
          std::memcpy(&v, secData + i * sizeof(v), sizeof(v));
          if (v.state >= renderStates.size()) return false;
          if (apply) {
            if (renderStates[v.state] == v.value) continue;
            renderStates[v.state] = v.value;
            if (v.state >= core::RS_WRAP0 && v.state < core::RS_WRAP0 + 8u) {
              const std::uint32_t shift = (v.state - core::RS_WRAP0) * 4u;
              wrapMaskLo = (wrapMaskLo & ~(0xfu << shift)) | ((v.value & 0xfu) << shift);
            } else if (v.state >= core::RS_WRAP8 && v.state < core::RS_WRAP8 + 8u) {
              const std::uint32_t shift = (v.state - core::RS_WRAP8) * 4u;
              wrapMaskHi = (wrapMaskHi & ~(0xfu << shift)) | ((v.value & 0xfu) << shift);
            }
            const std::uint32_t lutEntry = kRenderStateDirtyTable[v.state];
            dirty = dirty | static_cast<D>(lutEntry & ~kRenderStateMetaBits);
            if ((lutEntry & kRenderStateDrawPredBit) != 0u) {
              drawPredicatesDirty = true;
            }
            if ((lutEntry & kRenderStateFfpVsKeyBit) != 0u) {
              ++ffpVsKeyVersion;
            }
            if ((lutEntry & kRenderStateFfpPsKeyBit) != 0u) {
              ++ffpPsKeyVersion;
            }
          }
        }
        break;
      }
      case D9C_COMMAND_CHUNK_SECTION_TEXTURE: {
        for (unsigned i = 0; i < desc.count; ++i) {
          D9CCommandChunkWireTextureBinding v;
          std::memcpy(&v, secData + i * sizeof(v), sizeof(v));
          if constexpr (!Validated) {
            if (i && v.slot <= previousSlot) return false;
            previousSlot = v.slot;
            if (v.slot >= textures.size() || v.reserved0 || !validHandle(v.valid, v.handleIndex))
              return false;
          }
          if (!v.valid) continue;
          const auto newHandle = handle(v.handleIndex);
          if (apply) {
            const auto oldHandle = textures[v.slot];
            if (oldHandle == newHandle) continue;
            textures[v.slot] = newHandle;
            dirtyTextureMask |= 1u << v.slot;
            dirtySamplerMask |= 1u << v.slot;
            if (newHandle)
              nonNullTextureMask |= 1u << v.slot;
            else
              nonNullTextureMask &= ~(1u << v.slot);
            dirty = dirty | (D::Textures | D::Samplers);
            if (!pixelShader || (bool(oldHandle) != bool(newHandle)))
              dirty = dirty | (D::Pipeline | D::FfpPs);
          }
        }
        break;
      }
      case D9C_COMMAND_CHUNK_SECTION_STREAM: {
        for (unsigned i = 0; i < desc.count; ++i) {
          D9CCommandChunkWireStreamBinding v;
          std::memcpy(&v, secData + i * sizeof(v), sizeof(v));
          if constexpr (!Validated) {
            if (i && v.slot <= previousSlot) return false;
            previousSlot = v.slot;
            if (v.slot >= streams.size() || v.reserved0 || !validHandle(v.valid, v.handleIndex))
              return false;
          }
          if (!v.valid) continue;
          if (apply) {
            if (streams[v.slot].frequency != v.frequency) {
              streamFreqDirty = true;
            }
            streams[v.slot] = {handle(v.handleIndex), v.handleIndex, v.offset, v.stride,
                               v.frequency};
            dirtyStreamMask |= 1u << v.slot;
            dirty = dirty | D::Streams;
          }
        }
        break;
      }
      case D9C_COMMAND_CHUNK_SECTION_SHADER: {
        for (unsigned i = 0; i < desc.count; ++i) {
          D9CCommandChunkWireShaderBinding v;
          std::memcpy(&v, secData + i * sizeof(v), sizeof(v));
          if constexpr (!Validated) {
            if (i && v.stage <= previousSlot) return false;
            previousSlot = v.stage;
            if (v.stage > 1 || v.reserved0 || !validHandle(v.valid, v.handleIndex)) return false;
          }
          if (!v.valid) continue;
          if (apply) {
            const auto newH = handle(v.handleIndex);
            auto& slot = v.stage ? pixelShader : vertexShader;
            if (slot != newH) {
              slot = newH;
              dirty = dirty | (D::Pipeline | D::DrawVolatile);
            }
          }
        }
        break;
      }
      case D9C_COMMAND_CHUNK_SECTION_VERTEX_INPUT: {
        for (unsigned i = 0; i < desc.count; ++i) {
          D9CCommandChunkWireVertexInput v;
          std::memcpy(&v, secData + i * sizeof(v), sizeof(v));
          if constexpr (!Validated) {
            if (v.kind > 1 || !validHandle(v.valid, v.handleIndex) || (!v.valid && v.value) ||
                (!v.kind && v.handleIndex != D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX))
              return false;
          }
          if (!v.valid) continue;
          if (apply) {
            const auto newH = handle(v.handleIndex);
            if (fvf != v.value || vertexDeclaration != newH) {
              fvf = v.value;
              vertexDeclaration = newH;
              dirty = dirty | (D::Pipeline | D::Streams | D::FfpVs);
            }
          }
        }
        break;
      }
      case D9C_COMMAND_CHUNK_SECTION_INDEX_BUFFER: {
        for (unsigned i = 0; i < desc.count; ++i) {
          D9CCommandChunkWireIndexBinding v;
          std::memcpy(&v, secData + i * sizeof(v), sizeof(v));
          if constexpr (!Validated) {
            if (!validHandle(v.valid, v.handleIndex)) return false;
          }
          if (!v.valid) continue;
          if (apply) {
            const auto newH = handle(v.handleIndex);
            if (indexBuffer != newH || indexBufferIndex != v.handleIndex) {
              indexBuffer = newH;
              indexBufferIndex = v.handleIndex;
              dirty = dirty | D::IndexBuffer;
            }
          }
        }
        break;
      }
      case D9C_COMMAND_CHUNK_SECTION_RENDER_TARGET: {
        for (unsigned i = 0; i < desc.count; ++i) {
          D9CCommandChunkWireRenderTargetBinding v;
          std::memcpy(&v, secData + i * sizeof(v), sizeof(v));
          if constexpr (!Validated) {
            if (i && v.slot <= previousSlot) return false;
            previousSlot = v.slot;
            if (v.slot >= renderTargets.size() || v.reserved0 ||
                !validHandle(v.valid, v.handleIndex))
              return false;
          }
          if (!v.valid) continue;
          if (apply) {
            renderTargets[v.slot] = handle(v.handleIndex);
            drawPredicatesDirty = true;
            dirty = dirty | (D::RenderTargets | D::Pipeline | D::Viewport | D::Scissor);
          }
        }
        break;
      }
      case D9C_COMMAND_CHUNK_SECTION_DEPTH_STENCIL: {
        for (unsigned i = 0; i < desc.count; ++i) {
          D9CCommandChunkWireDepthStencilBinding v;
          std::memcpy(&v, secData + i * sizeof(v), sizeof(v));
          if constexpr (!Validated) {
            if (!validHandle(v.valid, v.handleIndex)) return false;
          }
          if (!v.valid) continue;
          if (apply) {
            depthStencil = handle(v.handleIndex);
            dirty = dirty | (D::RenderTargets | D::Pipeline);
          }
        }
        break;
      }
      case D9C_COMMAND_CHUNK_SECTION_VIEWPORT: {
        if (apply) {
          std::memcpy(&viewport, secData + (desc.count - 1u) * sizeof(D9CViewport),
                      sizeof(viewport));
          dirty = dirty | (D::Viewport | D::FfpVs | D::DrawVolatile);
        }
        break;
      }
      case D9C_COMMAND_CHUNK_SECTION_SCISSOR: {
        if (apply) {
          std::memcpy(&scissorRect, secData + (desc.count - 1u) * sizeof(D9CRect),
                      sizeof(scissorRect));
          dirty = dirty | D::Scissor;
        }
        break;
      }
      case D9C_COMMAND_CHUNK_SECTION_MATERIAL: {
        if (apply) {
          std::memcpy(&material, secData + (desc.count - 1u) * sizeof(D9CMaterial),
                      sizeof(material));
          ffpColdBlockVersion = allocColdBlockVersion();
          dirty = dirty | D::FfpVs;
        }
        break;
      }
      case D9C_COMMAND_CHUNK_SECTION_CLIP_PLANE: {
        bool ffpChanged = false;
        for (unsigned i = 0; i < desc.count; ++i) {
          D9CCommandChunkWireClipPlane v;
          std::memcpy(&v, secData + i * sizeof(v), sizeof(v));
          if constexpr (!Validated) {
            if (i && v.slot <= previousSlot) return false;
            previousSlot = v.slot;
            if (v.slot >= clipPlanes.size() || v.reserved0) return false;
          }
          if (apply) {
            std::copy_n(v.values, 4, clipPlanes[v.slot].begin());
            ffpChanged = true;
            dirty = dirty | (D::FfpVs | D::DrawVolatile);
          }
        }
        if (ffpChanged) {
          ffpColdBlockVersion = allocColdBlockVersion();
        }
        break;
      }
      case D9C_COMMAND_CHUNK_SECTION_TEXTURE_STAGE_STATE: {
        bool tssChanged = false;
        for (unsigned i = 0; i < desc.count; ++i) {
          D9CDrawPacketTextureStageState v;
          std::memcpy(&v, secData + i * sizeof(v), sizeof(v));
          if (v.stage >= textureStageStates.size() || v.type >= textureStageStates[0].size())
            return false;
          if (apply) {
            if (textureStageStates[v.stage][v.type] == v.value) continue;
            textureStageStates[v.stage][v.type] = v.value;
            tssChanged = true;
            dirty = dirty | (D::FfpVs | D::FfpPs | D::Pipeline);
          }
        }
        if (tssChanged) {
          tssBlockVersion = allocColdBlockVersion();
        }
        break;
      }
      case D9C_COMMAND_CHUNK_SECTION_SAMPLER_STATE: {
        bool sampChanged = false;
        for (unsigned i = 0; i < desc.count; ++i) {
          D9CDrawPacketSamplerState v;
          std::memcpy(&v, secData + i * sizeof(v), sizeof(v));
          if (v.sampler >= samplerStates.size() || v.type >= samplerStates[0].size()) return false;
          if (apply) {
            const auto oldValue = samplerStates[v.sampler][v.type];
            if (oldValue == v.value) continue;
            samplerStates[v.sampler][v.type] = v.value;
            dirtySamplerMask |= 1u << v.sampler;
            dirtySamplerStateOnlyMask |= 1u << v.sampler;
            sampChanged = true;
            if (v.type == core::SAMP_SRGB_TEXTURE) {
              dirty = dirty | D::Textures;
              dirtyTextureMask |= 1u << v.sampler;
            }
            if ((v.type == core::SAMP_MIPMAP_LOD_BIAS || v.type == core::SAMP_MAG_FILTER) &&
                (oldValue == core::kFourCcGet4 || v.value == core::kFourCcGet4))
              dirty = dirty | D::Pipeline;
            // Bias presence and Fetch4's point-filter gate participate in the key.
            if (v.type == core::SAMP_MIPMAP_LOD_BIAS ||
                (v.type == core::SAMP_MAG_FILTER &&
                 samplerStates[v.sampler][core::SAMP_MIPMAP_LOD_BIAS] == core::kFourCcGet4))
              dirty = dirty | D::Pipeline;
            dirty = dirty | D::Samplers;
          }
        }
        if (sampChanged) {
          samplerBlockVersion = allocColdBlockVersion();
        }
        break;
      }
      case D9C_COMMAND_CHUNK_SECTION_TRANSFORM: {
        bool xformChanged = false;
        for (unsigned i = 0; i < desc.count; ++i) {
          D9CDrawPacketTransform v;
          std::memcpy(&v, secData + i * sizeof(v), sizeof(v));
          if (v.reserved ||
              !(v.state == kTransformView || v.state == kTransformProjection ||
                (v.state >= kTransformTextureBase && v.state < kTransformTextureBase + 8u) ||
                (v.state >= kTransformWorldBase && v.state < kTransformWorldBase + 256u)))
            return false;
          if (apply) {
            transforms[v.state] = v.matrix;
            xformChanged = true;
            dirty = dirty | (v.state == kTransformProjection ? (D::FfpVs | D::FfpPs) : D::FfpVs);
          }
        }
        if (xformChanged) {
          transformsBlockVersion = allocColdBlockVersion();
        }
        break;
      }
      case D9C_COMMAND_CHUNK_SECTION_LIGHT: {
        bool ffpChanged = false;
        for (unsigned i = 0; i < desc.count; ++i) {
          D9CCommandChunkWireLight v;
          std::memcpy(&v, secData + i * sizeof(v), sizeof(v));
          if constexpr (!Validated) {
            if (i && v.slot <= previousSlot) return false;
            previousSlot = v.slot;
            if (v.slot >= lights.size() || v.reserved0) return false;
          }
          if (apply) {
            lights[v.slot].light = v.light;
            ffpChanged = true;
            dirty = dirty | (D::FfpVs | D::Pipeline);
          }
        }
        if (ffpChanged) {
          ffpColdBlockVersion = allocColdBlockVersion();
          ++ffpLightKeyVersion;
        }
        break;
      }
      case D9C_COMMAND_CHUNK_SECTION_LIGHT_ENABLE: {
        bool ffpChanged = false;
        for (unsigned i = 0; i < desc.count; ++i) {
          D9CCommandChunkWireLightEnable v;
          std::memcpy(&v, secData + i * sizeof(v), sizeof(v));
          if constexpr (!Validated) {
            if (i && v.slot <= previousSlot) return false;
            previousSlot = v.slot;
            if (v.slot >= lights.size() || v.enabled > 1) return false;
          }
          if (apply) {
            lights[v.slot].enabled = v.enabled;
            ffpChanged = true;
            dirty = dirty | (D::FfpVs | D::Pipeline);
          }
        }
        if (ffpChanged) {
          ffpColdBlockVersion = allocColdBlockVersion();
          ++ffpLightKeyVersion;
        }
        break;
      }
      case D9C_COMMAND_CHUNK_SECTION_UMA_CONST_BANK: {
        bool umaVsUpdated = false;
        bool umaPsUpdated = false;
        for (unsigned i = 0; i < desc.count; ++i) {
          D9CCommandChunkWireUmaConstBank v;
          std::memcpy(&v, secData + i * sizeof(v), sizeof(v));
          if (v.reserved != 0u || !d3d9::umaBankValid(v.stage, v.bank, v.regCount) ||
              (v.ringCursor & (d3d9::kUmaConstRingAlign - 1u)) != 0u) {
            return false;
          }
          if (!umaConstRingCpuData || !d3d9::umaConstRingCapacityValid(umaConstRingCapacity)) {
            return false;
          }
          const std::uint32_t physOff =
              static_cast<std::uint32_t>(v.ringCursor & (umaConstRingCapacity - 1u));
          const std::uint32_t bytes = static_cast<std::uint32_t>(v.regCount) * 16u;
          const std::uint32_t alignedSpan = d3d9::umaBankAlignedSpan(v.stage, v.bank);
          if (physOff > umaConstRingCapacity || bytes > umaConstRingCapacity - physOff) {
            return false;
          }
          if (apply) {
            if (d3d9::umaIsFlatBank(v.bank)) {
              if (v.stage == 0u) {
                umaVsBanks = {};
              } else {
                umaPsBanks = {};
              }
              umaFlatOverlay[v.stage].clear();
              auto& slot = umaFlat[v.stage];
              slot.live = true;
              slot.cursor = v.ringCursor;
              slot.endCursor = v.ringCursor + alignedSpan;
              slot.physOffset = physOff;
              slot.bytes = bytes;
              if (slot.endCursor > umaConstRingHighWater) {
                umaConstRingHighWater = slot.endCursor;
              }
            } else {
              (void)materializeUmaFlatToShadow(v.stage);
              auto& slot = (v.stage == 0u) ? umaVsBanks[v.bank] : umaPsBanks[v.bank];
              slot.live = true;
              slot.cursor = v.ringCursor;
              slot.endCursor = v.ringCursor + alignedSpan;
              slot.physOffset = physOff;
              slot.bytes = bytes;
              if (slot.endCursor > umaConstRingHighWater) {
                umaConstRingHighWater = slot.endCursor;
              }
            }
            if (v.stage == 0u) {
              ++vsConstVersion;
              ++vsBufferConstVersion;
              umaVsUpdated = true;
              dirty = dirty | D::VsConstF;
            } else {
              ++psConstVersion;
              ++psBufferConstVersion;
              umaPsUpdated = true;
              dirty = dirty | D::PsConstF;
            }
          }
        }
        if (umaVsUpdated) {
          vsConstBlockVersion = allocColdBlockVersion();
        }
        if (umaPsUpdated) {
          psConstBlockVersion = allocColdBlockVersion();
        }
        break;
      }
      default:
        return false;
    }
    if (apply && dirty != D::None) {
      stateDirty = stateDirty | dirty;
    }
  }
  return true;
}

}  // namespace dxmt9::direct_wire
