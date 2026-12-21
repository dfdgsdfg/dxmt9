// @formal-binding: domain=shader lean=Dxmt9AirValidator.Validator
#include "dxmt9_shader_air_validator_client.hpp"

#include "config/config.hpp"

#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <cstring>
#include <mutex>
#include <vector>

namespace dxmt9::air {
namespace {

constexpr const char* kDefaultValidatorPath =
    "formal/lean/.lake/build/bin/dxmt9-shader-air-validator";

std::mutex& runtimeValidatorMutex() {
  static std::mutex mu;
  return mu;
}

AirValidatorClient& runtimeValidatorClient() {
  static AirValidatorClient client;
  return client;
}

std::atomic<std::uint64_t>& validatedCounter() {
  static std::atomic<std::uint64_t> c{0};
  return c;
}

std::atomic<std::uint64_t>& rejectedCounter() {
  static std::atomic<std::uint64_t> c{0};
  return c;
}

std::atomic<std::uint64_t>& errorCounter() {
  static std::atomic<std::uint64_t> c{0};
  return c;
}

void setCloExec(int fd) noexcept {
  const int flags = ::fcntl(fd, F_GETFD);
  if (flags >= 0) {
    (void)::fcntl(fd, F_SETFD, flags | FD_CLOEXEC);
  }
}

}  // namespace

AirValidatorClient::~AirValidatorClient() {
  close();
}

bool AirValidatorClient::start(const std::string& validatorPath, std::string* outError) {
  close();
  if (validatorPath.empty()) {
    if (outError) *outError = "empty validator path";
    return false;
  }
  if (::access(validatorPath.c_str(), X_OK) != 0) {
    if (outError) {
      *outError = std::string("validator not executable: ") + std::strerror(errno);
    }
    return false;
  }

  int toChild[2]{-1, -1};
  int fromChild[2]{-1, -1};
  if (::pipe(toChild) != 0) {
    if (outError) *outError = std::string("pipe(toChild) failed: ") + std::strerror(errno);
    return false;
  }
  if (::pipe(fromChild) != 0) {
    if (outError) *outError = std::string("pipe(fromChild) failed: ") + std::strerror(errno);
    ::close(toChild[0]);
    ::close(toChild[1]);
    return false;
  }

  setCloExec(toChild[1]);
  setCloExec(fromChild[0]);
#ifdef F_SETNOSIGPIPE
  (void)::fcntl(toChild[1], F_SETNOSIGPIPE, 1);
#endif

  const pid_t pid = ::fork();
  if (pid < 0) {
    if (outError) *outError = std::string("fork failed: ") + std::strerror(errno);
    ::close(toChild[0]);
    ::close(toChild[1]);
    ::close(fromChild[0]);
    ::close(fromChild[1]);
    return false;
  }
  if (pid == 0) {
    ::dup2(toChild[0], STDIN_FILENO);
    ::dup2(fromChild[1], STDOUT_FILENO);
    ::close(toChild[0]);
    ::close(toChild[1]);
    ::close(fromChild[0]);
    ::close(fromChild[1]);
    std::vector<char> argv0(validatorPath.begin(), validatorPath.end());
    argv0.push_back('\0');
    char* argv[] = {argv0.data(), nullptr};
    ::execv(validatorPath.c_str(), argv);
    ::_exit(127);
  }

  ::close(toChild[0]);
  ::close(fromChild[1]);
  pid_ = static_cast<int>(pid);
  writeFp_ = ::fdopen(toChild[1], "w");
  readFp_ = ::fdopen(fromChild[0], "r");
  if (!writeFp_ || !readFp_) {
    if (!writeFp_) ::close(toChild[1]);
    if (!readFp_) ::close(fromChild[0]);
    if (outError) *outError = "fdopen failed for validator pipes";
    close();
    return false;
  }
  path_ = validatorPath;

  std::string pong;
  if (!sendLineAndRead("PING", pong) || pong != "PONG") {
    if (outError) {
      *outError = "validator PING handshake failed (got '" + pong + "')";
    }
    close();
    return false;
  }
  return true;
}

bool AirValidatorClient::sendLineAndRead(std::string_view line, std::string& outReply) {
  if (!isRunning()) {
    return false;
  }
  if (!line.empty() && std::fwrite(line.data(), 1, line.size(), writeFp_) != line.size()) {
    return false;
  }
  if (std::fputc('\n', writeFp_) != '\n' || std::fflush(writeFp_) != 0) {
    return false;
  }
  return readLine(outReply);
}

bool AirValidatorClient::readLine(std::string& outReply) {
  outReply.clear();
  if (!readFp_) {
    return false;
  }
  char buf[4096];
  bool sawAny = false;
  while (std::fgets(buf, sizeof(buf), readFp_) != nullptr) {
    sawAny = true;
    outReply.append(buf);
    if (!outReply.empty() && outReply.back() == '\n') {
      outReply.pop_back();
      break;
    }
  }
  if (!outReply.empty() && outReply.back() == '\r') {
    outReply.pop_back();
  }
  return sawAny;
}

AirValidatorVerdict AirValidatorClient::validateTrace(std::string_view traceV1Text) {
  if (!isRunning()) {
    return {false, "validator not running"};
  }
  if (std::fputs("BEGIN_TRACE\n", writeFp_) < 0) {
    close();
    return {false, "validator write failed"};
  }
  if (!traceV1Text.empty()) {
    if (std::fwrite(traceV1Text.data(), 1, traceV1Text.size(), writeFp_) != traceV1Text.size()) {
      close();
      return {false, "validator write failed"};
    }
    if (traceV1Text.back() != '\n' && std::fputc('\n', writeFp_) != '\n') {
      close();
      return {false, "validator write failed"};
    }
  }
  if (std::fputs("END_TRACE\n", writeFp_) < 0 || std::fflush(writeFp_) != 0) {
    close();
    return {false, "validator write failed"};
  }
  std::string reply;
  if (!readLine(reply) || reply.empty()) {
    close();
    return {false, "validator closed unexpectedly"};
  }
  if (reply == "VALID") {
    return {true, {}};
  }
  constexpr std::string_view kRejectPrefix = "REJECT ";
  if (reply.starts_with(kRejectPrefix)) {
    return {false, reply.substr(kRejectPrefix.size())};
  }
  return {false, reply};
}

void AirValidatorClient::close() noexcept {
  if (writeFp_) {
    (void)std::fputs("QUIT\n", writeFp_);
    (void)std::fflush(writeFp_);
    (void)std::fclose(writeFp_);
    writeFp_ = nullptr;
  }
  if (readFp_) {
    (void)std::fclose(readFp_);
    readFp_ = nullptr;
  }
  if (pid_ > 0) {
    int status = 0;
    (void)::waitpid(static_cast<pid_t>(pid_), &status, 0);
    pid_ = -1;
  }
  path_.clear();
}

RuntimeAirCertifyMode runtimeAirCertifyMode() noexcept {
  const auto val = util::getenvOptionalString("DXMT9_CERTIFY_AIR");
  if (!val || val->empty() || *val == "0") {
    return RuntimeAirCertifyMode::Off;
  }
  if (*val == "strict" || *val == "abort") {
    return RuntimeAirCertifyMode::Strict;
  }
  return RuntimeAirCertifyMode::Fallback;
}

std::string resolveRuntimeAirValidatorPath() {
  if (const auto val = util::getenvOptionalString("DXMT9_CERTIFY_AIR_VALIDATOR");
      val && !val->empty()) {
    return *val;
  }
  return std::string(kDefaultValidatorPath);
}

AirValidatorVerdict certifyRuntimeAirTrace(std::string_view traceV1Text) {
  std::lock_guard<std::mutex> lock(runtimeValidatorMutex());
  auto& client = runtimeValidatorClient();
  const std::string path = resolveRuntimeAirValidatorPath();
  if (!client.isRunning() || client.binaryPath() != path) {
    std::string err;
    if (!client.start(path, &err)) {
      errorCounter().fetch_add(1u, std::memory_order_relaxed);
      return {false, "validator launch failed (" + path + "): " + err};
    }
  }
  AirValidatorVerdict verdict = client.validateTrace(traceV1Text);
  if (verdict.valid) {
    validatedCounter().fetch_add(1u, std::memory_order_relaxed);
  } else if (!client.isRunning()) {
    errorCounter().fetch_add(1u, std::memory_order_relaxed);
  } else {
    rejectedCounter().fetch_add(1u, std::memory_order_relaxed);
  }
  return verdict;
}

RuntimeAirCertifyStats runtimeAirCertifyStats() noexcept {
  return RuntimeAirCertifyStats{
      .validated = validatedCounter().load(std::memory_order_relaxed),
      .rejected = rejectedCounter().load(std::memory_order_relaxed),
      .validatorErrors = errorCounter().load(std::memory_order_relaxed),
  };
}

void resetRuntimeAirCertifyStatsForTest() noexcept {
  validatedCounter().store(0u, std::memory_order_relaxed);
  rejectedCounter().store(0u, std::memory_order_relaxed);
  errorCounter().store(0u, std::memory_order_relaxed);
}

}  // namespace dxmt9::air
