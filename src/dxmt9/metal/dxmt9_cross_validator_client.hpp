#pragma once

// @formal-binding: domain=pass_lowering lean=Dxmt9CrossValidator.TileEquivProof

#include "dxmt9/core.hpp"
#include "shader/dxmt9_draw_shader.hpp"

#include <array>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace dxmt9::direct_wire {

struct CrossValidatorVerdict {
  bool valid = false;
  std::string reason;
};

// Persistent line-buffered IPC client for `dxmt9-cross-validator`.
class CrossValidatorClient {
public:
  CrossValidatorClient() = default;
  ~CrossValidatorClient();

  CrossValidatorClient(const CrossValidatorClient&) = delete;
  CrossValidatorClient& operator=(const CrossValidatorClient&) = delete;

  bool start(const std::string& validatorPath, std::string* outError = nullptr);
  bool isRunning() const noexcept { return writeFp_ != nullptr && readFd_ >= 0 && pid_ > 0; }
  const std::string& binaryPath() const noexcept { return path_; }

  CrossValidatorVerdict validateCrossTrace(std::string_view traceV1Text);
  void close() noexcept;

private:
  CrossValidatorVerdict sendBlock(std::string_view beginCmd, std::string_view endCmd,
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

struct CrossShaderUsageClaim {
  bool isVs = false;
  std::uint32_t samplerMask = 0u;
  bool psUsesDiscard = false;
  bool psWritesDepth = false;
  std::uint8_t psWrittenColorMask = 0u;
  bool vsIsDirectNdcPassThrough = false;
  bool fragmentlessDepthOnly = false;
  std::array<std::int8_t, 8> vsPassthroughTexcoord{-1, -1, -1, -1, -1, -1, -1, -1};
  std::vector<std::pair<std::uint8_t, std::uint8_t>> fusedTilePairs;
};

struct CrossTbdrDrawContext {
  std::uint8_t colorWriteMask = 0u;
  std::uint8_t fullOverColorMask = 0u;
  bool fullOverDepth = false;
  std::uint8_t physColorCount = 0u;
  std::array<std::uint8_t, 8> logToPhys{255u, 255u, 255u, 255u, 255u, 255u, 255u, 255u};
  std::uint32_t boundSampledTexMask = 0u;
  std::uint32_t extSampledMask = 0u;
  bool hasDepthOrStencil = false;
  std::vector<std::uint8_t> tileReadPhys;
};

struct CrossTraceInput {
  CrossShaderUsageClaim usageClaim{};
  CrossTbdrDrawContext tbdrCtx{};
  std::optional<std::uint64_t> drawOpId{};
  std::optional<std::uint8_t> subpassIdx{};
  std::string_view serialIrText{};
  std::string_view d3dbcTraceText{};
  std::string_view optTraceText{};
  std::string_view abiTraceText{};
  std::string_view airTraceText{};
  std::string_view mslTraceText{};
  std::string_view loweringTraceText{};
  std::string_view psCoordTraceText{};
  std::string_view fusionTraceText{};
  std::vector<std::string> requiredSections{};
};

// Extracts the `PRE_IR` body (up to and including `END_IR`) from an AIR
// `TRACE_V1` certificate so it can be embedded in `BEGIN_SERIAL_IR`..`END_SERIAL_IR`.
std::string extractPreIrSectionFromAirTrace(std::string_view airTraceV1Text);

std::string serializeCrossTraceV1(const CrossTraceInput& input);

enum class RuntimeCrossCertifyMode : std::uint8_t {
  Off = 0,
  Log = 1,
  Strict = 2,
};

struct RuntimeCrossCertifyStats {
  std::uint64_t validated = 0u;
  std::uint64_t rejected = 0u;
  std::uint64_t validatorErrors = 0u;
  std::uint64_t emissionFailures = 0u;
  std::uint64_t skippedEmpty = 0u;
};

struct RuntimeCrossDrawCapture {
  std::uint64_t opId = 0u;
  core::ShaderRef psRef{};
  drawshader::ShaderSourceContext sourceCtx{};
  bool fastMath = true;
  CrossShaderUsageClaim usageClaim{};
  CrossTbdrDrawContext tbdrCtx{};
};

struct RuntimeCrossCertifyCapture {
  std::vector<RuntimeCrossDrawCapture> draws;

  void reset() noexcept { draws.clear(); }
  bool empty() const noexcept { return draws.empty(); }
};

RuntimeCrossCertifyMode runtimeCrossCertifyMode() noexcept;
std::string resolveRuntimeCrossValidatorPath();
CrossValidatorVerdict certifyRuntimeCrossTrace(std::string_view traceV1Text);
bool certifyRuntimeCrossSession(const RuntimeCrossCertifyCapture& capture,
                                std::string_view loweringTraceText,
                                RuntimeCrossCertifyMode mode);
RuntimeCrossCertifyStats runtimeCrossCertifyStats() noexcept;
void resetRuntimeCrossCertifyStatsForTest() noexcept;

}  // namespace dxmt9::direct_wire
