#pragma once

#include <cstdio>
#include <string>
#include <string_view>

namespace dxmt9::util {

struct LeanValidatorReply {
  bool valid = false;
  std::string reason;
};

// Shared Unix/macOS RAII subprocess manager for Lean 4 certified validator
// binaries (`dxmt9-shader-{d3dbc,air,msl}-validator`, `dxmt9-tbdr-validator`,
// `dxmt9-cross-validator`). Never compiled on Windows PE builds.
class LeanValidatorProcess {
public:
  LeanValidatorProcess() = default;
  ~LeanValidatorProcess();

  LeanValidatorProcess(const LeanValidatorProcess&) = delete;
  LeanValidatorProcess& operator=(const LeanValidatorProcess&) = delete;

  bool start(const std::string& validatorPath, std::string* outError = nullptr);
  bool isRunning() const noexcept { return writeFp_ != nullptr && readFd_ >= 0 && pid_ > 0; }
  const std::string& binaryPath() const noexcept { return path_; }
  bool lastReadTimedOut() const noexcept { return lastReadTimedOut_; }

  bool sendLineAndRead(std::string_view line, std::string& outReply);
  LeanValidatorReply sendBlock(std::string_view beginCmd, std::string_view endCmd,
                               std::string_view traceText);
  void close() noexcept;

  static int readTimeoutMs() noexcept;

private:
  bool readLine(std::string& outReply);

  int pid_ = -1;
  std::FILE* writeFp_ = nullptr;
  int readFd_ = -1;
  std::string readBuf_;
  bool lastReadTimedOut_ = false;
  std::string path_;
};

}  // namespace dxmt9::util
