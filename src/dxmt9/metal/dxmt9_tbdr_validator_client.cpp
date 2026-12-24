// @formal-binding: domain=pass_lowering lean=Dxmt9TbdrValidator.DagValidator
#include "dxmt9_tbdr_validator_client.hpp"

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
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <sstream>
#include <utility>
#include <vector>

namespace dxmt9::direct_wire {
namespace {

constexpr std::string_view kDefaultTbdrValidatorPath =
    "formal/lean/.lake/build/bin/dxmt9-tbdr-validator";

std::mutex& runtimeTbdrValidatorMutex() noexcept {
  static std::mutex m;
  return m;
}

TbdrValidatorClient& runtimeTbdrValidatorClient() noexcept {
  static TbdrValidatorClient client;
  return client;
}

std::atomic<std::uint64_t>& tbdrValidatedCounter() noexcept {
  static std::atomic<std::uint64_t> c{0u};
  return c;
}

std::atomic<std::uint64_t>& tbdrRejectedCounter() noexcept {
  static std::atomic<std::uint64_t> c{0u};
  return c;
}

std::atomic<std::uint64_t>& tbdrErrorCounter() noexcept {
  static std::atomic<std::uint64_t> c{0u};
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

std::pair<std::int64_t, std::uint64_t> floatToExactRat(float v) noexcept {
  if (!std::isfinite(v)) return {0, 0};
  if (v == 0.0f) return {0, 1};
  int exp = 0;
  const float frac = std::frexp(v, &exp);
  const std::int64_t mant = static_cast<std::int64_t>(std::ldexp(frac, 24));
  const int shift = exp - 24;
  if (shift >= 0) {
    if (shift >= 38) {
      const double clamped = std::clamp(static_cast<double>(v), -1.0e18, 1.0e18);
      return {static_cast<std::int64_t>(std::llround(clamped)), 1};
    }
    return {mant * (std::int64_t{1} << shift), 1};
  }
  const int negShift = -shift;
  if (negShift <= 50) {
    std::int64_t num = mant;
    std::uint64_t den = std::uint64_t{1} << negShift;
    while (den > 1u && (num & 1) == 0) {
      num >>= 1;
      den >>= 1;
    }
    return {num, den};
  }
  constexpr std::uint64_t kMaxDen = std::uint64_t{1} << 30;
  const double scaled = std::round(static_cast<double>(v) * static_cast<double>(kMaxDen));
  return {static_cast<std::int64_t>(scaled), kMaxDen};
}

void writeEventLine(std::ostringstream& os, const ChunkPassDag::DagEvent& ev) {
  os << "E " << static_cast<unsigned>(ev.kind);
  for (std::size_t s = 0u; s < 4u; ++s) os << ' ' << ev.rtHandles[s];
  for (std::size_t s = 0u; s < 4u; ++s) os << ' ' << ev.rtOwningTex[s];
  os << ' ' << ev.dsHandle << ' ' << ev.dsOwningTex << ' ' << ev.presentSourceOwningTex << ' '
     << ev.presentSourceHandle << ' ' << ev.autoDsHandle << ' ' << ev.surfSrcOwningTex << ' '
     << ev.surfDstOwningTex << ' ' << ev.surfDstHandle << ' '
     << (ev.surfDstFullOverwrite ? 1u : 0u) << ' ' << (ev.surfSrcIsMsaaResolve ? 1u : 0u) << ' '
     << (ev.presentSourceIsMsaa ? 1u : 0u) << ' ' << (ev.discardDepthStencilOnPresent ? 1u : 0u)
     << ' ' << (ev.discardBackbufferOnPresent ? 1u : 0u) << ' '
     << static_cast<unsigned>(ev.pendingClearAspects) << ' '
     << static_cast<unsigned>(ev.colorWrittenMask) << ' '
     << static_cast<unsigned>(ev.clearFullCoverageMask) << ' '
     << static_cast<unsigned>(ev.clearPartialReadMask) << ' ' << (ev.usesDepth ? 1u : 0u) << ' '
     << (ev.usesStencil ? 1u : 0u) << ' ' << (ev.writesDepth ? 1u : 0u) << ' '
     << (ev.writesStencil ? 1u : 0u) << ' ' << (ev.splitByPerN ? 1u : 0u) << ' '
     << (ev.hitQuery ? 1u : 0u) << ' ' << (ev.readsAllTextures ? 1u : 0u) << ' '
     << (ev.hasVertexSampledTex ? 1u : 0u) << ' ' << (ev.openAtChunkEnd ? 1u : 0u) << ' '
     << (ev.srgbWriteEnable ? 1u : 0u) << ' ' << (ev.isLookahead ? 1u : 0u) << ' '
     << (ev.continuesInLookahead ? 1u : 0u) << ' ' << (ev.continuesAfterQuery ? 1u : 0u) << ' '
     << (ev.hints.valid ? 1u : 0u) << ' ' << static_cast<unsigned>(ev.hints.colorDiscardMask) << ' '
     << static_cast<unsigned>(ev.hints.deferColorStoreMask) << ' '
     << static_cast<unsigned>(ev.hints.dsDiscardMask) << ' ' << (ev.hints.deferDsStore ? 1u : 0u)
     << ' ' << ev.postEventLiveColorBitset << ' ' << static_cast<unsigned>(ev.flushLiveAspects)
     << ' ' << static_cast<unsigned>(ev.flushLiveColorMask);
  const std::uint8_t sc =
      static_cast<std::uint8_t>(std::min<std::size_t>(ev.sampledTexCount, ev.sampledTexIds.size()));
  os << ' ' << static_cast<unsigned>(sc);
  for (std::uint8_t k = 0u; k < sc; ++k) {
    os << ' ' << ev.sampledTexIds[k];
  }
  os << '\n';
}

void writeAffineConst5(std::ostringstream& os, const PsAffineConst& c) {
  const auto [num, den] = floatToExactRat(c.literal);
  os << ' ' << static_cast<unsigned>(c.kind) << ' ' << static_cast<unsigned>(c.constReg) << ' '
     << static_cast<unsigned>(c.constLane) << ' ' << num << ' ' << den;
}

}  // namespace

TbdrValidatorClient::~TbdrValidatorClient() {
  close();
}

bool TbdrValidatorClient::start(const std::string& validatorPath, std::string* outError) {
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

bool TbdrValidatorClient::sendLineAndRead(std::string_view line, std::string& outReply) {
  if (!isRunning()) return false;
  if (!line.empty() && std::fwrite(line.data(), 1, line.size(), writeFp_) != line.size()) {
    return false;
  }
  if (std::fputc('\n', writeFp_) != '\n' || std::fflush(writeFp_) != 0) {
    return false;
  }
  return readLine(outReply);
}

bool TbdrValidatorClient::readLine(std::string& outReply) {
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

TbdrValidatorVerdict TbdrValidatorClient::sendBlock(std::string_view beginCmd,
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

TbdrValidatorVerdict TbdrValidatorClient::validateDagTrace(std::string_view traceV1Text) {
  return sendBlock("BEGIN_DAG_TRACE", "END_DAG_TRACE", traceV1Text);
}

TbdrValidatorVerdict TbdrValidatorClient::validateReorderTrace(std::string_view traceV1Text) {
  return sendBlock("BEGIN_REORDER_TRACE", "END_REORDER_TRACE", traceV1Text);
}

TbdrValidatorVerdict TbdrValidatorClient::validateFusionTrace(std::string_view traceV1Text) {
  return sendBlock("BEGIN_FUSION_TRACE", "END_FUSION_TRACE", traceV1Text);
}

TbdrValidatorVerdict TbdrValidatorClient::validatePsCoordTrace(std::string_view traceV1Text) {
  return sendBlock("BEGIN_PS_COORD_TRACE", "END_PS_COORD_TRACE", traceV1Text);
}

TbdrValidatorVerdict TbdrValidatorClient::validateIslandComposeTrace(std::string_view traceV1Text) {
  return sendBlock("BEGIN_ISLAND_COMPOSE_TRACE", "END_ISLAND_COMPOSE_TRACE", traceV1Text);
}

TbdrValidatorVerdict TbdrValidatorClient::validateEagerFallbackTrace(std::string_view traceV1Text) {
  return sendBlock("BEGIN_EAGER_FALLBACK_TRACE", "END_EAGER_FALLBACK_TRACE", traceV1Text);
}

TbdrValidatorVerdict TbdrValidatorClient::validateGeomAlignTrace(std::string_view traceV1Text) {
  return sendBlock("BEGIN_GEOM_ALIGN_TRACE", "END_GEOM_ALIGN_TRACE", traceV1Text);
}

TbdrValidatorVerdict TbdrValidatorClient::validateLoweringTrace(std::string_view traceV1Text) {
  return sendBlock("BEGIN_LOWERING_TRACE", "END_LOWERING_TRACE", traceV1Text);
}

void TbdrValidatorClient::close() noexcept {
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

std::string serializeDagTraceV1(const ChunkPassDag& dag) {
  std::ostringstream os;
  os << "DAG_TRACE_V1\n";
  const std::uint32_t tc = dag.trackedSurfaceCount();
  for (std::uint32_t i = 0u; i < tc; ++i) {
    const auto ts = dag.trackedSurfaceAt(i);
    os << "T " << ts.handle << ' ' << ts.owningId << ' '
       << static_cast<unsigned>(ts.crossFrameDiscardMask) << '\n';
  }
  for (const auto& ev : dag.events()) {
    writeEventLine(os, ev);
  }
  os << "DAG_END " << tc << ' ' << dag.events().size() << '\n';
  return os.str();
}

std::string serializeReorderTraceV1(std::span<const ChunkPassDag::DagEvent> events,
                                    const PassReorderPlan& plan) {
  std::ostringstream os;
  os << "REORDER_TRACE_V1\n";
  for (const auto& ev : events) {
    writeEventLine(os, ev);
  }
  os << 'O';
  for (std::uint32_t i = 0u; i < plan.count && i < plan.order.size(); ++i) {
    os << ' ' << static_cast<unsigned>(plan.order[i]);
  }
  os << '\n';
  return os.str();
}

std::string serializeFusionTraceV1(const MultiSubpassFusionRequest& req,
                                   const MultiSubpassFusionPlan& plan) {
  std::ostringstream os;
  os << "FUSION_TRACE_V1\n";
  os << "P " << (plan.eligible ? 1u : 0u) << ' ' << (plan.rejectedByWarAlias ? 1u : 0u) << ' '
     << static_cast<unsigned>(plan.stageCount) << ' '
     << static_cast<unsigned>(plan.physicalColorCount) << ' '
     << static_cast<unsigned>(plan.consumedViaTilePhysicalMask) << ' '
     << static_cast<unsigned>(plan.elidedStorePhysicalMask) << '\n';

  os << "PR";
  for (std::uint8_t p = 0u; p < plan.physicalColorCount && p < kMaxPhysicalColorAttachments; ++p) {
    os << ' ' << plan.physicalRtHandles[p];
  }
  os << "\nPO";
  for (std::uint8_t p = 0u; p < plan.physicalColorCount && p < kMaxPhysicalColorAttachments; ++p) {
    os << ' ' << plan.physicalOwningIds[p];
  }
  os << "\nPL";
  for (std::uint8_t p = 0u; p < plan.physicalColorCount && p < kMaxPhysicalColorAttachments; ++p) {
    os << ' ' << (plan.physicalLiveAfterChain[p] ? 1u : 0u);
  }
  os << "\nTC";
  for (std::uint8_t sp = 0u; sp < plan.stageCount && sp < kMaxFusedSubpasses; ++sp) {
    os << ' ' << static_cast<unsigned>(plan.tileReadCount[sp]);
  }
  os << '\n';

  for (std::uint8_t sp = 0u; sp < kMaxFusedSubpasses; ++sp) {
    os << "LP " << static_cast<unsigned>(sp);
    for (std::uint8_t l = 0u; l < kMaxPhysicalColorAttachments; ++l) {
      os << ' ' << static_cast<unsigned>(plan.logicalToPhysical[sp][l]);
    }
    os << '\n';
    os << "TL " << static_cast<unsigned>(sp);
    for (std::uint8_t r = 0u; r < kMaxTileReadsPerSubpass; ++r) {
      os << ' ' << static_cast<unsigned>(plan.tileReadLogicalSlot[sp][r]);
    }
    os << '\n';
  }

  const std::uint8_t sc = std::min<std::uint8_t>(req.stageCount, kMaxFusedSubpasses);
  for (std::uint8_t sp = 0u; sp < sc; ++sp) {
    const auto& st = req.stages[sp];
    const std::uint8_t nt = std::min<std::uint8_t>(st.tileReadCount, kMaxTileReadsPerSubpass);
    os << "S " << static_cast<unsigned>(st.clearAspects) << ' '
       << (st.readsOnlyPixelAligned1To1 ? 1u : 0u) << ' ' << (st.usesVertexSampleOnFused ? 1u : 0u)
       << ' ' << static_cast<unsigned>(nt);
    for (std::uint8_t r = 0u; r < nt; ++r) {
      os << ' ' << st.tileReadOwningIds[r];
    }
    os << '\n';
    for (std::uint8_t s = 0u; s < 4u; ++s) {
      const auto& m = st.rts[s];
      os << "SM " << static_cast<unsigned>(s) << ' ' << m.handle << ' ' << m.owningTex << ' '
         << m.width << ' ' << m.height << ' ' << static_cast<unsigned>(m.sampleCount) << ' '
         << (m.liveAfterConsumer ? 1u : 0u) << '\n';
    }
    writeEventLine(os, st.pass);
  }
  os << "END_FUSION " << static_cast<unsigned>(sc) << '\n';
  return os.str();
}

std::string serializePsCoordTraceV1(const dxmt9::d3d9bc::ShaderIR& module,
                                    const std::array<PsSamplerTileCoordProof, 16>& proofs) {
  using namespace dxmt9::d3d9bc;
  using namespace dxmt9::translator::detail_;

  std::ostringstream os;
  os << "PS_COORD_TRACE_V1\n";
  os << "H " << (module.stage == D3DShaderStage::Pixel ? 1u : 0u) << ' ' << module.major << '\n';

  for (const auto& inst : module.instructions) {
    const bool isDcl = (inst.opcode == kD3DSIO_DCL && inst.operands.size() >= 2u);
    const bool isDef = (inst.opcode == kD3DSIO_DEF && inst.operands.size() >= 5u);
    const bool isTex = isTextureSampleOpcode(inst.opcode);
    const bool wrFirst = opcodeWritesFirstOperand(inst.opcode);
    const u32 sampIdx = isTex ? textureSamplerIndex(inst, module.stage) : 0u;
    bool dclIs2D = false;
    bool dclIsTc = false;
    u32 dclTcIdx = 0u;
    u32 dstMask = 0u;
    u32 dstMod = 0u;

    if (isDcl) {
      const u32 semTok = inst.operands[0];
      const u32 regTok = inst.operands[1];
      const auto dst = decodeRegisterRef(regTok, module.stage);
      if (dst.kind == D3DRegisterKind::Sampler && dst.index < 16u) {
        const u32 texType = (semTok & 0x78000000u) >> 27u;
        dclIs2D = (texType == 0u || texType == 2u);
      } else if (module.major >= 3u && decodeRegisterType(regTok) == kD3DSPR_INPUT &&
                 dst.index < 16u) {
        const u32 usage = (semTok & kD3DSP_DCL_USAGE_MASK) >> kD3DSP_DCL_USAGE_SHIFT;
        const u32 usageIdx = (semTok & kD3DSP_DCL_USAGEINDEX_MASK) >> kD3DSP_DCL_USAGEINDEX_SHIFT;
        if (usage == 5u && usageIdx < 8u) {
          dclIsTc = true;
          dclTcIdx = usageIdx;
        }
      }
    }
    if (!inst.operands.empty()) {
      dstMask = decodeWriteMask(inst.operands[0]) & 0xfu;
      dstMod = decodeDestModifier(inst.operands[0]);
    }

    os << "I " << inst.opcode << ' ' << inst.controls << ' ' << (inst.predicated ? 1u : 0u) << ' '
       << (wrFirst ? 1u : 0u) << ' ' << (isTex ? 1u : 0u) << ' ' << sampIdx << ' ' << dstMask << ' '
       << dstMod << ' ' << (dclIs2D ? 1u : 0u) << ' ' << (dclIsTc ? 1u : 0u) << ' ' << dclTcIdx;

    bool emitDef = false;
    std::array<float, 4> defF{};
    if (isDef) {
      const auto dst = decodeRegisterRef(inst.operands[0], module.stage);
      if (dst.kind == D3DRegisterKind::ConstFloat && dst.index < 224u) {
        emitDef = true;
        for (std::size_t c = 0u; c < 4u; ++c) {
          std::memcpy(&defF[c], &inst.operands[1u + c], sizeof(float));
        }
      }
    }
    os << ' ' << (emitDef ? 1u : 0u);
    for (std::size_t c = 0u; c < 4u; ++c) {
      if (emitDef) {
        const auto [num, den] = floatToExactRat(defF[c]);
        os << ' ' << num << ' ' << den;
      } else {
        os << " 0 1";
      }
    }

    const std::size_t opCount = isDef ? 1u : inst.operands.size();
    os << ' ' << opCount;
    for (std::size_t oi = 0u; oi < opCount; ++oi) {
      const u32 tok = inst.operands[oi];
      u32 rt = decodeRegisterType(tok);
      u32 ri = decodeRegisterIndex(tok);
      if (isDcl && oi == 1u &&
          decodeRegisterRef(tok, module.stage).kind == D3DRegisterKind::Sampler) {
        rt = 10u;
      } else if (isDef && oi == 0u) {
        const auto defDst = decodeRegisterRef(tok, module.stage);
        if (defDst.kind == D3DRegisterKind::ConstFloat) {
          rt = 2u;
          ri = defDst.index;
        }
      }
      const auto swz = decodeSwizzle(tok);
      const u32 smod = decodeSourceModifier(tok);
      const bool hasRel = (oi < inst.relAddrTokens.size() && inst.relAddrTokens[oi] != 0u);
      os << ' ' << rt << ' ' << ri << ' ' << static_cast<unsigned>(swz[0]) << ' '
         << static_cast<unsigned>(swz[1]) << ' ' << static_cast<unsigned>(swz[2]) << ' '
         << static_cast<unsigned>(swz[3]) << ' ' << smod << ' ' << (hasRel ? 1u : 0u);
    }
    os << '\n';
  }

  for (std::size_t s = 0u; s < 16u; ++s) {
    const auto& p = proofs[s];
    os << "C " << s << ' ' << static_cast<unsigned>(p.kind) << ' '
       << static_cast<unsigned>(p.tcIndex) << ' ' << (p.requiresProjWOne ? 1u : 0u);
    writeAffineConst5(os, p.scaleU);
    writeAffineConst5(os, p.biasU);
    writeAffineConst5(os, p.scaleV);
    writeAffineConst5(os, p.biasV);
    writeAffineConst5(os, p.projW);
    os << '\n';
  }
  os << "END_PS_COORD " << module.instructions.size() << " 16\n";
  return os.str();
}

std::string serializeIslandComposeTraceV1(const IslandComposeTraceInput& input) {
  std::ostringstream os;
  os << "ISLAND_COMPOSE_TRACE_V1\n";
  os << "B " << (input.hasPrefixQuery ? 1u : 0u) << ' ' << (input.hasUmaBank ? 1u : 0u) << ' '
     << (input.hasUmaRing ? 1u : 0u) << ' ' << static_cast<unsigned>(input.claimedBlockerOrd)
     << '\n';
  os << "C " << (input.passOpen ? 1u : 0u) << ' ' << input.openedPasses << ' '
     << (input.hintsValid ? 1u : 0u) << ' ' << static_cast<unsigned>(input.explicitDs) << ' '
     << static_cast<unsigned>(input.hintDs) << ' ' << static_cast<unsigned>(input.pendingDs) << ' '
     << static_cast<unsigned>(input.claimedDs) << ' ' << static_cast<unsigned>(input.explicitColor)
     << ' ' << static_cast<unsigned>(input.hintColor) << ' '
     << static_cast<unsigned>(input.pendingColor) << ' '
     << static_cast<unsigned>(input.claimedColor) << '\n';
  os << "I " << input.islandLen << ' ' << input.pos << ' ' << input.chainLen << ' '
     << input.candOrig << ' ' << static_cast<unsigned>(input.evDsDiscardMask) << ' '
     << (input.claimedHasInvertedTail ? 1u : 0u) << ' '
     << static_cast<unsigned>(input.claimedMergedDsDiscardMask) << '\n';
  os << 'O';
  for (std::uint16_t o : input.order) os << ' ' << static_cast<unsigned>(o);
  os << "\nLB";
  for (std::uint8_t b : input.baseLiveFlags) os << ' ' << (b ? 1u : 0u);
  os << "\nLC";
  for (std::uint8_t c : input.claimedLiveFlags) os << ' ' << (c ? 1u : 0u);
  os << '\n';
  return os.str();
}

std::string serializeEagerFallbackTraceV1(const EagerFallbackTraceInput& input) {
  std::ostringstream os;
  os << "EAGER_FALLBACK_TRACE_V1\n";
  os << "H " << input.openDs << ' ' << (input.perNBlocked ? 1u : 0u) << ' '
     << (input.chunkEndCanDefer ? 1u : 0u) << ' ' << (input.reachedLookaheadEnd ? 1u : 0u) << ' '
     << static_cast<unsigned>(input.claimedDiscardMask) << ' '
     << (input.claimedUndecided ? 1u : 0u) << '\n';
  os << "K " << (input.clearSameNonNullDs ? 1u : 0u) << ' ' << input.clearRectCount << ' '
     << (input.clearVpCovers ? 1u : 0u) << ' ' << (input.clearScEnabled ? 1u : 0u) << ' '
     << (input.clearScCovers ? 1u : 0u) << ' ' << (input.clearPreservesUncleared ? 1u : 0u) << ' '
     << static_cast<unsigned>(input.clearReqAspects) << ' '
     << static_cast<unsigned>(input.clearBackingAspects) << '\n';
  os << 'S';
  for (std::uint8_t s : input.steps) os << ' ' << static_cast<unsigned>(s);
  os << '\n';
  return os.str();
}

std::string serializeGeomAlignTraceV1(const GeomAlignTraceInput& input) {
  std::ostringstream os;
  os << "GEOM_ALIGN_TRACE_V1\n";
  os << "A " << input.alphaTestEnable << ' ' << input.alphaFunc << ' '
     << (input.claimedAlphaAlways ? 1u : 0u) << '\n';
  os << "B " << input.blendEnable << ' ' << input.srcBlend << ' ' << input.dstBlend << ' '
     << input.blendOp << ' ' << input.sepAlphaEnable << ' ' << input.srcBlendAlpha << ' '
     << input.dstBlendAlpha << ' ' << input.blendOpAlpha << ' '
     << (input.claimedBlendOpaque ? 1u : 0u) << '\n';
  os << "F " << input.colorOp << ' ' << input.texCoordIndex << ' ' << input.texTransformFlags << ' '
     << (input.pointSpriteEnable ? 1u : 0u) << ' ' << (input.hasProgrammableVs ? 1u : 0u) << ' '
     << input.stage << ' ' << static_cast<unsigned>(input.claimedFfpTexcoordOrd) << '\n';
  os << "G " << (input.isTriangleStrip ? 1u : 0u) << ' ' << input.rtWidth << ' ' << input.rtHeight
     << ' ' << input.cullMode << ' ' << (input.claimedCovered ? 1u : 0u) << ' '
     << (input.claimedOpaqueOverwrite ? 1u : 0u) << '\n';
  for (const auto& pt : input.pts) {
    const auto [xn, xd] = floatToExactRat(pt[0]);
    const auto [yn, yd] = floatToExactRat(pt[1]);
    os << "P " << xn << ' ' << xd << ' ' << yn << ' ' << yd << '\n';
  }
  return os.str();
}

RuntimeTbdrCertifyMode runtimeTbdrCertifyMode() noexcept {
  const auto val = util::getenvOptionalString("DXMT9_CERTIFY_TBDR");
  if (!val || val->empty() || *val == "0") {
    return RuntimeTbdrCertifyMode::Off;
  }
  if (*val == "strict" || *val == "abort") {
    return RuntimeTbdrCertifyMode::Strict;
  }
  return RuntimeTbdrCertifyMode::Log;
}

std::string resolveRuntimeTbdrValidatorPath() {
  if (const auto val = util::getenvOptionalString("DXMT9_CERTIFY_TBDR_VALIDATOR");
      val && !val->empty()) {
    return *val;
  }
  return std::string(kDefaultTbdrValidatorPath);
}

TbdrValidatorVerdict certifyRuntimeTbdrLoweringTrace(std::string_view traceV1Text) {
  std::lock_guard<std::mutex> lock(runtimeTbdrValidatorMutex());
  auto& client = runtimeTbdrValidatorClient();
  const std::string path = resolveRuntimeTbdrValidatorPath();
  if (!client.isRunning() || client.binaryPath() != path) {
    std::string err;
    if (!client.start(path, &err)) {
      tbdrErrorCounter().fetch_add(1u, std::memory_order_relaxed);
      return {false, "validator launch failed (" + path + "): " + err};
    }
  }
  const auto verdict = client.validateLoweringTrace(traceV1Text);
  if (verdict.valid) {
    tbdrValidatedCounter().fetch_add(1u, std::memory_order_relaxed);
  } else if (!client.isRunning()) {
    tbdrErrorCounter().fetch_add(1u, std::memory_order_relaxed);
  } else {
    tbdrRejectedCounter().fetch_add(1u, std::memory_order_relaxed);
  }
  return verdict;
}

RuntimeTbdrCertifyStats runtimeTbdrCertifyStats() noexcept {
  return RuntimeTbdrCertifyStats{
      .validated = tbdrValidatedCounter().load(std::memory_order_relaxed),
      .rejected = tbdrRejectedCounter().load(std::memory_order_relaxed),
      .validatorErrors = tbdrErrorCounter().load(std::memory_order_relaxed),
  };
}

void resetRuntimeTbdrCertifyStatsForTest() noexcept {
  tbdrValidatedCounter().store(0u, std::memory_order_relaxed);
  tbdrRejectedCounter().store(0u, std::memory_order_relaxed);
  tbdrErrorCounter().store(0u, std::memory_order_relaxed);
}

}  // namespace dxmt9::direct_wire
