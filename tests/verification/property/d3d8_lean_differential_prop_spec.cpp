// Differential property test comparing src/d3d8/d3d8_translate.hpp step-by-step
// against the formally proven Lean 4 oracle (`dxmt9-d3d8-lean-oracle`).
// Obligations: F-D3D8-1.1 through F-D3D8-1.4.

#include "d3d8_translate.hpp"

#include <sys/wait.h>
#include <unistd.h>

#include <array>
#include <cinttypes>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <sstream>
#include <string>
#include <vector>

namespace {

using namespace dxmt9::d3d8;

[[noreturn]] void failMsg(const char* expr, int line, const std::string& detail) noexcept {
  std::fprintf(stderr, "d3d8_lean_differential_prop_spec failed at line %d: %s (%s)\n", line, expr,
               detail.c_str());
  std::abort();
}

#define CHECK(expr)                                 \
  do {                                              \
    if (!(expr)) {                                  \
      failMsg(#expr, __LINE__, "assertion failed"); \
    }                                               \
  } while (0)

#define CHECK_EQ(lhs, rhs)                             \
  do {                                                 \
    const auto lhsVal_ = (lhs);                        \
    const auto rhsVal_ = (rhs);                        \
    if (!(lhsVal_ == rhsVal_)) {                       \
      std::ostringstream oss_;                         \
      oss_ << "lhs=" << lhsVal_ << " rhs=" << rhsVal_; \
      failMsg(#lhs " == " #rhs, __LINE__, oss_.str()); \
    }                                                  \
  } while (0)

class LeanOracleClient {
public:
  LeanOracleClient() = default;
  ~LeanOracleClient() { close(); }

  LeanOracleClient(const LeanOracleClient&) = delete;
  LeanOracleClient& operator=(const LeanOracleClient&) = delete;

  bool start(const std::string& path) {
    if (::access(path.c_str(), X_OK) != 0) return false;
    int toChild[2]{-1, -1};
    int fromChild[2]{-1, -1};
    if (::pipe(toChild) != 0) return false;
    if (::pipe(fromChild) != 0) {
      ::close(toChild[0]);
      ::close(toChild[1]);
      return false;
    }
    const pid_t pid = ::fork();
    if (pid < 0) {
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
      std::vector<char> argv0(path.begin(), path.end());
      argv0.push_back('\0');
      char* argv[] = {argv0.data(), nullptr};
      ::execv(path.c_str(), argv);
      ::_exit(127);
    }
    ::close(toChild[0]);
    ::close(fromChild[1]);
    pid_ = pid;
    writeFp_ = ::fdopen(toChild[1], "w");
    readFp_ = ::fdopen(fromChild[0], "r");
    if (!writeFp_ || !readFp_) {
      if (!writeFp_) ::close(toChild[1]);
      if (!readFp_) ::close(fromChild[0]);
      close();
      return false;
    }
    return query("ping") == "pong";
  }

  std::string query(const std::string& line) {
    CHECK(writeFp_ != nullptr && readFp_ != nullptr);
    CHECK(std::fprintf(writeFp_, "%s\n", line.c_str()) >= 0);
    CHECK(std::fflush(writeFp_) == 0);
    std::string out;
    char buf[1024];
    while (std::fgets(buf, sizeof(buf), readFp_) != nullptr) {
      out.append(buf);
      if (!out.empty() && out.back() == '\n') {
        out.pop_back();
        break;
      }
    }
    if (!out.empty() && out.back() == '\r') out.pop_back();
    ++queryCount_;
    return out;
  }

  void close() {
    if (writeFp_) {
      std::fprintf(writeFp_, "quit\n");
      std::fflush(writeFp_);
      std::fclose(writeFp_);
      writeFp_ = nullptr;
    }
    if (readFp_) {
      std::fclose(readFp_);
      readFp_ = nullptr;
    }
    if (pid_ > 0) {
      int st = 0;
      (void)::waitpid(pid_, &st, 0);
      pid_ = -1;
    }
  }

  std::uint64_t queryCount() const noexcept { return queryCount_; }

private:
  pid_t pid_ = -1;
  std::FILE* writeFp_ = nullptr;
  std::FILE* readFp_ = nullptr;
  std::uint64_t queryCount_ = 0u;
};

std::string bool01(bool b) {
  return b ? "1" : "0";
}

std::string rsActionStr(D3d8RsAction a) {
  switch (a) {
    case D3d8RsAction::ForwardToD3d9:
      return "forward";
    case D3d8RsAction::MapZBiasToDepthBias:
      return "zbias";
    case D3d8RsAction::RouteSwvpMethod:
      return "swvp";
    case D3d8RsAction::RouteNPatchMode:
      return "npatch";
    case D3d8RsAction::ShadowNoOp:
      return "noop";
  }
  return "invalid";
}

std::string copyPathStr(CopyRectsPath p) {
  switch (p) {
    case CopyRectsPath::UpdateSurface:
      return "update";
    case CopyRectsPath::StretchRectNone:
      return "stretch";
    case CopyRectsPath::GetRenderTargetData:
      return "getrt";
    case CopyRectsPath::CpuLockRectCopy:
      return "cpu";
  }
  return "invalid";
}

std::string declErrStr(DeclError e) {
  switch (e) {
    case DeclError::MissingEnd:
      return "missing_end";
    case DeclError::StreamTessUnsupported:
      return "stream_tess";
    case DeclError::TessellatorUnsupported:
      return "tessellator";
    case DeclError::ReservedToken:
      return "reserved";
    case DeclError::BadRegister:
      return "bad_reg";
    case DeclError::BadDataType:
      return "bad_type";
    case DeclError::TruncatedConst:
      return "trunc_const";
    case DeclError::TruncatedExt:
      return "trunc_ext";
    case DeclError::OffsetOverflow:
      return "offset_overflow";
  }
  return "invalid";
}

void testStateTranslateDifferential(LeanOracleClient& oracle) {
  const std::array<std::uint32_t, 8> kSdkVals = {
      0u, 32u, 120u, 220u, 120u | kDebugInfoMask, 220u | kDebugInfoMask, 221u, 0xFFFFFFFFu};
  for (const std::uint32_t v : kSdkVals) {
    CHECK_EQ(oracle.query("SDK_VER " + std::to_string(v)), bool01(validateSdkVersion(v)));
  }

  for (std::uint32_t f = 0u; f < 8u; ++f) {
    CHECK_EQ(oracle.query("WHQL " + std::to_string(f)), std::to_string(translateWhqlFlags(f)));
  }

  for (std::uint32_t t = 0u; t < 32u; ++t) {
    const auto s = translateTssToSampler(t);
    CHECK_EQ(oracle.query("TSS_SAMP " + std::to_string(t)), s ? std::to_string(*s) : "none");
  }

  const std::array<std::uint32_t, 9> kRsVals = {0u, 10u, 22u, 30u, 40u, 47u, 153u, 164u, 200u};
  for (const std::uint32_t r : kRsVals) {
    CHECK_EQ(oracle.query("RS_CLASS " + std::to_string(r)),
             rsActionStr(classifyD3d8RenderState(r)));
  }

  for (std::uint32_t se = 1u; se <= 5u; ++se) {
    for (int w = 0; w <= 1; ++w) {
      const PresentParams8Summary in{
          .swapEffect = se,
          .windowed = (w != 0),
          .flags = 1u,
          .fullscreenInterval = 0u,
      };
      const auto out = translatePresentParams8To9(in);
      const std::string local = std::to_string(out.swapEffect) + " " +
                                std::to_string(out.multiSampleQuality) + " " +
                                bool01(out.windowed) + " " + std::to_string(out.flags) + " " +
                                std::to_string(out.presentationInterval);
      CHECK_EQ(oracle.query("PP8 " + std::to_string(se) + " " + std::to_string(w) + " 1 0"), local);
    }
  }

  const std::array<Caps9Summary, 4> kCaps = {{
      {0xFFFFFFFFu, 0xFFFE0300u, 0xFFFF0300u, 512u},
      {0x00000000u, 0xFFFE0101u, 0xFFFF0101u, 96u},
      {0x40000001u, 0xFFFE0200u, 0xFFFF0104u, 256u},
      {0x12345678u, 0xFFFE0000u, 0xFFFF0000u, 64u},
  }};
  for (const auto& c : kCaps) {
    const auto out = clampCaps9To8(c);
    const std::string local = std::to_string(out.caps2) + " " + std::to_string(out.vsVersion) +
                              " " + std::to_string(out.psVersion) + " " +
                              std::to_string(out.maxVsConst);
    CHECK_EQ(oracle.query("CAPS8 " + std::to_string(c.caps2) + " " + std::to_string(c.vsVersion) +
                          " " + std::to_string(c.psVersion) + " " + std::to_string(c.maxVsConst)),
             local);
  }

  for (std::uint32_t s = 0u; s < 3u; ++s) {
    for (std::uint32_t d = 0u; d < 3u; ++d) {
      CHECK_EQ(
          oracle.query("COPY_POOL " + std::to_string(s) + " " + std::to_string(d)),
          copyPathStr(dispatchCopyRectsPool(static_cast<PoolKind>(s), static_cast<PoolKind>(d))));
    }
  }

  for (int hasNew = 0; hasNew <= 1; ++hasNew) {
    CHECK_EQ(oracle.query("SET_RT 7 " + std::to_string(hasNew) + " 19"),
             std::to_string(planSetRenderTarget(7u, hasNew != 0, 19u)));
  }
}

void testHandleAndDeclDifferential(LeanOracleClient& oracle) {
  for (std::uint32_t slot = 0u; slot < 16u; ++slot) {
    const std::uint32_t h = allocVsHandle(slot);
    CHECK_EQ(oracle.query("VSH_ALLOC " + std::to_string(slot)), std::to_string(h));
    CHECK_EQ(oracle.query("VSH_IS " + std::to_string(h)), bool01(isVertexShaderHandle(h)));
    CHECK_EQ(oracle.query("VSH_IS " + std::to_string(slot * 2u)),
             bool01(isVertexShaderHandle(slot * 2u)));
  }

  const std::vector<std::vector<std::uint32_t>> kDecls = {
      {(1u << 29u), (2u << 29u) | (2u << 16u) | 0u, (2u << 29u) | (1u << 28u) | (1u << 16u),
       (4u << 29u) | (1u << 25u) | 0u, 0x3F800000u, 0u, 0u, 0x3F800000u, kD3dvsdEndToken},
      {(1u << 29u) | (1u << 28u), kD3dvsdEndToken},
      {(3u << 29u), kD3dvsdEndToken},
      {(6u << 29u), kD3dvsdEndToken},
      {(2u << 29u) | 17u, kD3dvsdEndToken},
      {(2u << 29u) | (8u << 16u) | 0u, kD3dvsdEndToken},
      {(4u << 29u) | (1u << 25u), 1u, 2u, 3u},
      {(5u << 29u) | (3u << 24u), 1u, 2u},
      {(5u << 29u) | (2u << 24u), 1u, 2u, kD3dvsdEndToken},
      {0u},
  };
  for (const auto& decl : kDecls) {
    std::string cmd = "VSD_PARSE";
    for (const std::uint32_t w : decl) {
      cmd += " " + std::to_string(w);
    }
    const auto parsed = parseD3dvsd(decl);
    const std::string local = parsed ? ("ok " + std::to_string(parsed->elements.size()) + " " +
                                        std::to_string(parsed->consts.size()))
                                     : ("err " + declErrStr(parsed.error()));
    CHECK_EQ(oracle.query(cmd), local);
  }

  // OffsetOverflow parity: 1093 * D3DVSD_SKIP(15) = 65580 > 65535.
  constexpr std::uint32_t kSkip15 = (2u << 29u) | (1u << 28u) | (15u << 16u);
  std::vector<std::uint32_t> overflowDecl(1093u, kSkip15);
  overflowDecl.push_back(kD3dvsdEndToken);
  const auto ovParsed = parseD3dvsd(overflowDecl);
  CHECK(!ovParsed.has_value());
  CHECK_EQ(declErrStr(ovParsed.error()), "offset_overflow");
  std::string ovCmd = "VSD_PARSE";
  for (const std::uint32_t w : overflowDecl) {
    ovCmd += " " + std::to_string(w);
  }
  CHECK_EQ(oracle.query(ovCmd), "err offset_overflow");
}

void testWrapperCacheDifferential(LeanOracleClient& oracle) {
  std::mt19937 rng(0xD3D8CAFEu);
  WrapperCacheModelState st{.innerBaseRefs = 2u, .innerRefs = 2u};
  for (int step = 0; step < 250; ++step) {
    const std::uint32_t pick = rng() % 3u;
    const char* op = (pick == 0u) ? "get" : (pick == 1u ? "add" : "rel");
    const std::string cmd = "WRAP_STEP " + std::to_string(st.innerBaseRefs) + " " +
                            std::to_string(st.innerRefs) + " " + std::to_string(st.extRefs) + " " +
                            bool01(st.wrapperAlive) + " " + bool01(st.cached) + " " + op;
    std::optional<WrapperCacheModelState> next;
    if (pick == 0u) {
      next = wrapModelGet(st);
    } else if (pick == 1u) {
      next = wrapModelAddRef(st);
    } else {
      next = wrapModelRelease(st);
    }
    const std::string local =
        next ? (std::to_string(next->innerRefs) + " " + std::to_string(next->extRefs) + " " +
                bool01(next->wrapperAlive) + " " + bool01(next->cached))
             : "none";
    CHECK_EQ(oracle.query(cmd), local);
    if (next) st = *next;
  }
}

void testExtraPureHelpers() {
  const std::array<std::uint32_t, 5> kDecl = {
      (1u << 29u),
      (2u << 29u) | (2u << 16u) | 0u,  // v0 = FLOAT3 POSITION0
      (2u << 29u) | (4u << 16u) | 5u,  // v5 = D3DCOLOR COLOR0
      (2u << 29u) | (1u << 28u) | (2u << 16u),
      kD3dvsdEndToken,
  };
  const auto parsed = parseD3dvsd(kDecl);
  CHECK(parsed.has_value());
  CHECK_EQ(parsed->rawWordCount, 5u);
  CHECK_EQ(parsed->elements.size(), 2u);
  CHECK_EQ(parsed->elements[1].offset, 12u);

  const std::array<std::uint32_t, 5> kVs10 = {0xFFFE0100u, 0x00000001u, 0xC00F0000u, 0x90E40000u,
                                              0x0000FFFFu};
  const auto measured = measureD3d8ShaderDwords(kVs10.data(), true);
  CHECK(measured.has_value());
  CHECK_EQ(*measured, 5u);

  const auto synth = synthesizeVs11Dcl(parsed->elements, kVs10);
  CHECK(synth.has_value());
  CHECK_EQ((*synth)[0], kVs11Version);
  CHECK_EQ(synth->size(), kVs10.size() + 6u);
  CHECK_EQ((*synth)[1], kD3dsioDcl);
  CHECK_EQ((*synth)[2], 0x80000000u);
  CHECK_EQ((*synth)[3], 0x900F0000u);
  CHECK_EQ((*synth)[4], kD3dsioDcl);
  CHECK_EQ((*synth)[5], 0x8000000Au);
  CHECK_EQ((*synth)[6], 0x900F0005u);

  CHECK_EQ(computeSurfaceByteSize(21u, 16u, 16u), 1024u);
  CHECK_EQ(computeSurfaceByteSize(makeFourCc('D', 'X', 'T', '1'), 4u, 4u), 8u);
  CHECK_EQ(computeSurfaceByteSize(makeFourCc('D', 'X', 'T', '5'), 8u, 8u), 64u);
  CHECK_EQ(computeSurfaceByteSize(23u, 64u, 32u), 4096u);
}

}  // namespace

int main(int argc, char** argv) {
  std::string oraclePath = "formal/lean/.lake/build/bin/dxmt9-d3d8-lean-oracle";
  if (argc >= 2 && argv[1] && argv[1][0] != '\0') {
    oraclePath = argv[1];
  } else if (const char* envPath = std::getenv("DXMT9_D3D8_LEAN_ORACLE");
             envPath && envPath[0] != '\0') {
    oraclePath = envPath;
  }

  LeanOracleClient oracle;
  if (!oracle.start(oraclePath)) {
    std::fprintf(stderr,
                 "d3d8_lean_differential_prop_spec: Lean oracle not built at '%s'; skipping\n",
                 oraclePath.c_str());
    return 77;
  }

  testStateTranslateDifferential(oracle);
  testHandleAndDeclDifferential(oracle);
  testWrapperCacheDifferential(oracle);
  testExtraPureHelpers();

  oracle.close();
  std::printf("d3d8_lean_differential_prop_spec: PASS (%" PRIu64
              " differential oracle queries across F-D3D8-1.1..1.4)\n",
              oracle.queryCount());
  return 0;
}
