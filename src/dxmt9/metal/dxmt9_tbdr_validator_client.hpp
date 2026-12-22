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
  bool isRunning() const noexcept { return writeFp_ != nullptr && readFp_ != nullptr && pid_ > 0; }
  const std::string& binaryPath() const noexcept { return path_; }

  TbdrValidatorVerdict validateDagTrace(std::string_view traceV1Text);
  TbdrValidatorVerdict validateReorderTrace(std::string_view traceV1Text);
  TbdrValidatorVerdict validateFusionTrace(std::string_view traceV1Text);
  TbdrValidatorVerdict validatePsCoordTrace(std::string_view traceV1Text);
  void close() noexcept;

private:
  TbdrValidatorVerdict sendBlock(std::string_view beginCmd, std::string_view endCmd,
                                 std::string_view traceText);
  bool sendLineAndRead(std::string_view line, std::string& outReply);
  bool readLine(std::string& outReply);

  int pid_ = -1;
  std::FILE* writeFp_ = nullptr;
  std::FILE* readFp_ = nullptr;
  std::string path_;
};

std::string serializeDagTraceV1(const ChunkPassDag& dag);
std::string serializeReorderTraceV1(std::span<const ChunkPassDag::DagEvent> events,
                                    const PassReorderPlan& plan);
std::string serializeFusionTraceV1(const MultiSubpassFusionRequest& req,
                                   const MultiSubpassFusionPlan& plan);
std::string serializePsCoordTraceV1(const dxmt9::d3d9bc::ShaderIR& module,
                                    const std::array<PsSamplerTileCoordProof, 16>& proofs);

}  // namespace dxmt9::direct_wire
