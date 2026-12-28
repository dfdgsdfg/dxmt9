#pragma once

// @formal-binding: domain=pass_lowering lean=Dxmt9TbdrValidator.LoweringValidator

#include "metal/state/dxmt9_direct_encode_state.hpp"

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace dxmt9::direct_wire {

class DirectMetalBackendOps;
struct ValidatedWireChunk;

inline constexpr std::uint64_t kTbdrWitnessRatDen = 1048576ull;  // 2^20

// Returns the lowest set subresource bit index (`0..63`), or `0` when `subMask == 0`
// (meaning "all subresources").
constexpr std::uint8_t tbdrFirstSubBit(std::uint64_t subMask) noexcept {
  if (subMask == 0u) return 0u;
  return static_cast<std::uint8_t>(std::countr_zero(subMask));
}

// Raw render-state + exact-rational geometry witness certifying a `fullOver` draw
// claim in `Dxmt9TbdrValidator.LoweringValidator` (`DFW`).
struct TbdrFullscreenWitness {
  bool valid = false;
  std::uint32_t alphaTestEnable = 0u;
  std::uint32_t alphaFunc = 8u;
  std::uint32_t stencilEnable = 0u;
  std::uint32_t stencilFunc = 8u;
  std::uint32_t twoSided = 0u;
  std::uint32_t stencilCcwFunc = 8u;
  std::uint32_t clipPlaneEnable = 0u;
  std::uint32_t fillMode = 3u;
  std::uint32_t cullMode = 1u;
  std::uint32_t zEnable = 0u;
  std::uint32_t zWriteEnable = 0u;
  std::uint32_t zFunc = 8u;
  std::uint32_t blendEnable = 0u;
  std::uint32_t srcBlend = 2u;
  std::uint32_t dstBlend = 1u;
  std::uint32_t blendOp = 1u;
  std::uint32_t sepAlpha = 0u;
  std::uint32_t srcBlendAlpha = 2u;
  std::uint32_t dstBlendAlpha = 1u;
  std::uint32_t blendOpAlpha = 1u;
  std::array<std::uint32_t, 4> cwe{0xfu, 0xfu, 0xfu, 0xfu};
  bool psUsesDiscard = false;
  std::uint8_t psWrittenMask = 0u;
  bool vsPassThroughOrPosT = false;
  bool hasDepth = false;
  std::uint32_t rtW = 0u;
  std::uint32_t rtH = 0u;
  std::uint32_t vpX = 0u;
  std::uint32_t vpY = 0u;
  std::uint32_t vpW = 0u;
  std::uint32_t vpH = 0u;
  std::uint32_t scEnable = 0u;
  std::int32_t scLeft = 0;
  std::int32_t scTop = 0;
  std::int32_t scRight = 0;
  std::int32_t scBottom = 0;
  bool isStrip = false;
  std::uint8_t ptCount = 0u;
  std::array<std::array<std::int64_t, 2>, 6> ptNum{};
};

bool populateTbdrWitnessPts(TbdrFullscreenWitness& w,
                            std::span<const std::array<float, 2>> pts) noexcept;

struct TbdrSubSampleRef {
  std::uint64_t texId = 0u;
  std::uint8_t aspect = 0u;
  std::uint64_t subMask = 0u;  // 0 = all subresources
};

struct TbdrLiveKey {
  std::uint64_t texId = 0u;
  std::uint8_t aspect = 0u;
  std::uint8_t subIdx = 0u;
};

struct TbdrLiveCandidate {
  std::uint64_t texId = 0u;
  std::uint8_t aspect = 0u;
  std::uint64_t subMask = 0u;  // 0 = all subresources
};

// Shared pure predicate backed by Lean-extracted `TbdrPassKernel` + `DepthStencil` SSOT.
struct TracedDrawAccess {
  std::uint8_t colorWriteMask = 0u;
  bool writesDepth = false;
  bool writesStencil = false;
  bool readsDepth = false;
  bool readsStencil = false;
};

TracedDrawAccess computeTracedDrawAccess(const DirectEncodeState& state,
                                         std::uint8_t dsSupportedAspectMask,
                                         std::array<std::uint64_t, 4> rtOwningIds) noexcept;

struct TbdrD3d9Op {
  enum class Kind : std::uint8_t {
    Clear = 0,
    Draw = 1,
    SurfaceOp = 2,
    Query = 3,
    Readback = 4,
    Present = 5,
  };

  Kind kind = Kind::Clear;
  std::uint64_t opId = 0u;
  std::array<std::uint64_t, 4> rts{};
  std::array<std::uint64_t, 4> rtSubMasks{};
  std::uint64_t ds = 0u;
  std::uint64_t dsSubMask = 0u;
  std::uint8_t aspects = 0u;
  bool fullCov = false;
  std::uint32_t cTag = 0u;
  std::uint32_t zTag = 0u;
  std::uint32_t sTag = 0u;

  std::uint8_t colorWriteMask = 0u;
  bool writesDepth = false;
  bool writesStencil = false;
  std::uint8_t fullOverColorMask = 0u;
  bool fullOverDepth = false;
  bool fullOverStencil = false;
  bool readsDepth = false;
  bool readsStencil = false;
  bool hasActiveQuery = false;
  std::vector<TbdrSubSampleRef> sampled{};
  TbdrFullscreenWitness fullscreenWitness{};

  std::uint64_t srcTex = 0u;
  std::uint8_t srcAsp = 0u;
  std::uint64_t srcSubMask = 0u;
  std::uint8_t srcSub = 0u;
  std::uint64_t dstTex = 0u;
  std::uint8_t dstAsp = 0u;
  std::uint64_t dstSubMask = 0u;
  bool fullOver = false;
  std::uint32_t valTag = 0u;

  std::uint64_t autoDs = 0u;
  bool discardBb = false;
  bool discardDs = false;
};

struct TbdrM4ColorAttach {
  std::uint64_t texId = 0u;
  std::uint8_t loadAct = 1u;   // 0=DontCare, 1=Load, 2=Clear
  std::uint8_t storeAct = 1u;  // 0=DontCare, 1=Store, 2=Unknown, 3=MsaaResolveOnly
  std::uint64_t clearOpId = 0u;
  std::uint32_t clearTag = 0u;
  bool isMemoryless = false;
  std::uint64_t subMask = 0u;  // 0 = all subresources
  std::uint64_t resolveTexId = 0u;
  std::uint32_t pixelFormat = 0u;
  bool isSrgb = false;
};

struct TbdrM4DsAttach {
  std::uint64_t texId = 0u;
  bool hasDepth = false;
  std::uint8_t dLoad = 1u;
  std::uint8_t dStore = 1u;
  std::uint64_t dClearOp = 0u;
  std::uint32_t dClearTag = 0u;
  bool hasStencil = false;
  std::uint8_t sLoad = 1u;
  std::uint8_t sStore = 1u;
  std::uint64_t sClearOp = 0u;
  std::uint32_t sClearTag = 0u;
  bool isMemoryless = false;
  std::uint64_t subMask = 0u;  // 0 = all subresources
};

struct TbdrMetal4Op {
  enum class Kind : std::uint8_t {
    Barrier = 0,
    FenceUpdate = 1,
    FenceWait = 2,
    PromoteMemoryless = 3,
    OpenPass = 4,
    SetSubpassMap = 5,
    Draw = 6,
    PartialClear = 7,
    ClosePass = 8,
    ComputeBlit = 9,
    Query = 10,
    Readback = 11,
    Present = 12,
  };

  Kind kind = Kind::Barrier;
  std::uint64_t opId = 0u;

  std::uint8_t prodMask = 0u;
  std::uint8_t consMask = 0u;
  bool deviceVis = false;
  std::uint8_t fenceSlot = 0u;
  std::uint64_t texId = 0u;

  std::vector<TbdrM4ColorAttach> colors{};
  bool hasDs = false;
  TbdrM4DsAttach ds{};
  std::array<std::uint8_t, 8> logToPhys{255u, 255u, 255u, 255u, 255u, 255u, 255u, 255u};
  std::vector<std::uint8_t> tileReadPhys{};

  std::uint8_t colorWriteMask = 0u;
  bool writesDepth = false;
  bool writesStencil = false;
  std::uint8_t fullOverColorMask = 0u;
  bool fullOverDepth = false;
  bool fullOverStencil = false;
  bool readsDepth = false;
  bool readsStencil = false;
  bool hasActiveQuery = false;
  std::vector<TbdrSubSampleRef> extSampled{};
  std::vector<std::uint64_t> tileReads{};
  // Actual bound PSO `[[color(k)]]` tile-input `(samplerSlot, logicalColorSlot)` bindings.
  bool hasShaderTileInputs = true;
  std::vector<std::pair<std::uint8_t, std::uint8_t>> shaderTileInputs{};

  std::uint8_t aspects = 0u;
  std::uint32_t cTag = 0u;
  std::uint32_t zTag = 0u;
  std::uint32_t sTag = 0u;
  bool clearFullCov = false;

  std::vector<std::uint8_t> finalColorStores{};
  std::uint8_t finalDepthStore = 0u;
  std::uint8_t finalStencilStore = 0u;

  std::uint64_t srcTex = 0u;
  std::uint8_t srcAsp = 0u;
  std::uint64_t srcSubMask = 0u;
  std::uint8_t srcSub = 0u;
  std::uint64_t dstTex = 0u;
  std::uint8_t dstAsp = 0u;
  std::uint64_t dstSubMask = 0u;
  bool fullOver = false;
  std::uint32_t valTag = 0u;
  std::uint8_t stageBit = 1u;

  std::uint64_t autoDs = 0u;
  bool discardBb = false;
  bool discardDs = false;
};

struct TbdrLoweringTrace {
  std::vector<std::pair<std::uint64_t, std::uint8_t>> initUndef;
  std::vector<std::uint64_t> initMemoryless;
  std::vector<TbdrLiveKey> liveOut;
  std::vector<TbdrD3d9Op> d3d9Ops;
  std::vector<TbdrMetal4Op> metal4Ops;

  void clear() noexcept {
    initUndef.clear();
    initMemoryless.clear();
    liveOut.clear();
    d3d9Ops.clear();
    metal4Ops.clear();
  }
  bool empty() const noexcept { return d3d9Ops.empty() && metal4Ops.empty(); }

  void recordBarrier(std::uint8_t prodMask, std::uint8_t consMask, bool deviceVis);
  void recordFenceUpdate(std::uint8_t slot, std::uint8_t prodMask);
  void recordFenceWait(std::uint8_t slot, std::uint8_t consMask);
  void recordPromoteMemoryless(std::uint64_t texId);
  void recordOpenPass(std::vector<TbdrM4ColorAttach> colors, bool hasDs, const TbdrM4DsAttach& ds,
                      std::array<std::uint8_t, 8> logToPhys);
  void recordSetSubpassMap(std::array<std::uint8_t, 8> logToPhys,
                           std::vector<std::uint8_t> tileReadPhys);
  void recordDraw(std::uint64_t opId, const TracedDrawAccess& access,
                  std::uint8_t fullOverColorMask, bool fullOverDepth, bool fullOverStencil,
                  std::vector<TbdrSubSampleRef> extSampled, std::vector<std::uint64_t> tileReads,
                  bool hasActiveQuery,
                  std::vector<std::pair<std::uint8_t, std::uint8_t>> shaderTileInputs = {},
                  bool hasShaderTileInputs = true);
  void recordPartialClear(std::uint64_t opId, std::uint8_t aspects, std::uint32_t cTag,
                          std::uint32_t zTag, std::uint32_t sTag, bool fullCov = false);
  void recordClosePass(std::vector<std::uint8_t> finalColorStores, std::uint8_t finalDepthStore,
                       std::uint8_t finalStencilStore);
  void recordComputeBlit(std::uint64_t opId, std::uint64_t srcTex, std::uint8_t srcAsp,
                         std::uint64_t dstTex, std::uint8_t dstAsp, bool fullOver,
                         std::uint32_t valTag, std::uint8_t stageBit = 1u,
                         std::uint64_t srcSubMask = 0u, std::uint64_t dstSubMask = 0u);
  void recordQuery(std::uint64_t opId);
  void recordReadback(std::uint64_t opId, std::uint64_t srcTex, std::uint8_t srcSub = 0u,
                      std::uint64_t srcSubMask = 0u);
  void recordPresent(std::uint64_t opId, std::uint64_t srcTex, std::uint64_t autoDs, bool discardBb,
                     bool discardDs, std::uint8_t srcSub = 0u, std::uint64_t srcSubMask = 0u);
};

struct TbdrLoweringSession {
  TbdrLoweringTrace trace{};
  std::uint64_t nextOpIdBase = 1u;
  std::vector<std::uint64_t> seenSurfaces{};
  std::vector<TbdrLiveCandidate> writtenLiveCandidates{};
  std::vector<TbdrLiveCandidate> discardedOnPresent{};
  std::vector<TbdrLiveCandidate> discardableOnPresentCandidates{};
  std::vector<std::uint64_t> observedSubMasks{};
  bool sawPresent = false;
  bool activeOcclusion = false;

  void reset() noexcept {
    trace.clear();
    nextOpIdBase = 1u;
    seenSurfaces.clear();
    writtenLiveCandidates.clear();
    discardedOnPresent.clear();
    discardableOnPresentCandidates.clear();
    observedSubMasks.clear();
    sawPresent = false;
    activeOcclusion = false;
  }
  bool empty() const noexcept { return trace.empty(); }
  std::uint64_t allocOpIdBase(std::uint32_t recordCount) noexcept {
    const std::uint64_t base = nextOpIdBase;
    nextOpIdBase += static_cast<std::uint64_t>(recordCount) + 1u;
    return base;
  }
  void snapshotSurfaceIfUnseen(core::Handle surface, const DirectMetalBackendOps& ops);
  void noteDiscardableSurface(core::Handle surface, const DirectMetalBackendOps& ops);
  void snapshotInitialSurfaces(const ValidatedWireChunk& chunk, const DirectEncodeState& state,
                               const DirectMetalBackendOps& ops);
  void finalizeLiveOut();
  void markSurfaceDiscardedOnPresent(std::uint64_t owningId, std::uint8_t aspectMask,
                                     std::uint64_t subMask = 0u);
};

bool extractD3d9ChunkOpsFromWire(const ValidatedWireChunk& chunk,
                                 const DirectEncodeState& initialState, DirectMetalBackendOps& ops,
                                 std::uint64_t opIdBase, TbdrLoweringSession& session);

std::string serializeLoweringTraceV1(const TbdrLoweringTrace& trace);

}  // namespace dxmt9::direct_wire
