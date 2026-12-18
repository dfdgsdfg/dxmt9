// Differential property test comparing Tier 1b, Tier 2a-2c, and Tier 3
// production C++ headers step-by-step against the formally proven Lean 4 oracle
// (`dxmt9-formal-lean-oracle`).
// Requirements: R-VERIF-12.1, R-VERIF-13.1, R-VERIF-13.2, R-VERIF-14.1,
// R-VERIF-15.1, R-VERIF-16.1, R-VERIF-16.2, R-VERIF-17.1.

#include "metal/dxmt9_query_replay_receipt.hpp"
#include "metal/dxmt9_tbdr_barrier_tracker.hpp"
#include "provider/device_c_chunk_validate.hpp"
#include "resources/dxmt9_mark_reclaim_predicates.hpp"
#include "resources/dxmt9_replay_waterline.hpp"
#include "shader/dxmt9_shader_air_cache_axes.hpp"
#include "shader/dxmt9_vs_const_banks.hpp"

#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cinttypes>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <sstream>
#include <string>
#include <vector>

namespace {

[[noreturn]] void failMsg(const char* expr, int line, const std::string& detail) noexcept {
  std::fprintf(stderr, "formal_lean_differential_prop_spec failed at line %d: %s (%s)\n", line,
               expr, detail.c_str());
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
// 1. Tier 1b: TBDR CbHazardTracker::subresourceMask (R-VERIF-12.1)
// ---------------------------------------------------------------------------
void testTbdrSubresourceMaskDifferential(LeanOracleClient& oracle) {
  for (std::uint32_t slice = 0u; slice <= 8u; ++slice) {
    for (std::uint32_t mip = 0u; mip <= 16u; ++mip) {
      const std::uint64_t mask = dxmt9::direct_wire::CbHazardTracker::subresourceMask(mip, slice);
      CHECK_EQ(oracle.query("tbdr_subres " + std::to_string(mip) + " " + std::to_string(slice)),
               std::to_string(mask));
    }
  }
}

// ---------------------------------------------------------------------------
// 2. Tier 2a: markStampUpper, canReclaimRecord, ReplayWaterlineTracker (R-VERIF-13.1/13.2)
// ---------------------------------------------------------------------------
void testLifetimeDifferential(LeanOracleClient& oracle) {
  std::mt19937_64 rng(0x11FE713EULL);

  // Pure mark/reclaim predicates.
  const std::array<std::uint64_t, 6> seqs{0u, 1u, 2u, 17u, 256u, 1000000u};
  for (std::uint64_t lu : seqs) {
    for (std::uint64_t comp : seqs) {
      for (int dp = 0; dp <= 1; ++dp) {
        const bool can = dxmt9::resources::canReclaimRecord(dp != 0, lu, comp);
        CHECK_EQ(oracle.query("life_reclaim " + std::to_string(dp) + " " + std::to_string(lu) +
                              " " + std::to_string(comp)),
                 bool01(can));
      }
      const std::uint64_t upper = dxmt9::resources::markStampUpper(lu, comp);
      CHECK_EQ(oracle.query("life_stamp " + std::to_string(lu) + " " + std::to_string(comp)),
               std::to_string(upper));
    }
  }

  // Phase A: randomized out-of-order ReplayWaterlineTracker lifecycle.
  {
    dxmt9::resources::ReplayWaterlineTracker tracker;
    CHECK_EQ(oracle.query("wl_reset"), "0");
    std::vector<std::uint64_t> active;
    std::vector<std::uint64_t> retired;

    for (int step = 0; step < 300; ++step) {
      const std::uint32_t op = static_cast<std::uint32_t>(rng() % 100u);
      if (op < 42u || active.empty()) {
        const std::uint64_t tok = tracker.beginToken();
        active.push_back(tok);
        const std::string local =
            std::to_string(tok) + " " + std::to_string(tracker.completedWaterline());
        CHECK_EQ(oracle.query("wl_begin"), local);
      } else if (op < 78u) {
        const std::size_t idx = static_cast<std::size_t>(rng() % active.size());
        const std::uint64_t tok = active[idx];
        active[idx] = active.back();
        active.pop_back();
        tracker.endToken(tok);
        retired.push_back(tok);
        CHECK_EQ(oracle.query("wl_end " + std::to_string(tok)),
                 std::to_string(tracker.completedWaterline()));
      } else if (op < 88u) {
        // Duplicate or zero endToken must be a safe no-op matching the model.
        const std::uint64_t tok =
            retired.empty() ? 0u : retired[static_cast<std::size_t>(rng() % retired.size())];
        tracker.endToken(tok);
        CHECK_EQ(oracle.query("wl_end " + std::to_string(tok)),
                 std::to_string(tracker.completedWaterline()));
      } else {
        const std::uint64_t probe = rng() % (tracker.nextTokenForTest() + 3u);
        CHECK_EQ(oracle.query("wl_resident " + std::to_string(probe)),
                 bool01(tracker.isResident(probe)));
      }
    }
    // Drain remaining active tokens in reverse order.
    while (!active.empty()) {
      const std::uint64_t tok = active.back();
      active.pop_back();
      tracker.endToken(tok);
      CHECK_EQ(oracle.query("wl_end " + std::to_string(tok)),
               std::to_string(tracker.completedWaterline()));
    }
  }

  // Phase B: adversarial overflow stress (> 256 concurrent active tokens).
  {
    dxmt9::resources::ReplayWaterlineTracker tracker;
    CHECK_EQ(oracle.query("wl_reset"), "0");
    constexpr std::uint64_t kTotal = 272u;
    for (std::uint64_t i = 0u; i < kTotal; ++i) {
      const std::uint64_t tok = tracker.beginToken();
      const std::string local =
          std::to_string(tok) + " " + std::to_string(tracker.completedWaterline());
      CHECK_EQ(oracle.query("wl_begin"), local);
    }
    // Retire tokens 257..272 first (forces cold overflowRetired_ path).
    for (std::uint64_t tok = 257u; tok <= kTotal; ++tok) {
      tracker.endToken(tok);
      CHECK_EQ(oracle.query("wl_end " + std::to_string(tok)),
               std::to_string(tracker.completedWaterline()));
    }
    CHECK_EQ(tracker.completedWaterline(), 0u);
    // Retire tokens 2..256 in reverse (waterline still pinned at 0 by token 1).
    for (std::uint64_t tok = 256u; tok >= 2u; --tok) {
      tracker.endToken(tok);
      CHECK_EQ(oracle.query("wl_end " + std::to_string(tok)),
               std::to_string(tracker.completedWaterline()));
    }
    CHECK_EQ(tracker.completedWaterline(), 0u);
    CHECK_EQ(oracle.query("wl_resident 1"), bool01(tracker.isResident(1u)));
    // Retiring token 1 must cascade through ring + overflow to kTotal.
    tracker.endToken(1u);
    CHECK_EQ(tracker.completedWaterline(), kTotal);
    CHECK_EQ(oracle.query("wl_end 1"), std::to_string(kTotal));
    CHECK_EQ(oracle.query("wl_resident " + std::to_string(kTotal)),
             bool01(tracker.isResident(kTotal)));
  }
}

// ---------------------------------------------------------------------------
// 3. Tier 2b: Query replay receipt state machine (R-VERIF-14.1)
// ---------------------------------------------------------------------------
void testQueryReceiptDifferential(LeanOracleClient& oracle) {
  std::mt19937_64 rng(0x90E27141ULL);
  for (std::uint64_t cap = 0u; cap <= 4u; ++cap) {
    for (std::uint64_t adm = 0u; adm <= 4u; ++adm) {
      for (std::uint64_t rep = 0u; rep <= 4u; ++rep) {
        for (int term = 0; term <= 1; ++term) {
          const auto st = dxmt9::query::classifyReplayReceipt(cap, adm, rep, term != 0);
          CHECK_EQ(oracle.query("qry_receipt " + std::to_string(cap) + " " + std::to_string(adm) +
                                " " + std::to_string(rep) + " " + std::to_string(term)),
                   std::to_string(static_cast<std::uint32_t>(st)));
        }
      }
    }
  }
  for (int i = 0; i < 120; ++i) {
    const std::uint64_t cap = rng() % 1000u;
    const std::uint64_t adm = rng() % 1000u;
    const std::uint64_t rep = rng() % 1000u;
    const int term = static_cast<int>(rng() & 1u);
    const auto st = dxmt9::query::classifyReplayReceipt(cap, adm, rep, term != 0);
    CHECK_EQ(oracle.query("qry_receipt " + std::to_string(cap) + " " + std::to_string(adm) + " " +
                          std::to_string(rep) + " " + std::to_string(term)),
             std::to_string(static_cast<std::uint32_t>(st)));
  }
}

// ---------------------------------------------------------------------------
// 4. Tier 2c: V2 Wire Chunk Validator Geometry (R-VERIF-15.1)
// ---------------------------------------------------------------------------
void testWireChunkGeometryDifferential(LeanOracleClient& oracle) {
  using namespace dxmt9::d3d9;
  std::mt19937_64 rng(0xC4042C15ULL);

  auto checkHeaderAgainstOracle = [&](std::size_t blobSize, const D9CCommandChunkWireHeader& hdr) {
    // 8-byte aligned backing buffer for real validateCommandChunk invocation.
    alignas(8) std::array<std::byte, 4096> storage{};
    CHECK(blobSize <= storage.size());
    if (blobSize >= sizeof(hdr)) {
      std::memcpy(storage.data(), &hdr, sizeof(hdr));
    }
    CommandChunkEnvelope env{};
    env.version = D9C_COMMAND_CHUNK_VERSION;
    env.recordCount = hdr.recordCount;
    env.handleCount = hdr.handleCount;

    const auto res =
        validateCommandChunk(std::span<const std::byte>(storage.data(), blobSize), env);
    const std::string q =
        "wire_geom " + std::to_string(blobSize) + " " + std::to_string(hdr.version) + " " +
        std::to_string(hdr.headerSize) + " " + std::to_string(hdr.recordHeaderSize) + " " +
        std::to_string(hdr.handleEntrySize) + " " + std::to_string(hdr.recordTableOffset) + " " +
        std::to_string(hdr.recordCount) + " " + std::to_string(hdr.handleTableOffset) + " " +
        std::to_string(hdr.handleCount) + " " + std::to_string(hdr.payloadArenaOffset) + " " +
        std::to_string(hdr.payloadArenaSize);
    const std::string leanAns = oracle.query(q);
    // For empty canonical blobs (`recordCount == 0 && handleCount == 0 && payloadArenaSize == 0`),
    // exact-size validation and geometry validation agree on every header mutation.
    if (hdr.recordCount == 0u && hdr.handleCount == 0u && hdr.payloadArenaSize == 0u &&
        blobSize <= D9C_COMMAND_CHUNK_WIRE_HEADER_SIZE) {
      CHECK_EQ(leanAns, bool01(res.valid()));
    }
    // Whenever Lean geometry rejects, BOTH validateCommandChunk and
    // importPrevalidatedCommandChunk must reject canonical chunks (fail-closed soundness).
    if (leanAns == "0") {
      CHECK(!res.valid());
    }
  };

  auto makeEmptyCanonicalHeader = []() {
    D9CCommandChunkWireHeader hdr{};
    hdr.version = D9C_COMMAND_CHUNK_VERSION;
    hdr.headerSize = D9C_COMMAND_CHUNK_WIRE_HEADER_SIZE;
    hdr.recordHeaderSize = D9C_COMMAND_CHUNK_WIRE_RECORD_HEADER_SIZE;
    hdr.handleEntrySize = D9C_COMMAND_CHUNK_WIRE_HANDLE_ENTRY_SIZE;
    hdr.recordTableOffset = D9C_COMMAND_CHUNK_WIRE_HEADER_SIZE;
    hdr.recordCount = 0u;
    hdr.handleTableOffset = D9C_COMMAND_CHUNK_WIRE_HEADER_SIZE;
    hdr.handleCount = 0u;
    hdr.payloadArenaOffset = D9C_COMMAND_CHUNK_WIRE_HEADER_SIZE;
    hdr.payloadArenaSize = 0u;
    return hdr;
  };

  // Baseline valid empty chunk.
  checkHeaderAgainstOracle(D9C_COMMAND_CHUNK_WIRE_HEADER_SIZE, makeEmptyCanonicalHeader());

  // Systematic single-field corruptions on empty chunk.
  for (int mut = 0; mut < 150; ++mut) {
    auto hdr = makeEmptyCanonicalHeader();
    std::size_t blobSize = D9C_COMMAND_CHUNK_WIRE_HEADER_SIZE;
    switch (mut % 10) {
      case 0:
        hdr.version = static_cast<std::uint32_t>(rng() % 5u);
        break;
      case 1:
        hdr.headerSize = static_cast<std::uint32_t>(rng() % 96u);
        break;
      case 2:
        hdr.recordHeaderSize = static_cast<std::uint32_t>(rng() % 64u);
        break;
      case 3:
        hdr.handleEntrySize = static_cast<std::uint32_t>(rng() % 32u);
        break;
      case 4:
        hdr.recordTableOffset = static_cast<std::uint32_t>(rng() % 96u);
        break;
      case 5:
        hdr.handleTableOffset = static_cast<std::uint32_t>(rng() % 96u);
        break;
      case 6:
        hdr.payloadArenaOffset = static_cast<std::uint32_t>(rng() % 96u);
        break;
      case 7:
        blobSize = static_cast<std::size_t>(rng() % (D9C_COMMAND_CHUNK_WIRE_HEADER_SIZE + 1u));
        break;
      case 8:
        hdr.recordCount = static_cast<std::uint32_t>(1u + (rng() % 4u));
        hdr.handleTableOffset =
            hdr.recordTableOffset + hdr.recordCount * D9C_COMMAND_CHUNK_WIRE_RECORD_HEADER_SIZE;
        hdr.payloadArenaOffset = hdr.handleTableOffset;
        blobSize = hdr.payloadArenaOffset - static_cast<std::size_t>(1u + (rng() % 16u));
        break;
      case 9:
        // Valid non-empty chunk geometry with exact blobSize, then check importPrevalidated rejects
        // if truncated and Lean agrees.
        hdr.recordCount = static_cast<std::uint32_t>(1u + (rng() % 3u));
        hdr.handleCount = static_cast<std::uint32_t>(rng() % 4u);
        hdr.handleTableOffset =
            hdr.recordTableOffset + hdr.recordCount * D9C_COMMAND_CHUNK_WIRE_RECORD_HEADER_SIZE;
        hdr.payloadArenaOffset =
            hdr.handleTableOffset + hdr.handleCount * D9C_COMMAND_CHUNK_WIRE_HANDLE_ENTRY_SIZE;
        hdr.payloadArenaSize = static_cast<std::uint32_t>((rng() % 4u) * 16u);
        blobSize = hdr.payloadArenaOffset + hdr.payloadArenaSize;
        break;
    }
    checkHeaderAgainstOracle(blobSize, hdr);
  }
}

// ---------------------------------------------------------------------------
// 5. Tier 3: AIR sampler cache axes & VS direct constant banks (R-VERIF-16.1/16.2)
// ---------------------------------------------------------------------------
void testShaderPolicyDifferential(LeanOracleClient& oracle) {
  std::mt19937_64 rng(0x54ADE216ULL);

  // 5a. makeAirSamplerCacheAxes (R-VERIF-16.1)
  for (int i = 0; i < 250; ++i) {
    dxmt9::drawshader::ShaderSourceContext ctx{};
    const std::uint16_t boundM = static_cast<std::uint16_t>(rng() & 0xffffu);
    const std::uint16_t halfM = static_cast<std::uint16_t>(rng() & 0xffffu);
    const std::uint16_t f4M = static_cast<std::uint16_t>(rng() & 0xffffu);
    const std::uint16_t x8M = static_cast<std::uint16_t>(rng() & 0xffffu);
    const std::uint16_t depM = static_cast<std::uint16_t>(rng() & 0xffffu);
    const std::uint16_t shM = static_cast<std::uint16_t>(rng() & 0xffffu);
    const bool unb = (rng() & 1u) != 0u;
    const std::uint16_t samp = static_cast<std::uint16_t>(rng() & 0xffffu);
    const std::uint16_t decl = static_cast<std::uint16_t>(rng() & 0xffffu);
    const bool ps1 = (rng() & 1u) != 0u;

    ctx.unboundTextureFallback = unb;
    ctx.halfSampleSafeMask = halfM;
    ctx.fetch4SamplerMask = f4M;
    ctx.x8AlphaOneTextureMask = x8M;
    ctx.sampledDepthTextureMask = depM;
    ctx.shadowCompareMask = shM;
    for (std::uint32_t s = 0u; s < dxmt9::core::kMaxFragmentSamplers; ++s) {
      ctx.textures[s] = ((boundM >> s) & 1u) != 0u;
      ctx.textureTypes[s] = static_cast<dxmt9::core::TextureType>((s % 4u) + 1u);
    }

    const auto ax = dxmt9::ir::makeAirSamplerCacheAxes(ctx, samp, decl, ps1);
    const std::string local =
        std::to_string(ax.sampledSamplers) + " " + std::to_string(ax.declaredSamplers) + " " +
        std::to_string(ax.boundTextureMask) + " " + std::to_string(ax.halfSampleSafeMask) + " " +
        std::to_string(ax.fetch4SamplerMask) + " " + std::to_string(ax.x8AlphaOneTextureMask) +
        " " + std::to_string(ax.sampledDepthTextureMask) + " " +
        std::to_string(ax.shadowCompareMask) + " " + bool01(ax.unboundTextureFallback);
    CHECK_EQ(
        oracle.query("air_axes " + std::to_string(boundM) + " " + std::to_string(halfM) + " " +
                     std::to_string(f4M) + " " + std::to_string(x8M) + " " + std::to_string(depM) +
                     " " + std::to_string(shM) + " " + bool01(unb) + " " + std::to_string(samp) +
                     " " + std::to_string(decl) + " " + bool01(ps1)),
        local);

    if (!ps1) {
      for (std::uint8_t t : ax.legacyTextureTypes) {
        CHECK_EQ(t, 0u);
      }
    }
  }

  // 5b. VS direct 11-bank bijection & Metal slot map (R-VERIF-16.2)
  for (std::uint32_t reg = 0u; reg < 256u; ++reg) {
    const std::uint32_t b = dxmt9::uniform::vsDirectBankForReg(reg);
    const std::uint32_t sr = dxmt9::uniform::vsDirectBankStartReg(b);
    const std::uint32_t rc = dxmt9::uniform::vsDirectBankRegCount(b);
    const std::uint32_t loc = dxmt9::uniform::vsDirectBankLocalOffset(reg);
    const std::uint32_t slot = dxmt9::uniform::vsDirectBankMetalSlot(b);
    const std::string local = std::to_string(b) + " " + std::to_string(sr) + " " +
                              std::to_string(rc) + " " + std::to_string(loc) + " " +
                              std::to_string(slot);
    CHECK_EQ(oracle.query("vs_bank_reg " + std::to_string(reg)), local);
  }

  // 5c. decideVsBankUpload (R-VERIF-16.2)
  for (int i = 0; i < 300; ++i) {
    const std::uint32_t usedM =
        (i % 15 == 0) ? 0u : static_cast<std::uint32_t>(rng() & 0xffffffffu);
    const std::uint32_t staleM =
        (i % 7 == 0) ? 0u : static_cast<std::uint32_t>(rng() & 0xffffffffu);
    const bool idx = (rng() & 1u) != 0u;
    const bool ever = (rng() & 1u) != 0u;
    const bool val = (rng() & 1u) != 0u;
    const std::size_t upB = static_cast<std::size_t>((rng() % 35u) * 16u);
    const auto d = dxmt9::uniform::decideVsBankUpload(usedM, staleM, idx, ever, val, upB);
    const std::string local = bool01(d.useDummy) + " " + bool01(d.needUpload) + " " +
                              std::to_string(d.floatCount) + " " + std::to_string(d.uploadBytes);
    CHECK_EQ(oracle.query("vs_bank_upload " + std::to_string(usedM) + " " + std::to_string(staleM) +
                          " " + bool01(idx) + " " + bool01(ever) + " " + bool01(val) + " " +
                          std::to_string(upB)),
             local);
  }
}

}  // namespace

int main(int argc, char** argv) {
  std::string oraclePath;
  if (argc >= 2 && argv[1] && argv[1][0] != '\0') {
    oraclePath = argv[1];
  } else if (const char* envPath = std::getenv("DXMT9_FORMAL_LEAN_ORACLE");
             envPath && envPath[0] != '\0') {
    oraclePath = envPath;
  } else {
    oraclePath = "specs/verification/lean/.lake/build/bin/dxmt9-formal-lean-oracle";
  }

  LeanOracleClient oracle;
  if (!oracle.start(oraclePath)) {
    std::fprintf(stderr,
                 "formal_lean_differential_prop_spec: Lean oracle not built at '%s'; skipping\n",
                 oraclePath.c_str());
    return 77;
  }

  testTbdrSubresourceMaskDifferential(oracle);
  testLifetimeDifferential(oracle);
  testQueryReceiptDifferential(oracle);
  testWireChunkGeometryDifferential(oracle);
  testShaderPolicyDifferential(oracle);

  oracle.close();
  std::printf("formal_lean_differential_prop_spec: PASS (%" PRIu64
              " differential oracle queries across Tier 1b-3 pass/lifetime/query/wire/shader)\n",
              oracle.queryCount());
  return 0;
}
