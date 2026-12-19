// Differential property test comparing Priority 1-3 production C++ semantic
// translation functions against the formally proven Lean 4 oracle
// (`dxmt9-semantics-lean-oracle`).
// Requirements: R-VERIF-18.1..18.4, R-VERIF-19.1..19.4, R-VERIF-20.1..20.3,
// R-VERIF-21.1..21.2.

#include "config/generated/dxmt9_config_policy_tables.generated.hpp"
#include "config/runtime_config.hpp"
#include "dxmt9/core.hpp"
#include "dxmt9/wsi_surface_protocol.hpp"
#include "metal/dxmt9_direct_metal_draw_internal.hpp"
#include "metal/generated/dxmt9_tbdr_pass_tables.generated.hpp"
#include "metal_base/dxmt9_format_convert.hpp"
#include "pipeline/dxmt9_pipeline_cache.hpp"
#include "pipeline/generated/dxmt9_pipeline_policy_tables.generated.hpp"
#include "present/dxmt9_present_policy.hpp"
#include "tracing/generated/dxmt9_tracing_policy_tables.generated.hpp"
#include "pe/d3d9_pe_buffer_hazard.hpp"
#include "pe/d3d9_pe_cached_com_lifetime.hpp"
#include "pe/d3d9_pe_default_state.hpp"
#include "pe/d3d9_pe_shader_bytecode_scan.hpp"
#include "pe/d3d9_pe_state_views.hpp"
#include "shader/dxmt9_draw_state.hpp"
#include "shader/generated/dxmt9_opt_tables.generated.hpp"
#include "shader/dxmt9_shader_air_cache_axes.hpp"
#include "shader/generated/dxmt9_shader_semantics_tables.generated.hpp"
#include "shader/dxmt9_shader_varying_linkage.hpp"
#include "shader/dxmt9_vertex_descriptor.hpp"
#include "shader/dxmt9_vs_const_banks.hpp"
#include "wire/generated/d3d9_format_layout_tables.generated.hpp"
#include "wire/d3d9_format_pairs.hpp"
#include "wire/generated/d3d9_fvf_topology_tables.generated.hpp"
#include "wire/d3d9_lock_flags.hpp"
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

namespace {

using namespace dxmt9;

[[noreturn]] void failMsg(const char* expr, int line, const std::string& detail) noexcept {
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

std::vector<std::string> queryOracle(const std::string& oraclePath,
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

void testCoordSemanticsDifferential(const std::string& oraclePath, std::uint64_t& totalQueries) {
  std::vector<std::pair<std::uint32_t, std::uint32_t>> viewports = {
      {0, 0},     {0, 720},   {1280, 0},   {1, 1},       {2, 2},       {8, 6},       {320, 240},
      {640, 480}, {800, 600}, {1280, 720}, {1920, 1080}, {2560, 1440}, {3840, 2160},
  };
  std::mt19937 rng(0x5EED1801u);
  for (int i = 0; i < 40; ++i) {
    viewports.emplace_back(1u + (rng() % 4096u), 1u + (rng() % 2160u));
  }

  std::vector<std::string> cmds;
  cmds.reserve(viewports.size() + 3 + 32);
  for (const auto& [w, h] : viewports) {
    cmds.push_back("HPF " + std::to_string(w) + " " + std::to_string(h));
  }
  for (std::uint32_t cull = 1; cull <= 3; ++cull) {
    cmds.push_back("CULL " + std::to_string(cull));
  }

  struct DepthCase {
    const char* lName;
    core::Format lFmt;
    const char* mName;
    metal_base::PixelFormat mFmt;
  };
  const std::array<std::pair<const char*, core::Format>, 8> logicalDepths{{
      {"D16", core::Format::D16},
      {"D24S8", core::Format::D24S8},
      {"D24X8", core::Format::D24X8},
      {"DF16", core::Format::DF16},
      {"DF24", core::Format::DF24},
      {"D32", core::Format::D32},
      {"D32F", core::Format::D32F_LOCKABLE},
      {"INTZ", core::Format::INTZ},
  }};
  const std::array<std::pair<const char*, metal_base::PixelFormat>, 4> metalDepths{{
      {"D16U", metal_base::PixelFormat::Depth16Unorm},
      {"D24S8", metal_base::PixelFormat::Depth24Unorm_Stencil8},
      {"D32F", metal_base::PixelFormat::Depth32Float},
      {"D32FS8", metal_base::PixelFormat::Depth32Float_Stencil8},
  }};
  std::vector<DepthCase> depthCases;
  for (const auto& [ln, lf] : logicalDepths) {
    for (const auto& [mn, mf] : metalDepths) {
      depthCases.push_back({ln, lf, mn, mf});
      cmds.push_back(std::string("DBIAS ") + ln + " " + mn);
    }
  }

  const auto responses = queryOracle(oraclePath, cmds, totalQueries);
  std::size_t idx = 0;

  // 1a. halfPixelFixup across ALL 3 production paths: core::halfPixelFixup,
  //     draw_detail::progVsFixupConstants, draw_detail::ffpVertexConstants.
  direct_wire::DirectEncodeState st{};
  for (const auto& [w, h] : viewports) {
    long long fxNum = 0, fxDen = 1, fyNum = 0, fyDen = 1;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%lld %lld %lld %lld", &fxNum, &fxDen, &fyNum,
                         &fyDen),
             4);
    const double expFx = static_cast<double>(fxNum) / static_cast<double>(fxDen);
    const double expFy = static_cast<double>(fyNum) / static_cast<double>(fyDen);

    const core::Viewport vp{0, 0, w, h, 0.0f, 1.0f};
    const auto coreFixup = core::halfPixelFixup(vp);
    CHECK_NEAR(coreFixup[0], expFx, 1.0e-7);
    CHECK_NEAR(coreFixup[1], expFy, 1.0e-7);

    st.viewport = D9CViewport{0, 0, w, h, 0.0f, 1.0f};
    const auto progFixup = direct_wire::draw_detail::progVsFixupConstants(st);
    CHECK_NEAR(progFixup.halfPixelFixup[0], expFx, 1.0e-7);
    CHECK_NEAR(progFixup.halfPixelFixup[1], expFy, 1.0e-7);

    const auto ffpFixup = direct_wire::draw_detail::ffpVertexConstants(st);
    CHECK_NEAR(ffpFixup.halfPixelFixup[0], expFx, 1.0e-7);
    CHECK_NEAR(ffpFixup.halfPixelFixup[1], expFy, 1.0e-7);
  }

  // 1b. toCullMode
  for (std::uint32_t cull = 1; cull <= 3; ++cull) {
    unsigned expCull = 99;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u", &expCull), 1);
    CHECK_EQ(static_cast<unsigned>(convert::toCullMode(cull)), expCull);
  }

  // 1c. toMetalDepthBiasConstant
  for (const auto& dc : depthCases) {
    unsigned long long expScale = 0;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%llu", &expScale), 1);
    for (float bias : {-0.001f, 0.0f, 0.00025f}) {
      const float actual = convert::toMetalDepthBiasConstant(bias, dc.lFmt, dc.mFmt);
      const float expected = bias * static_cast<float>(expScale);
      CHECK_NEAR(actual, expected, 1.0e-2);
    }
  }
  CHECK_EQ(idx, responses.size());
}

// ============================================================================
// Priority 2 Differential: AlphaTest FsVolatile, Fog Resolution, Const Clamping
// ============================================================================

void testShaderSemanticsDifferential(const std::string& oraclePath, std::uint64_t& totalQueries) {
  std::vector<std::string> cmds;
  struct AlphaCase {
    std::uint32_t en;
    std::uint32_t fn;
  };
  std::vector<AlphaCase> alphaCases;
  for (std::uint32_t en = 0; en <= 1; ++en) {
    for (std::uint32_t fn = 0; fn <= 9; ++fn) {
      alphaCases.push_back({en, fn});
      cmds.push_back("ALPHA_VOL " + std::to_string(en) + " " + std::to_string(fn));
    }
  }

  struct FogCase {
    std::uint32_t psMajor;
    std::uint32_t en;
    std::uint32_t tab;
    std::uint32_t vtx;
  };
  std::vector<FogCase> fogCases;
  for (std::uint32_t psMaj = 0; psMaj <= 3; ++psMaj) {
    for (std::uint32_t en = 0; en <= 1; ++en) {
      for (std::uint32_t tab = 0; tab <= 3; ++tab) {
        for (std::uint32_t vtx = 0; vtx <= 3; ++vtx) {
          fogCases.push_back({psMaj, en, tab, vtx});
          cmds.push_back("FOG_RES " + std::to_string(psMaj) + " " + std::to_string(en) + " " +
                         std::to_string(tab) + " " + std::to_string(vtx));
        }
      }
    }
  }

  // Relative def overlay & clamp checks
  struct ClampCase {
    std::uint32_t base;
    std::int32_t a0;
    std::uint32_t maxIdx;
  };
  const std::array<ClampCase, 8> clampCases{{
      {0, -100, 255},
      {17, -17, 255},
      {17, 0, 255},
      {17, 2, 255},
      {250, 20, 255},
      {200, 50, 223},
      {0, 0, 223},
      {223, -1, 223},
  }};
  for (const auto& cc : clampCases) {
    cmds.push_back("CLAMP " + std::to_string(cc.base) + " " + std::to_string(cc.a0) + " " +
                   std::to_string(cc.maxIdx));
    cmds.push_back("DEF_LOAD " + std::to_string(cc.base) + " " + std::to_string(cc.a0) + " " +
                   std::to_string(cc.maxIdx) + " 17 777 19 888 255 999");
  }

  const auto responses = queryOracle(oraclePath, cmds, totalQueries);
  std::size_t idx = 0;

  // 2a. makeFsVolatile + resolveFragmentAlphaTestMode
  std::array<std::uint32_t, 256> rawRs{};
  for (const auto& ac : alphaCases) {
    unsigned expVol = 0, expToken = 0;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u %u", &expVol, &expToken), 2);
    const auto vol = state::makeFsVolatile(ac.en, ac.fn, 128u);
    CHECK_EQ(vol.alphaTest, expVol);

    rawRs.fill(0u);
    rawRs[core::RS_ALPHA_TEST_ENABLE] = ac.en;
    rawRs[core::RS_ALPHA_FUNC] = ac.fn;
    CHECK_EQ(static_cast<unsigned>(state::resolveFragmentAlphaTestMode(rawRs)), expToken);
  }

  // 2b. resolveFragmentFog + resolveFragmentFogConfig + pixelShaderAllowsFfpFog
  for (const auto& fc : fogCases) {
    unsigned expEffMode = 0, expEffSrc = 0, expCfg = 0;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u %u %u", &expEffMode, &expEffSrc, &expCfg),
             3);

    rawRs.fill(0u);
    rawRs[core::RS_FOG_ENABLE] = fc.en;
    rawRs[core::RS_FOG_TABLE_MODE] = fc.tab;
    rawRs[core::RS_FOG_FROM_VERTEX] = fc.vtx;
    CHECK_EQ(static_cast<unsigned>(state::resolveFragmentFogConfig(rawRs)), expCfg);

    core::FlatRenderStateSet flatRs{};
    std::array<core::FlatStateEntry, 3> ents{{
        {core::RS_FOG_ENABLE, fc.en},
        {core::RS_FOG_TABLE_MODE, fc.tab},
        {core::RS_FOG_FROM_VERTEX, fc.vtx},
    }};
    std::sort(ents.begin(), ents.end(),
              [](const core::FlatStateEntry& a, const core::FlatStateEntry& b) {
                return a.state < b.state;
              });
    for (std::size_t i = 0; i < ents.size(); ++i)
      flatRs.entries[i] = ents[i];
    flatRs.count = static_cast<std::uint32_t>(ents.size());
    const auto resolved = state::resolveFragmentFog(flatRs);

    core::ShaderRef psRef{};
    if (fc.psMajor > 0) {
      const std::uint32_t verTok = 0xffff0000u | (fc.psMajor << 8u);
      std::array<std::uint8_t, 4> bytes{};
      std::memcpy(bytes.data(), &verTok, sizeof(verTok));
      core::ShaderBytecode bc{};
      bc.bytes.assign(bytes.begin(), bytes.end());
      bc.hash = static_cast<std::uint64_t>(verTok);
      psRef = core::ShaderRef::makeBytecode(bc.hash, std::move(bc));
    }
    const bool allowed = state::pixelShaderAllowsFfpFog(psRef);
    const std::uint32_t effMode = allowed ? resolved.fogMode : 0u;
    const std::uint32_t effSrc = allowed ? resolved.fogSource : 0u;
    CHECK_EQ(effMode, expEffMode);
    CHECK_EQ(effSrc, expEffSrc);
  }

  // 2c. Relative clamp and dual-backend def-overlay agreement
  for (const auto& cc : clampCases) {
    unsigned expIdx = 0;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u", &expIdx), 1);
    const std::int64_t raw = static_cast<std::int64_t>(cc.base) + cc.a0;
    const unsigned cppClamped = static_cast<unsigned>(
        std::clamp<std::int64_t>(raw, 0, static_cast<std::int64_t>(cc.maxIdx)));
    CHECK_EQ(cppClamped, expIdx);

    long long vf = 0, vb = 0, vm = 0;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%lld %lld %lld", &vf, &vb, &vm), 3);
    CHECK_EQ(vf, vb);
    CHECK_EQ(vf, vm);
  }
  CHECK_EQ(idx, responses.size());

  // 2d. Exhaustive SM3.0 VS->PS varying semantic linkage (R-VERIF-19.5):
  //     all 14 x 16 = 224 (D3DDECLUSAGE, usageIndex) semantics + multi-input UE3 /
  //     overflow / missing-input combinations compared against Lean 4 oracle.
  struct VaryingQuery {
    std::uint8_t qUsage;
    std::uint8_t qIndex;
    std::vector<shaders::ExtraVaryingSemantic> live;
  };
  std::vector<VaryingQuery> vq;
  vq.reserve(300u);
  for (std::uint8_t u = 0u; u <= shaders::kMaxD3dDeclUsage; ++u) {
    for (std::uint8_t i = 0u; i <= shaders::kMaxD3dUsageIndex; ++i) {
      vq.push_back({u, i, {{u, i}}});
    }
  }
  // Multi-varying UE3 FVertexFactoryInterpolants (two different declaration orders)
  const std::vector<shaders::ExtraVaryingSemantic> ue3A{
      {10u, 0u}, {10u, 1u}, {10u, 2u}, {6u, 0u}, {3u, 0u}, {5u, 8u}, {5u, 15u}, {11u, 0u},
  };
  const std::vector<shaders::ExtraVaryingSemantic> ue3B{
      {11u, 0u}, {3u, 0u}, {10u, 2u}, {5u, 15u}, {6u, 0u}, {10u, 1u}, {5u, 8u}, {10u, 0u},
  };
  for (const auto& p : ue3A) {
    vq.push_back({p.usage, p.usageIndex, ue3A});
    vq.push_back({p.usage, p.usageIndex, ue3B});
  }
  // Missing-input fallbacks against empty layout
  for (const auto& p : std::vector<shaders::ExtraVaryingSemantic>{{10u, 0u},
                                                                  {10u, 1u},
                                                                  {10u, 2u},
                                                                  {5u, 0u},
                                                                  {5u, 8u},
                                                                  {6u, 0u},
                                                                  {11u, 0u},
                                                                  {0u, 0u},
                                                                  {4u, 0u}}) {
    vq.push_back({p.usage, p.usageIndex, {}});
  }
  // 10-slot extra capacity + 11th overflow boundary (COLOR2..COLOR12)
  std::vector<shaders::ExtraVaryingSemantic> elevenExtra;
  for (std::uint8_t ci = 2u; ci <= 12u; ++ci) {
    elevenExtra.push_back({10u, ci});
  }
  for (std::uint8_t ci = 2u; ci <= 12u; ++ci) {
    vq.push_back({10u, ci, elevenExtra});
  }

  std::vector<std::string> sm3Cmds;
  sm3Cmds.reserve(vq.size());
  for (const auto& q : vq) {
    std::ostringstream oss;
    oss << "SM3_VARYING " << static_cast<unsigned>(q.qUsage) << ' '
        << static_cast<unsigned>(q.qIndex);
    for (const auto& p : q.live) {
      oss << ' ' << static_cast<unsigned>(p.usage) << ' ' << static_cast<unsigned>(p.usageIndex);
    }
    sm3Cmds.push_back(oss.str());
  }
  const auto sm3Responses = queryOracle(oraclePath, sm3Cmds, totalQueries);
  for (std::size_t qi = 0u; qi < vq.size(); ++qi) {
    unsigned expTk = 99, expTl = 99, expUk = 99, expUl = 99;
    int expTe = -99, expUe = -99;
    CHECK_EQ(std::sscanf(sm3Responses[qi].c_str(), "%u %u %d %u %u %d", &expTk, &expTl, &expTe,
                         &expUk, &expUl, &expUe),
             6);
    shaders::VSOutLayout live = shaders::positionOnlyVSOutLayout();
    for (const auto& p : vq[qi].live) {
      shaders::recordLiveSm3Varying(live, p.usage, p.usageIndex, 4u);
    }
    const shaders::VSOutLayout untrim = shaders::mergeUntrimmedVsOutLayout(live);
    const auto rt = shaders::resolveSm3VaryingSlot(live, vq[qi].qUsage, vq[qi].qIndex);
    const auto ru = shaders::resolveSm3VaryingSlot(untrim, vq[qi].qUsage, vq[qi].qIndex);
    CHECK_EQ(static_cast<unsigned>(rt.kind), expTk);
    CHECK_EQ(rt.locn, expTl);
    CHECK_EQ(rt.extraSlot, expTe);
    CHECK_EQ(static_cast<unsigned>(ru.kind), expUk);
    CHECK_EQ(ru.locn, expUl);
    CHECK_EQ(ru.extraSlot, expUe);
    if (rt.kind == shaders::ResolvedVaryingKind::LocnFloat4 ||
        rt.kind == shaders::ResolvedVaryingKind::LocnScalarF32) {
      CHECK(rt.locn < 30u);
      CHECK(rt.locn != shaders::kPointSize0LocationIndex);
      CHECK(rt.locn != shaders::kClipDistanceLocationIndex);
    }
  }
}

// ============================================================================
// Priority 3 Differential: Exhaustive Formats, Swizzles, Policy, Blend, Stencil
// ============================================================================

void testStateFormatSemanticsDifferential(const std::string& oraclePath,
                                          std::uint64_t& totalQueries) {
  struct FmtEntry {
    const char* name;
    core::Format fmt;
  };
  const std::array<FmtEntry, 40> formats{{
      {"A8R8G8B8", core::Format::A8R8G8B8},
      {"X8R8G8B8", core::Format::X8R8G8B8},
      {"A8B8G8R8", core::Format::A8B8G8R8},
      {"X8B8G8R8", core::Format::X8B8G8R8},
      {"R5G6B5", core::Format::R5G6B5},
      {"A1R5G5B5", core::Format::A1R5G5B5},
      {"X1R5G5B5", core::Format::X1R5G5B5},
      {"A4R4G4B4", core::Format::A4R4G4B4},
      {"A8", core::Format::A8},
      {"R16F", core::Format::R16F},
      {"R32F", core::Format::R32F},
      {"G16R16F", core::Format::G16R16F},
      {"G32R32F", core::Format::G32R32F},
      {"G16R16", core::Format::G16R16},
      {"A16B16G16R16F", core::Format::A16B16G16R16F},
      {"A32B32G32R32F", core::Format::A32B32G32R32F},
      {"A16B16G16R16", core::Format::A16B16G16R16},
      {"Q16W16V16U16", core::Format::Q16W16V16U16},
      {"A2R10G10B10", core::Format::A2R10G10B10},
      {"A2B10G10R10", core::Format::A2B10G10R10},
      {"L8", core::Format::L8},
      {"L16", core::Format::L16},
      {"A8L8", core::Format::A8L8},
      {"V8U8", core::Format::V8U8},
      {"Q8W8V8U8", core::Format::Q8W8V8U8},
      {"V16U16", core::Format::V16U16},
      {"DXT1", core::Format::DXT1},
      {"DXT3", core::Format::DXT3},
      {"DXT5", core::Format::DXT5},
      {"ATI1", core::Format::ATI1},
      {"ATI2", core::Format::ATI2},
      {"D24S8", core::Format::D24S8},
      {"D24X8", core::Format::D24X8},
      {"D16", core::Format::D16},
      {"D32", core::Format::D32},
      {"D32F", core::Format::D32F_LOCKABLE},
      {"INTZ", core::Format::INTZ},
      {"DF16", core::Format::DF16},
      {"DF24", core::Format::DF24},
      {"D24FS8", core::Format::D24FS8},
  }};

  struct FmtQuery {
    core::Format fmt;
    bool d24;
    bool d32s8;
    bool isRt;
    bool supF;
    bool supX8;
  };
  std::vector<FmtQuery> fmtQueries;
  std::vector<std::string> cmds;

  for (const auto& fe : formats) {
    for (int d24 = 0; d24 <= 1; ++d24) {
      for (int d32s8 = 0; d32s8 <= 1; ++d32s8) {
        for (int isRt = 0; isRt <= 1; ++isRt) {
          for (int supF = 0; supF <= 1; ++supF) {
            for (int supX8 = 0; supX8 <= 1; ++supX8) {
              fmtQueries.push_back(
                  {fe.fmt, d24 != 0, d32s8 != 0, isRt != 0, supF != 0, supX8 != 0});
              cmds.push_back(std::string("FMT ") + fe.name + " " + std::to_string(d24) + " " +
                             std::to_string(d32s8) + " " + std::to_string(isRt) + " " +
                             std::to_string(supF) + " " + std::to_string(supX8));
            }
          }
        }
      }
    }
  }
  for (std::uint32_t c = 1; c <= 8; ++c)
    cmds.push_back("CMP " + std::to_string(c));
  for (std::uint32_t op = 1; op <= 5; ++op)
    cmds.push_back("BLEND_OP " + std::to_string(op));
  for (std::uint32_t f = 1; f <= 15; ++f) {
    cmds.push_back("BLEND_FAC " + std::to_string(f) + " 0");
    cmds.push_back("BLEND_FAC " + std::to_string(f) + " 1");
  }
  for (std::uint32_t src = 1; src <= 15; ++src) {
    for (std::uint32_t dst = 1; dst <= 15; ++dst) {
      cmds.push_back("BLEND_PAIR " + std::to_string(src) + " " + std::to_string(dst));
    }
  }
  for (std::uint32_t s = 1; s <= 8; ++s)
    cmds.push_back("STENCIL_OP " + std::to_string(s));
  for (std::uint32_t m = 0; m < 16; ++m)
    cmds.push_back("WMASK " + std::to_string(m));

  // 3g. Exhaustive 16 primary D3DLOCK_* subsets x 4 auxiliary flag subsets = 64 raw bitmasks
  std::vector<std::uint32_t> lockFlagCases;
  lockFlagCases.reserve(64);
  const std::array<std::uint32_t, 4> auxFlags{{
      0u,
      dxmt9::d3d9::kD3DLockNoSysLock,
      dxmt9::d3d9::kD3DLockNoDirtyUpdate,
      dxmt9::d3d9::kD3DLockNoSysLock | dxmt9::d3d9::kD3DLockNoDirtyUpdate,
  }};
  for (std::uint32_t aux : auxFlags) {
    for (std::uint32_t m = 0; m < 16; ++m) {
      std::uint32_t raw = aux;
      if ((m & 1u) != 0u) raw |= dxmt9::d3d9::kD3DLockReadOnly;
      if ((m & 2u) != 0u) raw |= dxmt9::d3d9::kD3DLockNoOverwrite;
      if ((m & 4u) != 0u) raw |= dxmt9::d3d9::kD3DLockDiscard;
      if ((m & 8u) != 0u) raw |= dxmt9::d3d9::kD3DLockDoNotWait;
      lockFlagCases.push_back(raw);
      cmds.push_back("LOCK_FLAGS " + std::to_string(raw));
    }
  }

  const auto responses = queryOracle(oraclePath, cmds, totalQueries);
  std::size_t idx = 0;

  // 3a. Exhaustive 40 formats x 32 limit/policy states = 1,280 checks
  for (const auto& q : fmtQueries) {
    unsigned expPf = 0, expSrgb = 0, swR = 0, swG = 0, swB = 0, swA = 0;
    unsigned hd = 0, hs = 0, nsw = 0, pfv = 0;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u %u %u %u %u %u %u %u %u %u", &expPf,
                         &expSrgb, &swR, &swG, &swB, &swA, &hd, &hs, &nsw, &pfv),
             10);

    core::BackendLimits lim{};
    lim.supportsDepth24Stencil8 = q.d24;
    lim.supportsDepth32FloatStencil8 = q.d32s8;

    core::TextureDesc td{};
    td.format = q.fmt;
    td.usage = q.isRt ? core::UsageRenderTarget : 0u;
    const auto policy = convert::toFormatMetalPolicy(td, lim, q.supF, q.supX8);

    CHECK_EQ(static_cast<unsigned>(policy.pixelFormat), expPf);
    CHECK_EQ(static_cast<unsigned>(policy.srgbPixelFormat), expSrgb);
    CHECK_EQ(static_cast<unsigned>(policy.shaderReadSwizzle.r), swR);
    CHECK_EQ(static_cast<unsigned>(policy.shaderReadSwizzle.g), swG);
    CHECK_EQ(static_cast<unsigned>(policy.shaderReadSwizzle.b), swB);
    CHECK_EQ(static_cast<unsigned>(policy.shaderReadSwizzle.a), swA);
    CHECK_EQ(convert::formatHasDepthAspect(q.fmt) ? 1u : 0u, hd);
    CHECK_EQ(convert::formatHasStencilAspect(q.fmt) ? 1u : 0u, hs);
    CHECK_EQ(convert::formatNeedsShaderReadSwizzle(q.fmt) ? 1u : 0u, nsw);
    const bool hasPfv = (std::to_underlying(policy.usage) &
                         std::to_underlying(metal_base::TextureUsage::PixelFormatView)) != 0u;
    CHECK_EQ(hasPfv ? 1u : 0u, pfv);
  }

  // 3b. CompareFunction (1..8)
  for (std::uint32_t c = 1; c <= 8; ++c) {
    unsigned exp = 99;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u", &exp), 1);
    CHECK_EQ(static_cast<unsigned>(convert::toCompareFunction(c)), exp);
  }

  // 3c. BlendOperation (1..5)
  for (std::uint32_t op = 1; op <= 5; ++op) {
    unsigned exp = 99;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u", &exp), 1);
    CHECK_EQ(static_cast<unsigned>(convert::toBlendOperation(op)), exp);
  }

  // 3d. BlendFactor (1..15 x {RGB, Alpha})
  for (std::uint32_t f = 1; f <= 15; ++f) {
    for (int lane = 0; lane <= 1; ++lane) {
      unsigned exp = 99;
      CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u", &exp), 1);
      CHECK_EQ(static_cast<unsigned>(convert::toBlendFactor(f, lane != 0)), exp);
    }
  }

  // 3d-pair. Exhaustive 15x15 = 225 legacy BothSrcAlpha / BothInvSrcAlpha pairs
  for (std::uint32_t src = 1; src <= 15; ++src) {
    for (std::uint32_t dst = 1; dst <= 15; ++dst) {
      unsigned expSrc = 99, expDst = 99;
      CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u %u", &expSrc, &expDst), 2);
      std::uint32_t s = src;
      std::uint32_t d = dst;
      convert::resolveLegacyBothBlendPair(s, d);
      CHECK_EQ(s, expSrc);
      CHECK_EQ(d, expDst);
    }
  }

  // 3e. StencilOperation (1..8)
  for (std::uint32_t s = 1; s <= 8; ++s) {
    unsigned exp = 99;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u", &exp), 1);
    CHECK_EQ(static_cast<unsigned>(convert::toStencilOperation(s)), exp);
  }

  // 3f. ColorWriteMask (0..15)
  for (std::uint32_t m = 0; m < 16; ++m) {
    unsigned exp = 99;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u", &exp), 1);
    CHECK_EQ(static_cast<unsigned>(convert::toColorWriteMask(m)), exp);
  }

  // 3g. D3D9 buffer lock-flag bitmask normalization, PE hazard flush, and Unix
  //     core-flag translation (R-VERIF-20.4)
  for (std::uint32_t raw : lockFlagCases) {
    unsigned expNorm = 0, expIntent = 99, expFlush = 99, expCore = 0;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u %u %u %u", &expNorm, &expIntent, &expFlush,
                         &expCore),
             4);
    CHECK_EQ(dxmt9::d3d9::normalizeD3d9LockFlags(raw), expNorm);
    CHECK_EQ(static_cast<unsigned>(dxmt9::d3d9::classifyD3d9BufferLock(raw)), expIntent);
    CHECK_EQ(dxmt9::d3d9::pe::bufferLockRequiresHazardFlush(raw) ? 1u : 0u, expFlush);
    CHECK_EQ(dxmt9::d3d9::d3d9LockFlagsToCoreMask(raw, core::UsageDiscard, core::UsageNoOverwrite,
                                                  core::UsageReadOnly),
             expCore);
  }
  CHECK_EQ(idx, responses.size());
}

// ============================================================================
// Phase B Differential: Vertex Decl / Stream Step / Sampler / Copy / D3DBC
// ============================================================================

void testPhaseBSemanticsDifferential(const std::string& oraclePath, std::uint64_t& totalQueries) {
  std::vector<std::string> cmds;

  // B.1a: All 18 D3DDECLTYPE values (0..16 supported + 17 unsupported)
  for (std::uint32_t t = 0u; t <= 17u; ++t) {
    cmds.push_back("VTX_FMT " + std::to_string(t));
  }

  // B.1b: Stream-source stepping across stream 0 and stream 1 x all 4 flag combinations
  struct StreamStepCase {
    std::uint32_t stream;
    std::uint32_t freq;
  };
  std::vector<StreamStepCase> stepCases;
  for (std::uint32_t st : {0u, 1u, 3u}) {
    for (std::uint32_t fl = 0u; fl < 4u; ++fl) {
      const std::uint32_t freq = ((fl & 1u) ? core::kStreamSourceIndexedData : 0u) |
                                 ((fl & 2u) ? core::kStreamSourceInstanceData : 0u) | 4u;
      stepCases.push_back({st, freq});
      cmds.push_back("STREAM_STEP " + std::to_string(st) + " " + std::to_string(freq));
    }
  }

  // B.2: Sampler state translation across filter, address, border, aniso, mip/lod, depthCompare
  struct SamplerCase {
    std::uint32_t minF, magF, mipF, au, av, aw, border, aniso, maxMip, lod;
    bool dc;
  };
  const std::vector<SamplerCase> samplerCases{
      {1, 1, 0, 1, 2, 3, 0x00000000u, 16, 4, 0, false},
      {1, 1, 0, 4, 5, 3, 0xffffffffu, 0, 3, 2, false},
      {2, 2, 1, 3, 4, 1, 0xff000000u, 8, 2, 1, false},
      {3, 2, 2, 1, 1, 1, 0x00abcdefu, 0, 0, 0, false},
      {3, 2, 3, 2, 4, 5, 0xff123456u, 32, 3, 1, false},
      {2, 3, 3, 4, 3, 2, 0xffffffffu, 8, 1, 4, false},
      {3, 3, 2, 3, 3, 3, 0x00000000u, 16, 2, 0, true},
      {2, 2, 0, 3, 3, 3, 0x00000000u, 4, 5, 0, true},
  };
  for (const auto& sc : samplerCases) {
    cmds.push_back(
        "SAMPLER " + std::to_string(sc.minF) + " " + std::to_string(sc.magF) + " " +
        std::to_string(sc.mipF) + " " + std::to_string(sc.au) + " " + std::to_string(sc.av) + " " +
        std::to_string(sc.aw) + " " + std::to_string(sc.border) + " " + std::to_string(sc.aniso) +
        " " + std::to_string(sc.maxMip) + " " + std::to_string(sc.lod) + " " + (sc.dc ? "1" : "0"));
  }

  // B.3a: Exhaustive 4x4x4 = 64 copy-op pool compatibility + UMA storage mode
  for (std::uint32_t op = 0u; op < 4u; ++op) {
    for (std::uint32_t sp = 0u; sp < 4u; ++sp) {
      for (std::uint32_t dp = 0u; dp < 4u; ++dp) {
        cmds.push_back("COPY_POOL " + std::to_string(op) + " " + std::to_string(sp) + " " +
                       std::to_string(dp));
      }
    }
  }

  // B.3b: UpdateTexture mip-chain sub-level alignment cases
  struct UpdTexCase {
    std::uint32_t sw, sh, sd, sl, dw, dh, dd, dl;
  };
  const std::vector<UpdTexCase> updTexCases{
      {512, 512, 1, 10, 512, 512, 1, 10}, {128, 128, 1, 2, 512, 512, 1, 10},
      {64, 32, 1, 4, 256, 128, 1, 9},     {512, 512, 1, 10, 128, 128, 1, 3},
      {16, 16, 4, 3, 64, 64, 16, 7},      {100, 100, 1, 2, 512, 512, 1, 10},
      {128, 64, 1, 2, 64, 128, 1, 2},     {0, 64, 1, 1, 64, 64, 1, 1},
  };
  for (const auto& tc : updTexCases) {
    cmds.push_back("UPD_TEX_MIP " + std::to_string(tc.sw) + " " + std::to_string(tc.sh) + " " +
                   std::to_string(tc.sd) + " " + std::to_string(tc.sl) + " " +
                   std::to_string(tc.dw) + " " + std::to_string(tc.dh) + " " +
                   std::to_string(tc.dd) + " " + std::to_string(tc.dl));
  }

  // B.4: TEXKILL SM1 vs SM2/SM3 x all 16 writemasks
  for (std::uint32_t maj : {1u, 2u, 3u}) {
    for (std::uint32_t m = 0u; m < 16u; ++m) {
      cmds.push_back("TEXKILL_MASK " + std::to_string(maj) + " " + std::to_string(m));
    }
  }

  const auto responses = queryOracle(oraclePath, cmds, totalQueries);
  std::size_t idx = 0u;

  for (std::uint32_t t = 0u; t <= 17u; ++t) {
    unsigned expAlign = 0, expSize = 0, expSup = 99;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u %u %u", &expAlign, &expSize, &expSup), 3);
    const auto info = shaders::vertexFormatInfo(static_cast<std::uint8_t>(t));
    CHECK_EQ(static_cast<unsigned>(info.alignBytes), expAlign);
    CHECK_EQ(static_cast<unsigned>(info.byteSize), expSize);
    CHECK_EQ(info.supported ? 1u : 0u, expSup);
  }

  for (const auto& sc : stepCases) {
    unsigned expPv = 99;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u", &expPv), 1);
    CHECK_EQ(shaders::streamIsPerVertexStep(sc.stream, sc.freq) ? 1u : 0u, expPv);
  }

  for (const auto& sc : samplerCases) {
    unsigned eMin = 99, eMag = 99, eMip = 99, eAu = 99, eAv = 99, eAw = 99;
    unsigned eBrd = 99, eAniso = 99, eLodMin = 99, eMaxInf = 99;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u %u %u %u %u %u %u %u %u %u", &eMin, &eMag,
                         &eMip, &eAu, &eAv, &eAw, &eBrd, &eAniso, &eLodMin, &eMaxInf),
             10);
    CHECK_EQ(static_cast<unsigned>(convert::toSamplerMinMagFilter(sc.minF)), eMin);
    CHECK_EQ(static_cast<unsigned>(convert::toSamplerMinMagFilter(sc.magF)), eMag);
    const auto au = convert::toSamplerAddressMode(sc.au);
    const auto av = convert::toSamplerAddressMode(sc.av);
    const auto aw = convert::toSamplerAddressMode(sc.aw);
    CHECK_EQ(static_cast<unsigned>(au), eAu);
    CHECK_EQ(static_cast<unsigned>(av), eAv);
    CHECK_EQ(static_cast<unsigned>(aw), eAw);
    const bool usesBorder = au == metal_base::SamplerAddressMode::ClampToBorderColor ||
                            av == metal_base::SamplerAddressMode::ClampToBorderColor ||
                            aw == metal_base::SamplerAddressMode::ClampToBorderColor;
    const auto brd = usesBorder ? convert::toSamplerBorderColor(sc.border)
                                : metal_base::SamplerBorderColor::TransparentBlack;
    CHECK_EQ(static_cast<unsigned>(brd), eBrd);
    CHECK_EQ(convert::toEffectiveMaxAnisotropy(sc.minF, sc.magF, sc.aniso, sc.dc), eAniso);
    auto mip = convert::toSamplerMipFilter(sc.mipF);
    const bool mipNone = mip == metal_base::SamplerMipFilter::NotMipmapped;
    const std::uint32_t lodMin = mipNone ? sc.lod : std::max(sc.lod, sc.maxMip);
    bool maxInf = true;
    if (mipNone && lodMin > 0u) {
      mip = metal_base::SamplerMipFilter::Nearest;
      maxInf = false;
    }
    CHECK_EQ(static_cast<unsigned>(mip), eMip);
    CHECK_EQ(lodMin, eLodMin);
    CHECK_EQ(maxInf ? 1u : 0u, eMaxInf);
  }

  for (std::uint32_t op = 0u; op < 4u; ++op) {
    for (std::uint32_t sp = 0u; sp < 4u; ++sp) {
      for (std::uint32_t dp = 0u; dp < 4u; ++dp) {
        unsigned expValid = 99, expSrcStor = 99, expDstStor = 99;
        CHECK_EQ(
            std::sscanf(responses[idx++].c_str(), "%u %u %u", &expValid, &expSrcStor, &expDstStor),
            3);
        CHECK_EQ(dxmt9::d3d9::generated::isCopyOpPoolPairValid(
                     static_cast<dxmt9::d3d9::generated::CopyOpKind>(op), sp, dp)
                     ? 1u
                     : 0u,
                 expValid);
        CHECK_EQ(static_cast<unsigned>(convert::toResourceOptions(static_cast<core::Pool>(sp), 0u)),
                 expSrcStor);
        CHECK_EQ(static_cast<unsigned>(convert::toResourceOptions(static_cast<core::Pool>(dp), 0u)),
                 expDstStor);
      }
    }
  }

  for (const auto& tc : updTexCases) {
    unsigned eValid = 99, eSrc = 99, eDst = 99, eCnt = 99;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u %u %u %u", &eValid, &eSrc, &eDst, &eCnt), 4);
    const auto plan = convert::generated::resolveUpdateTextureMipPlan(tc.sw, tc.sh, tc.sd, tc.sl,
                                                                      tc.dw, tc.dh, tc.dd, tc.dl);
    CHECK_EQ(plan.has_value() ? 1u : 0u, eValid);
    if (plan) {
      CHECK_EQ(plan->srcBase, eSrc);
      CHECK_EQ(plan->dstBase, eDst);
      CHECK_EQ(plan->copyLevels, eCnt);
    }
  }

  for (std::uint32_t maj : {1u, 2u, 3u}) {
    for (std::uint32_t m = 0u; m < 16u; ++m) {
      unsigned expMask = 99;
      CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u", &expMask), 1);
      CHECK_EQ(static_cast<unsigned>(shaders::generated::effectiveTexkillMask(maj, m)), expMask);
    }
  }

  CHECK_EQ(idx, responses.size());
}

// ============================================================================
// R-VERIF-28 Differential: SSA Optimizer Reflected Tables
// ============================================================================

void testOptSemanticsDifferential(const std::string& oraclePath, std::uint64_t& totalQueries) {
  std::vector<std::string> cmds;
  // 1) All 8 SampleTex demanded coordinate mask combinations
  for (unsigned is3d = 0u; is3d < 2u; ++is3d) {
    for (unsigned cmpZ = 0u; cmpZ < 2u; ++cmpZ) {
      for (unsigned needW = 0u; needW < 2u; ++needW) {
        cmds.push_back("OPT_SAMPLE_MASK " + std::to_string(is3d) + " " + std::to_string(cmpZ) +
                       " " + std::to_string(needW));
      }
    }
  }
  // 2) Exhaustive 16x16 = 256 WriteMaskMerge shadow table entries
  for (unsigned m1 = 0u; m1 < 16u; ++m1) {
    for (unsigned m2 = 0u; m2 < 16u; ++m2) {
      cmds.push_back("OPT_WM_SHADOW " + std::to_string(m1) + " " + std::to_string(m2));
    }
  }
  // 3) Integer Pow strength-reduction classifier for k in 0..20
  for (unsigned k = 0u; k <= 20u; ++k) {
    cmds.push_back("OPT_POW_KIND " + std::to_string(k));
  }

  const auto responses = queryOracle(oraclePath, cmds, totalQueries);
  std::size_t idx = 0u;

  for (unsigned is3d = 0u; is3d < 2u; ++is3d) {
    for (unsigned cmpZ = 0u; cmpZ < 2u; ++cmpZ) {
      for (unsigned needW = 0u; needW < 2u; ++needW) {
        unsigned expMask = 99;
        CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u", &expMask), 1);
        CHECK_EQ(static_cast<unsigned>(ir::generated::sampleTexDemandedCoordMask(
                     is3d != 0u, cmpZ != 0u, needW != 0u)),
                 expMask);
      }
    }
  }
  for (unsigned m1 = 0u; m1 < 16u; ++m1) {
    for (unsigned m2 = 0u; m2 < 16u; ++m2) {
      unsigned expShadow = 99;
      CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u", &expShadow), 1);
      CHECK_EQ(ir::generated::writeMaskShadowsInner(static_cast<std::uint8_t>(m1),
                                                    static_cast<std::uint8_t>(m2))
                   ? 1u
                   : 0u,
               expShadow);
    }
  }
  for (unsigned k = 0u; k <= 20u; ++k) {
    unsigned expKind = 99;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u", &expKind), 1);
    CHECK_EQ(static_cast<unsigned>(ir::generated::classifyPowStrengthReduce(k)), expKind);
  }
  CHECK_EQ(idx, responses.size());
}

// ============================================================================
// R-VERIF-29 Differential: StateBlock Partitions & D3D9 Default States
// ============================================================================

void testStateBlockSemanticsDifferential(const std::string& oraclePath,
                                         std::uint64_t& totalQueries) {
  std::vector<std::string> cmds;
  // 1) Exhaustive Fin 256 D3DRS_* scope
  for (unsigned k = 0u; k < 256u; ++k) {
    cmds.push_back("SB_RS_SCOPE " + std::to_string(k));
  }
  // 2) Exhaustive Fin 64 D3DTSS_* scope
  for (unsigned k = 0u; k < 64u; ++k) {
    cmds.push_back("SB_TSS_SCOPE " + std::to_string(k));
  }
  // 3) Exhaustive Fin 16 D3DSAMP_* scope
  for (unsigned k = 0u; k < 16u; ++k) {
    cmds.push_back("SB_SAMP_SCOPE " + std::to_string(k));
  }
  // 4) All 22 StateBlockCaptureCategory scopes
  for (unsigned c = 0u; c < 22u; ++c) {
    cmds.push_back("SB_CAT_SCOPE " + std::to_string(c));
  }
  // 5) Exhaustive Fin 256 default render states (autoDS = true, maxPointSize = 64.0f)
  const std::uint32_t kMaxPtBits = std::bit_cast<std::uint32_t>(64.0f);
  for (unsigned k = 0u; k < 256u; ++k) {
    cmds.push_back("SB_DEF_RS " + std::to_string(k) + " 1 " + std::to_string(kMaxPtBits));
  }
  // Also autoDS = false for D3DRS_ZENABLE (7)
  cmds.push_back("SB_DEF_RS 7 0 " + std::to_string(kMaxPtBits));
  // 6) Stage 0 and Stage 3 default TSS across keys 0..33
  for (unsigned st : {0u, 3u}) {
    for (unsigned k = 0u; k <= 33u; ++k) {
      cmds.push_back("SB_DEF_TSS " + std::to_string(st) + " " + std::to_string(k));
    }
  }
  // 7) Exhaustive Fin 16 default sampler states
  for (unsigned k = 0u; k < 16u; ++k) {
    cmds.push_back("SB_DEF_SAMP 0 " + std::to_string(k));
  }

  const auto responses = queryOracle(oraclePath, cmds, totalQueries);
  std::size_t idx = 0u;

  for (unsigned k = 0u; k < 256u; ++k) {
    unsigned expScope = 99;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u", &expScope), 1);
    const bool px = stateBlockRenderStateSelected(StateBlockCaptureDisposition::PixelState, k);
    const bool vx = stateBlockRenderStateSelected(StateBlockCaptureDisposition::VertexState, k);
    const unsigned gotScope = (px ? 1u : 0u) | (vx ? 2u : 0u);
    CHECK_EQ(gotScope, expScope);
    CHECK_EQ(stateBlockRenderStateSelected(StateBlockCaptureDisposition::All, k) ? 1u : 0u, 1u);
  }
  for (unsigned k = 0u; k < 64u; ++k) {
    unsigned expScope = 99;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u", &expScope), 1);
    const bool px =
        stateBlockTextureStageStateSelected(StateBlockCaptureDisposition::PixelState, k);
    const bool vx =
        stateBlockTextureStageStateSelected(StateBlockCaptureDisposition::VertexState, k);
    CHECK_EQ(((px ? 1u : 0u) | (vx ? 2u : 0u)), expScope);
  }
  for (unsigned k = 0u; k < 16u; ++k) {
    unsigned expScope = 99;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u", &expScope), 1);
    const bool px = stateBlockSamplerStateSelected(StateBlockCaptureDisposition::PixelState, k);
    const bool vx = stateBlockSamplerStateSelected(StateBlockCaptureDisposition::VertexState, k);
    CHECK_EQ(((px ? 1u : 0u) | (vx ? 2u : 0u)), expScope);
  }
  for (unsigned c = 0u; c < 22u; ++c) {
    unsigned expScope = 99;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u", &expScope), 1);
    const auto cat = static_cast<StateBlockCaptureCategory>(c);
    const bool px =
        stateBlockCaptureCategorySelected(StateBlockCaptureDisposition::PixelState, cat);
    const bool vx =
        stateBlockCaptureCategorySelected(StateBlockCaptureDisposition::VertexState, cat);
    CHECK_EQ(((px ? 1u : 0u) | (vx ? 2u : 0u)), expScope);
  }
  for (unsigned k = 0u; k < 256u; ++k) {
    unsigned long long expVal = 0;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%llu", &expVal), 1);
    CHECK_EQ(dxmt9::d3d9::defaultRenderStateValue(k, true, 64.0f),
             static_cast<std::uint32_t>(expVal));
  }
  {
    unsigned long long expVal = 0;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%llu", &expVal), 1);
    CHECK_EQ(dxmt9::d3d9::defaultRenderStateValue(7u, false, 64.0f),
             static_cast<std::uint32_t>(expVal));
  }
  for (unsigned st : {0u, 3u}) {
    for (unsigned k = 0u; k <= 33u; ++k) {
      unsigned long long expVal = 0;
      CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%llu", &expVal), 1);
      CHECK_EQ(dxmt9::d3d9::defaultTextureStageStateValue(st, k),
               static_cast<std::uint32_t>(expVal));
    }
  }
  for (unsigned k = 0u; k < 16u; ++k) {
    unsigned long long expVal = 0;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%llu", &expVal), 1);
    CHECK_EQ(dxmt9::d3d9::defaultSamplerStateValue(0u, k), static_cast<std::uint32_t>(expVal));
  }
  CHECK_EQ(idx, responses.size());
}

// ============================================================================
// R-VERIF-30 Differential: FVF Decoding & Primitive Topology Vertex Counts
// ============================================================================

void testFvfTopologySemanticsDifferential(const std::string& oraclePath,
                                          std::uint64_t& totalQueries) {
  std::vector<std::string> cmds;
  const std::vector<std::uint32_t> fvfPosCases{
      0x0000u, 0x0002u, 0x0004u, 0x4002u, 0x4004u, 0x0006u,
      0x0008u, 0x000au, 0x000cu, 0x000eu, 0x4006u, 0x4012u,
  };
  for (std::uint32_t fvf : fvfPosCases) {
    cmds.push_back("FVF_POS " + std::to_string(fvf));
  }

  struct PrimCase {
    std::uint32_t pt;
    std::uint32_t n;
  };
  std::vector<PrimCase> primCases;
  for (std::uint32_t pt = 0u; pt <= 7u; ++pt) {
    for (std::uint32_t n : {0u, 1u, 2u, 5u, 1000u}) {
      primCases.push_back({pt, n});
      cmds.push_back("PRIM_VCOUNT " + std::to_string(pt) + " " + std::to_string(n));
    }
  }

  const auto responses = queryOracle(oraclePath, cmds, totalQueries);
  std::size_t idx = 0u;

  for (std::uint32_t fvf : fvfPosCases) {
    unsigned eValid = 99, eDt = 99, eUse = 99, eBytes = 99, eBeta = 99, ePre = 99, eW = 99;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u %u %u %u %u %u %u", &eValid, &eDt, &eUse,
                         &eBytes, &eBeta, &ePre, &eW),
             7);
    const auto pePos = dxmt9::d3d9::generated::lookupFvfPosition(fvf);
    const auto shPos = shaders::generated::lookupFvfPosition(fvf);
    CHECK_EQ(pePos.has_value() ? 1u : 0u, eValid);
    CHECK_EQ(shPos.has_value() ? 1u : 0u, eValid);
    if (pePos && shPos) {
      CHECK_EQ(static_cast<unsigned>(pePos->declType), eDt);
      CHECK_EQ(static_cast<unsigned>(pePos->usage), eUse);
      CHECK_EQ(static_cast<unsigned>(pePos->byteSize), eBytes);
      CHECK_EQ(static_cast<unsigned>(pePos->betaCount), eBeta);
      CHECK_EQ(pePos->pretransformed ? 1u : 0u, ePre);
      CHECK_EQ(pePos->hasW ? 1u : 0u, eW);
      CHECK_EQ(static_cast<unsigned>(shPos->byteSize), eBytes);
      CHECK_EQ(shPos->hasW ? 1u : 0u, eW);
    }
  }

  for (const auto& pc : primCases) {
    unsigned eValid = 99, eCount = 99;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u %u", &eValid, &eCount), 2);
    const auto got = dxmt9::d3d9::generated::checkedPrimitiveVertexCount(pc.pt, pc.n);
    CHECK_EQ(got.has_value() ? 1u : 0u, eValid);
    if (got) {
      CHECK_EQ(*got, eCount);
    }
  }
  CHECK_EQ(idx, responses.size());
}

// ============================================================================
// R-VERIF-31 & R-VERIF-32 Differential: AIR Cache/FP16 Masks & FFP Lighting/Fog
// ============================================================================

void testAirCacheAndFfpLightingDifferential(const std::string& oraclePath,
                                            std::uint64_t& totalQueries) {
  std::vector<std::string> cmds;
  std::mt19937 rng(0x3132c0deu);

  struct HalfCase {
    std::uint16_t rawHalf, depth, shadow, fetch4, decl;
  };
  std::vector<HalfCase> halfCases{
      {0xffffu, 0x0001u, 0x0002u, 0x0004u, 0x00ffu},
      {0x00ffu, 0x0000u, 0x0000u, 0x0000u, 0x000fu},
      {0x00ffu, 0x00ffu, 0x0000u, 0x0000u, 0xffffu},
      {0x0000u, 0xffffu, 0xffffu, 0xffffu, 0xffffu},
  };
  for (int i = 0; i < 28; ++i) {
    halfCases.push_back({
        static_cast<std::uint16_t>(rng() & 0xffffu),
        static_cast<std::uint16_t>(rng() & 0xffffu),
        static_cast<std::uint16_t>(rng() & 0xffffu),
        static_cast<std::uint16_t>(rng() & 0xffffu),
        static_cast<std::uint16_t>(rng() & 0xffffu),
    });
  }
  for (const auto& c : halfCases) {
    cmds.push_back("AIR_HALF_MASK " + std::to_string(c.rawHalf) + " " + std::to_string(c.depth) +
                   " " + std::to_string(c.shadow) + " " + std::to_string(c.fetch4) + " " +
                   std::to_string(c.decl));
  }

  struct DepthCase {
    std::uint16_t depth, shadow, sampled;
  };
  std::vector<DepthCase> depthCases{
      {0x0000u, 0x0001u, 0x0003u},
      {0x0004u, 0x0002u, 0x0007u},
      {0xffffu, 0x0000u, 0x0000u},
      {0x0001u, 0x0008u, 0xffffu},
  };
  for (int i = 0; i < 28; ++i) {
    depthCases.push_back({
        static_cast<std::uint16_t>(rng() & 0xffffu),
        static_cast<std::uint16_t>(rng() & 0xffffu),
        static_cast<std::uint16_t>(rng() & 0xffffu),
    });
  }
  for (const auto& c : depthCases) {
    cmds.push_back("AIR_DEPTH_MASK " + std::to_string(c.depth) + " " + std::to_string(c.shadow) +
                   " " + std::to_string(c.sampled));
  }

  struct FlagCase {
    bool useFc, fcFog, alpha, fog, sA, sF, lod, bank, ms, fw, fdw, ps;
  };
  std::vector<FlagCase> flagCases;
  for (unsigned m = 0u; m < 16u; ++m) {
    flagCases.push_back({(m & 1u) != 0u, (m & 2u) != 0u, (m & 4u) != 0u, (m & 8u) != 0u, false,
                         false, false, false, false, false, false, false});
  }
  for (unsigned bit = 0u; bit < 8u; ++bit) {
    flagCases.push_back({true, false, true, true, bit == 0u, bit == 1u, bit == 2u, bit == 3u,
                         bit == 4u, bit == 5u, bit == 6u, bit == 7u});
  }
  for (const auto& c : flagCases) {
    cmds.push_back("AIR_PIXEL_FLAGS " + std::to_string(c.useFc ? 1 : 0) + " " +
                   std::to_string(c.fcFog ? 1 : 0) + " " + std::to_string(c.alpha ? 1 : 0) + " " +
                   std::to_string(c.fog ? 1 : 0) + " " + std::to_string(c.sA ? 1 : 0) + " " +
                   std::to_string(c.sF ? 1 : 0) + " " + std::to_string(c.lod ? 1 : 0) + " " +
                   std::to_string(c.bank ? 1 : 0) + " " + std::to_string(c.ms ? 1 : 0) + " " +
                   std::to_string(c.fw ? 1 : 0) + " " + std::to_string(c.fdw ? 1 : 0) + " " +
                   std::to_string(c.ps ? 1 : 0));
  }

  for (unsigned cv = 0u; cv < 2u; ++cv) {
    for (unsigned rs = 0u; rs <= 4u; ++rs) {
      cmds.push_back("FFP_MAT_SRC " + std::to_string(cv) + " " + std::to_string(rs));
    }
  }

  for (unsigned en = 0u; en < 2u; ++en) {
    for (unsigned tm = 0u; tm <= 4u; ++tm) {
      for (unsigned vm = 0u; vm <= 4u; ++vm) {
        cmds.push_back("FFP_FOG_SEL " + std::to_string(en) + " " + std::to_string(tm) + " " +
                       std::to_string(vm));
      }
    }
  }

  const auto responses = queryOracle(oraclePath, cmds, totalQueries);
  std::size_t idx = 0u;

  for (const auto& c : halfCases) {
    unsigned expMask = 0xffffffffu;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u", &expMask), 1);
    const std::uint16_t got = shaders::generated::normalizeHalfSampleSafeMask(
        c.rawHalf, c.depth, c.shadow, c.fetch4, c.decl);
    CHECK_EQ(static_cast<unsigned>(got), expMask);
    drawshader::ShaderSourceContext ctx{};
    ctx.halfSampleSafeMask = c.rawHalf;
    ctx.sampledDepthTextureMask = c.depth;
    ctx.shadowCompareMask = c.shadow;
    ctx.fetch4SamplerMask = c.fetch4;
    const auto axes = ir::makeAirSamplerCacheAxes(ctx, c.decl, c.decl, false);
    CHECK_EQ(static_cast<unsigned>(axes.halfSampleSafeMask), expMask);
  }

  for (const auto& c : depthCases) {
    unsigned expMask = 0xffffffffu;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u", &expMask), 1);
    const std::uint16_t got =
        shaders::generated::normalizeSampledDepthMask(c.depth, c.shadow, c.sampled);
    CHECK_EQ(static_cast<unsigned>(got), expMask);
    drawshader::ShaderSourceContext ctx{};
    ctx.sampledDepthTextureMask = c.depth;
    ctx.shadowCompareMask = c.shadow;
    const auto axes = ir::makeAirSamplerCacheAxes(ctx, c.sampled, c.sampled, false);
    CHECK_EQ(static_cast<unsigned>(axes.sampledDepthTextureMask), expMask);
  }

  for (const auto& c : flagCases) {
    unsigned long long expBits = ~0ull;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%llu", &expBits), 1);
    const std::uint64_t got = shaders::generated::encodePixelAirFlagBits(
        c.useFc, c.fcFog, c.alpha, c.fog, c.sA, c.sF, c.lod, c.bank, c.ms, c.fw, c.fdw, c.ps);
    CHECK_EQ(got, static_cast<std::uint64_t>(expBits));
  }
  // Explicit regression check for the R-VERIF-31 cache-collision fix:
  // useFunctionConstants=true, fcFogEligible=false MUST distinguish fogActive=false vs true.
  CHECK(shaders::generated::encodePixelAirFlagBits(true, false, false, false, false, false, false,
                                                   false, false, false, false, false) !=
        shaders::generated::encodePixelAirFlagBits(true, false, false, true, false, false, false,
                                                   false, false, false, false, false));

  for (unsigned cv = 0u; cv < 2u; ++cv) {
    for (unsigned rs = 0u; rs <= 4u; ++rs) {
      unsigned expSrc = 99u;
      CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u", &expSrc), 1);
      CHECK_EQ(static_cast<unsigned>(shaders::generated::resolveMaterialSource(cv != 0u, rs)),
               expSrc);
    }
  }

  for (unsigned en = 0u; en < 2u; ++en) {
    for (unsigned tm = 0u; tm <= 4u; ++tm) {
      for (unsigned vm = 0u; vm <= 4u; ++vm) {
        unsigned expMode = 99u, expSource = 99u;
        CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u %u", &expMode, &expSource), 2);
        const auto sel = shaders::generated::resolveFfpFogSelection(en != 0u, tm, vm);
        unsigned gotMode = 99u, gotSource = 99u;
        if (std::holds_alternative<shaders::generated::FfpFogDisabled>(sel)) {
          gotMode = 0u;
          gotSource = 0u;
        } else if (const auto* tf = std::get_if<shaders::generated::FfpTableFog>(&sel)) {
          gotMode = static_cast<unsigned>(tf->mode);
          gotSource = 0u;
        } else if (const auto* vf = std::get_if<shaders::generated::FfpVertexFog>(&sel)) {
          gotMode = static_cast<unsigned>(vf->mode);
          gotSource = 1u;
        }
        CHECK_EQ(gotMode, expMode);
        CHECK_EQ(gotSource, expSource);

        direct_wire::DirectEncodeState state{};
        state.renderStates[core::RS_FOG_ENABLE] = en;
        state.renderStates[core::RS_FOG_TABLE_MODE] = tm;
        state.renderStates[core::RS_FOG_FROM_VERTEX] = vm;
        const auto psConsts = direct_wire::draw_detail::ffpPixelConstants(state);
        CHECK_EQ(psConsts.fogMode, expMode);
        CHECK_EQ(psConsts.fogSource, expSource);
      }
    }
  }

  CHECK_EQ(idx, responses.size());
}

// ============================================================================
// R-VERIF-33..36 Differential: Depth/Stencil, Format Layout/Caps & Shader CF
// ============================================================================

void testDepthStencilFormatAndControlFlowDifferential(const std::string& oraclePath,
                                                      std::uint64_t& totalQueries) {
  std::vector<std::string> cmds;

  // R-VERIF-33: DS_TWOSIDED (2 x 5 = 10)
  for (unsigned ts = 0u; ts < 2u; ++ts) {
    for (unsigned cm = 0u; cm <= 4u; ++cm) {
      cmds.push_back("DS_TWOSIDED " + std::to_string(ts) + " " + std::to_string(cm));
    }
  }
  // R-VERIF-33: DS_STENCIL_WRITE (key edge cases including op=0 Keep, cullMode=2 CW, wm=0)
  struct StencilWriteCase {
    unsigned en, wm, f, zf, p, ts, cull, cf, czf, cp;
  };
  const std::vector<StencilWriteCase> swCases{
      {0u, 255u, 3u, 3u, 3u, 1u, 1u, 3u, 3u, 3u},
      {1u, 0u, 3u, 3u, 3u, 1u, 1u, 3u, 3u, 3u},
      {1u, 256u, 3u, 3u, 3u, 1u, 1u, 3u, 3u, 3u},
      {1u, 255u, 1u, 1u, 1u, 0u, 1u, 3u, 3u, 3u},
      {1u, 255u, 1u, 1u, 1u, 1u, 1u, 1u, 1u, 3u},
      {1u, 255u, 1u, 1u, 1u, 1u, 2u, 1u, 1u, 3u},  // CW cull ignores CCW_STENCIL*!
      {1u, 255u, 1u, 1u, 1u, 1u, 3u, 1u, 1u, 3u},  // CCW cull ignores CCW_STENCIL*!
      {1u, 255u, 0u, 0u, 0u, 0u, 1u, 0u, 0u, 0u},  // invalid op 0 -> Keep (non-mutating)!
      {1u, 255u, 1u, 1u, 8u, 0u, 2u, 1u, 1u, 1u},
      {1u, 1u, 1u, 2u, 1u, 0u, 3u, 1u, 1u, 1u},
  };
  for (const auto& c : swCases) {
    cmds.push_back("DS_STENCIL_WRITE " + std::to_string(c.en) + " " + std::to_string(c.wm) + " " +
                   std::to_string(c.f) + " " + std::to_string(c.zf) + " " + std::to_string(c.p) +
                   " " + std::to_string(c.ts) + " " + std::to_string(c.cull) + " " +
                   std::to_string(c.cf) + " " + std::to_string(c.czf) + " " + std::to_string(c.cp));
  }
  // R-VERIF-33: DS_STENCIL_PASS
  struct StencilPassCase {
    unsigned en, fn, ts, cull, cfn;
  };
  const std::vector<StencilPassCase> spCases{
      {0u, 1u, 1u, 1u, 1u}, {1u, 8u, 0u, 1u, 1u}, {1u, 8u, 1u, 1u, 8u},
      {1u, 8u, 1u, 1u, 4u}, {1u, 8u, 1u, 2u, 4u}, {1u, 4u, 0u, 1u, 8u},
  };
  for (const auto& c : spCases) {
    cmds.push_back("DS_STENCIL_PASS " + std::to_string(c.en) + " " + std::to_string(c.fn) + " " +
                   std::to_string(c.ts) + " " + std::to_string(c.cull) + " " +
                   std::to_string(c.cfn));
  }

  // R-VERIF-34: FMT_UMA_LAYOUT + FMT_SUBRECT_OFF
  struct UmaCase {
    std::uint32_t fmt, w, h;
  };
  const std::vector<UmaCase> umaCases{
      {21u, 64u, 32u},        {22u, 13u, 7u},       {33u, 16u, 16u},        {23u, 17u, 9u},
      {24u, 16u, 16u},        {28u, 5u, 5u},        {113u, 8u, 4u},         {116u, 4u, 4u},
      {827611204u, 16u, 16u}, {827611204u, 5u, 5u}, {894720068u, 17u, 13u}, {826889281u, 8u, 8u},
      {843666497u, 12u, 12u}, {75u, 64u, 64u},      {21u, 0u, 16u},         {99999u, 16u, 16u},
  };
  for (const auto& c : umaCases) {
    cmds.push_back("FMT_UMA_LAYOUT " + std::to_string(c.fmt) + " " + std::to_string(c.w) + " " +
                   std::to_string(c.h));
  }
  struct SubrectCase {
    std::uint32_t fmt, w, h, left, top;
  };
  const std::vector<SubrectCase> subCases{
      {21u, 64u, 32u, 0u, 0u},          {21u, 64u, 32u, 7u, 5u}, {827611204u, 16u, 16u, 4u, 8u},
      {894720068u, 17u, 13u, 16u, 12u}, {116u, 8u, 8u, 7u, 7u},  {28u, 10u, 10u, 9u, 9u},
  };
  for (const auto& c : subCases) {
    cmds.push_back("FMT_SUBRECT_OFF " + std::to_string(c.fmt) + " " + std::to_string(c.w) + " " +
                   std::to_string(c.h) + " " + std::to_string(c.left) + " " +
                   std::to_string(c.top));
  }

  // R-VERIF-35: FMT_DEPTH_TEX & FMT_AUTOGEN_Q
  const std::vector<std::uint32_t> depthTexFmts{70u, 71u, 73u, 75u, 77u, 79u, 80u, 82u, 83u, 84u};
  for (std::uint32_t f : depthTexFmts) {
    cmds.push_back("FMT_DEPTH_TEX " + std::to_string(f));
  }
  for (unsigned dyn = 0u; dyn < 2u; ++dyn) {
    for (unsigned rt = 1u; rt <= 7u; ++rt) {
      cmds.push_back("FMT_AUTOGEN_Q " + std::to_string(dyn) + " " + std::to_string(rt));
    }
  }

  // R-VERIF-36: SH_LOOP_CLAMP & SH_CMP_FCMP
  const std::vector<std::int32_t> loopCounts{-100, -1, 0, 1, 42, 255, 256, 100000};
  for (std::int32_t rc : loopCounts) {
    cmds.push_back("SH_LOOP_CLAMP " + std::to_string(rc));
  }
  for (unsigned ctrl = 0u; ctrl < 16u; ++ctrl) {
    cmds.push_back("SH_CMP_FCMP " + std::to_string(ctrl));
  }

  const auto responses = queryOracle(oraclePath, cmds, totalQueries);
  std::size_t idx = 0u;

  for (unsigned ts = 0u; ts < 2u; ++ts) {
    for (unsigned cm = 0u; cm <= 4u; ++cm) {
      unsigned exp = 99u;
      CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u", &exp), 1);
      CHECK_EQ(convert::generated::effectiveTwoSidedStencil(ts != 0u, cm) ? 1u : 0u, exp);
    }
  }
  for (const auto& c : swCases) {
    unsigned exp = 99u;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u", &exp), 1);
    CHECK_EQ(convert::generated::drawWritesStencilState(c.en != 0u, c.wm, c.f, c.zf, c.p,
                                                        c.ts != 0u, c.cull, c.cf, c.czf, c.cp)
                 ? 1u
                 : 0u,
             exp);
    CHECK_EQ(direct_wire::drawWritesStencilState(c.en != 0u, c.wm, c.f, c.zf, c.p, c.ts != 0u, c.cf,
                                                 c.czf, c.cp, c.cull)
                 ? 1u
                 : 0u,
             exp);
  }
  for (const auto& c : spCases) {
    unsigned exp = 99u;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u", &exp), 1);
    CHECK_EQ(
        convert::generated::stencilTestIsAlwaysPass(c.en != 0u, c.fn, c.ts != 0u, c.cull, c.cfn)
            ? 1u
            : 0u,
        exp);
  }
  for (const auto& c : umaCases) {
    unsigned eValid = 99u, ePitch = 0u, eBytes = 0u, eX8 = 99u;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u %u %u %u", &eValid, &ePitch, &eBytes, &eX8),
             4);
    const auto got = dxmt9::d3d9::generated::computeDirectUmaUploadLayout(c.fmt, c.w, c.h);
    CHECK_EQ(got.has_value() ? 1u : 0u, eValid);
    if (got) {
      CHECK_EQ(got->rowPitch, ePitch);
      CHECK_EQ(got->byteSize, eBytes);
      CHECK_EQ(got->needsX8AlphaFill ? 1u : 0u, eX8);
    }
  }
  for (const auto& c : subCases) {
    unsigned eValid = 99u;
    unsigned long long eOff = 0ull, eSz = 0ull;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u %llu %llu", &eValid, &eOff, &eSz), 3);
    const auto info = dxmt9::d3d9::generated::lookupD3d9FormatLayout(c.fmt);
    CHECK_EQ(info.has_value() ? 1u : 0u, eValid);
    if (info) {
      const auto pitch =
          static_cast<std::uint32_t>(dxmt9::d3d9::generated::formatRowPitch64(*info, c.w));
      const auto rows = dxmt9::d3d9::generated::formatRowCount64(*info, c.h);
      const auto off = dxmt9::d3d9::generated::computeLockSubrectOffset(
          info->blockWidth, info->blockHeight, info->blockBytes, c.w, c.h, pitch, c.left, c.top);
      CHECK_EQ(off, static_cast<std::uint64_t>(eOff));
      CHECK_EQ(static_cast<std::uint64_t>(pitch) * rows, static_cast<std::uint64_t>(eSz));
    }
  }
  for (std::uint32_t f : depthTexFmts) {
    unsigned exp = 99u;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u", &exp), 1);
    CHECK_EQ(dxmt9::d3d9::generated::isDepthAsTextureAllowed(f) ? 1u : 0u, exp);
  }
  for (unsigned dyn = 0u; dyn < 2u; ++dyn) {
    for (unsigned rt = 1u; rt <= 7u; ++rt) {
      unsigned exp = 99u;
      CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u", &exp), 1);
      CHECK_EQ(dxmt9::d3d9::generated::isAutogenQueryAllowed(dyn != 0u, rt) ? 1u : 0u, exp);
    }
  }
  for (std::int32_t rc : loopCounts) {
    unsigned exp = 999999u;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u", &exp), 1);
    CHECK_EQ(static_cast<unsigned>(shaders::generated::clampD3d9LoopCount(rc)), exp);
  }
  for (unsigned ctrl = 0u; ctrl < 16u; ++ctrl) {
    unsigned exp = 99u;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u", &exp), 1);
    CHECK_EQ(shaders::generated::d3dCompareControlToLlvmFcmp(ctrl), exp);
  }

  CHECK_EQ(idx, responses.size());
}

// ============================================================================
// R-VERIF-37..40 Differential: Skinning/Point, Rect/Blit, PresentParams, Matrix
// ============================================================================

void testSkinningRectPresentAndTransformDifferential(const std::string& oraclePath,
                                                     std::uint64_t& totalQueries) {
  std::vector<std::string> cmds;

  // R-VERIF-37: SKIN_PLAN & SKIN_UPLOAD & PT_SPRITE & PT_SCALE
  const std::vector<std::uint32_t> vbModes{0u, 1u, 2u, 3u, 4u, 256u};
  for (std::uint32_t vb : vbModes) {
    for (unsigned ie = 0u; ie < 2u; ++ie) {
      cmds.push_back("SKIN_UPLOAD " + std::to_string(vb) + " " + std::to_string(ie));
      for (unsigned hw = 0u; hw < 2u; ++hw) {
        for (unsigned hi = 0u; hi < 2u; ++hi) {
          cmds.push_back("SKIN_PLAN " + std::to_string(vb) + " " + std::to_string(ie) + " " +
                         std::to_string(hw) + " " + std::to_string(hi));
        }
      }
    }
  }
  for (unsigned a = 0u; a < 2u; ++a) {
    for (unsigned b = 0u; b < 2u; ++b) {
      cmds.push_back("PT_SPRITE " + std::to_string(a) + " " + std::to_string(b));
      cmds.push_back("PT_SCALE " + std::to_string(a) + " " + std::to_string(b));
    }
  }

  // R-VERIF-38: SCISSOR_CLAMP, CLEAR_CLIP, STRETCH_PATH
  struct ScissorCase {
    unsigned en;
    std::int64_t l, t, r, b;
    std::uint32_t w, h;
  };
  const std::vector<ScissorCase> scCases{
      {0u, 10, 20, 30, 40, 100u, 80u},  {1u, -5, 10, 999, 50, 100u, 100u},
      {1u, 50, 50, 10, 10, 100u, 100u}, {1u, 120, 120, 200, 200, 100u, 100u},
      {1u, 0, 0, 64, 32, 64u, 32u},     {1u, -100, -100, -10, -10, 64u, 32u},
  };
  for (const auto& c : scCases) {
    cmds.push_back("SCISSOR_CLAMP " + std::to_string(c.en) + " " + std::to_string(c.l) + " " +
                   std::to_string(c.t) + " " + std::to_string(c.r) + " " + std::to_string(c.b) +
                   " " + std::to_string(c.w) + " " + std::to_string(c.h));
  }
  struct ClearCase {
    std::int64_t vl, vt, vr, vb;
    unsigned hasCr;
    std::int64_t cl, ct, cr, cb;
    std::uint32_t w, h;
  };
  const std::vector<ClearCase> clCases{
      {0, 0, 100, 100, 0u, 0, 0, 0, 0, 100u, 100u},
      {10, 10, 90, 90, 1u, 20, 5, 80, 120, 100u, 100u},
      {0, 0, 50, 50, 1u, 60, 60, 100, 100, 100u, 100u},
      {-10, -10, 200, 200, 0u, 0, 0, 0, 0, 64u, 48u},
  };
  for (const auto& c : clCases) {
    cmds.push_back("CLEAR_CLIP " + std::to_string(c.vl) + " " + std::to_string(c.vt) + " " +
                   std::to_string(c.vr) + " " + std::to_string(c.vb) + " " +
                   std::to_string(c.hasCr) + " " + std::to_string(c.cl) + " " +
                   std::to_string(c.ct) + " " + std::to_string(c.cr) + " " + std::to_string(c.cb) +
                   " " + std::to_string(c.w) + " " + std::to_string(c.h));
  }
  struct StretchCase {
    unsigned sD, dD, cm, sW, sH, dW, dH, sR, dR, sS, dS;
  };
  const std::vector<StretchCase> stCases{
      {0u, 0u, 1u, 64u, 64u, 64u, 64u, 0u, 0u, 1u, 1u},
      {0u, 0u, 1u, 64u, 64u, 32u, 32u, 0u, 0u, 1u, 1u},
      {1u, 1u, 1u, 64u, 64u, 64u, 64u, 0u, 0u, 1u, 1u},
      {1u, 1u, 1u, 64u, 64u, 32u, 32u, 0u, 0u, 1u, 1u},
      {0u, 0u, 1u, 64u, 64u, 64u, 64u, 0u, 0u, 4u, 1u},
      {0u, 0u, 1u, 64u, 64u, 64u, 64u, 1u, 0u, 4u, 1u},
      {0u, 0u, 1u, 0u, 64u, 64u, 64u, 0u, 0u, 1u, 1u},
  };
  for (const auto& c : stCases) {
    cmds.push_back("STRETCH_PATH " + std::to_string(c.sD) + " " + std::to_string(c.dD) + " " +
                   std::to_string(c.cm) + " " + std::to_string(c.sW) + " " + std::to_string(c.sH) +
                   " " + std::to_string(c.dW) + " " + std::to_string(c.dH) + " " +
                   std::to_string(c.sR) + " " + std::to_string(c.dR) + " " + std::to_string(c.sS) +
                   " " + std::to_string(c.dS));
  }

  // R-VERIF-39: PP_VALID & RESETEX_MODE
  struct PpCase {
    std::uint32_t sw, bb, iv, mt, mq;
    unsigned ex;
  };
  const std::vector<PpCase> ppCases{
      {1u, 1u, 1u, 0u, 0u, 0u},  {5u, 1u, 1u, 0u, 0u, 0u}, {5u, 1u, 1u, 0u, 0u, 1u},
      {4u, 1u, 1u, 0u, 0u, 1u},  {1u, 4u, 1u, 0u, 0u, 0u}, {1u, 30u, 1u, 0u, 0u, 1u},
      {1u, 31u, 1u, 0u, 0u, 1u}, {3u, 2u, 1u, 0u, 0u, 0u}, {3u, 1u, 0x80000000u, 0u, 0u, 0u},
      {1u, 1u, 3u, 0u, 0u, 0u},  {2u, 1u, 1u, 2u, 0u, 0u}, {1u, 1u, 1u, 2u, 0u, 0u},
      {1u, 1u, 1u, 0u, 1u, 0u},
  };
  for (const auto& c : ppCases) {
    cmds.push_back("PP_VALID " + std::to_string(c.sw) + " " + std::to_string(c.bb) + " " +
                   std::to_string(c.iv) + " " + std::to_string(c.mt) + " " + std::to_string(c.mq) +
                   " " + std::to_string(c.ex));
  }
  struct RxCase {
    unsigned win, hm, ms, es, mw, mh, pw, ph;
  };
  const std::vector<RxCase> rxCases{
      {1u, 0u, 0u, 24u, 0u, 0u, 800u, 600u},      {1u, 1u, 24u, 24u, 800u, 600u, 800u, 600u},
      {0u, 0u, 0u, 24u, 0u, 0u, 800u, 600u},      {0u, 1u, 24u, 24u, 800u, 600u, 800u, 600u},
      {0u, 1u, 20u, 24u, 800u, 600u, 800u, 600u}, {0u, 1u, 24u, 24u, 640u, 480u, 800u, 600u},
  };
  for (const auto& c : rxCases) {
    cmds.push_back("RESETEX_MODE " + std::to_string(c.win) + " " + std::to_string(c.hm) + " " +
                   std::to_string(c.ms) + " " + std::to_string(c.es) + " " + std::to_string(c.mw) +
                   " " + std::to_string(c.mh) + " " + std::to_string(c.pw) + " " +
                   std::to_string(c.ph));
  }

  // R-VERIF-40: MAT_MULT_XFORM
  const std::vector<std::pair<int, int>> matCases{{10, 2}, {-5, 3}, {7, 1}, {0, 4}};
  for (const auto& [tx, sx] : matCases) {
    cmds.push_back("MAT_MULT_XFORM " + std::to_string(tx) + " " + std::to_string(sx));
  }

  const auto responses = queryOracle(oraclePath, cmds, totalQueries);
  std::size_t idx = 0u;

  for (std::uint32_t vb : vbModes) {
    for (unsigned ie = 0u; ie < 2u; ++ie) {
      unsigned expUp = 99u;
      CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u", &expUp), 1);
      CHECK_EQ(shaders::generated::blendMatrixUploadCount(vb, ie != 0u), expUp);
      for (unsigned hw = 0u; hw < 2u; ++hw) {
        for (unsigned hi = 0u; hi < 2u; ++hi) {
          unsigned eKind = 99u, eWc = 99u, eIx = 99u;
          CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u %u %u", &eKind, &eWc, &eIx), 3);
          const auto plan =
              shaders::generated::resolveVertexBlendPlan(vb, ie != 0u, hw != 0u, hi != 0u);
          unsigned gKind = 99u, gWc = 0u, gIx = 0u;
          if (std::holds_alternative<shaders::generated::VertexBlendDisabled>(plan)) {
            gKind = 0u;
          } else if (std::holds_alternative<shaders::generated::VertexBlendIndexedRigid>(plan)) {
            gKind = 1u;
            gIx = 1u;
          } else if (const auto* w = std::get_if<shaders::generated::VertexBlendWeighted>(&plan)) {
            gKind = 2u;
            gWc = w->weightCount;
            gIx = w->indexed ? 1u : 0u;
          }
          CHECK_EQ(gKind, eKind);
          CHECK_EQ(gWc, eWc);
          CHECK_EQ(gIx, eIx);
        }
      }
    }
  }
  for (unsigned a = 0u; a < 2u; ++a) {
    for (unsigned b = 0u; b < 2u; ++b) {
      unsigned expSp = 99u, expSc = 99u;
      CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u", &expSp), 1);
      CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u", &expSc), 1);
      CHECK_EQ(shaders::generated::pointSpriteActive(a != 0u, b != 0u) ? 1u : 0u, expSp);
      CHECK_EQ(shaders::generated::pointScaleActive(a != 0u, b != 0u) ? 1u : 0u, expSc);
    }
  }
  for (const auto& c : scCases) {
    unsigned long long ex = 0, ey = 0, ew = 0, eh = 0;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%llu %llu %llu %llu", &ex, &ey, &ew, &eh), 4);
    const auto got =
        convert::generated::clampMetalScissorRect(c.en != 0u, c.l, c.t, c.r, c.b, c.w, c.h);
    CHECK_EQ(got.x, ex);
    CHECK_EQ(got.y, ey);
    CHECK_EQ(got.width, ew);
    CHECK_EQ(got.height, eh);
  }
  for (const auto& c : clCases) {
    unsigned eOk = 99u;
    unsigned long long ex = 0, ey = 0, ew = 0, eh = 0;
    CHECK_EQ(
        std::sscanf(responses[idx++].c_str(), "%u %llu %llu %llu %llu", &eOk, &ex, &ey, &ew, &eh),
        5);
    const auto got = convert::generated::computeClearClipRect(c.vl, c.vt, c.vr, c.vb, c.hasCr != 0u,
                                                              c.cl, c.ct, c.cr, c.cb, c.w, c.h);
    CHECK_EQ(got.has_value() ? 1u : 0u, eOk);
    if (got) {
      CHECK_EQ(got->x, ex);
      CHECK_EQ(got->y, ey);
      CHECK_EQ(got->width, ew);
      CHECK_EQ(got->height, eh);
    }
  }
  for (const auto& c : stCases) {
    unsigned ePath = 99u;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u", &ePath), 1);
    const auto got =
        convert::generated::classifyStretchRectPath(c.sD != 0u, c.dD != 0u, c.cm != 0u, c.sW, c.sH,
                                                    c.dW, c.dH, c.sR != 0u, c.dR != 0u, c.sS, c.dS);
    CHECK_EQ(static_cast<unsigned>(got), ePath);
  }
  for (const auto& c : ppCases) {
    unsigned eRes = 99u;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u", &eRes), 1);
    const auto got =
        dxmt9::d3d9::generated::validatePresentParameters(c.sw, c.bb, c.iv, c.mt, c.mq, c.ex != 0u);
    CHECK_EQ(static_cast<unsigned>(got), eRes);
  }
  for (const auto& c : rxCases) {
    unsigned eOk = 99u;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u", &eOk), 1);
    CHECK_EQ(dxmt9::d3d9::generated::validateResetExMode(c.win != 0u, c.hm != 0u, c.ms, c.es, c.mw,
                                                         c.mh, c.pw, c.ph)
                 ? 1u
                 : 0u,
             eOk);
  }
  for (const auto& [tx, sx] : matCases) {
    int eVx = 0, eR3x = 0;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%d %d", &eVx, &eR3x), 2);
    const float cur[16] = {
        1.f, 0.f, 0.f, 0.f, 0.f, 1.f, 0.f, 0.f, 0.f, 0.f, 1.f, 0.f, static_cast<float>(tx),
        0.f, 0.f, 1.f};
    const float arg[16] = {static_cast<float>(sx),
                           0.f,
                           0.f,
                           0.f,
                           0.f,
                           static_cast<float>(sx),
                           0.f,
                           0.f,
                           0.f,
                           0.f,
                           static_cast<float>(sx),
                           0.f,
                           0.f,
                           0.f,
                           0.f,
                           1.f};
    float out[16]{};
    dxmt9::d3d9::generated::multiplyTransformRowMajor(cur, arg, out);
    const int gVx = static_cast<int>(out[0] + out[12]);
    const int gR3x = static_cast<int>(out[12]);
    CHECK_EQ(gVx, eVx);
    CHECK_EQ(gR3x, eR3x);
  }

  CHECK_EQ(idx, responses.size());
}

// ============================================================================
// Domain-owned formal contracts: F-SHADER-1, F-CORE-1, F-BACK-1, F-BACK-2
// ============================================================================

void testAluResourceBlendAndDrawBoundsDifferential(const std::string& oraclePath,
                                                   std::uint64_t& totalQueries) {
  std::vector<std::string> cmds;

  // F-SHADER-1: ALU_ADDR_ROUND & ALU_POW_GUARD
  for (unsigned maj = 0u; maj <= 4u; ++maj) {
    cmds.push_back("ALU_ADDR_ROUND " + std::to_string(maj));
  }
  for (unsigned h = 0u; h < 2u; ++h) {
    for (unsigned nz = 0u; nz < 2u; ++nz) {
      cmds.push_back("ALU_POW_GUARD " + std::to_string(h) + " " + std::to_string(nz));
    }
  }

  // F-CORE-1: RES_MIP_CNT, RES_AUTOGEN, RES_POOL_USAGE, RES_SHARED
  struct MipCase {
    std::uint32_t lv, us, w, h, d;
  };
  const std::vector<MipCase> mipCases{
      {0u, 0u, 64u, 64u, 1u},   {0u, 0x400u, 64u, 64u, 1u}, {1u, 0u, 64u, 64u, 1u},
      {7u, 0u, 64u, 64u, 1u},   {8u, 0u, 64u, 64u, 1u},     {0u, 0u, 0u, 64u, 1u},
      {0u, 0u, 128u, 32u, 16u}, {3u, 0u, 1u, 1u, 1u},
  };
  for (const auto& c : mipCases) {
    cmds.push_back("RES_MIP_CNT " + std::to_string(c.lv) + " " + std::to_string(c.us) + " " +
                   std::to_string(c.w) + " " + std::to_string(c.h) + " " + std::to_string(c.d));
  }
  struct AutoCase {
    std::uint32_t us, pl, lv;
    unsigned iv;
  };
  const std::vector<AutoCase> autoCases{
      {0u, 2u, 4u, 1u},     {0x400u, 0u, 0u, 0u}, {0x400u, 0u, 1u, 0u}, {0x400u, 0u, 2u, 0u},
      {0x400u, 1u, 0u, 0u}, {0x400u, 2u, 0u, 0u}, {0x400u, 3u, 0u, 0u}, {0x400u, 0u, 1u, 1u},
  };
  for (const auto& c : autoCases) {
    cmds.push_back("RES_AUTOGEN " + std::to_string(c.us) + " " + std::to_string(c.pl) + " " +
                   std::to_string(c.lv) + " " + std::to_string(c.iv));
  }
  const std::vector<std::uint32_t> poolUsages{0u, 1u, 2u, 0x200u, 0x201u};
  for (unsigned kind = 0u; kind < 8u; ++kind) {
    for (unsigned ext = 0u; ext < 2u; ++ext) {
      for (unsigned pool = 0u; pool <= 4u; ++pool) {
        for (std::uint32_t us : poolUsages) {
          cmds.push_back("RES_POOL_USAGE " + std::to_string(kind) + " " + std::to_string(ext) +
                         " " + std::to_string(pool) + " " + std::to_string(us));
        }
      }
    }
  }
  struct ShCase {
    unsigned kind, ext, hh, pool, lv;
  };
  const std::vector<ShCase> shCases{
      {0u, 0u, 0u, 0u, 1u}, {0u, 0u, 1u, 0u, 1u}, {0u, 1u, 1u, 0u, 1u}, {0u, 1u, 1u, 2u, 1u},
      {0u, 1u, 1u, 2u, 0u}, {0u, 1u, 1u, 2u, 2u}, {1u, 1u, 1u, 2u, 1u}, {2u, 1u, 1u, 2u, 1u},
      {3u, 1u, 1u, 0u, 1u}, {3u, 1u, 1u, 2u, 1u}, {4u, 0u, 1u, 0u, 1u}, {4u, 1u, 1u, 1u, 1u},
      {5u, 1u, 1u, 2u, 1u}, {5u, 1u, 1u, 3u, 1u}, {6u, 1u, 1u, 0u, 1u}, {7u, 0u, 1u, 0u, 1u},
  };
  for (const auto& c : shCases) {
    cmds.push_back("RES_SHARED " + std::to_string(c.kind) + " " + std::to_string(c.ext) + " " +
                   std::to_string(c.hh) + " " + std::to_string(c.pool) + " " +
                   std::to_string(c.lv));
  }

  // F-BACK-1: BLEND_KEY & MS_MASK_A2C
  struct BlendCase {
    std::uint32_t fmt, bl, sep, ro, ao, sr, dr, sa, da, wm;
  };
  const std::vector<BlendCase> blendCases{
      {0u, 1u, 1u, 2u, 3u, 5u, 6u, 7u, 8u, 0xffffffffu},
      {80u, 0u, 1u, 2u, 3u, 5u, 6u, 7u, 8u, 0xffffffffu},
      {80u, 1u, 0u, 1u, 3u, 12u, 1u, 2u, 1u, 0xfu},
      {80u, 1u, 1u, 1u, 2u, 12u, 1u, 2u, 1u, 0xffffffffu},
      {80u, 1u, 1u, 1u, 2u, 5u, 6u, 13u, 1u, 0x35u},
  };
  for (const auto& c : blendCases) {
    cmds.push_back("BLEND_KEY " + std::to_string(c.fmt) + " " + std::to_string(c.bl) + " " +
                   std::to_string(c.sep) + " " + std::to_string(c.ro) + " " + std::to_string(c.ao) +
                   " " + std::to_string(c.sr) + " " + std::to_string(c.dr) + " " +
                   std::to_string(c.sa) + " " + std::to_string(c.da) + " " + std::to_string(c.wm));
  }
  struct MsA2cCase {
    std::uint32_t sc, rm, ty, ps;
  };
  const std::vector<MsA2cCase> msCases{
      {1u, 0u, 0u, 0u},
      {4u, 0x5u, core::kFourCcAtoc, 0u},
      {4u, 0xfu, core::kFourCcA2M1, 0u},
      {4u, 0x1fu, 0u, core::kFourCcA2M1},
      {8u, 0x7fu, core::kFourCcA2M0, core::kFourCcA2M0},
      {32u, 0xffffffffu, 0u, 0u},
      {32u, 0xfffffffeu, 0u, 0u},
  };
  for (const auto& c : msCases) {
    cmds.push_back("MS_MASK_A2C " + std::to_string(c.sc) + " " + std::to_string(c.rm) + " " +
                   std::to_string(c.ty) + " " + std::to_string(c.ps));
  }

  // F-BACK-2: DRAW_BOUNDS
  struct DrawCase {
    std::uint32_t pr, fi;
    std::uint64_t ib;
    unsigned wd, ix;
    std::int32_t bv;
    std::uint32_t fr;
  };
  const std::vector<DrawCase> drawCases{
      {0u, 0u, 64u, 0u, 1u, 0, 1u},           {2u, 0u, 12u, 0u, 0u, -4, 0x40000008u},
      {2u, 0u, 12u, 0u, 1u, -4, 0x40000008u}, {2u, 0u, 24u, 1u, 1u, 10, 0x40000000u},
      {2u, 1u, 24u, 1u, 1u, 0, 0x80000002u},  {2u, 1u, 28u, 1u, 1u, 0, 1u},
  };
  for (const auto& c : drawCases) {
    cmds.push_back("DRAW_BOUNDS " + std::to_string(c.pr) + " " + std::to_string(c.fi) + " " +
                   std::to_string(c.ib) + " " + std::to_string(c.wd) + " " + std::to_string(c.ix) +
                   " " + std::to_string(c.bv) + " " + std::to_string(c.fr));
  }

  // F-CORE-2: DEV_LIFE (exhaustive 2 * 3 * 2 * 2 * 2 * 3 = 144 tuples)
  struct DevLifeCase {
    unsigned ex, ph, oc, ins, isb, pdc;
  };
  std::vector<DevLifeCase> lifeCases;
  for (unsigned ex = 0u; ex < 2u; ++ex) {
    for (unsigned ph = 0u; ph < 3u; ++ph) {
      for (unsigned oc = 0u; oc < 2u; ++oc) {
        for (unsigned ins = 0u; ins < 2u; ++ins) {
          for (unsigned isb = 0u; isb < 2u; ++isb) {
            for (const unsigned pdc : {0u, 1u, 3u}) {
              lifeCases.push_back({ex, ph, oc, ins, isb, pdc});
              cmds.push_back("DEV_LIFE " + std::to_string(ex) + " " + std::to_string(ph) + " " +
                             std::to_string(oc) + " " + std::to_string(ins) + " " +
                             std::to_string(isb) + " " + std::to_string(pdc));
            }
          }
        }
      }
    }
  }

  // F-QUERY-1: QRY_API (10 types * 3 phases * 5 issue-flag shapes = 150 differential queries)
  struct QryApiCase {
    unsigned qt, ph, ifl, pdn, sz, gfl, gr;
  };
  std::vector<QryApiCase> qryCases;
  for (const unsigned qt : {0u, 4u, 5u, 8u, 9u, 10u, 11u, 12u, 13u, 99u}) {
    for (unsigned ph = 0u; ph < 3u; ++ph) {
      for (const unsigned ifl : {0u, 1u, 2u, 3u, 4u}) {
        const unsigned pdn = (qt + ph + ifl) & 1u;
        const unsigned sz = (ifl == 0u) ? 0u : ((ifl == 1u) ? 2u : 16u);
        const unsigned gfl = (ifl >= 3u) ? 2u : (ifl & 1u);
        const unsigned gr = (ph + ifl) & 1u;
        qryCases.push_back({qt, ph, ifl, pdn, sz, gfl, gr});
        cmds.push_back("QRY_API " + std::to_string(qt) + " " + std::to_string(ph) + " " +
                       std::to_string(ifl) + " " + std::to_string(pdn) + " " + std::to_string(sz) +
                       " " + std::to_string(gfl) + " " + std::to_string(gr));
      }
    }
  }

  // F-CAPS-1: FAC_CAPS (2 adapters * 5 devTypes * 6 format pairs = 60 differential queries)
  struct FacCapsCase {
    unsigned ad, cnt, dt, af, bf, wn, rt, ds, sm;
  };
  std::vector<FacCapsCase> facCases;
  for (const unsigned ad : {0u, 1u}) {
    for (const unsigned dt : {0u, 1u, 2u, 3u, 5u}) {
      for (const auto& pair : std::array<std::pair<unsigned, unsigned>, 6>{
               {{22u, 21u}, {22u, 22u}, {21u, 23u}, {0u, 0u}, {75u, 22u}, {23u, 23u}}}) {
        const unsigned wn = (ad + dt + pair.first) & 1u;
        const unsigned rt = (pair.first == 0u) ? 0x4C4C554Eu : pair.first;
        const unsigned ds = (dt & 1u) ? 75u : 80u;
        const unsigned sm = (dt + pair.second) % 5u;
        facCases.push_back({ad, 1u, dt, pair.first, pair.second, wn, rt, ds, sm});
        cmds.push_back("FAC_CAPS " + std::to_string(ad) + " 1 " + std::to_string(dt) + " " +
                       std::to_string(pair.first) + " " + std::to_string(pair.second) + " " +
                       std::to_string(wn) + " " + std::to_string(rt) + " " + std::to_string(ds) +
                       " " + std::to_string(sm));
      }
    }
  }

  // F-SHADER-2: D3DBC_TEX (6 SampleKinds * 2 projected * 4 TexDims = 48 exhaustive tuples)
  struct D3dbcTexCase {
    std::uint32_t hdr;
    unsigned isVs, sk, prj, dim, isPx, opk, maj, ctl;
  };
  std::vector<D3dbcTexCase> d3dbcTexCases;
  const std::array<std::uint32_t, 6> hdrs{0xFFFE0101u, 0xFFFE0300u, 0xFFFF0200u,
                                          0xFFFF0000u, 0xFFFE0400u, 0x12340200u};
  for (unsigned sk = 0u; sk < 6u; ++sk) {
    for (unsigned prj = 0u; prj < 2u; ++prj) {
      for (unsigned dim = 0u; dim < 4u; ++dim) {
        const std::uint32_t hdr = hdrs[sk];
        const unsigned isVs = (sk + prj) & 1u;
        const unsigned isPx = (dim + prj) & 1u;
        const unsigned opk = (sk + dim) % 3u;
        const unsigned maj = 1u + ((sk + prj) % 3u);
        const unsigned ctl = (dim + prj) % 4u;
        d3dbcTexCases.push_back({hdr, isVs, sk, prj, dim, isPx, opk, maj, ctl});
        cmds.push_back("D3DBC_TEX " + std::to_string(hdr) + " " + std::to_string(isVs) + " " +
                       std::to_string(sk) + " " + std::to_string(prj) + " " + std::to_string(dim) +
                       " " + std::to_string(isPx) + " " + std::to_string(opk) + " " +
                       std::to_string(maj) + " " + std::to_string(ctl));
      }
    }
  }

  // F-BACK-3: TEX_HEAP_PRES (60 differential tuples covering usage lattice, present ADT, heap tiers)
  struct TexHeapPresCase {
    unsigned curU, reqU, appInt;
    int ovInt;
    unsigned dv, lds, hl;
    std::uint64_t fp;
    unsigned pool, usage, live;
    std::uint64_t lSeq, cSeq;
  };
  std::vector<TexHeapPresCase> thpCases;
  const std::array<unsigned, 5> usages{0u, 1u, 4u, 16u, 21u};
  const std::array<std::uint64_t, 4> fps{0u, 4096u, 32768u, 131072u};
  for (unsigned ai = 0u; ai < 3u; ++ai) {
    for (unsigned uIdx = 0u; uIdx < 5u; ++uIdx) {
      for (unsigned fIdx = 0u; fIdx < 4u; ++fIdx) {
        const unsigned curU = usages[uIdx];
        const unsigned reqU = usages[(uIdx + fIdx + 1u) % 5u];
        const int ovInt = static_cast<int>((ai + fIdx) % 4u) - 1;  // -1, 0, 1, 2
        const unsigned dv = (uIdx == 4u) ? 1u : 0u;
        const unsigned lds = (ai + uIdx) & 1u;
        const unsigned hl = (fIdx == 3u && ai == 2u) ? 1u : 0u;
        const unsigned pool = (uIdx + fIdx) % 4u;
        const unsigned heapUsage = (uIdx == 3u) ? 0x200u : ((uIdx == 2u) ? 0x1u : 0u);
        const unsigned live = (fIdx == 0u) ? 1u : 0u;
        const std::uint64_t lSeq = 2u + fIdx;
        const std::uint64_t cSeq = 3u + ai;
        thpCases.push_back(
            {curU, reqU, ai, ovInt, dv, lds, hl, fps[fIdx], pool, heapUsage, live, lSeq, cSeq});
        cmds.push_back("TEX_HEAP_PRES " + std::to_string(curU) + " " + std::to_string(reqU) + " " +
                       std::to_string(ai) + " " + std::to_string(ovInt) + " " + std::to_string(dv) +
                       " " + std::to_string(lds) + " " + std::to_string(hl) + " " +
                       std::to_string(fps[fIdx]) + " " + std::to_string(pool) + " " +
                       std::to_string(heapUsage) + " " + std::to_string(live) + " " +
                       std::to_string(lSeq) + " " + std::to_string(cSeq));
      }
    }
  }

  // F-WSI-1: WSI_LIFE (64 tuples covering all 2^5 adapter caps/headless + protocol/release states)
  struct WsiLifeCase {
    unsigned ux, ow, es, lg, ul, hl, prot;
    std::uint64_t hwnd, sTok, lTok;
    unsigned dc, q, ra, claims;
  };
  std::vector<WsiLifeCase> wsiCases;
  for (unsigned mask = 0u; mask < 64u; ++mask) {
    const unsigned ux = (mask >> 0) & 1u;
    const unsigned ow = (mask >> 1) & 1u;
    const unsigned es = (mask >> 2) & 1u;
    const unsigned lg = (mask >> 3) & 1u;
    const unsigned ul = (mask >> 4) & 1u;
    const unsigned hl = (mask >> 5) & 1u;
    const unsigned prot = mask % 4u;
    const std::uint64_t hwnd = (mask % 5u == 0u) ? 0u : 0x100u;
    const std::uint64_t sTok = ((mask / 2u) % 3u == 0u) ? 0u : 0x200u;
    const std::uint64_t lTok = ((mask / 4u) % 3u == 0u) ? 0u : 0x300u;
    const unsigned dc = (mask >> 1) & 1u;
    const unsigned q = (mask >> 2) & 1u;
    const unsigned ra = (mask >> 3) & 1u;
    const unsigned claims = mask % 4u;
    wsiCases.push_back({ux, ow, es, lg, ul, hl, prot, hwnd, sTok, lTok, dc, q, ra, claims});
    cmds.push_back("WSI_LIFE " + std::to_string(ux) + " " + std::to_string(ow) + " " +
                   std::to_string(es) + " " + std::to_string(lg) + " " + std::to_string(ul) + " " +
                   std::to_string(hl) + " " + std::to_string(prot) + " " + std::to_string(hwnd) +
                   " " + std::to_string(sTok) + " " + std::to_string(lTok) + " " +
                   std::to_string(dc) + " " + std::to_string(q) + " " + std::to_string(ra) + " " +
                   std::to_string(claims));
  }

  // F-CFG-1: CFG_PREC (32 exhaustive tier masks * namespaces/bounds = 32 differential queries)
  struct CfgPrecCase {
    std::string key;
    int pi;
    unsigned fps, lat, sm, mask;
  };
  std::vector<CfgPrecCase> cfgCases;
  const std::array<std::string, 4> cfgKeys{"d3d9.presentinterval", "dxmt9.borderless", "dxmt.hud",
                                           "unknown.key"};
  const std::array<int, 4> cfgPis{-2, -1, 4, 5};
  for (unsigned mask = 0u; mask < 32u; ++mask) {
    const std::string& key = cfgKeys[mask & 3u];
    const int pi = cfgPis[(mask >> 2) & 3u];
    const unsigned fps = (mask & 1u) ? 10000u : 10001u;
    const unsigned lat = (mask & 2u) ? 16u : 17u;
    const unsigned sm = mask % 5u;
    cfgCases.push_back({key, pi, fps, lat, sm, mask});
    const unsigned bh = (mask >> 0) & 1u;
    const unsigned gh = (mask >> 1) & 1u;
    const unsigned ah = (mask >> 2) & 1u;
    const unsigned ih = (mask >> 3) & 1u;
    const unsigned eh = (mask >> 4) & 1u;
    cmds.push_back("CFG_PREC " + key + " " + std::to_string(pi) + " " + std::to_string(fps) + " " +
                   std::to_string(lat) + " " + std::to_string(sm) + " " + std::to_string(bh) +
                   " 10 " + std::to_string(gh) + " 20 " + std::to_string(ah) + " 30 " +
                   std::to_string(ih) + " 40 " + std::to_string(eh) + " 50");
  }

  // F-BACK-4 & F-REC-1.1: PSO_ARCH_CACHE (32 tuples: clean + every single-bit diagnostic override *
  // MSL/AIR + snapshot cache epoch/hash/dirty matrix)
  struct PsoArchCacheCase {
    unsigned fm, air, eEp, cEp, eH, cH, dirty;
  };
  std::vector<PsoArchCacheCase> pacCases;
  for (unsigned i = 0u; i < 16u; ++i) {
    const unsigned fm = (i == 0u) ? 1u : ((i == 1u) ? 0u : (1u | (1u << (i - 1u))));
    for (unsigned air = 0u; air < 2u; ++air) {
      const unsigned eEp = 5u;
      const unsigned cEp = (i & 1u) ? 6u : 5u;
      const unsigned eH = 100u + i;
      const unsigned cH = (i & 2u) ? (101u + i) : eH;
      const unsigned dirty = (i & 4u) ? 1u : 0u;
      pacCases.push_back({fm, air, eEp, cEp, eH, cH, dirty});
      cmds.push_back("PSO_ARCH_CACHE " + std::to_string(fm) + " " + std::to_string(air) + " " +
                     std::to_string(eEp) + " " + std::to_string(cEp) + " " + std::to_string(eH) +
                     " " + std::to_string(cH) + " " + std::to_string(dirty));
    }
  }

  // F-CORE-3: COM_VRAM (12 packed states * 4 actions = 48 differential queries)
  struct ComVramCase {
    std::uint32_t packed;
    unsigned act, pool, imp;
    std::uint32_t mib;
    std::uint64_t used;
  };
  std::vector<ComVramCase> comVramCases;
  const std::array<std::uint32_t, 6> packedVals{0u, 1u, 2u, 0x7FFFFFFFu, 0x80000000u, 0x80000001u};
  const std::array<std::uint32_t, 6> mibVals{0u, 32u, 64u, 2048u, 4095u, 8192u};
  for (std::size_t pi = 0u; pi < packedVals.size(); ++pi) {
    for (unsigned act = 0u; act < 4u; ++act) {
      for (unsigned imp = 0u; imp < 2u; ++imp) {
        const unsigned pool = static_cast<unsigned>((pi + act) % 4u);
        const std::uint32_t mib = mibVals[(pi + act + imp) % mibVals.size()];
        const std::uint64_t used =
            (imp == 0u) ? (static_cast<std::uint64_t>(act) * 33554432ull) : 5000000000ull;
        comVramCases.push_back({packedVals[pi], act, pool, imp, mib, used});
        cmds.push_back("COM_VRAM " + std::to_string(packedVals[pi]) + " " + std::to_string(act) +
                       " " + std::to_string(pool) + " " + std::to_string(imp) + " " +
                       std::to_string(mib) + " " + std::to_string(used));
      }
    }
  }

  // F-BACK-5.1: FLAT_CODEC (32 tuples covering opcodes 0..24, 4B/8B alignment, OP_WRAP, producer
  // identity)
  struct FlatCodecCase {
    unsigned op, pb, rb, cb, cap, fe, le, fs, ls;
  };
  std::vector<FlatCodecCase> flatCodecCases;
  const std::array<unsigned, 8> ops{0u, 1u, 5u, 12u, 22u, 23u, 24u, 0xFFFFu};
  const std::array<unsigned, 4> pbs{0u, 2u, 4u, 8u};
  for (std::size_t oi = 0u; oi < ops.size(); ++oi) {
    for (std::size_t pi = 0u; pi < pbs.size(); ++pi) {
      const unsigned op = ops[oi];
      const unsigned pb = pbs[pi];
      const unsigned rb = (pi & 1u) ? 16u : 32u;
      const unsigned cb = (oi & 1u) ? 96u : 112u;
      const unsigned cap = 128u;
      const unsigned fe = (oi == 0u) ? 0u : 1u;
      const unsigned le = (oi == 0u) ? 0u : ((pi == 1u) ? 0u : 5u);
      const unsigned fs = (oi == 0u) ? 0u : 2u;
      const unsigned ls = (oi == 0u) ? 0u : ((pi == 3u) ? 1u : 6u);
      flatCodecCases.push_back({op, pb, rb, cb, cap, fe, le, fs, ls});
      cmds.push_back("FLAT_CODEC " + std::to_string(op) + " " + std::to_string(pb) + " " +
                     std::to_string(rb) + " " + std::to_string(cb) + " " + std::to_string(cap) +
                     " " + std::to_string(fe) + " " + std::to_string(le) + " " +
                     std::to_string(fs) + " " + std::to_string(ls));
    }
  }

  // F-REC-1.2 & F-BACK-5.2: CROSS_REFINE (36 tuples: 3 UpKinds * 2 admitted * 3 policies * 2
  // passBoundary)
  struct CrossRefineCase {
    unsigned uk, adm, pol, mr, pb, sub, rec, cap;
  };
  std::vector<CrossRefineCase> crCases;
  for (unsigned uk = 0u; uk < 3u; ++uk) {
    for (unsigned adm = 0u; adm < 2u; ++adm) {
      for (unsigned pol = 0u; pol < 3u; ++pol) {
        for (unsigned pb = 0u; pb < 2u; ++pb) {
          const unsigned mr = (uk + pb) & 1u;
          const unsigned sub = uk;
          const unsigned rec = 2u + adm + pb;
          const unsigned cap = (adm == 0u) ? 0u : 2u;
          crCases.push_back({uk, adm, pol, mr, pb, sub, rec, cap});
          cmds.push_back("CROSS_REFINE " + std::to_string(uk) + " " + std::to_string(adm) + " " +
                         std::to_string(pol) + " " + std::to_string(mr) + " " + std::to_string(pb) +
                         " " + std::to_string(sub) + " " + std::to_string(rec) + " " +
                         std::to_string(cap));
        }
      }
    }
  }

  // F-TRACE-1 & F-CORE-4.2: TRACE_HR (16 tuples covering all 12 known HRESULTs + unknown wire
  // codes + causal bracket + retention eviction)
  struct TraceHrCase {
    std::int64_t tsA, tsB, unc;
    unsigned rc, lo;
    std::uint32_t rawHr;
  };
  const std::vector<TraceHrCase> traceHrCases{
      {100, 105, 10, 0u, 0u, static_cast<std::uint32_t>(core::D3D_OK)},
      {100, 100, 0, 1u, 0u, static_cast<std::uint32_t>(core::S_FALSE)},
      {110, 105, 5, 0u, 1u, static_cast<std::uint32_t>(core::S_PRESENT_OCCLUDED)},
      {111, 105, 5, 1u, 1u, static_cast<std::uint32_t>(core::D3DERR_INVALIDCALL)},
      {50, 40, 10, 0u, 0u, static_cast<std::uint32_t>(core::D3DERR_NOTAVAILABLE)},
      {51, 40, 10, 2u, 0u, static_cast<std::uint32_t>(core::D3DERR_DEVICELOST)},
      {0, 0, 0, 0u, 0u, static_cast<std::uint32_t>(core::D3DERR_DEVICENOTRESET)},
      {10, 5, 0, 0u, 1u, static_cast<std::uint32_t>(core::D3DERR_NOTFOUND)},
      {100, 200, 1000, 0u, 0u, 0x8876017Cu},
      {200, 100, 50, 3u, 0u, static_cast<std::uint32_t>(core::E_OUTOFMEMORY)},
      {1000, 1000, 1000, 0u, 0u, static_cast<std::uint32_t>(core::E_NOTIMPL)},
      {1001, 1000, 0, 0u, 1u, 0x80004005u},
      {500, 500, 10, 0u, 0u, 0x0000DEADu},
      {500, 400, 10, 1u, 0u, 0x00000002u},
      {0, 10, 0, 0u, 0u, 0xFFFFFFFFu},
      {20, 10, 10, 0u, 0u, 0x12345678u},
  };
  for (const auto& c : traceHrCases) {
    cmds.push_back("TRACE_HR " + std::to_string(c.tsA) + " " + std::to_string(c.tsB) + " " +
                   std::to_string(c.unc) + " " + std::to_string(c.rc) + " " + std::to_string(c.lo) +
                   " " + std::to_string(c.rawHr));
  }

  const auto responses = queryOracle(oraclePath, cmds, totalQueries);
  std::size_t idx = 0u;

  for (unsigned maj = 0u; maj <= 4u; ++maj) {
    unsigned exp = 99u;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u", &exp), 1);
    CHECK_EQ(static_cast<unsigned>(shaders::generated::resolveAddressRoundMode(maj)), exp);
  }
  for (unsigned h = 0u; h < 2u; ++h) {
    for (unsigned nz = 0u; nz < 2u; ++nz) {
      unsigned exp = 99u;
      CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u", &exp), 1);
      CHECK_EQ(shaders::generated::powExponentNeedsZeroGuard(h != 0u, nz != 0u) ? 1u : 0u, exp);
    }
  }
  for (const auto& c : mipCases) {
    unsigned eFull = 0u, eSeed = 0u, eValid = 99u;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u %u %u", &eFull, &eSeed, &eValid), 3);
    const std::uint32_t mn = std::min(c.w, std::min(c.h, c.d));
    const std::uint32_t mx = std::max(c.w, std::max(c.h, c.d));
    CHECK_EQ(dxmt9::d3d9::generated::fullMipLevelCount(mx), eFull);
    CHECK_EQ(dxmt9::d3d9::generated::seedTextureLevelCount(c.lv, c.us, c.w, c.h, c.d), eSeed);
    CHECK_EQ(dxmt9::d3d9::generated::validateTextureLevels(mn, mx, c.lv) ? 1u : 0u, eValid);
  }
  for (const auto& c : autoCases) {
    unsigned exp = 99u;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u", &exp), 1);
    CHECK_EQ(dxmt9::d3d9::generated::validateAutogenTexture(c.us, c.pl, c.lv, c.iv != 0u) ? 1u : 0u,
             exp);
  }
  for (unsigned kind = 0u; kind < 8u; ++kind) {
    for (unsigned ext = 0u; ext < 2u; ++ext) {
      for (unsigned pool = 0u; pool <= 4u; ++pool) {
        for (std::uint32_t us : poolUsages) {
          unsigned exp = 99u;
          CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u", &exp), 1);
          CHECK_EQ(dxmt9::d3d9::generated::validateResourcePoolAndUsage(
                       static_cast<dxmt9::d3d9::generated::ResourceKind>(kind), ext != 0u, pool, us)
                       ? 1u
                       : 0u,
                   exp);
        }
      }
    }
  }
  for (const auto& c : shCases) {
    unsigned exp = 99u;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u", &exp), 1);
    CHECK_EQ(static_cast<unsigned>(dxmt9::d3d9::generated::validateSharedHandle(
                 static_cast<dxmt9::d3d9::generated::ResourceKind>(c.kind), c.ext != 0u, c.hh != 0u,
                 c.pool, c.lv)),
             exp);
  }
  for (const auto& c : blendCases) {
    unsigned eFmt = 0u, eBl = 0u, eRo = 0u, eAo = 0u, eSr = 0u, eDr = 0u, eSa = 0u, eDa = 0u,
             eWm = 0u;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u %u %u %u %u %u %u %u %u", &eFmt, &eBl, &eRo,
                         &eAo, &eSr, &eDr, &eSa, &eDa, &eWm),
             9);
    const auto g = convert::generated::resolveBlendKey(c.fmt, c.bl != 0u, c.sep != 0u, c.ro, c.ao,
                                                       c.sr, c.dr, c.sa, c.da, c.wm);
    CHECK_EQ(g.pixelFormat, eFmt);
    CHECK_EQ(g.blendingEnabled ? 1u : 0u, eBl);
    CHECK_EQ(g.rgbBlendOperation, eRo);
    CHECK_EQ(g.alphaBlendOperation, eAo);
    CHECK_EQ(g.sourceRGBBlendFactor, eSr);
    CHECK_EQ(g.destinationRGBBlendFactor, eDr);
    CHECK_EQ(g.sourceAlphaBlendFactor, eSa);
    CHECK_EQ(g.destinationAlphaBlendFactor, eDa);
    CHECK_EQ(g.colorWriteMask, eWm);
    // Also verify production pipeline::detail::canonicalizeBlendAttachmentKey idempotence & mask.
    pipeline::BlendAttachmentKey prod{};
    prod.pixelFormat = g.pixelFormat;
    prod.blendingEnabled = g.blendingEnabled;
    prod.rgbBlendOperation = g.rgbBlendOperation;
    prod.alphaBlendOperation = g.alphaBlendOperation;
    prod.sourceRGBBlendFactor = g.sourceRGBBlendFactor;
    prod.destinationRGBBlendFactor = g.destinationRGBBlendFactor;
    prod.sourceAlphaBlendFactor = g.sourceAlphaBlendFactor;
    prod.destinationAlphaBlendFactor = g.destinationAlphaBlendFactor;
    prod.colorWriteMask = c.wm;
    const auto canon = pipeline::detail::canonicalizeBlendAttachmentKey(prod);
    CHECK_EQ(canon.colorWriteMask, eWm);
  }
  for (const auto& c : msCases) {
    unsigned eMs = 99u, eA2c = 99u;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u %u", &eMs, &eA2c), 2);
    CHECK_EQ(convert::generated::multisampleMaskActive(c.sc, c.rm) ? 1u : 0u, eMs);
    CHECK_EQ(convert::generated::alphaToCoverageEnabled(c.ty, c.ps) ? 1u : 0u, eA2c);
    CHECK_EQ(core::isAlphaToCoverageEnabled(c.ty, c.ps) ? 1u : 0u, eA2c);
  }
  for (const auto& c : drawCases) {
    unsigned eFit = 99u, eInst = 0u, eStg = 99u;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u %u %u", &eFit, &eInst, &eStg), 3);
    CHECK_EQ(direct_wire::indexedTrianglesFit(c.pr, c.fi, c.ib, c.wd != 0u) ? 1u : 0u, eFit);
    CHECK_EQ(direct_wire::generated::resolveDrawInstanceCount(c.ix != 0u, c.fr), eInst);
    CHECK_EQ(direct_wire::generated::stageInAllowedForDraw(c.ix != 0u, c.bv, c.fr) ? 1u : 0u, eStg);
  }
  for (const auto& c : lifeCases) {
    unsigned eCoop = 99u, eSt = 99u, eShr = 99u, eNins = 99u, ePblk = 99u, eFnr = 99u;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u %u %u %u %u %u", &eCoop, &eSt, &eShr, &eNins,
                         &ePblk, &eFnr),
             6);
    const auto phase = static_cast<dxmt9::d3d9::generated::DevicePhase>(c.ph);
    const bool isEx = c.ex != 0u;
    CHECK_EQ(static_cast<unsigned>(dxmt9::d3d9::generated::queryCooperativeLevel(isEx, phase)),
             eCoop);
    CHECK_EQ(
        static_cast<unsigned>(dxmt9::d3d9::generated::queryCheckDeviceState(phase, c.oc != 0u)),
        eSt);
    const auto step =
        dxmt9::d3d9::generated::stepSceneToggle(isEx, phase, c.ins != 0u, c.isb != 0u);
    CHECK_EQ(static_cast<unsigned>(step.outcome), eShr);
    CHECK_EQ(step.inScene ? 1u : 0u, eNins);
    CHECK_EQ(dxmt9::d3d9::generated::resetPoolDefaultBlocked(isEx, c.pdc) ? 1u : 0u, ePblk);
    CHECK_EQ(dxmt9::d3d9::generated::resetFailureEntersNotReset(isEx) ? 1u : 0u, eFnr);
  }
  for (const auto& c : qryCases) {
    unsigned eDsz = 99u, eIout = 99u, eNph = 99u, eGout = 99u, eCpy = 99u;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u %u %u %u %u", &eDsz, &eIout, &eNph, &eGout,
                         &eCpy),
             5);
    const std::uint32_t dsz = dxmt9::d3d9::generated::queryDataSize(c.qt);
    CHECK_EQ(dsz, eDsz);
    const auto phase = static_cast<dxmt9::d3d9::generated::QueryApiPhase>(c.ph);
    const auto step = dxmt9::d3d9::generated::stepQueryApi(c.qt, phase, c.ifl);
    CHECK_EQ(static_cast<unsigned>(step.outcome), eIout);
    CHECK_EQ(static_cast<unsigned>(step.nextPhase), eNph);
    const auto gd = dxmt9::d3d9::generated::classifyQueryGetData(phase, c.pdn != 0u, c.sz, dsz,
                                                                 c.gfl, c.gr != 0u);
    CHECK_EQ(static_cast<unsigned>(gd.outcome), eGout);
    CHECK_EQ(gd.copyBytes, eCpy);
  }
  for (const auto& c : facCases) {
    unsigned eG = 99u, eCdt = 99u, eCds = 99u, eCcv = 99u, eVs20 = 99u, ePs20 = 99u;
    std::uint32_t eVs = 0u, ePs = 0u;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u %u %u %u %" SCNu32 " %" SCNu32 " %u %u", &eG,
                         &eCdt, &eCds, &eCcv, &eVs, &ePs, &eVs20, &ePs20),
             8);
    CHECK_EQ(static_cast<unsigned>(
                 dxmt9::d3d9::generated::validateFactoryAdapterAndDevType(c.ad, c.cnt, c.dt)),
             eG);
    CHECK_EQ(static_cast<unsigned>(dxmt9::d3d9::generated::checkDeviceTypePair(
                 c.ad, c.cnt, c.dt, c.af, c.bf, c.wn != 0u)),
             eCdt);
    CHECK_EQ(static_cast<unsigned>(
                 dxmt9::d3d9::generated::checkDepthStencilMatch(c.ad, c.cnt, c.dt, c.rt, c.ds)),
             eCds);
    CHECK_EQ(static_cast<unsigned>(
                 dxmt9::d3d9::generated::checkFormatConversion(c.ad, c.cnt, c.dt, c.af, c.bf)),
             eCcv);
    if (eG == 0u) {
      CHECK_EQ(core::dxmt9FormatPair_isDepthStencilCompatible(c.af, c.rt, c.ds) ? 0u : 2u, eCds);
      CHECK_EQ(core::dxmt9FormatPair_canConvert(c.af, c.bf) ? 0u : 2u, eCcv);
    }
    const auto sm = dxmt9::d3d9::generated::resolveShaderModelCaps(c.sm);
    CHECK_EQ(sm.vsVersion, eVs);
    CHECK_EQ(sm.psVersion, ePs);
    CHECK_EQ(sm.supportsVs20 ? 1u : 0u, eVs20);
    CHECK_EQ(sm.supportsPs20 ? 1u : 0u, ePs20);
  }
  for (const auto& c : d3dbcTexCases) {
    unsigned eHdr = 99u, eProj = 99u, eLanes = 99u, eStage = 99u, eCtrl = 99u;
    int eDsx = 0, eDsy = 0;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u %u %u %u %u %d %d", &eHdr, &eProj, &eLanes,
                         &eStage, &eCtrl, &eDsx, &eDsy),
             7);
    CHECK_EQ(dxmt9::d3d9::generated::validateD3dbcVersionHeader(c.hdr, c.isVs != 0u) ? 1u : 0u,
             eHdr);
    CHECK_EQ(shaders::generated::shouldProjectTextureCoord(c.sk == 1u, c.prj != 0u, c.dim == 1u)
                 ? 1u
                 : 0u,
             eProj);
    CHECK_EQ(shaders::generated::sampleCoordLaneCount(c.dim), eLanes);
    CHECK_EQ(shaders::generated::stageAllowsTexOp(c.isPx != 0u, c.opk) ? 1u : 0u, eStage);
    CHECK_EQ(static_cast<unsigned>(shaders::generated::resolveTexControlsOrdinal(c.maj, c.ctl)),
             eCtrl);
    CHECK_EQ(shaders::generated::kDsxScreenPolarity, eDsx);
    CHECK_EQ(shaders::generated::kDsyScreenPolarity, eDsy);
  }
  // F-SHADER-2.1 comment-skipping scan negative control (S.T.A.L.K.E.R. CoP DBUG payload).
  {
    const std::array<std::uint32_t, 7> stream{0xFFFE0300u, (2u << 16) | 0xFFFEu, 0xFFFFFFFFu,
                                              0x0000FFFFu, 0x00000001u,          0x0000FFFFu,
                                              0x00000000u};
    std::size_t endWords = 0u;
    CHECK_EQ(static_cast<unsigned>(
                 dxmt9::d3d9::scanShaderBytecodeForEnd(stream.data(), stream.size(), &endWords)),
             static_cast<unsigned>(dxmt9::d3d9::ShaderBytecodeScanResult::EndFound));
    CHECK_EQ(endWords, 6u);
  }
  for (const auto& c : thpCases) {
    unsigned ePm = 99u, eEff = 99u, eMode = 99u, eTf = 99u, eBf = 99u, eRc = 99u;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u %u %u %u %u %u", &ePm, &eEff, &eMode, &eTf,
                         &eBf, &eRc),
             6);
    CHECK_EQ(pipeline::generated::promoteTextureUsageMask(c.curU, c.reqU), ePm);
    CHECK_EQ(pipeline::generated::resolveEffectivePresentInterval(c.appInt, c.ovInt, c.dv != 0u),
             eEff);
    const auto mode = pipeline::generated::resolvePresentPacingMode(c.appInt, c.ovInt, c.dv != 0u,
                                                                    c.lds != 0u, c.hl != 0u);
    CHECK_EQ(static_cast<unsigned>(mode.kind), eMode);
    if (c.hl == 0u) {
      const auto pacing =
          resolvePresentPacing(static_cast<core::PresentInterval>(c.appInt), c.ovInt, c.dv != 0u,
                               c.lds != 0u, 0u, util::FrameLimiterMode::Auto, 60.0);
      CHECK_EQ(pacing.displaySyncEnabled ? 1u : 0u, (eMode == 2u) ? 1u : 0u);
    }
    CHECK_EQ(static_cast<unsigned>(
                 pipeline::generated::classifyTextureHeapFamily(c.fp, c.pool, c.usage)),
             eTf);
    CHECK_EQ(
        static_cast<unsigned>(pipeline::generated::classifyBufferHeapFamily(c.fp, c.pool, c.usage)),
        eBf);
    CHECK_EQ(pipeline::generated::heapEligibleForReclaim(c.live, c.lSeq, c.cSeq) ? 1u : 0u, eRc);
  }
  for (const auto& c : wsiCases) {
    unsigned eAd = 99u, eCp = 99u, eAdopt = 99u, eRest = 99u, eRel = 99u;
    unsigned eCv = 99u, eCrem = 99u, eCrh = 99u;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u %u %u %u %u %u %u %u", &eAd, &eCp, &eAdopt,
                         &eRest, &eRel, &eCv, &eCrem, &eCrh),
             8);
    CHECK_EQ(static_cast<unsigned>(dxmt9::d3d9::generated::selectWsiAdapter(
                 c.ux != 0u, c.ow != 0u, c.es != 0u, c.lg != 0u, c.hl != 0u)),
             eAd);
    CHECK_EQ(dxmt9::d3d9::generated::selectCurrentSurfaceProtocolOrd(c.es != 0u, c.lg != 0u), eCp);
    CHECK_EQ(static_cast<unsigned>(dxmt9::wsi::selectSurfaceProtocol(c.es != 0u, c.lg != 0u)), eCp);
    dxmt9::wsi::SurfaceBindingState bs{};
    bs.protocol = static_cast<dxmt9::wsi::SurfaceProtocol>(c.prot);
    bs.hwnd = c.hwnd;
    bs.surfaceToken = c.sTok;
    bs.layerToken = c.lTok;
    bs.releaseAttempted = c.ra != 0u;
    CHECK_EQ(dxmt9::d3d9::generated::validWsiAdoptionCandidate(c.prot, c.hwnd, c.sTok, c.lTok,
                                                               c.ra != 0u)
                 ? 1u
                 : 0u,
             eAdopt);
    CHECK_EQ(dxmt9::wsi::validAdoptionCandidate(bs) ? 1u : 0u, eAdopt);
    CHECK_EQ(dxmt9::d3d9::generated::validWsiPresenterRestore(c.prot, c.hwnd, c.lTok) ? 1u : 0u,
             eRest);
    CHECK_EQ(dxmt9::wsi::validPresenterRestoreBinding(bs.protocol, c.hwnd, c.lTok) ? 1u : 0u,
             eRest);
    CHECK_EQ(dxmt9::d3d9::generated::canAttemptWsiWineRelease(c.prot, c.sTok, c.dc != 0u, c.q != 0u,
                                                              c.ra != 0u)
                 ? 1u
                 : 0u,
             eRel);
    CHECK_EQ(dxmt9::wsi::canAttemptWineRelease(bs, c.dc != 0u, c.q != 0u) ? 1u : 0u, eRel);
    const auto cl = dxmt9::wsi::releaseLegacyHostViewClaim(c.claims);
    CHECK_EQ(cl.valid ? 1u : 0u, eCv);
    CHECK_EQ(static_cast<unsigned>(cl.remainingClaims), eCrem);
    CHECK_EQ(cl.releaseHostView ? 1u : 0u, eCrh);
  }
  for (const auto& c : cfgCases) {
    unsigned eNs = 99u, eAcc = 99u, ePi = 99u, eFps = 99u, eLat = 99u, eSm = 99u, eRes = 99u;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u %u %u %u %u %u %u", &eNs, &eAcc, &ePi, &eFps,
                         &eLat, &eSm, &eRes),
             7);
    const auto ns = util::generated::classifyConfigKeyNamespace(c.key);
    CHECK_EQ(static_cast<unsigned>(ns), eNs);
    CHECK_EQ(util::generated::isAcceptedConfigNamespace(ns) ? 1u : 0u, eAcc);
    CHECK_EQ(util::generated::isValidPresentInterval(c.pi) ? 1u : 0u, ePi);
    CHECK_EQ(util::generated::isValidMaxFrameRate(c.fps) ? 1u : 0u, eFps);
    CHECK_EQ(util::generated::isValidMaxFrameLatency(c.lat) ? 1u : 0u, eLat);
    CHECK_EQ(util::generated::isValidShaderModel(c.sm) ? 1u : 0u, eSm);
    auto opt = [](bool has, unsigned v) -> std::optional<unsigned> {
      return has ? std::optional<unsigned>(v) : std::nullopt;
    };
    const unsigned resolved = util::generated::resolveFiveTierOption<unsigned>(
        99u, opt((c.mask & 1u) != 0u, 10u), opt((c.mask & 2u) != 0u, 20u),
        opt((c.mask & 4u) != 0u, 30u), opt((c.mask & 8u) != 0u, 40u),
        opt((c.mask & 16u) != 0u, 50u));
    CHECK_EQ(resolved, eRes);
  }
  // F-CFG-1 end-to-end check against parseRuntimeConfig: malformed inline entry preserves lower
  // tier, and dxmt.* key is cleanly rejected without mutating sibling keys.
  {
    std::vector<std::string> warns;
    const auto cfg = util::parseRuntimeConfig(
        "d3d9.presentInterval = 2\ndxmt.hud = false\n",
        "d3d9.presentInterval = 99; d3d9.maxFrameLatency = 4", "game.exe",
        [](std::string_view) { return std::nullopt; }, &warns);
    CHECK_EQ(cfg.presentInterval, 2);
    CHECK_EQ(cfg.maxFrameLatency, 4u);
    CHECK_EQ(cfg.hud, true);
    CHECK_EQ(warns.size() >= 2u, true);
  }
  for (const auto& c : pacCases) {
    unsigned eElig = 99u, eNs = 99u, eSv = 99u;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u %u %u", &eElig, &eNs, &eSv), 3);
    const bool elig = pipeline::generated::isProductionArchiveEligible(
        (c.fm & 1u) != 0u, (c.fm & 2u) != 0u, (c.fm & 4u) != 0u, (c.fm & 8u) != 0u,
        (c.fm & 16u) != 0u, (c.fm & 32u) != 0u, (c.fm & 64u) != 0u, (c.fm & 128u) != 0u,
        (c.fm & 256u) != 0u, (c.fm & 512u) != 0u, (c.fm & 1024u) != 0u, (c.fm & 2048u) != 0u,
        (c.fm & 4096u) != 0u);
    CHECK_EQ(elig ? 1u : 0u, eElig);
    CHECK_EQ(pipeline::generated::archiveBackendNamespace(c.air != 0u), eNs);
    CHECK_EQ(pipeline::generated::snapshotCacheEntryValid(c.eEp, c.cEp, c.eH, c.cH, c.dirty != 0u)
                 ? 1u
                 : 0u,
             eSv);
    // Verify makeShaderSourceDebugEnvKey separates MSL vs Direct AIR and every diagnostic override.
    const std::uint64_t defKey = pipeline::makeShaderSourceDebugEnvKey(
        true, false, false, false, false, false, false, false, std::string_view{}, false, false,
        false, false, c.air != 0u);
    const std::uint64_t curKey = pipeline::makeShaderSourceDebugEnvKey(
        (c.fm & 1u) != 0u, (c.fm & 2u) != 0u, (c.fm & 4u) != 0u, (c.fm & 8u) != 0u,
        (c.fm & 16u) != 0u, (c.fm & 32u) != 0u, (c.fm & 64u) != 0u, (c.fm & 128u) != 0u,
        (c.fm & 256u) != 0u ? std::string_view{"diag"} : std::string_view{}, (c.fm & 512u) != 0u,
        (c.fm & 1024u) != 0u, (c.fm & 2048u) != 0u, (c.fm & 4096u) != 0u, c.air != 0u);
    CHECK_EQ((curKey == defKey) ? 1u : 0u, eElig);
  }
  for (const auto& c : comVramCases) {
    std::uint32_t eNext = 0u, eExt = 0u, eAvail = 0u;
    unsigned eAcqP = 99u, eRelP = 99u, eDest = 99u, eVal = 99u, ePd = 99u;
    CHECK_EQ(
        std::sscanf(responses[idx++].c_str(), "%" SCNu32 " %" SCNu32 " %u %u %u %u %u %" SCNu32,
                    &eNext, &eExt, &eAcqP, &eRelP, &eDest, &eVal, &ePd, &eAvail),
        8);
    const auto tr = dxmt9::d3d9::pe::planCachedComTransition(
        c.packed, static_cast<dxmt9::d3d9::pe::CachedComAction>(c.act));
    CHECK_EQ(tr.next, eNext);
    CHECK_EQ(tr.externalRefs, eExt);
    CHECK_EQ(tr.acquireParents ? 1u : 0u, eAcqP);
    CHECK_EQ(tr.releaseParents ? 1u : 0u, eRelP);
    CHECK_EQ(tr.destroy ? 1u : 0u, eDest);
    CHECK_EQ(tr.valid ? 1u : 0u, eVal);
    CHECK_EQ(dxmt9::d3d9::generated::poolDefaultResetContribution(c.pool, c.imp != 0u), ePd);
    CHECK_EQ(util::computeAvailableTextureMem(c.mib, c.used), eAvail);
  }
  for (const auto& c : flatCodecCases) {
    std::uint64_t eFb = 0u;
    unsigned eHdr = 99u, eWrap = 99u, ePi = 99u;
    CHECK_EQ(
        std::sscanf(responses[idx++].c_str(), "%" SCNu64 " %u %u %u", &eFb, &eHdr, &eWrap, &ePi),
        4);
    const std::uint64_t fb = dxmt9::d3d9::generated::flatPacketFrameBytes(c.pb);
    CHECK_EQ(fb, eFb);
    CHECK_EQ(fb % 8u, 0u);
    CHECK_EQ(dxmt9::d3d9::generated::validateFlatRecordHeader(c.op, c.pb, c.rb) ? 1u : 0u, eHdr);
    CHECK_EQ(dxmt9::d3d9::generated::ringTailNeedsWrap(c.cb, fb, c.cap) ? 1u : 0u, eWrap);
    D9CCommandChunkProducerIdentity pid{c.fe, c.le, c.fs, c.ls};
    CHECK_EQ(dxmt9::d3d9::commandChunkProducerIdentityImportable(pid) ? 1u : 0u, ePi);
  }
  for (const auto& c : crCases) {
    unsigned eS0 = 99u, eIb = 99u, eSpl = 99u, eRep = 99u;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u %u %u %u", &eS0, &eIb, &eSpl, &eRep), 4);
    CHECK_EQ(dxmt9::d3d9::generated::upPostDrawClearsStream0(static_cast<std::uint8_t>(c.uk),
                                                             c.adm != 0u)
                 ? 1u
                 : 0u,
             eS0);
    CHECK_EQ(dxmt9::d3d9::generated::upPostDrawClearsIndexBuffer(static_cast<std::uint8_t>(c.uk),
                                                                 c.adm != 0u)
                 ? 1u
                 : 0u,
             eIb);
    CHECK_EQ(direct_wire::generated::shouldSplitMidChunkSubCb(
                 static_cast<std::uint8_t>(c.pol), c.mr != 0u, c.pb != 0u, c.sub, c.rec, c.cap)
                 ? 1u
                 : 0u,
             eSpl);
    CHECK_EQ(direct_wire::generated::repeatIndexedAllowedForMidChunkPolicy(
                 static_cast<std::uint8_t>(c.pol))
                 ? 1u
                 : 0u,
             eRep);
  }
  for (const auto& c : traceHrCases) {
    unsigned eCa = 99u, eEv = 99u, eSt = 99u, eOk = 99u;
    std::uint32_t eHr = 0u;
    CHECK_EQ(std::sscanf(responses[idx++].c_str(), "%u %u %u %" SCNu32 " %u", &eCa, &eEv, &eSt,
                         &eHr, &eOk),
             5);
    CHECK_EQ(dxmt9::tracing::generated::checkCausalBracket(c.tsA, c.tsB, c.unc) ? 1u : 0u, eCa);
    CHECK_EQ(dxmt9::tracing::generated::canEvictTraceArtifact(c.rc, c.lo != 0u) ? 1u : 0u, eEv);
    const auto st = dxmt9::d3d9::generated::decodeBridgeHresultFailClosed(c.rawHr);
    CHECK_EQ(static_cast<unsigned>(st), eSt);
    const std::uint32_t roundHr = dxmt9::d3d9::generated::wireStatusToHresult(st);
    CHECK_EQ(roundHr, eHr);
    CHECK_EQ(dxmt9::d3d9::generated::wireHresultSucceeded(roundHr) ? 1u : 0u, eOk);
  }

  CHECK_EQ(idx, responses.size());
}

void testTbdrPassKernelDifferential(const std::string& oraclePath, std::uint64_t& totalQueries) {
  struct Case {
    std::uint32_t rects;
    std::uint32_t scEn;
    std::uint32_t scCov;
    std::uint32_t vpCov;
    std::uint32_t req;
    std::uint32_t back;
    std::uint32_t act;
    std::uint32_t pres;
    std::uint32_t sameDs;
    std::uint32_t reason;
    std::uint32_t hasP;
    std::uint32_t presA;
    std::uint32_t hz;
    std::uint32_t wt;
    std::uint32_t isW;
  };
  std::vector<Case> cases;
  for (std::uint32_t rsn = 0u; rsn <= 8u; ++rsn) {
    for (std::uint32_t mask = 0u; mask < 16u; ++mask) {
      cases.push_back({
          (mask & 1u),
          (mask >> 1u) & 1u,
          (mask >> 2u) & 1u,
          1u,
          static_cast<std::uint32_t>(1u + (rsn % 7u)),
          static_cast<std::uint32_t>((mask & 8u) ? 7u : 5u),
          (mask >> 3u) & 1u,
          1u,
          (rsn % 2u),
          rsn,
          (mask & 2u) ? 1u : 0u,
          (mask & 4u) ? 1u : 0u,
          static_cast<std::uint32_t>(rsn + 2u),
          static_cast<std::uint32_t>((mask & 1u) ? (rsn + 3u) : rsn),
          (mask & 8u) ? 1u : 0u,
      });
    }
  }

  std::vector<std::string> cmds;
  cmds.reserve(cases.size());
  for (const auto& c : cases) {
    char buf[192];
    std::snprintf(buf, sizeof(buf), "TBDR_PASS %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u",
                  c.rects, c.scEn, c.scCov, c.vpCov, c.req, c.back, c.act, c.pres, c.sameDs,
                  c.reason, c.hasP, c.presA, c.hz, c.wt, c.isW);
    cmds.emplace_back(buf);
  }

  const auto responses = queryOracle(oraclePath, cmds, totalQueries);
  CHECK_EQ(responses.size(), cases.size());

  for (std::size_t i = 0u; i < cases.size(); ++i) {
    const auto& c = cases[i];
    unsigned eCo = 0u, eDm = 0u, eFl = 0u, eWt = 0u, eVis = 0u;
    CHECK_EQ(std::sscanf(responses[i].c_str(), "%u %u %u %u %u", &eCo, &eDm, &eFl, &eWt, &eVis), 5);
    const bool gotCo = dxmt9::direct_wire::generated::canCoalescePendingClear(
        c.rects, c.scEn != 0u, c.scCov != 0u, c.vpCov != 0u, static_cast<std::uint8_t>(c.req),
        static_cast<std::uint8_t>(c.back), c.act != 0u, c.pres != 0u);
    const std::uint8_t gotDm = dxmt9::direct_wire::generated::computePassCloseDiscardAspects(
        c.sameDs != 0u, c.vpCov != 0u, c.scEn != 0u, c.scCov != 0u, c.pres != 0u,
        static_cast<std::uint8_t>(c.req), static_cast<std::uint8_t>(c.back), c.rects);
    const bool gotFl = dxmt9::direct_wire::generated::mustFlushPendingClearBefore(
        static_cast<std::uint8_t>(c.reason), c.hasP != 0u, c.presA != 0u);
    const auto gotBr =
        dxmt9::direct_wire::generated::decideTbdrBarrierSync(c.hz, c.wt, c.isW != 0u);
    CHECK_EQ(gotCo ? 1u : 0u, eCo);
    CHECK_EQ(static_cast<unsigned>(gotDm), eDm);
    CHECK_EQ(gotFl ? 1u : 0u, eFl);
    CHECK_EQ(gotBr.waitNeeded ? 1u : 0u, eWt);
    CHECK_EQ(gotBr.needsDeviceVisibility ? 1u : 0u, eVis);
  }
}

}  // namespace

int main(int argc, char** argv) {
  std::string oraclePath;
  if (argc >= 2 && argv[1] && argv[1][0] != '\0') {
    oraclePath = argv[1];
  } else if (const char* envPath = std::getenv("DXMT9_SEMANTICS_LEAN_ORACLE");
             envPath && envPath[0] != '\0') {
    oraclePath = envPath;
  } else {
    oraclePath = "formal/lean/.lake/build/bin/dxmt9-semantics-lean-oracle";
  }

  if (::access(oraclePath.c_str(), X_OK) != 0) {
    std::fprintf(stderr,
                 "semantics_lean_differential_prop_spec: Lean oracle not built at '%s'; skipping\n",
                 oraclePath.c_str());
    return 77;
  }

  std::uint64_t totalQueries = 0;
  testCoordSemanticsDifferential(oraclePath, totalQueries);
  testShaderSemanticsDifferential(oraclePath, totalQueries);
  testStateFormatSemanticsDifferential(oraclePath, totalQueries);
  testPhaseBSemanticsDifferential(oraclePath, totalQueries);
  testOptSemanticsDifferential(oraclePath, totalQueries);
  testStateBlockSemanticsDifferential(oraclePath, totalQueries);
  testFvfTopologySemanticsDifferential(oraclePath, totalQueries);
  testAirCacheAndFfpLightingDifferential(oraclePath, totalQueries);
  testDepthStencilFormatAndControlFlowDifferential(oraclePath, totalQueries);
  testSkinningRectPresentAndTransformDifferential(oraclePath, totalQueries);
  testAluResourceBlendAndDrawBoundsDifferential(oraclePath, totalQueries);
  testTbdrPassKernelDifferential(oraclePath, totalQueries);

  std::printf("semantics_lean_differential_prop_spec: PASS (%" PRIu64
              " differential oracle queries across Priority 1-3 + Phase B + R-VERIF-28..40 + "
              "domain contracts)\n",
              totalQueries);
  return 0;
}
