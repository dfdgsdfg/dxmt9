#pragma once

#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>

namespace dxmt9::air {

struct AirValidatorVerdict {
  bool valid = false;
  std::string reason;
};

// Persistent line-buffered IPC client for `dxmt9-shader-air-validator` (`TRACE_V1`).
class AirValidatorClient {
public:
  AirValidatorClient() = default;
  ~AirValidatorClient();

  AirValidatorClient(const AirValidatorClient&) = delete;
  AirValidatorClient& operator=(const AirValidatorClient&) = delete;

  bool start(const std::string& validatorPath, std::string* outError = nullptr);
  bool isRunning() const noexcept { return writeFp_ != nullptr && readFd_ >= 0 && pid_ > 0; }
  const std::string& binaryPath() const noexcept { return path_; }

  AirValidatorVerdict validateTrace(std::string_view traceV1Text);
  void close() noexcept;

private:
  bool sendLineAndRead(std::string_view line, std::string& outReply);
  bool readLine(std::string& outReply);

  int pid_ = -1;
  std::FILE* writeFp_ = nullptr;
  int readFd_ = -1;
  std::string readBuf_;
  bool lastReadTimedOut_ = false;
  std::string path_;
};

enum class RuntimeAirCertifyMode : std::uint8_t {
  Off = 0,
  Fallback = 1,
  Strict = 2,
};

struct RuntimeAirCertifyStats {
  std::uint64_t validated = 0;
  std::uint64_t rejected = 0;
  std::uint64_t validatorErrors = 0;
};

RuntimeAirCertifyMode runtimeAirCertifyMode() noexcept;
std::string resolveRuntimeAirValidatorPath();
AirValidatorVerdict certifyRuntimeAirTrace(std::string_view traceV1Text);
RuntimeAirCertifyStats runtimeAirCertifyStats() noexcept;
void resetRuntimeAirCertifyStatsForTest() noexcept;

}  // namespace dxmt9::air
