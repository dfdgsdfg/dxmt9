#pragma once

// Differential property test comparing Priority 1-3 production C++ semantic
// translation functions against the formally proven Lean 4 oracle
// (`dxmt9-semantics-lean-oracle`).
// Requirements: R-VERIF-18.1..18.4, R-VERIF-19.1..19.4, R-VERIF-20.1..20.3,
// R-VERIF-21.1..21.2.

#include "config/generated/dxmt9_config_policy_tables.generated.hpp"
#include "config/runtime_config.hpp"
#include "dxmt9/core.hpp"
#include "dxmt9/wsi_surface_protocol.hpp"
#include "metal/encoder/dxmt9_direct_metal_draw_internal.hpp"
#include "metal/generated/dxmt9_tbdr_pass_tables.generated.hpp"
#include "metal_base/dxmt9_format_convert.hpp"
#include "pipeline/cache/dxmt9_pipeline_cache.hpp"
#include "metal_base/generated/dxmt9_pipeline_policy_tables.generated.hpp"
#include "present/policy/dxmt9_present_policy.hpp"
#include "tracing/generated/dxmt9_tracing_policy_tables.generated.hpp"
#include "pe/resources/d3d9_pe_buffer_hazard.hpp"
#include "pe/lifetime/d3d9_pe_cached_com_lifetime.hpp"
#include "pe/lifetime/d3d9_pe_dual_com_lifetime.hpp"
#include "pe/state/d3d9_pe_default_state.hpp"
#include "pe/abi/d3d9_pe_shader_bytecode_scan.hpp"
#include "pe/state/d3d9_pe_state_views.hpp"
#include "shader/abi/dxmt9_draw_state.hpp"
#include "shader/generated/dxmt9_opt_tables.generated.hpp"
#include "shader/abi/dxmt9_shader_air_cache_axes.hpp"
#include "shader/generated/dxmt9_shader_semantics_tables.generated.hpp"
#include "shader/abi/dxmt9_shader_varying_linkage.hpp"
#include "shader/abi/dxmt9_vertex_descriptor.hpp"
#include "shader/abi/dxmt9_vs_const_banks.hpp"
#include "wire/generated/d3d9_format_layout_tables.generated.hpp"
#include "wire/d3d9_format_pairs.hpp"
#include "wire/generated/d3d9_fvf_topology_tables.generated.hpp"
#include "wire/d3d9_lock_flags.hpp"
#include "wire/generated/d3d9_lock_flags_tables.generated.hpp"
#include "wire/generated/d3d9_present_params_tables.generated.hpp"
#include "wire/generated/d3d9_query_api_tables.generated.hpp"
#include "wire/generated/d3d9_resource_copy_tables.generated.hpp"
#include "wire/generated/d3d9_shader_validate_tables.generated.hpp"
#include "wire/device_c_chunk_schema.hpp"

#include <sys/wait.h>
#include <unistd.h>

#include <array>
#include <cinttypes>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <random>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace dxmt9::semantics_diff {

using namespace dxmt9;

[[noreturn]] inline void failMsg(const char* expr, int line, const std::string& detail) noexcept {
  std::fprintf(stderr, "semantics_lean_differential_prop_spec failed at line %d: %s (%s)\n", line,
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

#define CHECK_NEAR(lhs, rhs, eps)                                          \
  do {                                                                     \
    const double lhsVal_ = static_cast<double>(lhs);                       \
    const double rhsVal_ = static_cast<double>(rhs);                       \
    if (!(std::fabs(lhsVal_ - rhsVal_) <= (eps))) {                        \
      std::ostringstream oss_;                                             \
      oss_ << "lhs=" << lhsVal_ << " rhs=" << rhsVal_ << " eps=" << (eps); \
      failMsg(#lhs " ~= " #rhs, __LINE__, oss_.str());                     \
    }                                                                      \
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
    return writeFp_ != nullptr && readFp_ != nullptr;
  }

  std::vector<std::string> runBatch(const std::vector<std::string>& lines) {
    CHECK(writeFp_ != nullptr && readFp_ != nullptr);
    for (const auto& ln : lines) {
      std::fwrite(ln.data(), 1, ln.size(), writeFp_);
      std::fputc('\n', writeFp_);
    }
    std::fclose(writeFp_);
    writeFp_ = nullptr;

    std::vector<std::string> out;
    out.reserve(lines.size());
    char buf[512];
    while (std::fgets(buf, sizeof(buf), readFp_) != nullptr) {
      std::string s(buf);
      while (!s.empty() && (s.back() == '\n' || s.back() == '\r'))
        s.pop_back();
      out.push_back(std::move(s));
    }
    close();
    CHECK_EQ(out.size(), lines.size());
    queryCount_ += lines.size();
    return out;
  }

  std::uint64_t queryCount() const noexcept { return queryCount_; }

  void close() {
    if (writeFp_) {
      std::fclose(writeFp_);
      writeFp_ = nullptr;
    }
    if (readFp_) {
      std::fclose(readFp_);
      readFp_ = nullptr;
    }
    if (pid_ > 0) {
      int status = 0;
      ::waitpid(pid_, &status, 0);
      pid_ = -1;
    }
  }

private:
  pid_t pid_ = -1;
  FILE* writeFp_ = nullptr;
  FILE* readFp_ = nullptr;
  std::uint64_t queryCount_ = 0;
};

inline std::vector<std::string> queryOracle(const std::string& oraclePath,
                                            const std::vector<std::string>& cmds,
                                            std::uint64_t& totalQueries) {
  LeanOracleClient client;
  CHECK(client.start(oraclePath));
  auto res = client.runBatch(cmds);
  totalQueries += client.queryCount();
  return res;
}

// ============================================================================
// Priority 1 Differential: Coordinate, Half-Pixel Fixup, Cull, DepthBias
// ============================================================================

void testCoordSemanticsDifferential(const std::string& oraclePath, std::uint64_t& totalQueries);
void testShaderSemanticsDifferential(const std::string& oraclePath, std::uint64_t& totalQueries);
void testStateFormatSemanticsDifferential(const std::string& oraclePath,
                                          std::uint64_t& totalQueries);
void testPhaseBSemanticsDifferential(const std::string& oraclePath, std::uint64_t& totalQueries);
void testOptSemanticsDifferential(const std::string& oraclePath, std::uint64_t& totalQueries);
void testStateBlockSemanticsDifferential(const std::string& oraclePath,
                                         std::uint64_t& totalQueries);
void testFvfTopologySemanticsDifferential(const std::string& oraclePath,
                                          std::uint64_t& totalQueries);
void testAirCacheAndFfpLightingDifferential(const std::string& oraclePath,
                                            std::uint64_t& totalQueries);
void testDepthStencilFormatAndControlFlowDifferential(const std::string& oraclePath,
                                                      std::uint64_t& totalQueries);
void testSkinningRectPresentAndTransformDifferential(const std::string& oraclePath,
                                                     std::uint64_t& totalQueries);
void testAluResourceBlendAndDrawBoundsDifferential(const std::string& oraclePath,
                                                   std::uint64_t& totalQueries);
void testTbdrPassKernelDifferential(const std::string& oraclePath, std::uint64_t& totalQueries);
void testSm1FramingAndSwapChainRouteDifferential(const std::string& oraclePath,
                                                 std::uint64_t& totalQueries);
void testPeDirectRingLeaseDifferential(const std::string& oraclePath, std::uint64_t& totalQueries);
void testTbdrClearTypedDifferential(const std::string& oraclePath, std::uint64_t& totalQueries);

}  // namespace dxmt9::semantics_diff
