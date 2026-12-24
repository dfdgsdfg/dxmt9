#pragma once

#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>

namespace dxmt9::d3dbc {

struct D3dbcValidatorVerdict {
  bool valid = false;
  std::string reason;
};

// Persistent line-buffered IPC client for `dxmt9-shader-d3dbc-validator`
// (`LOWER_TRACE_V1`).
class D3dbcValidatorClient {
public:
  D3dbcValidatorClient() = default;
  ~D3dbcValidatorClient();

  D3dbcValidatorClient(const D3dbcValidatorClient&) = delete;
  D3dbcValidatorClient& operator=(const D3dbcValidatorClient&) = delete;

  bool start(const std::string& validatorPath, std::string* outError = nullptr);
  bool isRunning() const noexcept { return writeFp_ != nullptr && readFd_ >= 0 && pid_ > 0; }
  const std::string& binaryPath() const noexcept { return path_; }

  D3dbcValidatorVerdict validateLowerTrace(std::string_view lowerTraceV1Text);
  void close() noexcept;

private:
  D3dbcValidatorVerdict sendBlock(std::string_view beginCmd, std::string_view endCmd,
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

enum class RuntimeD3dbcCertifyMode : std::uint8_t {
  Off = 0,
  Log = 1,
  Strict = 2,
};

struct RuntimeD3dbcCertifyStats {
  std::uint64_t validated = 0;
  std::uint64_t rejected = 0;
  std::uint64_t validatorErrors = 0;
};

RuntimeD3dbcCertifyMode runtimeD3dbcCertifyMode() noexcept;
std::string resolveRuntimeD3dbcValidatorPath();
D3dbcValidatorVerdict certifyRuntimeLowerTrace(std::string_view lowerTraceV1Text);
RuntimeD3dbcCertifyStats runtimeD3dbcCertifyStats() noexcept;
void resetRuntimeD3dbcCertifyStatsForTest() noexcept;

}  // namespace dxmt9::d3dbc
