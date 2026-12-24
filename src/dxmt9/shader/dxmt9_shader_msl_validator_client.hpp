#pragma once

#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>

namespace dxmt9::msl {

struct MslValidatorVerdict {
  bool valid = false;
  std::string reason;
};

// Persistent line-buffered IPC client for `dxmt9-shader-msl-validator`
// (`OPT_TRACE_V1`, `ABI_TRACE_V1`, `MSL_TRACE_V1`).
class MslValidatorClient {
public:
  MslValidatorClient() = default;
  ~MslValidatorClient();

  MslValidatorClient(const MslValidatorClient&) = delete;
  MslValidatorClient& operator=(const MslValidatorClient&) = delete;

  bool start(const std::string& validatorPath, std::string* outError = nullptr);
  bool isRunning() const noexcept { return writeFp_ != nullptr && readFd_ >= 0 && pid_ > 0; }
  const std::string& binaryPath() const noexcept { return path_; }

  MslValidatorVerdict validateOptTrace(std::string_view optTraceV1Text);
  MslValidatorVerdict validateAbiTrace(std::string_view abiTraceV1Text);
  MslValidatorVerdict validateMslTrace(std::string_view mslTraceV1Text);
  void close() noexcept;

private:
  MslValidatorVerdict sendBlock(std::string_view beginCmd, std::string_view endCmd,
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

enum class RuntimeMslCertifyMode : std::uint8_t {
  Off = 0,
  Log = 1,
  Strict = 2,
};

struct RuntimeMslCertifyStats {
  std::uint64_t optValidated = 0;
  std::uint64_t abiValidated = 0;
  std::uint64_t mslValidated = 0;
  std::uint64_t rejected = 0;
  std::uint64_t validatorErrors = 0;
};

RuntimeMslCertifyMode runtimeMslCertifyMode() noexcept;
std::string resolveRuntimeMslValidatorPath();
MslValidatorVerdict certifyRuntimeOptTrace(std::string_view optTraceV1Text);
MslValidatorVerdict certifyRuntimeAbiTrace(std::string_view abiTraceV1Text);
MslValidatorVerdict certifyRuntimeMslTrace(std::string_view mslTraceV1Text);
RuntimeMslCertifyStats runtimeMslCertifyStats() noexcept;
void resetRuntimeMslCertifyStatsForTest() noexcept;

}  // namespace dxmt9::msl
