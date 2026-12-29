#pragma once

#include "util/dxmt9_lean_validator_process.hpp"

#include <cstdint>
#include <string>
#include <string_view>

namespace dxmt9::msl {

struct MslValidatorVerdict {
  bool valid = false;
  std::string reason;
};

// Persistent line-buffered IPC client for `dxmt9-shader-msl-validator`
// (`OPT_TRACE_V1`, `ABI_TRACE_V1`, `PP_TRACE_V1`, `MSL_TRACE_V1`).
class MslValidatorClient {
public:
  MslValidatorClient() = default;
  ~MslValidatorClient() = default;

  MslValidatorClient(const MslValidatorClient&) = delete;
  MslValidatorClient& operator=(const MslValidatorClient&) = delete;

  bool start(const std::string& validatorPath, std::string* outError = nullptr);
  bool isRunning() const noexcept { return process_.isRunning(); }
  const std::string& binaryPath() const noexcept { return process_.binaryPath(); }

  MslValidatorVerdict validateOptTrace(std::string_view optTraceV1Text);
  MslValidatorVerdict validateAbiTrace(std::string_view abiTraceV1Text);
  MslValidatorVerdict validatePpTrace(std::string_view ppTraceV1Text);
  MslValidatorVerdict validateMslTrace(std::string_view mslTraceV1Text);
  void close() noexcept;

private:
  util::LeanValidatorProcess process_;
};

enum class RuntimeMslCertifyMode : std::uint8_t {
  Off = 0,
  Log = 1,
  Strict = 2,
};

struct RuntimeMslCertifyStats {
  std::uint64_t optValidated = 0;
  std::uint64_t abiValidated = 0;
  std::uint64_t ppValidated = 0;
  std::uint64_t mslValidated = 0;
  std::uint64_t rejected = 0;
  std::uint64_t validatorErrors = 0;
};

RuntimeMslCertifyMode runtimeMslCertifyMode() noexcept;
std::string resolveRuntimeMslValidatorPath();
MslValidatorVerdict certifyRuntimeOptTrace(std::string_view optTraceV1Text);
MslValidatorVerdict certifyRuntimeAbiTrace(std::string_view abiTraceV1Text);
MslValidatorVerdict certifyRuntimePpTrace(std::string_view ppTraceV1Text);
MslValidatorVerdict certifyRuntimeMslTrace(std::string_view mslTraceV1Text);
RuntimeMslCertifyStats runtimeMslCertifyStats() noexcept;
void resetRuntimeMslCertifyStatsForTest() noexcept;

}  // namespace dxmt9::msl
