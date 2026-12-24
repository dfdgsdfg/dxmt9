// @formal-binding: domain=shader lean=Dxmt9MslValidator.MslValidator
#include "dxmt9_shader_msl_validator_client.hpp"

#include "config/config.hpp"

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <vector>

namespace dxmt9::msl {
namespace {

constexpr const char* kDefaultValidatorPath =
    "formal/lean/.lake/build/bin/dxmt9-shader-msl-validator";

std::mutex& runtimeValidatorMutex() {
  static std::mutex mu;
  return mu;
}

MslValidatorClient& runtimeValidatorClient() {
  static MslValidatorClient client;
  return client;
}

std::atomic<std::uint64_t>& optValidatedCounter() {
  static std::atomic<std::uint64_t> c{0};
  return c;
}

std::atomic<std::uint64_t>& abiValidatedCounter() {
  static std::atomic<std::uint64_t> c{0};
  return c;
}

std::atomic<std::uint64_t>& mslValidatedCounter() {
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

int validatorReadTimeoutMs() noexcept {
  const auto val = util::getenvOptionalString("DXMT9_CERTIFY_TIMEOUT_MS");
  if (!val || val->empty()) return 10000;
  char* end = nullptr;
  const long parsed = std::strtol(val->c_str(), &end, 10);
  if (end == val->c_str() || *end != '\0') return 10000;
  return static_cast<int>(std::clamp<long>(parsed, 50L, 600000L));
}

void setCloExec(int fd) noexcept {
  const int flags = ::fcntl(fd, F_GETFD);
  if (flags >= 0) {
    (void)::fcntl(fd, F_SETFD, flags | FD_CLOEXEC);
  }
}

MslValidatorVerdict runGlobalCertify(std::string_view kind, std::string_view text) {
  std::lock_guard<std::mutex> lock(runtimeValidatorMutex());
  auto& client = runtimeValidatorClient();
  const std::string path = resolveRuntimeMslValidatorPath();
  if (!client.isRunning() || client.binaryPath() != path) {
    std::string err;
    if (!client.start(path, &err)) {
      errorCounter().fetch_add(1u, std::memory_order_relaxed);
      return {false, "validator launch failed (" + path + "): " + err};
    }
  }
  MslValidatorVerdict verdict;
  if (kind == "opt") {
    verdict = client.validateOptTrace(text);
    if (verdict.valid) optValidatedCounter().fetch_add(1u, std::memory_order_relaxed);
  } else if (kind == "abi") {
    verdict = client.validateAbiTrace(text);
    if (verdict.valid) abiValidatedCounter().fetch_add(1u, std::memory_order_relaxed);
  } else {
    verdict = client.validateMslTrace(text);
    if (verdict.valid) mslValidatedCounter().fetch_add(1u, std::memory_order_relaxed);
  }
  if (!verdict.valid) {
    if (!client.isRunning()) {
      errorCounter().fetch_add(1u, std::memory_order_relaxed);
    } else {
      rejectedCounter().fetch_add(1u, std::memory_order_relaxed);
    }
  }
  return verdict;
}

}  // namespace

MslValidatorClient::~MslValidatorClient() {
  close();
}

bool MslValidatorClient::start(const std::string& validatorPath, std::string* outError) {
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
  if (!writeFp_) {
    ::close(toChild[1]);
    ::close(fromChild[0]);
    if (outError) *outError = "fdopen failed for validator pipes";
    close();
    return false;
  }
  readFd_ = fromChild[0];
  readBuf_.clear();
  lastReadTimedOut_ = false;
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

bool MslValidatorClient::sendLineAndRead(std::string_view line, std::string& outReply) {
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

bool MslValidatorClient::readLine(std::string& outReply) {
  outReply.clear();
  lastReadTimedOut_ = false;
  if (readFd_ < 0) return false;
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::milliseconds(validatorReadTimeoutMs());
  bool sawAny = false;
  char buf[4096];
  for (;;) {
    const std::size_t nlPos = readBuf_.find('\n');
    if (nlPos != std::string::npos) {
      outReply.assign(readBuf_, 0u, nlPos);
      readBuf_.erase(0u, nlPos + 1u);
      sawAny = true;
      break;
    }
    const auto now = std::chrono::steady_clock::now();
    if (now >= deadline) {
      lastReadTimedOut_ = true;
      return false;
    }
    const int remMs = static_cast<int>(std::max<std::int64_t>(
        1, std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count()));
    struct pollfd pfd{};
    pfd.fd = readFd_;
    pfd.events = POLLIN;
    const int pr = ::poll(&pfd, 1, remMs);
    if (pr < 0) {
      if (errno == EINTR) continue;
      return false;
    }
    if (pr == 0) {
      lastReadTimedOut_ = true;
      return false;
    }
    const ssize_t n = ::read(readFd_, buf, sizeof(buf));
    if (n > 0) {
      sawAny = true;
      readBuf_.append(buf, static_cast<std::size_t>(n));
      continue;
    }
    if (n < 0 && errno == EINTR) continue;
    if (!readBuf_.empty()) {
      outReply.swap(readBuf_);
      sawAny = true;
    }
    break;
  }
  if (!outReply.empty() && outReply.back() == '\r') {
    outReply.pop_back();
  }
  return sawAny;
}

MslValidatorVerdict MslValidatorClient::sendBlock(std::string_view beginCmd,
                                                  std::string_view endCmd,
                                                  std::string_view traceText) {
  if (!isRunning()) {
    return {false, "validator not running"};
  }
  if (std::fwrite(beginCmd.data(), 1, beginCmd.size(), writeFp_) != beginCmd.size() ||
      std::fputc('\n', writeFp_) != '\n') {
    close();
    return {false, "validator write failed"};
  }
  if (!traceText.empty()) {
    if (std::fwrite(traceText.data(), 1, traceText.size(), writeFp_) != traceText.size()) {
      close();
      return {false, "validator write failed"};
    }
    if (traceText.back() != '\n' && std::fputc('\n', writeFp_) != '\n') {
      close();
      return {false, "validator write failed"};
    }
  }
  if (std::fwrite(endCmd.data(), 1, endCmd.size(), writeFp_) != endCmd.size() ||
      std::fputc('\n', writeFp_) != '\n' || std::fflush(writeFp_) != 0) {
    close();
    return {false, "validator write failed"};
  }
  std::string reply;
  if (!readLine(reply) || reply.empty()) {
    const bool timedOut = lastReadTimedOut_;
    close();
    return {false, timedOut ? "validator read timed out" : "validator closed unexpectedly"};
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

MslValidatorVerdict MslValidatorClient::validateOptTrace(std::string_view optTraceV1Text) {
  return sendBlock("BEGIN_OPT_TRACE", "END_OPT_TRACE", optTraceV1Text);
}

MslValidatorVerdict MslValidatorClient::validateAbiTrace(std::string_view abiTraceV1Text) {
  return sendBlock("BEGIN_ABI_TRACE", "END_ABI_TRACE", abiTraceV1Text);
}

MslValidatorVerdict MslValidatorClient::validateMslTrace(std::string_view mslTraceV1Text) {
  return sendBlock("BEGIN_MSL_TRACE", "END_MSL_TRACE", mslTraceV1Text);
}

void MslValidatorClient::close() noexcept {
  const bool forceKill = lastReadTimedOut_;
  if (writeFp_) {
    if (!forceKill) {
      (void)std::fputs("QUIT\n", writeFp_);
      (void)std::fflush(writeFp_);
    }
    (void)std::fclose(writeFp_);
    writeFp_ = nullptr;
  }
  if (readFd_ >= 0) {
    (void)::close(readFd_);
    readFd_ = -1;
  }
  readBuf_.clear();
  if (pid_ > 0) {
    const pid_t pid = static_cast<pid_t>(pid_);
    int status = 0;
    bool reaped = false;
    if (!forceKill) {
      const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(100);
      while (std::chrono::steady_clock::now() < deadline) {
        const pid_t w = ::waitpid(pid, &status, WNOHANG);
        if (w == pid || (w < 0 && errno != EINTR)) {
          reaped = true;
          break;
        }
        ::usleep(2000);
      }
    }
    if (!reaped) {
      (void)::kill(pid, SIGKILL);
      while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {
      }
    }
    pid_ = -1;
  }
  lastReadTimedOut_ = false;
  path_.clear();
}

RuntimeMslCertifyMode runtimeMslCertifyMode() noexcept {
  const auto val = util::getenvOptionalString("DXMT9_CERTIFY_MSL");
  if (!val || val->empty() || *val == "0") {
    return RuntimeMslCertifyMode::Off;
  }
  if (*val == "strict" || *val == "abort") {
    return RuntimeMslCertifyMode::Strict;
  }
  return RuntimeMslCertifyMode::Log;
}

std::string resolveRuntimeMslValidatorPath() {
  if (const auto val = util::getenvOptionalString("DXMT9_CERTIFY_MSL_VALIDATOR");
      val && !val->empty()) {
    return *val;
  }
  return std::string(kDefaultValidatorPath);
}

MslValidatorVerdict certifyRuntimeOptTrace(std::string_view optTraceV1Text) {
  return runGlobalCertify("opt", optTraceV1Text);
}

MslValidatorVerdict certifyRuntimeAbiTrace(std::string_view abiTraceV1Text) {
  return runGlobalCertify("abi", abiTraceV1Text);
}

MslValidatorVerdict certifyRuntimeMslTrace(std::string_view mslTraceV1Text) {
  return runGlobalCertify("msl", mslTraceV1Text);
}

RuntimeMslCertifyStats runtimeMslCertifyStats() noexcept {
  return RuntimeMslCertifyStats{
      .optValidated = optValidatedCounter().load(std::memory_order_relaxed),
      .abiValidated = abiValidatedCounter().load(std::memory_order_relaxed),
      .mslValidated = mslValidatedCounter().load(std::memory_order_relaxed),
      .rejected = rejectedCounter().load(std::memory_order_relaxed),
      .validatorErrors = errorCounter().load(std::memory_order_relaxed),
  };
}

void resetRuntimeMslCertifyStatsForTest() noexcept {
  optValidatedCounter().store(0u, std::memory_order_relaxed);
  abiValidatedCounter().store(0u, std::memory_order_relaxed);
  mslValidatedCounter().store(0u, std::memory_order_relaxed);
  rejectedCounter().store(0u, std::memory_order_relaxed);
  errorCounter().store(0u, std::memory_order_relaxed);
}

}  // namespace dxmt9::msl
