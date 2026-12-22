// @formal-binding: domain=pass_lowering lean=Dxmt9CrossValidator.TileEquivProof
#include "dxmt9_cross_validator_client.hpp"

#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <sstream>
#include <vector>

namespace dxmt9::direct_wire {
namespace {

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
  if (!readFp_) return false;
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

CrossValidatorVerdict CrossValidatorClient::validateCrossTrace(std::string_view traceV1Text) {
  return sendBlock("BEGIN_CROSS_TRACE", "END_CROSS_TRACE", traceV1Text);
}

void CrossValidatorClient::close() noexcept {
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
  writeSection(os, "BEGIN_ABI", "END_ABI", input.abiTraceText);
  writeSection(os, "BEGIN_AIR_TRACE", "END_AIR_TRACE", input.airTraceText);
  writeSection(os, "BEGIN_MSL", "END_MSL", input.mslTraceText);
  writeSection(os, "BEGIN_LOWERING", "END_LOWERING", input.loweringTraceText);
  writeSection(os, "BEGIN_PS_COORD", "END_PS_COORD", input.psCoordTraceText);
  writeSection(os, "BEGIN_FUSION", "END_FUSION", input.fusionTraceText);

  return os.str();
}

}  // namespace dxmt9::direct_wire
