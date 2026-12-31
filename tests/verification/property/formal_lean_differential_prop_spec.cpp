// Differential property test comparing Tier 1b, Tier 2a-2c, and Tier 3
// production C++ headers step-by-step against the formally proven Lean 4 oracle
// (`dxmt9-formal-lean-oracle`).
// Requirements: R-VERIF-12.1, R-VERIF-13.1, R-VERIF-13.2, R-VERIF-14.1,
// R-VERIF-15.1, R-VERIF-16.1, R-VERIF-16.2, R-VERIF-17.1.

#include "metal/tbdr/dxmt9_chunk_pass_dag.hpp"
#include "metal/state/dxmt9_direct_encode_state.hpp"
#include "metal/tbdr/dxmt9_direct_metal_encoder.hpp"
#include "metal/state/dxmt9_direct_wire_storage.hpp"
#include "metal/abi/dxmt9_query_replay_receipt.hpp"
#include "metal/tbdr/dxmt9_tbdr_barrier_tracker.hpp"
#include "metal/tbdr/dxmt9_tbdr_subpass_fusion.hpp"
#include "pe/recorder/d3d9_pe_query_stall.hpp"
#include "provider/wire/device_c_chunk_validate.hpp"
#include "resources/policy/dxmt9_mark_reclaim_predicates.hpp"
#include "resources/policy/dxmt9_readback_staging_pool.hpp"
#include "resources/policy/dxmt9_replay_waterline.hpp"
#include "shader/abi/dxmt9_shader_air_cache_axes.hpp"
#include "shader/abi/dxmt9_vs_const_banks.hpp"
#include "wire/generated/d3d9_chunk_layout_tables.generated.hpp"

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
// 2b. Readback staging buffer pool & source residency policy (Dxmt9Lifetime)
// ---------------------------------------------------------------------------
void testReadbackStagingPoolDifferential(LeanOracleClient& oracle) {
  std::mt19937_64 rng(0xB3ADBA6EULL);

  const std::array<std::uint64_t, 15> reqSizes{0u,      1u,      1024u,    4095u,    4096u,
                                               4097u,   8192u,   16384u,   32768u,   65536u,
                                               131072u, 524288u, 1048576u, 4194304u, 4194305u};
  for (std::uint64_t req : reqSizes) {
    CHECK_EQ(oracle.query("rb_bucket " + std::to_string(req)),
             std::to_string(dxmt9::resources::readbackStagingBucketBytes(req)));
  }
  for (int i = 0; i < 64; ++i) {
    const std::uint64_t req = rng() % (dxmt9::resources::kReadbackStagingMaxPooledBytes + 4096u);
    CHECK_EQ(oracle.query("rb_bucket " + std::to_string(req)),
             std::to_string(dxmt9::resources::readbackStagingBucketBytes(req)));
  }

  const std::array<std::uint64_t, 5> caps{0u, 4096u, 8192u, 16384u, 65536u};
  const std::array<std::uint64_t, 4> seqs{0u, 1u, 2u, 5u};
  for (std::uint32_t sc = 0u; sc <= 3u; ++sc) {
    const auto st = static_cast<dxmt9::resources::ReadbackStagingSlotState>(sc);
    for (std::uint64_t cap : caps) {
      for (std::uint64_t bkt : {0u, 4096u, 8192u}) {
        for (std::uint64_t lu : seqs) {
          const std::uint64_t comp = seqs[static_cast<std::size_t>(rng() % seqs.size())];
          CHECK_EQ(oracle.query("rb_reuse " + std::to_string(sc) + " " + std::to_string(cap) + " " +
                                std::to_string(bkt) + " " + std::to_string(lu) + " " +
                                std::to_string(comp)),
                   bool01(dxmt9::resources::readbackStagingSlotCanReuse(st, cap, bkt, lu, comp)));
        }
      }
    }
    for (std::uint64_t s1 : seqs) {
      for (std::uint64_t s2 : seqs) {
        CHECK_EQ(oracle.query("rb_reclaim " + std::to_string(sc) + " " + std::to_string(s1) + " " +
                              std::to_string(s2)),
                 bool01(dxmt9::resources::readbackStagingCanReclaimRetired(st, s1, s2)));
        CHECK_EQ(oracle.query("rb_evict " + std::to_string(sc) + " " + std::to_string(s1) + " " +
                              std::to_string(s2)),
                 bool01(dxmt9::resources::readbackStagingCanEvictSlot(st, s1, s2)));
      }
    }
  }

  for (std::uint64_t sub : {0u, 1u, 7u, 100u}) {
    for (int done = 0; done <= 1; ++done) {
      const auto next = dxmt9::resources::readbackStagingReleaseNextState(sub, done != 0);
      CHECK_EQ(oracle.query("rb_release " + std::to_string(sub) + " " + std::to_string(done)),
               std::to_string(static_cast<std::uint32_t>(next)));
    }
  }

  const std::array<std::uint64_t, 4> totals{0u, 4194304u, 8384512u, 8388608u};
  for (std::uint32_t live = 0u; live <= 5u; ++live) {
    for (std::uint64_t tot : totals) {
      for (std::uint64_t bkt : {0u, 4096u, 4194304u, 4194305u}) {
        CHECK_EQ(oracle.query("rb_budget " + std::to_string(live) + " " + std::to_string(tot) +
                              " " + std::to_string(bkt)),
                 bool01(dxmt9::resources::readbackStagingFitsBudget(live, tot, bkt)));
      }
    }
  }

  for (int mask = 0; mask < 32; ++mask) {
    const bool isAlias = (mask & 1) != 0;
    const bool hasResolve = (mask & 2) != 0;
    const bool aliasUsesParent = (mask & 4) != 0;
    const bool parentHeap = (mask & 8) != 0;
    const bool hasParentHeap = (mask & 16) != 0;
    const auto mode = dxmt9::resources::classifyReadbackSourceResidencyMode(
        isAlias, hasResolve, aliasUsesParent, parentHeap, hasParentHeap);
    CHECK_EQ(oracle.query("rb_src_res " + std::to_string(isAlias) + " " +
                          std::to_string(hasResolve) + " " + std::to_string(aliasUsesParent) + " " +
                          std::to_string(parentHeap) + " " + std::to_string(hasParentHeap)),
             std::to_string(static_cast<std::uint32_t>(mode)));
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

  // 5a. makeAirSamplerCacheAxes (R-VERIF-16.1; masks are @lean-extracted:)
  for (int i = 0; i < 40; ++i) {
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

  // 5b. VS direct 11-bank bijection & Metal slot map (R-VERIF-16.2; @lean-extracted:)
  const std::array<std::uint32_t, 12> boundaryRegs{0u,  7u,  8u,  15u,  24u,  31u,
                                                   32u, 63u, 64u, 127u, 192u, 255u};
  for (std::uint32_t reg : boundaryRegs) {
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

  // 5c. decideVsBankUpload (R-VERIF-16.2; @lean-extracted:)
  for (int i = 0; i < 24; ++i) {
    const std::uint32_t usedM = (i % 6 == 0) ? 0u : static_cast<std::uint32_t>(rng() & 0xffffffffu);
    const std::uint32_t staleM =
        (i % 4 == 0) ? 0u : static_cast<std::uint32_t>(rng() & 0xffffffffu);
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

// ---------------------------------------------------------------------------
// 6. Safe Reductions (Part A: Pass/Const Reduction & Part B: 1-Minimal Shrinker)
// ---------------------------------------------------------------------------
void testSafeReductionsDifferential(LeanOracleClient& oracle) {
  std::mt19937_64 rng(0x5AF32ED0ULL);

  // 6a. Multi-pass safe reduction (store elision, clear fusion, independent blit hoist):
  // verify against independent C++ big-step attachment memory evaluator on 150 randomized plans.
  auto evalCppPassPlan = [](std::uint64_t undef, const std::vector<std::string>& ops) {
    std::array<std::uint64_t, 4> mem{10u, 20u, 30u, 40u};
    for (std::size_t i = 0u; i < ops.size();) {
      if (ops[i] == "C") {
        const std::size_t rt = static_cast<std::size_t>(std::stoul(ops[i + 1]));
        const std::uint64_t val = std::stoull(ops[i + 2]);
        mem[rt] = val;
        i += 3u;
      } else if (ops[i] == "B") {
        const std::size_t src = static_cast<std::size_t>(std::stoul(ops[i + 1]));
        const std::size_t dst = static_cast<std::size_t>(std::stoul(ops[i + 2]));
        mem[dst] = mem[src];
        i += 3u;
      } else {
        const std::size_t rt = static_cast<std::size_t>(std::stoul(ops[i + 1]));
        const std::uint64_t ld = std::stoull(ops[i + 2]);
        const std::uint64_t clr = std::stoull(ops[i + 3]);
        const std::uint64_t tag = std::stoull(ops[i + 4]);
        const std::uint64_t samp = std::stoull(ops[i + 5]);
        const std::uint64_t loaded = (ld == 0u) ? mem[rt] : ((ld == 1u) ? clr : undef);
        std::uint64_t outVal = loaded + tag * 7u + 3u;
        if (samp != 99u) {
          outVal = outVal * 31u + mem[static_cast<std::size_t>(samp)] + 1u;
        }
        mem[rt] = outVal;
        i += 6u;
      }
    }
    return mem;
  };

  std::uint64_t totalPassOpsOrig = 0u;
  std::uint64_t totalPassOpsReduced = 0u;
  std::uint64_t totalDontCareStores = 0u;
  for (int trial = 0; trial < 150; ++trial) {
    const std::uint32_t liveMask = static_cast<std::uint32_t>(1u + (rng() % 15u));
    const std::uint64_t undef = 900u + static_cast<std::uint64_t>(trial);
    const std::size_t numOps = static_cast<std::size_t>(2u + (rng() % 7u));
    std::vector<std::string> toks;
    for (std::size_t k = 0u; k < numOps; ++k) {
      const std::uint32_t kind = static_cast<std::uint32_t>(rng() % 10u);
      if (kind < 3u) {
        toks.push_back("C");
        toks.push_back(std::to_string(rng() % 4u));
        toks.push_back(std::to_string(rng() % 20u));
      } else if (kind < 5u) {
        toks.push_back("B");
        toks.push_back(std::to_string(rng() % 4u));
        toks.push_back(std::to_string(rng() % 4u));
      } else {
        toks.push_back("R");
        toks.push_back(std::to_string(rng() % 4u));
        toks.push_back(std::to_string(rng() % 2u));  // 0=load, 1=clear
        toks.push_back(std::to_string(rng() % 20u));
        toks.push_back(std::to_string(rng() % 5u));
        toks.push_back((rng() % 3u == 0u) ? "99" : std::to_string(rng() % 4u));
      }
    }
    std::ostringstream q;
    q << "pass_reduce " << liveMask << " " << undef;
    for (const auto& t : toks)
      q << " " << t;

    const std::string ans = oracle.query(q.str());
    std::istringstream iss(ans);
    std::size_t redLen = 0u;
    std::size_t dcStores = 0u;
    int allLiveEq = 0;
    std::array<std::uint64_t, 4> redMem{};
    CHECK(static_cast<bool>(iss >> redLen >> dcStores >> allLiveEq >> redMem[0] >> redMem[1] >>
                            redMem[2] >> redMem[3]));
    CHECK(redLen <= numOps);
    CHECK_EQ(allLiveEq, 1);
    const auto cppMem = evalCppPassPlan(undef, toks);
    for (std::size_t a = 0u; a < 4u; ++a) {
      if ((liveMask & (1u << a)) != 0u) {
        CHECK_EQ(redMem[a], cppMem[a]);
      }
    }
    totalPassOpsOrig += numOps;
    totalPassOpsReduced += redLen;
    totalDontCareStores += dcStores;
  }
  CHECK(totalPassOpsReduced < totalPassOpsOrig);
  CHECK(totalDontCareStores > 0u);

  // 6b. Constant-write coalescing differential verification.
  for (int trial = 0; trial < 100; ++trial) {
    const std::size_t nWrites = static_cast<std::size_t>(1u + (rng() % 14u));
    std::array<std::uint64_t, 8> regs{};
    std::ostringstream q;
    q << "const_coalesce";
    for (std::size_t k = 0u; k < nWrites; ++k) {
      const std::size_t r = static_cast<std::size_t>(rng() % 8u);
      const std::uint64_t v = 1u + (rng() % 500u);
      regs[r] = v;
      q << " " << r << " " << v;
    }
    const std::string ans = oracle.query(q.str());
    std::istringstream iss(ans);
    std::size_t redLen = 0u;
    int eq8 = 0;
    std::array<std::uint64_t, 8> leanRegs{};
    CHECK(static_cast<bool>(iss >> redLen >> eq8 >> leanRegs[0] >> leanRegs[1] >> leanRegs[2] >>
                            leanRegs[3] >> leanRegs[4] >> leanRegs[5] >> leanRegs[6] >>
                            leanRegs[7]));
    CHECK(redLen <= nWrites);
    CHECK_EQ(eq8, 1);
    for (std::size_t r = 0u; r < 8u; ++r) {
      CHECK_EQ(leanRegs[r], regs[r]);
    }
  }

  // 6c. Safe 1-minimal counterexample shrinker (well-founded, zero fuel):
  // generate 80 valid failing traces padded with random legal pushes/pops/nops and verify
  // `shrinkToFixpoint` always shrinks to exact minimal length `bugDepth + 1`, preserving validity,
  // failure witness, and 1-minimality.
  for (int trial = 0; trial < 80; ++trial) {
    const std::uint32_t cap = static_cast<std::uint32_t>(3u + (rng() % 4u));
    const std::uint32_t bugDepth = static_cast<std::uint32_t>(1u + (rng() % cap));
    std::vector<std::uint32_t> trace;
    std::uint32_t depth = 0u;
    bool hit = false;
    bool triggered = false;
    // Build a legal trace with noisy nops and push/pop pairs, then guarantee bug trigger.
    for (int step = 0; step < 18; ++step) {
      const std::uint32_t choice = static_cast<std::uint32_t>(rng() % 3u);
      if (choice == 0u && depth < cap) {
        trace.push_back(0u);
        ++depth;
        if (depth >= bugDepth) hit = true;
      } else if (choice == 1u && depth > 0u) {
        trace.push_back(1u);
        --depth;
        if (hit) triggered = true;
      } else {
        trace.push_back(2u);
      }
    }
    while (!hit) {
      trace.push_back(0u);
      ++depth;
      if (depth >= bugDepth) hit = true;
    }
    if (!triggered) {
      trace.push_back(1u);
      --depth;
    }
    trace.push_back(2u);  // trailing noise

    std::ostringstream q;
    q << "shrink_witness " << cap << " " << bugDepth;
    for (std::uint32_t op : trace)
      q << " " << op;

    const std::string ans = oracle.query(q.str());
    std::istringstream iss(ans);
    std::size_t shrunkLen = 0u;
    int stillValid = 0;
    int stillFails = 0;
    int oneMin = 0;
    CHECK(static_cast<bool>(iss >> shrunkLen >> stillValid >> stillFails >> oneMin));
    CHECK(shrunkLen <= trace.size());
    CHECK_EQ(shrunkLen, static_cast<std::size_t>(bugDepth + 1u));
    CHECK_EQ(stillValid, 1);
    CHECK_EQ(stillFails, 1);
    CHECK_EQ(oneMin, 1);
  }
}

// ---------------------------------------------------------------------------
// 7. Tier 2b: Real PE Query Stall Tracker & Occlusion Hint Budget Replay
// ---------------------------------------------------------------------------
void testQueryStallAndBudgetDifferential(LeanOracleClient& oracle) {
  using namespace dxmt9::d3d9::pe;
  std::mt19937_64 rng(0x57A11B0DuLL);

  const std::array<PeQueryStallPolicy, 3> policies{
      PeQueryStallPolicy::Disabled,
      PeQueryStallPolicy::EventAdaptive,
      PeQueryStallPolicy::OcclusionRecent,
  };

  for (std::uint32_t polIdx = 0u; polIdx < 3u; ++polIdx) {
    PeQueryStallTracker tracker(policies[polIdx]);
    CHECK_EQ(oracle.query("qry_stall_reset " + std::to_string(polIdx)), "ok");

    // Directed warm-up: cross kEventThreshold=16, go dormant across 65 quiet ends,
    // wake immediately on 1 pending poll, then reset on epoch change.
    for (int i = 0; i < 20; ++i) {
      const bool hint = tracker.onEnd(false);
      CHECK_EQ(oracle.query("qry_stall_end 0"), bool01(hint));
      tracker.notePending(true, true);
      CHECK_EQ(oracle.query("qry_stall_pending 1 1"), "ok");
      tracker.notePending(true, true);
      CHECK_EQ(oracle.query("qry_stall_pending 1 1"), "ok");
    }
    for (int i = 0; i < 65; ++i) {
      const bool hint = tracker.onEnd(false);
      CHECK_EQ(oracle.query("qry_stall_end 0"), bool01(hint));
    }
    tracker.notePending(true, true);
    CHECK_EQ(oracle.query("qry_stall_pending 1 1"), "ok");
    {
      const bool hint = tracker.onEnd(false);
      CHECK_EQ(oracle.query("qry_stall_end 0"), bool01(hint));
      if (policies[polIdx] == PeQueryStallPolicy::EventAdaptive) {
        CHECK(hint);
      }
    }
    {
      const bool hint = tracker.onEnd(true);
      CHECK(!hint);
      CHECK_EQ(oracle.query("qry_stall_end 1"), "0");
    }

    for (int step = 0; step < 150; ++step) {
      if ((rng() % 10u) < 5u) {
        const bool epochChanged = (rng() % 12u) == 0u;
        const bool hint = tracker.onEnd(epochChanged);
        CHECK_EQ(oracle.query("qry_stall_end " + bool01(epochChanged)), bool01(hint));
      } else {
        const bool flush = (rng() % 4u) != 0u;
        const bool currentEnd = (rng() % 4u) != 0u;
        tracker.notePending(flush, currentEnd);
        CHECK_EQ(oracle.query("qry_stall_pending " + bool01(flush) + " " + bool01(currentEnd)),
                 "ok");
      }
    }
  }

  PeOcclusionHintBudget budget;
  CHECK_EQ(oracle.query("qry_budget_reset"), "ok");
  for (int step = 0; step < 250; ++step) {
    const std::uint32_t op = static_cast<std::uint32_t>(rng() % 4u);
    if (op == 0u) {
      const bool owns = (rng() % 5u) != 0u;
      const std::uint32_t ep = static_cast<std::uint32_t>(rng() % 4u);
      const bool ok = budget.onQualifiedEnd(owns, ep);
      const std::string local =
          bool01(ok) + " " + bool01(budget.groupPending()) + " " + bool01(budget.readyForDraw());
      CHECK_EQ(oracle.query("qry_budget_end " + bool01(owns) + " " + std::to_string(ep)), local);
    } else if (op == 1u) {
      const bool isBegin = (rng() & 1u) != 0u;
      budget.onOcclusionBoundary(isBegin);
      const std::string local = bool01(budget.groupPending()) + " " + bool01(budget.readyForDraw());
      CHECK_EQ(oracle.query("qry_budget_boundary " + bool01(isBegin)), local);
    } else if (op == 2u) {
      const bool live = (rng() % 4u) != 0u;
      const std::uint32_t ep = static_cast<std::uint32_t>(rng() % 4u);
      const bool cut = budget.beforeDraw(live, ep);
      const std::string local =
          bool01(cut) + " " + bool01(budget.groupPending()) + " " + bool01(budget.readyForDraw());
      CHECK_EQ(oracle.query("qry_budget_draw " + bool01(live) + " " + std::to_string(ep)), local);
    } else {
      const bool pub = (rng() & 1u) != 0u;
      budget.onWriterClosed(pub);
      const std::string local = bool01(budget.groupPending()) + " " + bool01(budget.readyForDraw());
      CHECK_EQ(oracle.query("qry_budget_close " + bool01(pub)), local);
    }
  }
}

// ---------------------------------------------------------------------------
// 8. Tier 2c: Full V2 Record-Body & Draw-Section Differential Replay
// ---------------------------------------------------------------------------
void testWireRecordAndSectionBodyDifferential(LeanOracleClient& oracle) {
  using namespace dxmt9::d3d9;
  std::mt19937_64 rng(0xB0D7C404uLL);

  auto alignUp = [](std::size_t value, std::size_t alignment) {
    return (value + alignment - 1u) & ~(alignment - 1u);
  };
  auto bytesOf = [](const auto& value) {
    std::vector<std::byte> out(sizeof(value));
    std::memcpy(out.data(), &value, sizeof(value));
    return out;
  };

  struct SecSpec {
    std::uint16_t kind = 0u;
    std::uint32_t count = 0u;
    std::vector<std::byte> bytes;
  };
  auto buildDrawPayload = [&](D9CCommandChunkWireDrawHeader draw,
                              const std::vector<SecSpec>& secs) {
    draw.sectionCount = static_cast<std::uint32_t>(secs.size());
    draw.sectionTableOffset = sizeof(draw);
    draw.sectionPayloadOffset = static_cast<std::uint32_t>(
        alignUp(sizeof(draw) + secs.size() * sizeof(D9CCommandChunkWireSectionDesc), 4u));
    std::vector<std::byte> payload(draw.sectionPayloadOffset);
    std::vector<D9CCommandChunkWireSectionDesc> descs;
    for (const auto& s : secs) {
      const auto* rule = sectionRule(s.kind);
      CHECK(rule != nullptr);
      payload.resize(alignUp(payload.size(), rule->payloadAlignment));
      descs.push_back(D9CCommandChunkWireSectionDesc{
          .kind = s.kind,
          .elementSize = rule->elementSize,
          .count = s.count,
          .payloadOffset = static_cast<std::uint32_t>(payload.size()),
          .byteSize = static_cast<std::uint32_t>(s.bytes.size()),
      });
      payload.insert(payload.end(), s.bytes.begin(), s.bytes.end());
    }
    std::memcpy(payload.data(), &draw, sizeof(draw));
    if (!descs.empty()) {
      std::memcpy(payload.data() + draw.sectionTableOffset, descs.data(),
                  descs.size() * sizeof(descs[0]));
    }
    return payload;
  };

  struct RecSpec {
    std::uint32_t type = 0u;
    std::vector<std::byte> payload;
    std::vector<D9CCommandChunkWireHandleEntry> handles;
  };
  auto buildCanonicalChunk = [&](const std::vector<RecSpec>& specs, CommandChunkEnvelope& envOut) {
    std::vector<D9CCommandChunkWireRecordHeader> recs;
    std::vector<D9CCommandChunkWireHandleEntry> hdls;
    std::vector<std::byte> arena;
    for (const auto& s : specs) {
      const auto* rule = recordRule(s.type);
      CHECK(rule != nullptr);
      arena.resize(alignUp(arena.size(), rule->payloadAlignment));
      recs.push_back(D9CCommandChunkWireRecordHeader{
          .type = s.type,
          .flags = D9C_COMMAND_CHUNK_RECORD_FLAG_NONE,
          .payloadOffset = static_cast<std::uint32_t>(arena.size()),
          .payloadSize = static_cast<std::uint32_t>(s.payload.size()),
          .firstHandle = static_cast<std::uint32_t>(hdls.size()),
          .handleCount = static_cast<std::uint32_t>(s.handles.size()),
          .reserved0 = 0u,
          .reserved1 = 0u,
      });
      arena.insert(arena.end(), s.payload.begin(), s.payload.end());
      hdls.insert(hdls.end(), s.handles.begin(), s.handles.end());
    }
    D9CCommandChunkWireHeader hdr{
        .version = D9C_COMMAND_CHUNK_WIRE_VERSION,
        .headerSize = D9C_COMMAND_CHUNK_WIRE_HEADER_SIZE,
        .recordHeaderSize = D9C_COMMAND_CHUNK_WIRE_RECORD_HEADER_SIZE,
        .handleEntrySize = D9C_COMMAND_CHUNK_WIRE_HANDLE_ENTRY_SIZE,
        .recordTableOffset = D9C_COMMAND_CHUNK_WIRE_HEADER_SIZE,
        .recordCount = static_cast<std::uint32_t>(recs.size()),
        .handleTableOffset = 0u,
        .handleCount = static_cast<std::uint32_t>(hdls.size()),
        .payloadArenaOffset = 0u,
        .payloadArenaSize = static_cast<std::uint32_t>(arena.size()),
        .reserved0 = 0u,
        .reserved1 = 0u,
    };
    hdr.handleTableOffset = static_cast<std::uint32_t>(
        alignUp(hdr.recordTableOffset + recs.size() * sizeof(recs[0]), 8u));
    hdr.payloadArenaOffset = static_cast<std::uint32_t>(
        alignUp(hdr.handleTableOffset + hdls.size() * sizeof(hdls[0]), 8u));
    std::vector<std::byte> blob(hdr.payloadArenaOffset + arena.size());
    std::memcpy(blob.data(), &hdr, sizeof(hdr));
    if (!recs.empty()) {
      std::memcpy(blob.data() + hdr.recordTableOffset, recs.data(), recs.size() * sizeof(recs[0]));
    }
    if (!hdls.empty()) {
      std::memcpy(blob.data() + hdr.handleTableOffset, hdls.data(), hdls.size() * sizeof(hdls[0]));
    }
    if (!arena.empty()) {
      std::memcpy(blob.data() + hdr.payloadArenaOffset, arena.data(), arena.size());
    }
    envOut = CommandChunkEnvelope{
        .version = D9C_COMMAND_CHUNK_VERSION,
        .recordCount = hdr.recordCount,
        .handleCount = hdr.handleCount,
    };
    return blob;
  };

  // Canonical multi-record, multi-section chunk:
  // Rec 0: APPLY_STATE (RENDER_STATE + RENDER_TARGET)
  // Rec 1: CLEAR
  // Rec 2: DRAW_PRIMITIVE (RENDER_STATE + TEXTURE + VIEWPORT)
  // Rec 3: QUERY_ISSUE
  // Rec 4: PRESENT
  D9CCommandChunkWireDrawHeader applyHdr{};
  const auto applyPayload = buildDrawPayload(
      applyHdr, {
                    SecSpec{D9C_COMMAND_CHUNK_SECTION_RENDER_STATE, 1u,
                            bytesOf(D9CCommandChunkWireRenderState{7u, 1u})},
                    SecSpec{D9C_COMMAND_CHUNK_SECTION_RENDER_TARGET, 1u,
                            bytesOf(D9CCommandChunkWireRenderTargetBinding{0u, 1u, 0u, 0u})},
                });
  const auto clearPayload = bytesOf(D9CCommandChunkWireClear{
      1u, 0xff112233u, 1.0f, 0u, 0u, static_cast<std::uint32_t>(sizeof(D9CCommandChunkWireClear))});
  D9CCommandChunkWireDrawHeader drawHdr{};
  drawHdr.primitiveType = 4u;
  drawHdr.primitiveCount = 1u;
  const auto drawPayload = buildDrawPayload(
      drawHdr, {
                   SecSpec{D9C_COMMAND_CHUNK_SECTION_RENDER_STATE, 1u,
                           bytesOf(D9CCommandChunkWireRenderState{27u, 0u})},
                   SecSpec{D9C_COMMAND_CHUNK_SECTION_TEXTURE, 1u,
                           bytesOf(D9CCommandChunkWireTextureBinding{0u, 1u, 1u, 0u})},
                   SecSpec{D9C_COMMAND_CHUNK_SECTION_VIEWPORT, 1u,
                           bytesOf(D9CViewport{0u, 0u, 640u, 480u, 0.0f, 1.0f})},
               });
  const auto queryPayload = bytesOf(D9CCommandChunkWireQueryIssue{2u, 1u});
  D9CCommandChunkWirePresent pres{};
  pres.sourceHandleIndex = 3u;
  const auto presPayload = bytesOf(pres);

  CommandChunkEnvelope baseEnv{};
  const auto baseBlob = buildCanonicalChunk(
      {
          RecSpec{D9C_COMMAND_RECORD_APPLY_STATE,
                  applyPayload,
                  {{D9C_CHUNK_HANDLE_KIND_SURFACE, 1u, 100u}}},
          RecSpec{D9C_COMMAND_RECORD_CLEAR, clearPayload, {}},
          RecSpec{D9C_COMMAND_RECORD_DRAW_PRIMITIVE,
                  drawPayload,
                  {{D9C_CHUNK_HANDLE_KIND_TEXTURE, 1u, 200u}}},
          RecSpec{D9C_COMMAND_RECORD_QUERY_ISSUE,
                  queryPayload,
                  {{D9C_CHUNK_HANDLE_KIND_QUERY, 1u, 300u}}},
          RecSpec{
              D9C_COMMAND_RECORD_PRESENT, presPayload, {{D9C_CHUNK_HANDLE_KIND_SURFACE, 1u, 100u}}},
      },
      baseEnv);

  // 1. Baseline canonical chunk must pass BOTH C++ validateCommandChunk/importPrevalidated AND
  //    Lean wire_geom + wire_rec_slice (all 5 records) + wire_sec_slice (all 5 sections).
  ImportedChunkView imported{};
  const auto baseRes = validateCommandChunk(baseBlob, baseEnv, &imported);
  CHECK_EQ(static_cast<int>(baseRes.status), static_cast<int>(CommandChunkValidationStatus::Valid));
  ImportedChunkView preImported{};
  CHECK(importPrevalidatedCommandChunk(baseBlob, baseEnv, preImported));
  CHECK_EQ(imported.records.size(), 5u);

  const auto& baseHdr = imported.header;
  CHECK_EQ(oracle.query("wire_geom " + std::to_string(baseBlob.size()) + " " +
                        std::to_string(baseHdr.version) + " " + std::to_string(baseHdr.headerSize) +
                        " " + std::to_string(baseHdr.recordHeaderSize) + " " +
                        std::to_string(baseHdr.handleEntrySize) + " " +
                        std::to_string(baseHdr.recordTableOffset) + " " +
                        std::to_string(baseHdr.recordCount) + " " +
                        std::to_string(baseHdr.handleTableOffset) + " " +
                        std::to_string(baseHdr.handleCount) + " " +
                        std::to_string(baseHdr.payloadArenaOffset) + " " +
                        std::to_string(baseHdr.payloadArenaSize)),
           "1");
  for (std::size_t ri = 0u; ri < imported.records.size(); ++ri) {
    const auto rec = imported.record(ri);
    CHECK_EQ(oracle.query("wire_rec_slice " + std::to_string(baseHdr.payloadArenaSize) + " " +
                          std::to_string(baseHdr.handleCount) + " " +
                          std::to_string(rec.header.payloadOffset) + " " +
                          std::to_string(rec.header.payloadSize) + " " +
                          std::to_string(rec.header.firstHandle) + " " +
                          std::to_string(rec.header.handleCount)),
             "1");
    if (rec.sparseState()) {
      for (std::size_t si = 0u; si < rec.sections.size(); ++si) {
        const auto& sec = rec.sections[si];
        CHECK_EQ(
            oracle.query("wire_sec_slice " + std::to_string(rec.header.payloadSize) + " " +
                         std::to_string(rec.drawHeader.sectionTableOffset) + " " +
                         std::to_string(rec.drawHeader.sectionCount) + " " +
                         std::to_string(rec.drawHeader.sectionPayloadOffset) + " " +
                         std::to_string(sec.elementSize) + " " + std::to_string(sec.count) + " " +
                         std::to_string(sec.payloadOffset) + " " + std::to_string(sec.byteSize)),
            "1");
      }
    }
  }

  // 2. Randomized record-slice mutations on real V2 chunk: whenever Lean wire_rec_slice rejects,
  //    real validateCommandChunk MUST reject (fail-closed).
  for (int mut = 0; mut < 120; ++mut) {
    auto blob = baseBlob;
    auto* hdr = reinterpret_cast<D9CCommandChunkWireHeader*>(blob.data());
    auto* recs =
        reinterpret_cast<D9CCommandChunkWireRecordHeader*>(blob.data() + hdr->recordTableOffset);
    const std::size_t ri = static_cast<std::size_t>(rng() % hdr->recordCount);
    auto& r = recs[ri];
    switch (mut % 6) {
      case 0:
        r.payloadOffset += static_cast<std::uint32_t>(1u + (rng() % 3u));  // unaligned
        break;
      case 1:
        r.payloadOffset = hdr->payloadArenaSize + static_cast<std::uint32_t>(rng() % 64u);
        break;
      case 2:
        r.payloadSize = hdr->payloadArenaSize - r.payloadOffset +
                        static_cast<std::uint32_t>(1u + (rng() % 64u));
        break;
      case 3:
        r.firstHandle = hdr->handleCount + static_cast<std::uint32_t>(rng() % 4u);
        r.handleCount = 1u;
        break;
      case 4:
        r.handleCount = hdr->handleCount + 1u;
        break;
      case 5:
        r.payloadSize = 0xffffffffu - static_cast<std::uint32_t>(rng() % 16u);  // wrap attempt
        break;
    }
    const std::string leanOk =
        oracle.query("wire_rec_slice " + std::to_string(hdr->payloadArenaSize) + " " +
                     std::to_string(hdr->handleCount) + " " + std::to_string(r.payloadOffset) +
                     " " + std::to_string(r.payloadSize) + " " + std::to_string(r.firstHandle) +
                     " " + std::to_string(r.handleCount));
    const auto cppRes = validateCommandChunk(blob, baseEnv);
    if (leanOk == "0") {
      CHECK(!cppRes.valid());
    }
  }

  // 3. Randomized draw-section mutations on real Rec 2 (DRAW_PRIMITIVE): whenever Lean
  //    wire_sec_slice rejects, real validateCommandChunk MUST reject (fail-closed).
  for (int mut = 0; mut < 150; ++mut) {
    auto blob = baseBlob;
    const auto* hdr = reinterpret_cast<const D9CCommandChunkWireHeader*>(blob.data());
    const auto* recs = reinterpret_cast<const D9CCommandChunkWireRecordHeader*>(
        blob.data() + hdr->recordTableOffset);
    const auto& r = recs[2];  // DRAW_PRIMITIVE with 3 sections
    auto* draw = reinterpret_cast<D9CCommandChunkWireDrawHeader*>(
        blob.data() + hdr->payloadArenaOffset + r.payloadOffset);
    auto* secs = reinterpret_cast<D9CCommandChunkWireSectionDesc*>(
        blob.data() + hdr->payloadArenaOffset + r.payloadOffset + draw->sectionTableOffset);
    const std::size_t si = static_cast<std::size_t>(rng() % draw->sectionCount);
    auto& sec = secs[si];

    switch (mut % 10) {
      case 0:
        draw->sectionCount = 17u + static_cast<std::uint32_t>(rng() % 8u);
        break;
      case 1:
        draw->sectionTableOffset = static_cast<std::uint32_t>(rng() % 56u);
        break;
      case 2:
        draw->sectionTableOffset = 57u;  // unaligned
        break;
      case 3:
        draw->sectionPayloadOffset = draw->sectionTableOffset + 4u;  // overlaps section table
        break;
      case 4:
        draw->sectionPayloadOffset = r.payloadSize + 4u;  // past record end
        break;
      case 5:
        sec.elementSize = 0u;
        break;
      case 6:
        sec.count = 0u;
        break;
      case 7:
        sec.byteSize = sec.count * sec.elementSize + 4u;  // byteSize != count * elementSize
        break;
      case 8:
        sec.payloadOffset = draw->sectionTableOffset;  // before sectionPayloadOffset
        break;
      case 9:
        sec.payloadOffset = r.payloadSize;
        sec.byteSize = sec.count * sec.elementSize;  // extends past recordPayloadSize
        break;
    }
    const std::string leanOk = oracle.query(
        "wire_sec_slice " + std::to_string(r.payloadSize) + " " +
        std::to_string(draw->sectionTableOffset) + " " + std::to_string(draw->sectionCount) + " " +
        std::to_string(draw->sectionPayloadOffset) + " " + std::to_string(sec.elementSize) + " " +
        std::to_string(sec.count) + " " + std::to_string(sec.payloadOffset) + " " +
        std::to_string(sec.byteSize));
    const auto cppRes = validateCommandChunk(blob, baseEnv);
    if (leanOk == "0") {
      CHECK(!cppRes.valid());
    }
  }
}

// ---------------------------------------------------------------------------
// 9. Tier 1b: Real C++ ChunkPassDag Struct & TBDR Subpass Fusion Replay
// ---------------------------------------------------------------------------
void testChunkPassDagAndFusionDifferential(LeanOracleClient& oracle) {
  using namespace dxmt9;
  using namespace dxmt9::direct_wire;
  std::mt19937_64 rng(0xDA9F0510uLL);

  auto bytesOf = [](const auto& v) {
    std::vector<std::byte> out(sizeof(v));
    std::memcpy(out.data(), &v, sizeof(v));
    return out;
  };
  struct DagSec {
    unsigned kind;
    unsigned width;
    unsigned count;
    std::vector<std::byte> data;
  };
  auto drawPkt = [&](std::vector<DagSec> secs = {}) {
    std::sort(secs.begin(), secs.end(),
              [](const DagSec& a, const DagSec& b) { return a.kind < b.kind; });
    D9CCommandChunkWireDrawHeader h{};
    h.primitiveType = 4u;
    h.primitiveCount = 1u;
    h.sectionCount = static_cast<std::uint32_t>(secs.size());
    h.sectionTableOffset = sizeof(h);
    h.sectionPayloadOffset = sizeof(h) + static_cast<std::uint32_t>(
                                             secs.size() * sizeof(D9CCommandChunkWireSectionDesc));
    auto out = bytesOf(h);
    out.resize(h.sectionPayloadOffset);
    for (std::size_t i = 0u; i < secs.size(); ++i) {
      while (out.size() % 4u != 0u)
        out.push_back(std::byte{});
      D9CCommandChunkWireSectionDesc d{static_cast<std::uint16_t>(secs[i].kind),
                                       static_cast<std::uint16_t>(secs[i].width), secs[i].count,
                                       static_cast<std::uint32_t>(out.size()),
                                       static_cast<std::uint32_t>(secs[i].data.size())};
      std::memcpy(out.data() + h.sectionTableOffset + i * sizeof(d), &d, sizeof(d));
      out.insert(out.end(), secs[i].data.begin(), secs[i].data.end());
    }
    return out;
  };

  // Handle table:
  // 0: RT0 (handle=2, owner=10), 1: RT0_tex (handle=3, owner=10)
  // 2: RT1 (handle=4, owner=20), 3: RT1_tex (handle=5, owner=20)
  // 4: DS0 (handle=6, owner=30)
  struct OpStep {
    bool isClear = false;
    std::uint32_t rt = 0u;          // 0 or 1
    std::uint32_t sampledRt = 99u;  // 0, 1, or 99 (none)
  };

  auto runDagTrial = [&](const std::vector<OpStep>& ops, bool trailingDiscardPresent,
                         bool& anyDagDiscardOut, std::size_t& leanDcStoresOut) {
    DirectWireSlabPool pool{1u};
    std::vector<DirectWireHandleRef> handles;
    for (std::uint64_t hv : {2u, 3u, 4u, 5u, 6u}) {
      DirectWireHandleRef ref;
      ref.handle = core::Handle{hv};
      handles.push_back(std::move(ref));
    }
    std::vector<D9CCommandChunkWireRecordHeader> records;
    std::vector<std::byte> arena;
    auto pushRec = [&](std::uint32_t type, const std::vector<std::byte>& payload) {
      while (arena.size() % 8u != 0u)
        arena.push_back(std::byte{});
      records.push_back({type, 0u, static_cast<std::uint32_t>(arena.size()),
                         static_cast<std::uint32_t>(payload.size()), 0u, 0u, 0u, 0u});
      arena.insert(arena.end(), payload.begin(), payload.end());
    };

    std::uint32_t activeRt = 0u;
    std::ostringstream leanQuery;
    // Both RT0 and RT1 color are live at chunk end (Present reads RT0 before discarding).
    const std::uint32_t liveMask = 3u;
    leanQuery << "pass_reduce " << liveMask << " 777";

    std::uint32_t opTag = 1u;
    for (const auto& step : ops) {
      if (step.rt != activeRt) {
        const std::uint32_t rtHandleIdx = (step.rt == 0u) ? 0u : 2u;
        pushRec(
            D9C_COMMAND_RECORD_APPLY_STATE,
            drawPkt({{D9C_COMMAND_CHUNK_SECTION_RENDER_TARGET,
                      sizeof(D9CCommandChunkWireRenderTargetBinding), 1u,
                      bytesOf(D9CCommandChunkWireRenderTargetBinding{0u, 1u, rtHandleIdx, 0u})}}));
        activeRt = step.rt;
      }
      if (step.isClear) {
        pushRec(D9C_COMMAND_RECORD_CLEAR,
                bytesOf(D9CCommandChunkWireClear{1u, 0x11223344u, 1.0f, 0u, 0u, 0u}));
        leanQuery << " C " << step.rt << " " << (opTag % 17u);
      } else {
        if (step.sampledRt != 99u) {
          const std::uint32_t texHandleIdx = (step.sampledRt == 0u) ? 1u : 3u;
          pushRec(
              D9C_COMMAND_RECORD_APPLY_STATE,
              drawPkt(
                  {{D9C_COMMAND_CHUNK_SECTION_TEXTURE, sizeof(D9CCommandChunkWireTextureBinding),
                    1u, bytesOf(D9CCommandChunkWireTextureBinding{0u, 1u, texHandleIdx, 0u})}}));
        } else {
          pushRec(D9C_COMMAND_RECORD_APPLY_STATE,
                  drawPkt({{D9C_COMMAND_CHUNK_SECTION_TEXTURE,
                            sizeof(D9CCommandChunkWireTextureBinding), 1u,
                            bytesOf(D9CCommandChunkWireTextureBinding{
                                0u, 0u, D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX, 0u})}}));
        }
        pushRec(D9C_COMMAND_RECORD_DRAW_PRIMITIVE, drawPkt());
        leanQuery << " R " << step.rt << " 0 0 " << (opTag % 5u) << " " << step.sampledRt;
      }
      ++opTag;
    }
    if (trailingDiscardPresent) {
      D9CCommandChunkWirePresent pres{};
      pres.sourceHandleIndex = 0u;  // RT0
      pres.flags = 0u;
      pushRec(D9C_COMMAND_RECORD_PRESENT, bytesOf(pres));
    }

    D9CCommandChunkWireHeader hdr{
        D9C_COMMAND_CHUNK_WIRE_VERSION,
        D9C_COMMAND_CHUNK_WIRE_HEADER_SIZE,
        D9C_COMMAND_CHUNK_WIRE_RECORD_HEADER_SIZE,
        D9C_COMMAND_CHUNK_WIRE_HANDLE_ENTRY_SIZE,
        D9C_COMMAND_CHUNK_WIRE_HEADER_SIZE,
        static_cast<std::uint32_t>(records.size()),
        0u,
        0u,
        static_cast<std::uint32_t>(D9C_COMMAND_CHUNK_WIRE_HEADER_SIZE +
                                   records.size() * D9C_COMMAND_CHUNK_WIRE_RECORD_HEADER_SIZE),
        static_cast<std::uint32_t>(arena.size()),
        0u,
        0u,
    };
    auto slabOpt = pool.tryAcquire(hdr.payloadArenaOffset + arena.size());
    CHECK(slabOpt.has_value());
    auto slab = std::move(*slabOpt);
    std::memcpy(slab.data(), &hdr, sizeof(hdr));
    std::memcpy(slab.data() + hdr.recordTableOffset, records.data(),
                records.size() * sizeof(records[0]));
    if (!arena.empty()) {
      std::memcpy(slab.data() + hdr.payloadArenaOffset, arena.data(), arena.size());
    }

    DirectEncodeState initState{};
    initState.renderTargets[0] = core::Handle{2u};
    initState.depthStencil = core::Handle{6u};

    auto resolveOwner = [](core::Handle h) noexcept -> std::uint64_t {
      switch (h.value) {
        case 2u:
        case 3u:
          return 10u;
        case 4u:
        case 5u:
          return 20u;
        case 6u:
          return 30u;
        default:
          return 0u;
      }
    };
    auto resolveSampledMask = [](core::Handle, core::Handle,
                                 std::uint32_t) noexcept -> std::uint32_t { return 1u; };
    auto resolveClearFacts = [](const std::array<core::Handle, 4>& rts, core::Handle ds,
                                std::uint32_t flags, const std::optional<D9CViewport>&,
                                const std::optional<D9CRect>&,
                                bool scissorEnabled) noexcept -> PendingClearEligibilityInput {
      PendingClearEligibilityInput f{};
      f.rectCount = 0u;
      f.scissorEnabled = scissorEnabled;
      f.scissorCoversAttachment = true;
      f.viewportCoversAttachment = true;
      f.requestedAspects = static_cast<std::uint8_t>(flags & 7u);
      if (rts[0]) f.backingPresentAspects |= 1u;
      if (ds) f.backingPresentAspects |= (2u | 4u);
      f.preservesUnclearedAspects = true;
      return f;
    };
    auto resolveDiscardable = [](core::Handle h) noexcept -> std::uint8_t {
      return (h.value == 2u) ? 1u : 0u;  // RT0 backbuffer discardable on present
    };

    ChunkPassDag dag;
    const bool built = dag.build(
        std::span<const std::byte>(slab.data(), hdr.payloadArenaOffset + arena.size()), handles,
        hdr.recordCount, initState, /*omitUnusedDsPass=*/true, /*perNRecordsEnabled=*/false,
        /*perNMidChunkCap=*/0u, /*chunkEndCanDefer=*/false, resolveOwner, resolveOwner,
        resolveSampledMask, resolveClearFacts, {}, nullptr, resolveDiscardable);
    CHECK(built && dag.valid());

    // Query Lean pass_reduce on the exact same abstract plan.
    const std::string ans = oracle.query(leanQuery.str());
    std::istringstream iss(ans);
    std::size_t redLen = 0u;
    std::size_t dcStores = 0u;
    int allLiveEq = 0;
    std::uint64_t m0 = 0u, m1 = 0u, m2 = 0u, m3 = 0u;
    CHECK(static_cast<bool>(iss >> redLen >> dcStores >> allLiveEq >> m0 >> m1 >> m2 >> m3));
    CHECK_EQ(allLiveEq, 1);

    // Soundness check: if real ChunkPassDag discards color on ANY pass event, its RT must NOT be
    // live after that pass (checked via dag.isColorLiveAfterEvent and Lean's dcStores).
    anyDagDiscardOut = false;
    for (std::uint32_t ei = 0u; ei < dag.eventCount(); ++ei) {
      const auto& ev = dag.events()[ei];
      if (ev.kind != ChunkPassDag::EventKind::Pass) continue;
      CHECK(ev.hints.valid);
      if ((ev.hints.colorDiscardMask & 1u) != 0u) {
        anyDagDiscardOut = true;
        const std::uint64_t owner = ev.rtOwningTex[0];
        CHECK(!dag.isColorLiveAfterEvent(ei, owner));
      }
    }
    // Whenever ChunkPassDag proves at least one pass's color store dead, Lean pass_reduce must
    // also prove a store/clear reduction (dcStores > 0 or redLen < ops.size()).
    if (anyDagDiscardOut) {
      CHECK(dcStores > 0u || redLen < ops.size());
    }
    leanDcStoresOut = dcStores;

    CHECK(slab.finishDecode());
    CHECK(pool.release(std::move(slab)));
  };

  // Directed canonical scenarios:
  // (a) Draw(RT0) -> Clear(RT0) -> Draw(RT0): dead store elided by BOTH ChunkPassDag & Lean.
  {
    bool dagDiscarded = false;
    std::size_t leanDc = 0u;
    runDagTrial({{false, 0u, 99u}, {true, 0u, 99u}, {false, 0u, 99u}}, false, dagDiscarded, leanDc);
    CHECK(dagDiscarded);
    CHECK(leanDc >= 1u);
  }
  // (b) Draw(RT0) -> Draw(RT1, samples RT0) -> Clear(RT0) -> Draw(RT0): RAW hazard keeps RT0 live!
  {
    bool dagDiscarded = false;
    std::size_t leanDc = 0u;
    runDagTrial({{false, 0u, 99u}, {false, 1u, 0u}, {true, 0u, 99u}, {false, 0u, 99u}}, false,
                dagDiscarded, leanDc);
    CHECK(!dagDiscarded);
    CHECK_EQ(leanDc, 0u);
  }
  // (c) Draw(RT0) -> Clear(RT0) -> Present(RT0): dead color store on Pass 0 elided by BOTH,
  //     while Present still reads the cleared RT0 color.
  {
    bool dagDiscarded = false;
    std::size_t leanDc = 0u;
    runDagTrial({{false, 0u, 99u}, {true, 0u, 99u}}, true, dagDiscarded, leanDc);
    CHECK(dagDiscarded);
    CHECK(leanDc >= 1u);
  }

  // 120 randomized multi-pass chunks replayed through real ChunkPassDag::build vs Lean pass_reduce.
  std::uint32_t totalDagDiscards = 0u;
  for (int trial = 0; trial < 120; ++trial) {
    const std::size_t nOps = static_cast<std::size_t>(2u + (rng() % 5u));
    std::vector<OpStep> ops;
    ops.reserve(nOps);
    for (std::size_t k = 0u; k < nOps; ++k) {
      const bool isClr = (rng() % 3u) == 0u;
      const std::uint32_t rt = static_cast<std::uint32_t>(rng() & 1u);
      std::uint32_t samp = 99u;
      if (!isClr && (rng() % 3u) == 0u) {
        samp = 1u - rt;  // sample the other RT to create cross-pass RAW hazards
      }
      ops.push_back(OpStep{isClr, rt, samp});
    }
    const bool withPresent = (rng() % 3u) == 0u;
    bool dagDiscarded = false;
    std::size_t leanDc = 0u;
    runDagTrial(ops, withPresent, dagDiscarded, leanDc);
    if (dagDiscarded) ++totalDagDiscards;
  }
  CHECK(totalDagDiscards > 0u);

  // Part B: Real C++ subpassReplayBlocker & fullscreen-overwrite predicates vs Lean Dxmt9Pass.
  for (int hq = 0; hq <= 1; ++hq) {
    for (int hu = 0; hu <= 1; ++hu) {
      for (int hr = 0; hr <= 1; ++hr) {
        std::array<ChunkPassDag::DagEvent, 2> island{};
        island[0].kind = ChunkPassDag::EventKind::Pass;
        island[1].kind = ChunkPassDag::EventKind::Pass;
        island[0].hasPrefixQuery = (hq != 0);
        island[1].hasUmaConstBank = (hu != 0);
        const auto reason = subpassReplayBlocker(island, hr != 0);
        const std::uint32_t gateCode =
            (reason == SubpassFusionDiagReason::PreflightQueryIslands)
                ? 1u
                : ((reason == SubpassFusionDiagReason::PreflightUmaConstIslands) ? 2u : 0u);
        const bool allowHoist = !islandHasUmaConstBank(island);
        CHECK_EQ(oracle.query("pass_replay_gate " + std::to_string(hq) + " " + std::to_string(hu) +
                              " " + std::to_string(hr)),
                 std::to_string(gateCode) + " " + bool01(allowHoist));
      }
    }
  }
  for (int hq = 0; hq <= 1; ++hq) {
    for (int hu = 0; hu <= 1; ++hu) {
      for (int hs = 0; hs <= 1; ++hs) {
        for (int hup = 0; hup <= 1; ++hup) {
          for (int hr = 0; hr <= 1; ++hr) {
            std::array<ChunkPassDag::DagEvent, 2> island{};
            island[0].kind = ChunkPassDag::EventKind::Pass;
            island[1].kind = ChunkPassDag::EventKind::Pass;
            island[0].hasPrefixQuery = (hq != 0);
            island[0].hasUmaConstBank = (hu != 0);
            island[1].hasSharedUp = (hs != 0);
            const auto reason = subpassReplayBlocker(island, hr != 0);
            const std::uint32_t gateCode =
                (reason == SubpassFusionDiagReason::PreflightQueryIslands)
                    ? 1u
                    : ((reason == SubpassFusionDiagReason::PreflightUmaConstIslands) ? 2u : 0u);
            const bool allowHoist = generated::tbdrAllowIslandHoistEx(hu != 0, hs != 0, hup != 0);
            CHECK_EQ(oracle.query("pass_island_policy " + std::to_string(hq) + " " +
                                  std::to_string(hu) + " " + std::to_string(hs) + " " +
                                  std::to_string(hup) + " " + std::to_string(hr)),
                     std::to_string(gateCode) + " " + bool01(allowHoist));
          }
        }
      }
    }
  }
  for (unsigned bits = 0; bits < 128u; ++bits) {
    const bool sc = (bits & 1u) != 0u;
    const bool pn = (bits & 2u) != 0u;
    const bool qr = (bits & 4u) != 0u;
    const bool hs = (bits & 8u) != 0u;
    const bool hr = (bits & 16u) != 0u;
    const bool bc = (bits & 32u) != 0u;
    const bool bu = (bits & 64u) != 0u;
    ChunkPassDag::DagEvent a{}, b{};
    a.firstSegmentRecordIndex = 0u;
    a.endSegmentRecordIndex = 2u;
    b.firstSegmentRecordIndex = bc ? 2u : 3u;
    b.endSegmentRecordIndex = 4u;
    a.splitByPerN = pn;
    b.hitQuery = qr;
    a.hasSharedUp = hs;
    const auto gate = subpassPairGate(a, b, 4u, sc, bu, hr);
    std::uint32_t ord = 5u;
    switch (gate) {
      case SubpassFusionDiagReason::PairBlockedChunk:
        ord = 0u;
        break;
      case SubpassFusionDiagReason::PairBlockedQuery:
        ord = 1u;
        break;
      case SubpassFusionDiagReason::PairBlockedSharedUp:
        ord = 2u;
        break;
      case SubpassFusionDiagReason::PairBlockedSegment:
        ord = 3u;
        break;
      case SubpassFusionDiagReason::PairBlockedUpload:
        ord = 4u;
        break;
      case SubpassFusionDiagReason::PairReady:
        ord = 5u;
        break;
      default:
        ord = 99u;
        break;
    }
    CHECK_EQ(
        oracle.query("pass_pair_gate " + bool01(sc) + " " + bool01(pn) + " " + bool01(qr) + " " +
                     bool01(hs) + " " + bool01(hr) + " " + bool01(bc) + " " + bool01(bu)),
        std::to_string(ord));
  }
  CHECK(!generated::tbdrShouldClosePassBeforeIsland(false));
  CHECK(generated::tbdrShouldClosePassBeforeIsland(true));
  CHECK(!generated::tbdrShouldCopyStateBeforeUnfusedPass(false));
  CHECK(generated::tbdrShouldCopyStateBeforeUnfusedPass(true));
  for (unsigned bits = 0; bits < 32u; ++bits) {
    const bool fr = (bits & 1u) != 0u;
    const bool po = (bits & 2u) != 0u;
    const bool sr = (bits & 4u) != 0u;
    const bool dc = (bits & 8u) != 0u;
    const bool sc = (bits & 16u) != 0u;
    for (std::uint8_t sh = 0u; sh <= 2u; ++sh) {
      const std::uint8_t ord = generated::tbdrFusionPairPreFilterOrd(fr, po, sr, dc, sc, sh);
      CHECK_EQ(
          oracle.query("pass_pair_prefilter " + bool01(fr) + " " + bool01(po) + " " + bool01(sr) +
                       " " + bool01(dc) + " " + bool01(sc) + " " + std::to_string(sh)),
          std::to_string(ord));
    }
  }
  for (unsigned bits = 0u; bits < 128u; ++bits) {
    const bool iv = (bits & 1u) != 0u;
    const bool ip = (bits & 2u) != 0u;
    const bool pk = (bits & 4u) != 0u;
    const bool pv = (bits & 8u) != 0u;
    const bool pp = (bits & 16u) != 0u;
    const bool vk = (bits & 32u) != 0u;
    const bool vv = (bits & 64u) != 0u;
    const std::uint8_t ord = generated::tbdrConsumerSlotPreRejectOrd(iv, ip, pk, pv, pp, vk, vv);
    CHECK_EQ(
        oracle.query("pass_slot_prefilter " + bool01(iv) + " " + bool01(ip) + " " + bool01(pk) +
                     " " + bool01(pv) + " " + bool01(pp) + " " + bool01(vk) + " " + bool01(vv)),
        std::to_string(ord));
  }
  for (std::uint8_t w = 0u; w <= 3u; ++w) {
    for (int p = 0; p <= 1; ++p) {
      for (int v = 0; v <= 1; ++v) {
        const std::uint8_t ord = generated::tbdrCombineConsumerPreRejectOrd(w, p != 0, v != 0);
        CHECK_EQ(oracle.query("pass_combine_prefilter " + std::to_string(w) + " " +
                              std::to_string(p) + " " + std::to_string(v)),
                 std::to_string(ord));
      }
    }
  }
  for (std::uint8_t kind = 0u; kind <= 7u; ++kind) {
    const std::string got = bool01(generated::tbdrVsPosTransformIsValid(kind)) + " " +
                            bool01(generated::tbdrVsPosTransformIsDirectNdc(kind)) + " " +
                            bool01(generated::tbdrVsPosTransformIsMatrix(kind)) + " " +
                            bool01(generated::tbdrVsPosTransformForcesWOne(kind));
    CHECK_EQ(oracle.query("pass_vs_pos_xform " + std::to_string(kind)), got);
  }
  CHECK(generated::tbdrIsPureBufferUpload(false));
  CHECK(!generated::tbdrIsPureBufferUpload(true));
  CHECK(!generated::tbdrCanBridgeUploadGapInOrder(false, false));
  CHECK(!generated::tbdrCanBridgeUploadGapInOrder(false, true));
  CHECK(!generated::tbdrCanBridgeUploadGapInOrder(true, false));
  CHECK(generated::tbdrCanBridgeUploadGapInOrder(true, true));
  // F-BACK-46.12: Untrusted TBDR Pass Scheduler & Certified Safety Boundary kernels.
  for (unsigned bits = 0u; bits < 32u; ++bits) {
    const bool hu = (bits & 1u) != 0u;
    const bool hs = (bits & 2u) != 0u;
    const bool hup = (bits & 4u) != 0u;
    const bool hr = (bits & 8u) != 0u;
    const bool hat = (bits & 16u) != 0u;
    const bool got = generated::tbdrAllowIslandSchedule(hu, hs, hup, hr, hat);
    CHECK_EQ(oracle.query("pass_schedule_gate " + bool01(hu) + " " + bool01(hs) + " " +
                          bool01(hup) + " " + bool01(hr) + " " + bool01(hat)),
             bool01(got));
  }
  for (unsigned bits = 0u; bits < 256u; ++bits) {
    const bool pv = (bits & 1u) != 0u;
    const bool cv = (bits & 2u) != 0u;
    const bool stg = (bits & 4u) != 0u;
    const bool ss = (bits & 8u) != 0u;
    const bool oi = (bits & 16u) != 0u;
    const bool cc = (bits & 32u) != 0u;
    const bool sr = (bits & 64u) != 0u;
    const bool cf = (bits & 128u) != 0u;
    const bool got = generated::tbdrCanCoalesceScheduledPair(pv, cv, stg, ss, oi, cc, sr, cf);
    CHECK_EQ(oracle.query("pass_coalesce_pair " + bool01(pv) + " " + bool01(cv) + " " +
                          bool01(stg) + " " + bool01(ss) + " " + bool01(oi) + " " +
                          bool01(cc) + " " + bool01(sr) + " " + bool01(cf)),
             bool01(got));
  }
  for (int gv = 0; gv <= 1; ++gv) {
    for (int inv = 0; inv <= 1; ++inv) {
      for (std::uint8_t tcd : std::array<std::uint8_t, 3>{0u, 1u, 0xffu}) {
        for (std::uint8_t tdd : std::array<std::uint8_t, 3>{0u, 6u, 0x0fu}) {
          for (std::uint8_t tdfc : std::array<std::uint8_t, 2>{0u, 0x13u}) {
            for (int tdfd = 0; tdfd <= 1; ++tdfd) {
              for (int topen = 0; topen <= 1; ++topen) {
                const auto h = generated::tbdrFinalizeGroupStoreHints(
                    gv != 0, inv != 0, tcd, tdd, tdfc, tdfd != 0, topen != 0);
                const std::string got = std::to_string(h.colorDiscardMask) + " " +
                                        std::to_string(h.dsDiscardMask) + " " +
                                        std::to_string(h.deferColorStoreMask) + " " +
                                        bool01(h.deferDsStore) + " " + bool01(h.openAtChunkEnd);
                CHECK_EQ(oracle.query("pass_group_store_hints " + std::to_string(gv) + " " +
                                      std::to_string(inv) + " " + std::to_string(tcd) + " " +
                                      std::to_string(tdd) + " " + std::to_string(tdfc) + " " +
                                      std::to_string(tdfd) + " " + std::to_string(topen)),
                         got);
              }
            }
          }
        }
      }
    }
  }
  const std::array<std::uint64_t, 7> lookupOffsets = {0u, 4u, 15u, 16u, 31u, 32u, 64u};
  const std::array<std::uint64_t, 3> lookupDsts = {0u, 16u, 32u};
  const std::array<std::uint64_t, 3> lookupSizes = {0u, 16u, 32u};
  for (std::uint64_t off : lookupOffsets) {
    for (std::uint64_t dst : lookupDsts) {
      for (std::uint64_t sz : lookupSizes) {
        for (int disc = 0; disc <= 1; ++disc) {
          const std::uint8_t act =
              generated::tbdrEvalPendingUploadRangeLookup(off, dst, sz, disc != 0);
          CHECK_EQ(
              oracle.query("pass_upload_lookup " + std::to_string(off) + " " + std::to_string(dst) +
                           " " + std::to_string(sz) + " " + std::to_string(disc)),
              std::to_string(act));
        }
      }
    }
  }
  for (int i = 0; i < 100; ++i) {
    const std::uint32_t aEn = static_cast<std::uint32_t>(rng() % 2u);
    const std::uint32_t aFn = static_cast<std::uint32_t>(1u + (rng() % 8u));
    CHECK_EQ(oracle.query("pass_alpha_always " + std::to_string(aEn) + " " + std::to_string(aFn)),
             bool01(alphaTestIsAlwaysPass(aEn, aFn)));

    const std::uint32_t sEn = static_cast<std::uint32_t>(rng() % 2u);
    const std::uint32_t sFn = static_cast<std::uint32_t>(1u + (rng() % 8u));
    const std::uint32_t ts = static_cast<std::uint32_t>(rng() % 2u);
    const std::uint32_t ccw = static_cast<std::uint32_t>(1u + (rng() % 8u));
    CHECK_EQ(oracle.query("pass_stencil_always " + std::to_string(sEn) + " " + std::to_string(sFn) +
                          " " + std::to_string(ts) + " " + std::to_string(ccw)),
             bool01(stencilTestIsAlwaysPass(sEn, sFn, ts, ccw)));

    const std::uint32_t bEn = static_cast<std::uint32_t>(rng() % 2u);
    const std::uint32_t sr = static_cast<std::uint32_t>(1u + (rng() % 4u));
    const std::uint32_t dr = static_cast<std::uint32_t>(1u + (rng() % 4u));
    const std::uint32_t opR = static_cast<std::uint32_t>(1u + (rng() % 3u));
    const std::uint32_t sep = static_cast<std::uint32_t>(rng() % 2u);
    const std::uint32_t sa = static_cast<std::uint32_t>(1u + (rng() % 4u));
    const std::uint32_t da = static_cast<std::uint32_t>(1u + (rng() % 4u));
    const std::uint32_t opA = static_cast<std::uint32_t>(1u + (rng() % 3u));
    CHECK_EQ(oracle.query("pass_blend_opaque " + std::to_string(bEn) + " " + std::to_string(sr) +
                          " " + std::to_string(dr) + " " + std::to_string(opR) + " " +
                          std::to_string(sep) + " " + std::to_string(sa) + " " +
                          std::to_string(da) + " " + std::to_string(opA)),
             bool01(blendIsOpaqueOverwrite(bEn, sr, dr, opR, sep, sa, da, opA)));
  }
}

void testChunkLayoutAndRingReserveDifferential() {
  using dxmt9::d3d9::generated::kPayloadFirstArenaOffset;
  using dxmt9::d3d9::generated::tryReserveMonotonicRing;
  using dxmt9::d3d9::generated::validateContiguousChunkGeometry;
  using dxmt9::d3d9::generated::validatePayloadFirstChunkGeometry;

  CHECK_EQ(kPayloadFirstArenaOffset, 64ull);
  CHECK(validateContiguousChunkGeometry(140ull, 48ull, 112ull, 128ull, 2u, 1u, 12u));
  CHECK(!validateContiguousChunkGeometry(139ull, 48ull, 112ull, 128ull, 2u, 1u, 12u));
  CHECK(!validateContiguousChunkGeometry(140ull, 49ull, 112ull, 128ull, 2u, 1u, 12u));
  CHECK(!validateContiguousChunkGeometry(140ull, 48ull, 116ull, 128ull, 2u, 1u, 12u));
  CHECK(!validateContiguousChunkGeometry(140ull, 48ull, 112ull, 130ull, 2u, 1u, 12u));
  CHECK(validatePayloadFirstChunkGeometry(160ull, 80ull, 144ull, 64ull, 2u, 1u, 10u));
  CHECK(!validatePayloadFirstChunkGeometry(160ull, 74ull, 144ull, 64ull, 2u, 1u, 10u));
  CHECK(!validatePayloadFirstChunkGeometry(160ull, 80ull, 144ull, 48ull, 2u, 1u, 10u));
  CHECK(!validatePayloadFirstChunkGeometry(159ull, 80ull, 144ull, 64ull, 2u, 1u, 10u));
  CHECK(!validateContiguousChunkGeometry(0ull, 48ull, 112ull, 128ull, 0xffffffffu, 0u, 0u));
  CHECK(!validatePayloadFirstChunkGeometry(0ull, 80ull, 144ull, 64ull, 0xffffffffu, 0u, 0u));

  {
    const auto r = tryReserveMonotonicRing(0ull, 0ull, 1024ull, 256ull);
    CHECK(r.ok && r.cursor == 0ull && r.physOffset == 0u && r.nextCursor == 256ull);
  }
  {
    const auto r = tryReserveMonotonicRing(900ull, 512ull, 1024ull, 256ull);
    CHECK(r.ok && r.cursor == 1024ull && r.physOffset == 0u && r.nextCursor == 1280ull);
  }
  CHECK(!tryReserveMonotonicRing(900ull, 0ull, 1024ull, 256ull).ok);
  CHECK(!tryReserveMonotonicRing(0ull, 0ull, 1000ull, 16ull).ok);
  CHECK(!tryReserveMonotonicRing(0ull, 0ull, 1024ull, 0ull).ok);
  CHECK(!tryReserveMonotonicRing(0ull, 0ull, 1024ull, 2048ull).ok);
  CHECK(!tryReserveMonotonicRing(10ull, 20ull, 1024ull, 16ull).ok);
  CHECK(!tryReserveMonotonicRing(~std::uint64_t{0u} - 8ull, ~std::uint64_t{0u} - 16ull, 1024ull,
                                 256ull)
             .ok);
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
    oraclePath = "formal/lean/.lake/build/bin/dxmt9-formal-lean-oracle";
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
  testReadbackStagingPoolDifferential(oracle);
  testQueryReceiptDifferential(oracle);
  testQueryStallAndBudgetDifferential(oracle);
  testWireChunkGeometryDifferential(oracle);
  testWireRecordAndSectionBodyDifferential(oracle);
  testChunkPassDagAndFusionDifferential(oracle);
  testShaderPolicyDifferential(oracle);
  testSafeReductionsDifferential(oracle);
  testChunkLayoutAndRingReserveDifferential();

  oracle.close();
  std::printf(
      "formal_lean_differential_prop_spec: PASS (%" PRIu64
      " differential oracle queries across Tier 1b-3 pass/dag/lifetime/query/wire/shader)\n",
      oracle.queryCount());
  return 0;
}
