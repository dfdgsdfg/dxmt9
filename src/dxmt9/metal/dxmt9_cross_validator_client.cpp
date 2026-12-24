// @formal-binding: domain=pass_lowering lean=Dxmt9CrossValidator.TileEquivProof
#include "dxmt9_cross_validator_client.hpp"

#include "config/config.hpp"
#include "dxmt9_tbdr_ps_coord_proof.hpp"
#include "dxmt9_tbdr_shader_usage.hpp"
#include "dxmt9_tbdr_validator_client.hpp"
#include "log/log.hpp"
#include "shader/dxmt9_shader_air_emitter.hpp"
#include "shader/dxmt9_shader_d3dbc_trace.hpp"
#include "shader/dxmt9_shader_decoder.hpp"
#include "shader/dxmt9_shader_msl_trace.hpp"
#include "shader/dxmt9_shader_runtime_abi.hpp"
#include "shader/dxmt9_shader_runtime_msl.hpp"
#include "shader/dxmt9_shader_ssa_ir.hpp"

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
#include <span>
#include <sstream>
#include <vector>

namespace dxmt9::direct_wire {
namespace {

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

void writeSection(std::ostringstream& os, std::string_view beginTag, std::string_view endTag,
                  std::string_view body) {
  if (body.empty()) return;
  os << beginTag << '\n' << body;
  if (body.back() != '\n') os << '\n';
  os << endTag << '\n';
}

constexpr std::string_view kDefaultCrossValidatorPath =
    "formal/lean/.lake/build/bin/dxmt9-cross-validator";

std::mutex& runtimeCrossValidatorMutex() noexcept {
  static std::mutex m;
  return m;
}

CrossValidatorClient& runtimeCrossValidatorClient() noexcept {
  static CrossValidatorClient client;
  return client;
}

std::atomic<std::uint64_t>& crossValidatedCounter() noexcept {
  static std::atomic<std::uint64_t> c{0u};
  return c;
}

std::atomic<std::uint64_t>& crossRejectedCounter() noexcept {
  static std::atomic<std::uint64_t> c{0u};
  return c;
}

std::atomic<std::uint64_t>& crossErrorCounter() noexcept {
  static std::atomic<std::uint64_t> c{0u};
  return c;
}

std::atomic<std::uint64_t>& crossEmissionFailCounter() noexcept {
  static std::atomic<std::uint64_t> c{0u};
  return c;
}

std::atomic<std::uint64_t>& crossSkippedEmptyCounter() noexcept {
  static std::atomic<std::uint64_t> c{0u};
  return c;
}

}  // namespace

CrossValidatorClient::~CrossValidatorClient() {
  close();
}

bool CrossValidatorClient::start(const std::string& validatorPath, std::string* outError) {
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

bool CrossValidatorClient::sendLineAndRead(std::string_view line, std::string& outReply) {
  if (!isRunning()) return false;
  if (!line.empty() && std::fwrite(line.data(), 1, line.size(), writeFp_) != line.size()) {
    return false;
  }
  if (std::fputc('\n', writeFp_) != '\n' || std::fflush(writeFp_) != 0) {
    return false;
  }
  return readLine(outReply);
}

bool CrossValidatorClient::readLine(std::string& outReply) {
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

CrossValidatorVerdict CrossValidatorClient::sendBlock(std::string_view beginCmd,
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

CrossValidatorVerdict CrossValidatorClient::validateCrossTrace(std::string_view traceV1Text) {
  return sendBlock("BEGIN_CROSS_TRACE", "END_CROSS_TRACE", traceV1Text);
}

void CrossValidatorClient::close() noexcept {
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

std::string extractPreIrSectionFromAirTrace(std::string_view airTraceV1Text) {
  std::ostringstream os;
  bool inPreIr = false;
  std::size_t pos = 0u;
  while (pos < airTraceV1Text.size()) {
    const std::size_t end = airTraceV1Text.find('\n', pos);
    const std::size_t lineEnd = (end == std::string_view::npos) ? airTraceV1Text.size() : end;
    const std::string_view line = airTraceV1Text.substr(pos, lineEnd - pos);
    if (!inPreIr) {
      if (line == "PRE_IR") {
        inPreIr = true;
      }
    } else {
      os << line << '\n';
      if (line == "END_IR") {
        return os.str();
      }
    }
    if (end == std::string_view::npos) break;
    pos = end + 1u;
  }
  return {};
}

std::string serializeCrossTraceV1(const CrossTraceInput& input) {
  std::ostringstream os;
  os << "CROSS_TRACE_V1\n";

  std::vector<std::string_view> reqs;
  if (!input.requiredSections.empty()) {
    reqs.reserve(input.requiredSections.size());
    for (const auto& s : input.requiredSections) {
      reqs.push_back(s);
    }
  } else {
    if (!input.serialIrText.empty()) reqs.push_back("SERIAL_IR");
    if (!input.d3dbcTraceText.empty()) reqs.push_back("D3DBC");
    if (!input.optTraceText.empty()) reqs.push_back("OPT_TRACE");
    if (!input.abiTraceText.empty()) reqs.push_back("ABI");
    if (!input.airTraceText.empty()) reqs.push_back("AIR_TRACE");
    if (!input.mslTraceText.empty()) reqs.push_back("MSL");
    if (!input.loweringTraceText.empty()) reqs.push_back("LOWERING");
    if (!input.psCoordTraceText.empty()) reqs.push_back("PS_COORD");
    if (!input.fusionTraceText.empty()) reqs.push_back("FUSION");
  }
  if (!reqs.empty()) {
    os << "REQUIRE";
    for (const std::string_view s : reqs) {
      os << ' ' << s;
    }
    os << '\n';
  }

  const auto& u = input.usageClaim;
  os << "USAGE " << (u.isVs ? 1u : 0u) << ' ' << u.samplerMask << ' ' << (u.psUsesDiscard ? 1u : 0u)
     << ' ' << (u.psWritesDepth ? 1u : 0u) << ' ' << static_cast<unsigned>(u.psWrittenColorMask)
     << ' ' << (u.vsIsDirectNdcPassThrough ? 1u : 0u) << ' ' << (u.fragmentlessDepthOnly ? 1u : 0u);
  for (std::int8_t t : u.vsPassthroughTexcoord) {
    os << ' ' << static_cast<int>(t);
  }
  os << ' ' << u.fusedTilePairs.size();
  for (const auto& [s, k] : u.fusedTilePairs) {
    os << ' ' << static_cast<unsigned>(s) << ' ' << static_cast<unsigned>(k);
  }
  os << '\n';

  const auto& tc = input.tbdrCtx;
  os << "TBDR_CTX " << static_cast<unsigned>(tc.colorWriteMask) << ' '
     << static_cast<unsigned>(tc.fullOverColorMask) << ' ' << (tc.fullOverDepth ? 1u : 0u) << ' '
     << static_cast<unsigned>(tc.physColorCount);
  for (std::uint8_t p : tc.logToPhys) {
    os << ' ' << static_cast<unsigned>(p);
  }
  os << ' ' << tc.boundSampledTexMask << ' ' << tc.extSampledMask << ' '
     << (tc.hasDepthOrStencil ? 1u : 0u) << ' ' << tc.tileReadPhys.size();
  for (std::uint8_t p : tc.tileReadPhys) {
    os << ' ' << static_cast<unsigned>(p);
  }
  os << '\n';

  if (input.drawOpId.has_value() || input.subpassIdx.has_value()) {
    os << "DRAW_REF ";
    if (input.drawOpId.has_value()) {
      os << *input.drawOpId;
    } else {
      os << '-';
    }
    os << ' ';
    if (input.subpassIdx.has_value()) {
      os << static_cast<unsigned>(*input.subpassIdx);
    } else {
      os << '-';
    }
    os << '\n';
  }

  writeSection(os, "BEGIN_SERIAL_IR", "END_SERIAL_IR", input.serialIrText);
  writeSection(os, "BEGIN_D3DBC", "END_D3DBC", input.d3dbcTraceText);
  writeSection(os, "BEGIN_OPT_TRACE", "END_OPT_TRACE", input.optTraceText);
  writeSection(os, "BEGIN_ABI", "END_ABI", input.abiTraceText);
  writeSection(os, "BEGIN_AIR_TRACE", "END_AIR_TRACE", input.airTraceText);
  writeSection(os, "BEGIN_MSL", "END_MSL", input.mslTraceText);
  writeSection(os, "BEGIN_LOWERING", "END_LOWERING", input.loweringTraceText);
  writeSection(os, "BEGIN_PS_COORD", "END_PS_COORD", input.psCoordTraceText);
  writeSection(os, "BEGIN_FUSION", "END_FUSION", input.fusionTraceText);

  return os.str();
}

RuntimeCrossCertifyMode runtimeCrossCertifyMode() noexcept {
  const auto val = util::getenvOptionalString("DXMT9_CERTIFY_CROSS");
  if (!val || val->empty() || *val == "0") {
    return RuntimeCrossCertifyMode::Off;
  }
  if (*val == "strict" || *val == "abort") {
    return RuntimeCrossCertifyMode::Strict;
  }
  return RuntimeCrossCertifyMode::Log;
}

std::string resolveRuntimeCrossValidatorPath() {
  if (const auto val = util::getenvOptionalString("DXMT9_CERTIFY_CROSS_VALIDATOR");
      val && !val->empty()) {
    return *val;
  }
  return std::string(kDefaultCrossValidatorPath);
}

CrossValidatorVerdict certifyRuntimeCrossTrace(std::string_view traceV1Text) {
  std::lock_guard<std::mutex> lock(runtimeCrossValidatorMutex());
  auto& client = runtimeCrossValidatorClient();
  const std::string path = resolveRuntimeCrossValidatorPath();
  if (!client.isRunning() || client.binaryPath() != path) {
    std::string err;
    if (!client.start(path, &err)) {
      crossErrorCounter().fetch_add(1u, std::memory_order_relaxed);
      return {false, "validator launch failed (" + path + "): " + err};
    }
  }
  const auto verdict = client.validateCrossTrace(traceV1Text);
  if (verdict.valid) {
    crossValidatedCounter().fetch_add(1u, std::memory_order_relaxed);
  } else if (!client.isRunning()) {
    crossErrorCounter().fetch_add(1u, std::memory_order_relaxed);
  } else {
    crossRejectedCounter().fetch_add(1u, std::memory_order_relaxed);
  }
  return verdict;
}

bool certifyRuntimeCrossSession(const RuntimeCrossCertifyCapture& capture,
                                std::string_view loweringTraceText,
                                RuntimeCrossCertifyMode mode) {
  if (mode == RuntimeCrossCertifyMode::Off || capture.empty()) {
    return true;
  }
  bool allValid = true;
  for (const auto& cap : capture.draws) {
    const auto* bc = cap.psRef.bytecode();
    if (!bc || bc->bytes.empty() || (bc->bytes.size() % sizeof(std::uint32_t)) != 0u) {
      crossSkippedEmptyCounter().fetch_add(1u, std::memory_order_relaxed);
      allValid = false;
      util::logf(util::LogLevel::Error, "dxmt9-cross-certify",
                 "missing/invalid PS bytecode opId=%llu hash=0x%016llx",
                 static_cast<unsigned long long>(cap.opId),
                 static_cast<unsigned long long>(cap.psRef.hash));
      if (mode == RuntimeCrossCertifyMode::Strict) {
        std::abort();
      }
      continue;
    }
    std::vector<std::uint32_t> words(bc->bytes.size() / sizeof(std::uint32_t));
    std::memcpy(words.data(), bc->bytes.data(), bc->bytes.size());
    const auto decoded =
        translator::detail_::translateD3DBytecodeToShaderIR(cap.psRef, /*vertex=*/false,
                                                            cap.sourceCtx);
    if (decoded.instructions.empty()) {
      crossSkippedEmptyCounter().fetch_add(1u, std::memory_order_relaxed);
      allValid = false;
      util::logf(util::LogLevel::Error, "dxmt9-cross-certify",
                 "empty decoded PS IR opId=%llu hash=0x%016llx",
                 static_cast<unsigned long long>(cap.opId),
                 static_cast<unsigned long long>(cap.psRef.hash));
      if (mode == RuntimeCrossCertifyMode::Strict) {
        std::abort();
      }
      continue;
    }
    ir::LowerTranslationTrace lowerTrace;
    ir::IrModule baseIr = ir::lowerD3dbcToSsaIrWithTrace(words, decoded, lowerTrace,
                                                         /*strictFloatEmulation=*/!cap.fastMath);
    if (baseIr.hasUnsupportedLowering) {
      allValid = false;
      crossRejectedCounter().fetch_add(1u, std::memory_order_relaxed);
      util::logf(util::LogLevel::Error, "dxmt9-cross-certify",
                 "unsupported PS lowering opId=%llu hash=0x%016llx diag=%s",
                 static_cast<unsigned long long>(cap.opId),
                 static_cast<unsigned long long>(cap.psRef.hash), baseIr.diagnostic.c_str());
      if (mode == RuntimeCrossCertifyMode::Strict) {
        std::abort();
      }
      continue;
    }
    ir::OptTranslationTrace optTrace;
    ir::optimizeSsaIrWithTrace(baseIr, optTrace, {}, cap.fastMath);

    std::string serialIrText;
    if (!cap.usageClaim.fusedTilePairs.empty()) {
      drawshader::ShaderSourceContext serialCtx = cap.sourceCtx;
      serialCtx.fusedTileInputSamplers.fill(0xffu);
      serialCtx.fusedTileLogicalSlots.fill(0xffu);
      for (const auto& [s, _] : cap.usageClaim.fusedTilePairs) {
        if (s < 16u) {
          serialCtx.halfSampleSafeMask &= static_cast<std::uint16_t>(~(1u << s));
        }
      }
      ir::IrModule serialIr = baseIr;
      ir::lowerRuntimeAbi(serialIr, &decoded, serialCtx);
      const auto serAir = air::emitSsaIrToMetallibWithTrace(
          serialIr, {.fastMath = cap.fastMath, .abiMode = air::AirAbiMode::RuntimeDirect});
      if (serAir.has_value()) {
        serialIrText = extractPreIrSectionFromAirTrace(serAir->trace.traceV1Text);
      }
      if (serialIrText.empty()) {
        crossEmissionFailCounter().fetch_add(1u, std::memory_order_relaxed);
        allValid = false;
        util::logf(util::LogLevel::Error, "dxmt9-cross-certify",
                   "serial IR emission failed opId=%llu hash=0x%016llx",
                   static_cast<unsigned long long>(cap.opId),
                   static_cast<unsigned long long>(cap.psRef.hash));
        if (mode == RuntimeCrossCertifyMode::Strict) {
          std::abort();
        }
        continue;
      }
    }

    ir::IrModule targetIr = baseIr;
    ir::AbiTranslationTrace abiTrace;
    ir::lowerRuntimeAbiWithTrace(targetIr, &decoded, cap.sourceCtx, abiTrace, cap.fastMath);

    std::string airTraceText;
    if (const auto airRes = air::emitSsaIrToMetallibWithTrace(
            targetIr, {.fastMath = cap.fastMath, .abiMode = air::AirAbiMode::RuntimeDirect});
        airRes.has_value()) {
      airTraceText = airRes->trace.traceV1Text;
    } else {
      crossEmissionFailCounter().fetch_add(1u, std::memory_order_relaxed);
      allValid = false;
      util::logf(util::LogLevel::Error, "dxmt9-cross-certify",
                 "AIR trace emission failed opId=%llu hash=0x%016llx",
                 static_cast<unsigned long long>(cap.opId),
                 static_cast<unsigned long long>(cap.psRef.hash));
      if (mode == RuntimeCrossCertifyMode::Strict) {
        std::abort();
      }
      continue;
    }

    std::string mslTraceText;
    if (const auto mslRes = ir::tryEmitRuntimeMslWithTrace(targetIr, cap.fastMath);
        mslRes.has_value()) {
      mslTraceText = mslRes->trace.mslTraceV1Text;
    } else {
      crossEmissionFailCounter().fetch_add(1u, std::memory_order_relaxed);
      allValid = false;
      util::logf(util::LogLevel::Error, "dxmt9-cross-certify",
                 "MSL trace emission failed opId=%llu hash=0x%016llx",
                 static_cast<unsigned long long>(cap.opId),
                 static_cast<unsigned long long>(cap.psRef.hash));
      if (mode == RuntimeCrossCertifyMode::Strict) {
        std::abort();
      }
      continue;
    }

    const auto usage = analyzeShaderUsageForTbdr(decoded, /*vertex=*/false);
    const std::string psCoordTraceText =
        serializePsCoordTraceV1(decoded, usage.psTileCoordProofs);

    CrossTraceInput in{};
    in.usageClaim = cap.usageClaim;
    in.tbdrCtx = cap.tbdrCtx;
    in.drawOpId = cap.opId;
    in.serialIrText = serialIrText;
    in.d3dbcTraceText = lowerTrace.lowerTraceV1Text;
    in.optTraceText = optTrace.optTraceV1Text;
    in.abiTraceText = abiTrace.abiTraceV1Text;
    in.airTraceText = airTraceText;
    in.mslTraceText = mslTraceText;
    in.loweringTraceText = loweringTraceText;
    in.psCoordTraceText = psCoordTraceText;
    in.requiredSections = {"D3DBC", "OPT_TRACE", "ABI", "AIR_TRACE", "MSL", "LOWERING", "PS_COORD"};
    if (!cap.usageClaim.fusedTilePairs.empty()) {
      in.requiredSections.push_back("SERIAL_IR");
    }

    const std::string crossText = serializeCrossTraceV1(in);
    const auto verdict = certifyRuntimeCrossTrace(crossText);
    if (!verdict.valid) {
      allValid = false;
      util::logf(util::LogLevel::Error, "dxmt9-cross-certify",
                 "Shader<->TBDR cross-certify REJECT opId=%llu hash=0x%016llx reason=%s",
                 static_cast<unsigned long long>(cap.opId),
                 static_cast<unsigned long long>(cap.psRef.hash), verdict.reason.c_str());
      if (mode == RuntimeCrossCertifyMode::Strict) {
        std::abort();
      }
    }
  }
  return allValid;
}

RuntimeCrossCertifyStats runtimeCrossCertifyStats() noexcept {
  return RuntimeCrossCertifyStats{
      .validated = crossValidatedCounter().load(std::memory_order_relaxed),
      .rejected = crossRejectedCounter().load(std::memory_order_relaxed),
      .validatorErrors = crossErrorCounter().load(std::memory_order_relaxed),
      .emissionFailures = crossEmissionFailCounter().load(std::memory_order_relaxed),
      .skippedEmpty = crossSkippedEmptyCounter().load(std::memory_order_relaxed),
  };
}

void resetRuntimeCrossCertifyStatsForTest() noexcept {
  crossValidatedCounter().store(0u, std::memory_order_relaxed);
  crossRejectedCounter().store(0u, std::memory_order_relaxed);
  crossErrorCounter().store(0u, std::memory_order_relaxed);
  crossEmissionFailCounter().store(0u, std::memory_order_relaxed);
  crossSkippedEmptyCounter().store(0u, std::memory_order_relaxed);
}

}  // namespace dxmt9::direct_wire
