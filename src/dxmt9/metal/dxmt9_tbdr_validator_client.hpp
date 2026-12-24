#pragma once

#include "dxmt9_chunk_pass_dag.hpp"
#include "dxmt9_tbdr_ps_coord_proof.hpp"
#include "dxmt9_tbdr_subpass_fusion.hpp"

#include <array>
#include <cstdio>
#include <span>
#include <string>
#include <string_view>

namespace dxmt9::direct_wire {

struct TbdrValidatorVerdict {
  bool valid = false;
  std::string reason;
};

// Persistent line-buffered IPC client for `dxmt9-tbdr-validator`.
class TbdrValidatorClient {
public:
  TbdrValidatorClient() = default;
  ~TbdrValidatorClient();

  TbdrValidatorClient(const TbdrValidatorClient&) = delete;
  TbdrValidatorClient& operator=(const TbdrValidatorClient&) = delete;

  bool start(const std::string& validatorPath, std::string* outError = nullptr);
  bool isRunning() const noexcept { return writeFp_ != nullptr && readFd_ >= 0 && pid_ > 0; }
  const std::string& binaryPath() const noexcept { return path_; }

  TbdrValidatorVerdict validateDagTrace(std::string_view traceV1Text);
  TbdrValidatorVerdict validateReorderTrace(std::string_view traceV1Text);
  TbdrValidatorVerdict validateFusionTrace(std::string_view traceV1Text);
  TbdrValidatorVerdict validatePsCoordTrace(std::string_view traceV1Text);
  TbdrValidatorVerdict validateIslandComposeTrace(std::string_view traceV1Text);
  TbdrValidatorVerdict validateEagerFallbackTrace(std::string_view traceV1Text);
  TbdrValidatorVerdict validateGeomAlignTrace(std::string_view traceV1Text);
  TbdrValidatorVerdict validateLoweringTrace(std::string_view traceV1Text);
  void close() noexcept;

private:
  TbdrValidatorVerdict sendBlock(std::string_view beginCmd, std::string_view endCmd,
                                 std::string_view traceText);
  bool sendLineAndRead(std::string_view line, std::string& outReply);
  bool readLine(std::string& outReply);

  int pid_ = -1;
  std::FILE* writeFp_ = nullptr;
  int readFd_ = -1;
  std::string readBuf_;
  bool lastReadTimedOut_ = false;
  std::string path_;
};

struct IslandComposeTraceInput {
  bool hasPrefixQuery = false;
  bool hasUmaBank = false;
  bool hasUmaRing = false;
  std::uint8_t claimedBlockerOrd = 0u;
  bool passOpen = false;
  std::uint32_t openedPasses = 0u;
  bool hintsValid = false;
  std::uint8_t explicitDs = 0u;
  std::uint8_t hintDs = 0u;
  std::uint8_t pendingDs = 0u;
  std::uint8_t claimedDs = 0u;
  std::uint8_t explicitColor = 0u;
  std::uint8_t hintColor = 0u;
  std::uint8_t pendingColor = 0u;
  std::uint8_t claimedColor = 0u;
  std::uint32_t islandLen = 0u;
  std::uint32_t pos = 0u;
  std::uint32_t chainLen = 0u;
  std::uint32_t candOrig = 0u;
  std::uint8_t evDsDiscardMask = 0u;
  std::span<const std::uint16_t> order{};
  std::span<const std::uint8_t> baseLiveFlags{};
  std::span<const std::uint8_t> claimedLiveFlags{};
  bool claimedHasInvertedTail = false;
  std::uint8_t claimedMergedDsDiscardMask = 0u;
};

struct EagerFallbackTraceInput {
  std::uint64_t openDs = 0u;
  bool perNBlocked = false;
  bool chunkEndCanDefer = false;
  bool reachedLookaheadEnd = false;
  bool clearSameNonNullDs = false;
  std::uint32_t clearRectCount = 0u;
  bool clearVpCovers = false;
  bool clearScEnabled = false;
  bool clearScCovers = false;
  bool clearPreservesUncleared = false;
  std::uint8_t clearReqAspects = 0u;
  std::uint8_t clearBackingAspects = 0u;
  std::span<const std::uint8_t> steps{};
  std::uint8_t claimedDiscardMask = 0u;
  bool claimedUndecided = false;
};

struct GeomAlignTraceInput {
  std::uint32_t alphaTestEnable = 0u;
  std::uint32_t alphaFunc = 8u;
  bool claimedAlphaAlways = true;
  std::uint32_t blendEnable = 0u;
  std::uint32_t srcBlend = 2u;
  std::uint32_t dstBlend = 1u;
  std::uint32_t blendOp = 1u;
  std::uint32_t sepAlphaEnable = 0u;
  std::uint32_t srcBlendAlpha = 2u;
  std::uint32_t dstBlendAlpha = 1u;
  std::uint32_t blendOpAlpha = 1u;
  bool claimedBlendOpaque = true;
  std::uint32_t colorOp = 4u;
  std::uint32_t texCoordIndex = 0u;
  std::uint32_t texTransformFlags = 0u;
  bool pointSpriteEnable = false;
  bool hasProgrammableVs = false;
  std::uint32_t stage = 0u;
  std::uint8_t claimedFfpTexcoordOrd = 0u;
  bool isTriangleStrip = false;
  std::uint32_t rtWidth = 0u;
  std::uint32_t rtHeight = 0u;
  std::uint32_t cullMode = 1u;
  std::span<const std::array<float, 2>> pts{};
  bool claimedCovered = false;
  bool claimedOpaqueOverwrite = false;
};

std::string serializeDagTraceV1(const ChunkPassDag& dag);
std::string serializeReorderTraceV1(std::span<const ChunkPassDag::DagEvent> events,
                                    const PassReorderPlan& plan);
std::string serializeFusionTraceV1(const MultiSubpassFusionRequest& req,
                                   const MultiSubpassFusionPlan& plan);
std::string serializePsCoordTraceV1(const dxmt9::d3d9bc::ShaderIR& module,
                                    const std::array<PsSamplerTileCoordProof, 16>& proofs);
std::string serializeIslandComposeTraceV1(const IslandComposeTraceInput& input);
std::string serializeEagerFallbackTraceV1(const EagerFallbackTraceInput& input);
std::string serializeGeomAlignTraceV1(const GeomAlignTraceInput& input);

enum class RuntimeTbdrCertifyMode : std::uint8_t {
  Off = 0,
  Log = 1,
  Strict = 2,
};

struct RuntimeTbdrCertifyStats {
  std::uint64_t validated = 0u;
  std::uint64_t rejected = 0u;
  std::uint64_t validatorErrors = 0u;
};

RuntimeTbdrCertifyMode runtimeTbdrCertifyMode() noexcept;
std::string resolveRuntimeTbdrValidatorPath();
TbdrValidatorVerdict certifyRuntimeTbdrLoweringTrace(std::string_view traceV1Text);
RuntimeTbdrCertifyStats runtimeTbdrCertifyStats() noexcept;
void resetRuntimeTbdrCertifyStatsForTest() noexcept;

}  // namespace dxmt9::direct_wire
