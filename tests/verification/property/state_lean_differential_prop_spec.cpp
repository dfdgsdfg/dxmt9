// Differential property test comparing Tier 1a production C++ state shadow,
// Direct PSO memo, and PE constant dirty-mask headers step-by-step against the
// formally proven Lean 4 oracle (`dxmt9-state-lean-oracle`).
// Requirements: R-VERIF-11.1 through R-VERIF-11.3, R-VERIF-17.1.

#include "metal/state/dxmt9_direct_binding_shadow.hpp"
#include "metal/state/dxmt9_direct_pso_memo.hpp"
#include "pe/state/d3d9_pe_const_shadow.hpp"

#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cinttypes>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <sstream>
#include <string>
#include <vector>

namespace {

using namespace dxmt9::direct_wire;

[[noreturn]] void failMsg(const char* expr, int line, const std::string& detail) noexcept {
  std::fprintf(stderr, "state_lean_differential_prop_spec failed at line %d: %s (%s)\n", line, expr,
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
      int status = 0;
      (void)::waitpid(pid_, &status, 0);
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

// ---------------------------------------------------------------------------
// 1. DirectBindingShadow (R-VERIF-11.1)
// ---------------------------------------------------------------------------
void testDirectBindingShadowDifferential(LeanOracleClient& oracle) {
  std::mt19937_64 rng(0x57A7E111ULL);
  DirectBindingShadow sh{};
  CHECK_EQ(oracle.query("sh_reset"), "ok");

  for (int step = 0; step < 600; ++step) {
    const std::uint32_t op = static_cast<std::uint32_t>(rng() % 100u);
    if (op < 5u) {
      sh.resetPass();
      CHECK_EQ(oracle.query("sh_reset"), "ok");
    } else if (op < 11u) {
      sh.resetPassPreserveMetal4Tables();
      CHECK_EQ(oracle.query("sh_reset_m4"), "ok");
    } else if (op < 15u) {
      sh.invalidateAllConsts();
      CHECK_EQ(oracle.query("sh_inv_consts"), "ok");
    } else if (op < 20u) {
      const bool touched = (rng() & 1u) != 0u;
      sh.invalidateAuxFsSlot0(touched);
      CHECK_EQ(oracle.query("sh_inv_aux " + bool01(touched)), "ok");
    } else if (op < 23u) {
      sh.invalidateAllTextures();
      CHECK_EQ(oracle.query("sh_inv_tex"), "ok");
    } else if (op < 26u) {
      sh.invalidateAllStreams();
      CHECK_EQ(oracle.query("sh_inv_streams"), "ok");
    } else if (op < 36u) {
      const std::uint64_t h = rng() % 5u;
      const bool emit = sh.decidePsoBind(h);
      CHECK_EQ(oracle.query("sh_pso " + std::to_string(h)), bool01(emit));
    } else if (op < 48u) {
      const unsigned stage = static_cast<unsigned>(rng() % 3u);
      const std::uint64_t h = rng() % 4u;
      const std::uint64_t off = (rng() % 4u) * 256u;
      const auto act = sh.decideConstBind(stage, h, off);
      CHECK_EQ(oracle.query("sh_const " + std::to_string(stage) + " " + std::to_string(h) + " " +
                            std::to_string(off)),
               std::to_string(static_cast<std::uint32_t>(act)));
    } else if (op < 64u) {
      const unsigned slot = static_cast<unsigned>(rng() % 6u);
      const std::uint64_t h = rng() % 4u;
      const std::uint64_t off = (rng() % 4u) * 64u;
      const std::uint32_t stride = static_cast<std::uint32_t>((rng() % 3u) * 16u);
      const auto act = sh.decideStreamBind(slot, h, off, stride);
      CHECK_EQ(oracle.query("sh_stream " + std::to_string(slot) + " " + std::to_string(h) + " " +
                            std::to_string(off) + " " + std::to_string(stride)),
               std::to_string(static_cast<std::uint32_t>(act)));
    } else if (op < 74u) {
      const unsigned b = static_cast<unsigned>(rng() % 12u);
      const std::uint64_t addr = (rng() % 5u) * 256u;
      const bool emit = sh.decideVsBankBind(b, addr);
      CHECK_EQ(oracle.query("sh_vsbank " + std::to_string(b) + " " + std::to_string(addr)),
               bool01(emit));
    } else if (op < 82u) {
      const unsigned b = static_cast<unsigned>(rng() % 8u);
      const std::uint64_t addr = (rng() % 5u) * 256u;
      const bool emit = sh.decidePsBankBind(b, addr);
      CHECK_EQ(oracle.query("sh_psbank " + std::to_string(b) + " " + std::to_string(addr)),
               bool01(emit));
    } else if (op < 88u) {
      const unsigned s = static_cast<unsigned>(rng() % 5u);
      const std::uint64_t h = rng() % 4u;
      const bool emit = sh.decideFragTexBind(s, h);
      CHECK_EQ(oracle.query("sh_ftex " + std::to_string(s) + " " + std::to_string(h)),
               bool01(emit));
    } else if (op < 93u) {
      const unsigned s = static_cast<unsigned>(rng() % 5u);
      const std::uint64_t h = rng() % 4u;
      const bool emit = sh.decideFragSampBind(s, h);
      CHECK_EQ(oracle.query("sh_fsamp " + std::to_string(s) + " " + std::to_string(h)),
               bool01(emit));
    } else {
      const std::uint32_t fm = static_cast<std::uint32_t>(rng() % 3u);
      const std::uint32_t cm = static_cast<std::uint32_t>(rng() % 3u);
      const std::uint32_t db = static_cast<std::uint32_t>(rng() % 3u);
      const std::uint32_t sb = static_cast<std::uint32_t>(rng() % 3u);
      const std::uint32_t dc = static_cast<std::uint32_t>(rng() % 2u);
      const auto d = sh.decideRasterizerBindDelta(fm, cm, db, sb, dc);
      const std::string local = bool01(d.initClipWinding) + " " + bool01(d.fillChanged) + " " +
                                bool01(d.cullChanged) + " " + bool01(d.biasChanged) + " " +
                                bool01(d.depthClipChanged);
      CHECK_EQ(
          oracle.query("sh_rast " + std::to_string(fm) + " " + std::to_string(cm) + " " +
                       std::to_string(db) + " " + std::to_string(sb) + " " + std::to_string(dc)),
          local);
    }
  }
}

// ---------------------------------------------------------------------------
// 2. DirectPsoMemo (R-VERIF-11.2)
// ---------------------------------------------------------------------------
void testDirectPsoMemoDifferential(LeanOracleClient& oracle) {
  std::mt19937_64 rng(0x57A7E112ULL);
  DirectPsoMemo memo{};
  CHECK_EQ(oracle.query("memo_clear"), "ok");

  // Build 24 distinct DirectPsoInputs across all 4 (vs, ps) modes including collisions.
  std::vector<DirectPsoInputs> pool(24);
  for (std::size_t i = 0u; i < pool.size(); ++i) {
    pool[i].vs.value = (i % 4u == 0u || i % 4u == 2u) ? 0u : (100u + (i % 6u));
    pool[i].ps.value = (i % 4u == 0u || i % 4u == 1u) ? 0u : (200u + (i / 6u));
    pool[i].decl.value = 300u + (i % 3u);
    pool[i].packedFlags =
        static_cast<std::uint32_t>((i & 1u) ? DirectPsoInputs::kFlagBlendEnable : 0u);
    pool[i].context.formats[0] = 80u;
    pool[i].context.ffpDeclLayoutHash = pool[i].vs ? 0ull : (0x4000ull + (i % 5u));
    pool[i].colorWrite[0] = 0xfu;
    if (!pool[i].vs) pool[i].ffpVsKey.hash = 0x1000ull + i;
    if (!pool[i].ps) pool[i].ffpPsKey.hash = 0x2000ull + i;
  }

  for (int step = 0; step < 500; ++step) {
    const std::uint32_t op = static_cast<std::uint32_t>(rng() % 100u);
    if (op < 6u) {
      memo.clear();
      CHECK_EQ(oracle.query("memo_clear"), "ok");
    } else if (op < 55u) {
      const std::size_t kid = static_cast<std::size_t>(rng() % pool.size());
      const std::size_t setB = DirectPsoMemo::setIndex(pool[kid]);
      const DirectPsoReady* found = memo.find(pool[kid]);
      const std::string local =
          found ? ("some " + std::to_string(found->handle) + " " + bool01(found->samplerLodBias))
                : "none";
      CHECK_EQ(oracle.query("memo_find " + std::to_string(setB) + " " + std::to_string(kid)),
               local);
    } else {
      const std::size_t kid = static_cast<std::size_t>(rng() % pool.size());
      const std::size_t setB = DirectPsoMemo::setIndex(pool[kid]);
      // Include handle==0 failed-compile insertions to verify strict no-op behavior!
      const std::uint64_t handle = (rng() % 6u == 0u) ? 0u : (1000u + kid);
      const bool lod = (kid & 1u) != 0u;
      memo.insert(pool[kid], DirectPsoReady{handle, lod});
      CHECK_EQ(oracle.query("memo_insert " + std::to_string(setB) + " " + std::to_string(kid) +
                            " " + std::to_string(handle) + " " + bool01(lod)),
               "ok");
    }
  }
}

// ---------------------------------------------------------------------------
// 3. PE ConstShadow dirty bitset & chunk-cut bounds (R-VERIF-11.3)
// ---------------------------------------------------------------------------
void testConstDirtyDifferential(LeanOracleClient& oracle) {
  std::mt19937_64 rng(0x57A7E113ULL);
  ConstShadow sh{};
  CHECK_EQ(oracle.query("cd_clear"), "0 0");

  auto markAndTrackBounds = [&](std::uint32_t start, std::uint32_t end) {
    const std::uint32_t clampedEnd = std::min<std::uint32_t>(end, 256u);
    if (start >= clampedEnd) return;
    sh.markDirtyRange(start, clampedEnd);
    if (sh.dirtyEnd > sh.dirtyStart) {
      sh.dirtyStart = std::min(sh.dirtyStart, start);
      sh.dirtyEnd = std::max(sh.dirtyEnd, clampedEnd);
    } else {
      sh.dirtyStart = start;
      sh.dirtyEnd = clampedEnd;
    }
  };

  for (int step = 0; step < 500; ++step) {
    const std::uint32_t op = static_cast<std::uint32_t>(rng() % 100u);
    if (op < 6u) {
      sh.clear();
      CHECK_EQ(oracle.query("cd_clear"), "0 0");
    } else if (op < 45u) {
      const std::uint32_t s = static_cast<std::uint32_t>(rng() % 270u);
      const std::uint32_t len = static_cast<std::uint32_t>(rng() % 40u);
      const std::uint32_t e = s + len;
      markAndTrackBounds(s, e);
      const std::string local = std::to_string(sh.dirtyStart) + " " + std::to_string(sh.dirtyEnd);
      CHECK_EQ(oracle.query("cd_mark " + std::to_string(s) + " " + std::to_string(e)), local);
    } else if (op < 75u) {
      const std::uint32_t s = static_cast<std::uint32_t>(rng() % 270u);
      const std::uint32_t len = static_cast<std::uint32_t>(rng() % 64u);
      const std::uint32_t e = s + len;
      sh.clearDirtyRange(s, e);
      const std::string local = std::to_string(sh.dirtyStart) + " " + std::to_string(sh.dirtyEnd);
      CHECK_EQ(oracle.query("cd_clear_range " + std::to_string(s) + " " + std::to_string(e)),
               local);
    } else if (op < 92u) {
      const std::uint32_t lim = static_cast<std::uint32_t>(rng() % 270u);
      std::uint32_t outS = 0u, outE = 0u;
      const bool ok = sh.dirtyRangeBelow(lim, outS, outE);
      const std::string local =
          ok ? ("some " + std::to_string(outS) + " " + std::to_string(outE)) : "none";
      CHECK_EQ(oracle.query("cd_below " + std::to_string(lim)), local);
    } else {
      const std::uint32_t reg = static_cast<std::uint32_t>(rng() % 264u);
      CHECK_EQ(oracle.query("cd_is " + std::to_string(reg)), bool01(sh.isDirty(reg)));
    }
  }
}

}  // namespace

int main(int argc, char** argv) {
  std::string oraclePath;
  if (argc >= 2 && argv[1] && argv[1][0] != '\0') {
    oraclePath = argv[1];
  } else if (const char* envPath = std::getenv("DXMT9_STATE_LEAN_ORACLE");
             envPath && envPath[0] != '\0') {
    oraclePath = envPath;
  } else {
    oraclePath = "formal/lean/.lake/build/bin/dxmt9-state-lean-oracle";
  }

  LeanOracleClient oracle;
  if (!oracle.start(oraclePath)) {
    std::fprintf(stderr,
                 "state_lean_differential_prop_spec: Lean oracle not built at '%s'; skipping\n",
                 oraclePath.c_str());
    return 77;
  }

  testDirectBindingShadowDifferential(oracle);
  testDirectPsoMemoDifferential(oracle);
  testConstDirtyDifferential(oracle);

  oracle.close();
  std::printf("state_lean_differential_prop_spec: PASS (%" PRIu64
              " differential oracle queries across Tier 1a state shadow/PSO memo/const dirty)\n",
              oracle.queryCount());
  return 0;
}
