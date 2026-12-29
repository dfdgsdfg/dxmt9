#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#include "dxmt9_shader_test_helpers.hpp"
#include "dxmt9/core.hpp"
#include "shader/air/dxmt9_air_bitcode_writer.hpp"
#include "shader/abi/dxmt9_d3d9_bytecode.hpp"
#include "shader/service/dxmt9_draw_shader.hpp"
#include "shader/air/dxmt9_shader_air_emitter.hpp"
#include "shader/air/dxmt9_shader_air_validator_client.hpp"
#include "shader/ir/dxmt9_shader_d3dbc_trace.hpp"
#include "shader/ir/dxmt9_shader_d3dbc_validator_client.hpp"
#include "shader/runtime_abi/dxmt9_shader_msl_trace.hpp"
#include "shader/runtime_abi/dxmt9_shader_msl_validator_client.hpp"
#include "shader/runtime_abi/dxmt9_shader_pp_narrow.hpp"
#include "shader/runtime_abi/dxmt9_shader_runtime_abi.hpp"
#include "shader/msl/dxmt9_shader_runtime_msl.hpp"
#include "shader/ir/dxmt9_shader_ssa_ir.hpp"
#include "shader/service/dxmt9_shader_translator.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unistd.h>
#include <unordered_map>
#include <vector>

namespace fs = std::filesystem;
using namespace dxmt9::air;
using namespace dxmt9::core;
using namespace dxmt9::core::fixture;
using namespace dxmt9::d3d9bc;
using namespace dxmt9::ir;

namespace {

constexpr u32 kRtSize = 16u;
constexpr u32 kMaxConstSlots = 1024u;
constexpr u32 kMaxMismatchesRecorded = 64u;
constexpr std::array<float, 4> kPsSentinel = {-7.25f, 13.5f, -3.75f, 0.125f};
constexpr std::array<u8, 4> kRgba8Sentinel = {11u, 23u, 37u, 251u};

std::string jsonEscape(std::string_view s) {
  std::string out;
  out.reserve(s.size() + 8u);
  for (unsigned char ch : s) {
    switch (ch) {
      case '\\':
        out += "\\\\";
        break;
      case '"':
        out += "\\\"";
        break;
      case '\n':
        out += "\\n";
        break;
      case '\r':
        out += "\\r";
        break;
      case '\t':
        out += "\\t";
        break;
      default:
        if (ch < 0x20u) {
          char buf[8];
          std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned>(ch));
          out += buf;
        } else {
          out.push_back(static_cast<char>(ch));
        }
        break;
    }
  }
  return out;
}

std::string trimCopy(std::string_view sv) {
  size_t b = 0;
  while (b < sv.size() && std::isspace(static_cast<unsigned char>(sv[b])))
    ++b;
  size_t e = sv.size();
  while (e > b && std::isspace(static_cast<unsigned char>(sv[e - 1])))
    --e;
  return std::string(sv.substr(b, e - b));
}

std::string toHex64(u64 v) {
  char buf[20];
  std::snprintf(buf, sizeof(buf), "0x%016llx", static_cast<unsigned long long>(v));
  return std::string(buf);
}

std::string sha256Hex(std::span<const u8> bytes) {
  const auto d = sha256(bytes);
  std::string out;
  out.reserve(64);
  for (u8 b : d) {
    char buf[4];
    std::snprintf(buf, sizeof(buf), "%02x", static_cast<unsigned>(b));
    out += buf;
  }
  return out;
}

float fp16ToFloat(u16 h) {
  const u32 sign = static_cast<u32>(h & 0x8000u) << 16;
  const u32 exp = (h >> 10) & 0x1fu;
  const u32 frac = h & 0x03ffu;
  if (exp == 0u) {
    if (frac == 0u) {
      return std::bit_cast<float>(sign);
    }
    u32 m = frac;
    u32 e = 127u - 14u;
    while ((m & 0x0400u) == 0u) {
      m <<= 1;
      --e;
    }
    m &= 0x03ffu;
    return std::bit_cast<float>(sign | (e << 23) | (m << 13));
  }
  if (exp == 31u) {
    const u32 fBits = sign | 0x7f800000u | (frac != 0u ? (frac << 13) | 0x00400000u : 0u);
    return std::bit_cast<float>(fBits);
  }
  const u32 eBits = (exp + (127u - 15u)) << 23;
  return std::bit_cast<float>(sign | eBits | (frac << 13));
}

u64 splitmix64(u64& state) {
  u64 z = (state += 0x9e3779b97f4a7c15ULL);
  z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
  z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
  return z ^ (z >> 31);
}

float randRange(u64& rng, float lo, float hi) {
  const double u = static_cast<double>(splitmix64(rng) >> 11) * (1.0 / 9007199254740992.0);
  return static_cast<float>(lo + (hi - lo) * u);
}

const char* mslTypeFor(ValueType ty) {
  const char* base = "float";
  if (ty.scalar == ScalarType::Float16)
    base = "half";
  else if (ty.scalar == ScalarType::Int32)
    base = "int";
  else if (ty.scalar == ScalarType::UInt32)
    base = "uint";
  else if (ty.scalar == ScalarType::Bool)
    base = "bool";
  if (ty.lanes <= 1u) return base;
  if (ty.scalar == ScalarType::Float32) {
    switch (ty.lanes) {
      case 2:
        return "float2";
      case 3:
        return "float3";
      default:
        return "float4";
    }
  }
  if (ty.scalar == ScalarType::Float16) {
    switch (ty.lanes) {
      case 2:
        return "half2";
      case 3:
        return "half3";
      default:
        return "half4";
    }
  }
  if (ty.scalar == ScalarType::Int32) {
    return ty.lanes == 2 ? "int2" : (ty.lanes == 3 ? "int3" : "int4");
  }
  return "float4";
}

struct BundleProvenance {
  bool manifested = false;
  std::string bundleId;
  std::string appId;
  std::string scene;
  std::string sourceKind;
  std::string licenseScope;
  std::string capturedAt;
  std::string dxmt9GitSha;
  std::string wineId;
  std::string captureCommand;
  std::string notes;
};

struct GateOptions {
  std::string dir;
  std::string reportJson;
  u32 synthSeeds = 2u;
  bool skipGpuDiff = false;
  bool rgba8Oracle = false;
  float absTol = 2.0e-3f;
  float relTol = 2.0e-3f;
  double minAirCoveragePct = 0.0;
  bool allowUnmanifested = false;
  bool writeManifest = false;
  bool strictIngest = false;
  bool agxAudit = false;
  bool agxAll = false;
  bool strictAgxTodo = false;
  u32 agxLimit = 32u;
  std::string extractorPath;
  std::string pythonPath;
  std::string disasmPath;
  std::string certifyAirValidator;
  std::string certifyMslValidator;
  std::string certifyD3dbcValidator;
  std::optional<u64> filterHash;
  u32 limit = 0u;
  u32 shardIndex = 0u;
  u32 shardCount = 1u;

  std::string bundleId = "local-bundle";
  std::string appId = "unknown-app";
  std::string scene = "default";
  std::string wineId = "unknown-wine";
  std::string sourceKind = "local-capture";
  std::string licenseScope = "local-only-third-party";
  std::string gitSha = "unknown";
  std::string captureCmd;
  std::string notes;

  std::string injectMismatch;
};

std::string stripTomlCommentAndQuotes(std::string_view raw) {
  bool inQuotes = false;
  std::string clean;
  for (size_t i = 0; i < raw.size(); ++i) {
    const char c = raw[i];
    if (c == '"' && (i == 0 || raw[i - 1] != '\\')) {
      inQuotes = !inQuotes;
    }
    if (c == '#' && !inQuotes) {
      break;
    }
    clean.push_back(c);
  }
  std::string t = trimCopy(clean);
  if (t.size() >= 2 && t.front() == '"' && t.back() == '"') {
    std::string unq;
    for (size_t i = 1; i + 1 < t.size(); ++i) {
      if (t[i] == '\\' && i + 2 < t.size()) {
        ++i;
      }
      unq.push_back(t[i]);
    }
    return unq;
  }
  return t;
}

bool parseBundleManifest(const fs::path& manifestPath, BundleProvenance& out, std::string& err) {
  std::ifstream in(manifestPath);
  if (!in) {
    err = "missing MANIFEST.toml at " + manifestPath.string();
    return false;
  }
  std::string section;
  std::string schema;
  std::string manifestVer;
  std::string line;
  while (std::getline(in, line)) {
    std::string t = trimCopy(line);
    if (t.empty() || t.front() == '#') {
      continue;
    }
    if (t.front() == '[' && t.back() == ']') {
      section = trimCopy(std::string_view(t).substr(1, t.size() - 2));
      continue;
    }
    const auto eq = t.find('=');
    if (eq == std::string::npos) {
      continue;
    }
    const std::string key = trimCopy(std::string_view(t).substr(0, eq));
    const std::string val = stripTomlCommentAndQuotes(std::string_view(t).substr(eq + 1));
    if (section.empty()) {
      if (key == "manifest_version")
        manifestVer = val;
      else if (key == "schema")
        schema = val;
    } else if (section == "provenance") {
      if (key == "bundle_id")
        out.bundleId = val;
      else if (key == "app_id")
        out.appId = val;
      else if (key == "scene")
        out.scene = val;
      else if (key == "source_kind")
        out.sourceKind = val;
      else if (key == "license_scope")
        out.licenseScope = val;
      else if (key == "captured_at")
        out.capturedAt = val;
      else if (key == "dxmt9_git_sha")
        out.dxmt9GitSha = val;
      else if (key == "wine_id")
        out.wineId = val;
      else if (key == "capture_command")
        out.captureCommand = val;
      else if (key == "notes")
        out.notes = val;
    }
  }
  if (manifestVer != "1" || schema != "dxmt9.d3dbc_dump_manifest.v1") {
    err = "invalid manifest_version/schema in MANIFEST.toml";
    return false;
  }
  if (out.bundleId.empty() || out.appId.empty() || out.sourceKind.empty() ||
      out.licenseScope.empty() || out.capturedAt.empty() || out.dxmt9GitSha.empty()) {
    err = "MANIFEST.toml [provenance] missing required fields";
    return false;
  }
  out.manifested = true;
  return true;
}

std::string utcNowRfc3339() {
  std::time_t t = std::time(nullptr);
  std::tm gmt{};
  gmtime_r(&t, &gmt);
  char buf[32];
  std::strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%SZ", &gmt);
  return std::string(buf);
}

struct DiscoveredShader {
  std::string relPath;
  u64 hash = 0;
  std::vector<u8> bytes;
  bool isVertex = false;
  u32 major = 0;
  u32 minor = 0;
  std::string modelName;
};

struct StageCounts {
  u64 vs_2_0 = 0;
  u64 vs_3_0 = 0;
  u64 ps_2_0 = 0;
  u64 ps_2_x = 0;
  u64 ps_3_0 = 0;
  u64 other = 0;
};

struct FallbackBucket {
  std::string reason;
  u64 count = 0;
  std::vector<std::string> sampleHashes;
};

struct MismatchRecord {
  std::string file;
  std::string hash;
  std::string stage;
  std::string model;
  u32 seed = 0;
  std::string kind;
  u32 x = 0;
  u32 y = 0;
  std::string attachment;
  std::array<float, 4> mslRgba{};
  std::array<float, 4> airRgba{};
  float maxDelta = 0.0f;
};

struct GpuDiffStats {
  u64 attempted = 0;
  u64 nonVacuousPassed = 0;
  u64 allDiscardedBoth = 0;
  u64 vsVacuousClipped = 0;
  u64 bothNonFiniteEvents = 0;
  u64 vmChecked = 0;
};

struct AgxPairSpec {
  u32 index = 0;
  std::string label;
  std::string hash;
  std::string stage;
  std::string model;
  std::string mslArcPath;
  std::string airArcPath;
  bool expectSampleMask = false;
  bool expectZsEmit = false;
};

struct AgxAuditStats {
  u64 audited = 0;
  u64 pass = 0;
  u64 stackRegressions = 0;
  u64 todoRegressions = 0;
  u64 cprogOverflowRegressions = 0;
  u64 maskOrZsRegressions = 0;
  double insnRatioP50 = 1.0;
  double insnRatioP95 = 1.0;
  double insnRatioMax = 1.0;
};

struct AirCertifyStats {
  bool enabled = false;
  u64 attempted = 0;
  u64 valid = 0;
  u64 rejected = 0;
};

struct MslCertifyStats {
  bool enabled = false;
  u64 attempted = 0;
  u64 valid = 0;
  u64 rejected = 0;
  u64 optValid = 0;
  u64 abiValid = 0;
  u64 ppValid = 0;
  u64 mslValid = 0;
};

struct D3dbcCertifyStats {
  bool enabled = false;
  u64 attempted = 0;
  u64 valid = 0;
  u64 rejected = 0;
};

struct GateReport {
  BundleProvenance provenance;
  std::string inputDir;
  u64 totalBinFiles = 0;
  u64 uniqueShaders = 0;
  u64 ingestInvalid = 0;
  u64 decodeFailed = 0;
  u64 ssaVerified = 0;
  u64 airEmitted = 0;
  u64 airLoadMismatch = 0;
  u64 failClosedViolations = 0;
  StageCounts stages;
  std::vector<FallbackBucket> fallbacks;
  GpuDiffStats gpuDiff;
  AgxAuditStats agxAudit;
  D3dbcCertifyStats d3dbcCertify;
  AirCertifyStats airCertify;
  MslCertifyStats mslCertify;
  std::vector<MismatchRecord> mismatches;
  u64 totalMismatchCount = 0;
};

std::string shaderModelName(bool isVertex, u32 major, u32 minor) {
  char buf[32];
  std::snprintf(buf, sizeof(buf), "%s_%u_%u", isVertex ? "vs" : "ps", major, minor);
  return std::string(buf);
}

void bumpStageCount(StageCounts& sc, bool isVertex, u32 major, u32 minor) {
  if (isVertex) {
    if (major == 2u && minor == 0u)
      ++sc.vs_2_0;
    else if (major == 3u && minor == 0u)
      ++sc.vs_3_0;
    else
      ++sc.other;
  } else {
    if (major == 2u && minor == 0u)
      ++sc.ps_2_0;
    else if (major == 2u && minor > 0u)
      ++sc.ps_2_x;
    else if (major == 3u && minor == 0u)
      ++sc.ps_3_0;
    else
      ++sc.other;
  }
}

void writeManifestFile(const fs::path& dirPath, const GateOptions& opts, u64 binCount,
                       const std::vector<DiscoveredShader>& uniqueShaders,
                       const std::vector<std::pair<std::string, std::string>>& fileHashes) {
  std::ostringstream digestInput;
  for (const auto& [rel, sha] : fileHashes) {
    digestInput << rel << ":" << sha << "\n";
  }
  const std::string digestStr = digestInput.str();
  const std::string contentSha = sha256Hex(
      std::span<const u8>(reinterpret_cast<const u8*>(digestStr.data()), digestStr.size()));

  std::ofstream out(dirPath / "MANIFEST.toml", std::ios::binary | std::ios::trunc);
  if (!out) {
    throw std::runtime_error("failed to write MANIFEST.toml in " + dirPath.string());
  }
  out << "manifest_version = 1\n"
      << "schema = \"dxmt9.d3dbc_dump_manifest.v1\"\n\n"
      << "[provenance]\n"
      << "bundle_id = \"" << jsonEscape(opts.bundleId) << "\"\n"
      << "app_id = \"" << jsonEscape(opts.appId) << "\"\n"
      << "scene = \"" << jsonEscape(opts.scene) << "\"\n"
      << "source_kind = \"" << jsonEscape(opts.sourceKind) << "\"\n"
      << "license_scope = \"" << jsonEscape(opts.licenseScope) << "\"\n"
      << "captured_at = \"" << utcNowRfc3339() << "\"\n"
      << "dxmt9_git_sha = \"" << jsonEscape(opts.gitSha) << "\"\n"
      << "wine_id = \"" << jsonEscape(opts.wineId) << "\"\n"
      << "capture_command = \"" << jsonEscape(opts.captureCmd) << "\"\n"
      << "notes = \"" << jsonEscape(opts.notes) << "\"\n\n"
      << "[summary]\n"
      << "bin_count = " << binCount << "\n"
      << "unique_hash_count = " << uniqueShaders.size() << "\n"
      << "content_sha256 = \"" << contentSha << "\"\n";
}

// --- Software SSA VM (VS Cross-Check) ---------------------------------------

struct VmVal {
  std::array<float, 4> f{};
  std::array<i32, 4> i{};
  bool b = false;
};

struct VmResult {
  bool ok = true;
  bool discarded = false;
  std::map<u32, std::array<float, 4>> outputs;
};

VmResult evalSsaIrVm(const IrModule& mod, const std::map<u32, std::array<float, 4>>& inputs,
                     const std::array<std::array<float, 4>, kMaxConstSlots>& constFloats,
                     const std::array<bool, 16>& constBools) {
  VmResult res;
  if (mod.blocks.empty()) {
    res.ok = false;
    return res;
  }
  std::vector<VmVal> vals(mod.instructions.size());
  std::vector<std::vector<std::array<float, 4>>> scratches(mod.scratches.size());
  for (size_t s = 0; s < mod.scratches.size(); ++s) {
    scratches[s].assign(std::max<u32>(1u, mod.scratches[s].count), {});
  }

  u32 curBlock = 0u;
  u32 prevBlock = kInvalidId;
  for (u32 steps = 0; steps < 8192u; ++steps) {
    const auto& bb = mod.blocks[curBlock];
    for (u32 idx : bb.instIndices) {
      const auto& inst = mod.instructions[idx];
      if (inst.dead) continue;
      VmVal out{};
      std::visit(
          [&](const auto& p) {
            using T = std::decay_t<decltype(p)>;
            if constexpr (std::is_same_v<T, ConstFloat>) {
              out.f[0] = p.value;
            } else if constexpr (std::is_same_v<T, ConstFloat4>) {
              out.f = p.value;
            } else if constexpr (std::is_same_v<T, ConstInt>) {
              out.i[0] = p.value;
            } else if constexpr (std::is_same_v<T, ConstUInt>) {
              out.i[0] = static_cast<i32>(p.value);
            } else if constexpr (std::is_same_v<T, ConstBool>) {
              out.b = p.value;
            } else if constexpr (std::is_same_v<T, LoadInput>) {
              const auto& inDecl = mod.inputs[p.input.id];
              if (auto it = inputs.find(inDecl.locationIndex); it != inputs.end()) {
                out.f = it->second;
              }
            } else if constexpr (std::is_same_v<T, LoadConstFloat>) {
              i32 cIdx = static_cast<i32>(p.index);
              if (p.relAddr.has_value()) {
                cIdx += vals[p.relAddr->id].i[0];
              }
              cIdx = std::clamp<i32>(cIdx, 0, static_cast<i32>(kMaxConstSlots - 1u));
              out.f = constFloats[static_cast<size_t>(cIdx)];
            } else if constexpr (std::is_same_v<T, LoadConstInt>) {
              if (auto it = mod.defInts.find(p.index); it != mod.defInts.end()) {
                out.i = it->second;
              }
            } else if constexpr (std::is_same_v<T, LoadConstBool>) {
              if (auto it = mod.defBools.find(p.index); it != mod.defBools.end()) {
                out.b = it->second;
              } else {
                out.b = constBools[p.index % 16u];
              }
            } else if constexpr (std::is_same_v<T, LoadScratch>) {
              const auto& sc = scratches[p.scratch.id];
              const i32 sIdx =
                  std::clamp<i32>(vals[p.index.id].i[0], 0, static_cast<i32>(sc.size()) - 1);
              out.f = sc[static_cast<size_t>(sIdx)];
            } else if constexpr (std::is_same_v<T, StoreScratch>) {
              auto& sc = scratches[p.scratch.id];
              const i32 sIdx =
                  std::clamp<i32>(vals[p.index.id].i[0], 0, static_cast<i32>(sc.size()) - 1);
              const auto& v = vals[p.value.id].f;
              for (u8 c = 0; c < 4u; ++c) {
                if ((p.writeMask & (1u << c)) != 0u) {
                  sc[static_cast<size_t>(sIdx)][c] = v[c];
                }
              }
            } else if constexpr (std::is_same_v<T, UnaryOp>) {
              const auto& s = vals[p.src.id];
              if (p.op == UnaryKind::FloatToInt) {
                for (u8 c = 0; c < inst.type.lanes; ++c) {
                  out.i[c] = static_cast<i32>(std::round(s.f[c]));
                }
              } else if (p.op == UnaryKind::IntToFloat) {
                for (u8 c = 0; c < inst.type.lanes; ++c) {
                  out.f[c] = static_cast<float>(s.i[c]);
                }
              } else if (p.op == UnaryKind::Not) {
                out.b = !s.b;
              } else {
                for (u8 c = 0; c < inst.type.lanes; ++c) {
                  const float x = s.f[c];
                  switch (p.op) {
                    case UnaryKind::Neg:
                      out.f[c] = -x;
                      break;
                    case UnaryKind::Abs:
                      out.f[c] = std::fabs(x);
                      break;
                    case UnaryKind::Rcp:
                      out.f[c] = 1.0f / x;
                      break;
                    case UnaryKind::Rsq:
                      out.f[c] = 1.0f / std::sqrt(x);
                      break;
                    case UnaryKind::Sqrt:
                      out.f[c] = std::sqrt(x);
                      break;
                    case UnaryKind::Exp2:
                      out.f[c] = std::exp2(x);
                      break;
                    case UnaryKind::Exp:
                      out.f[c] = std::exp(x);
                      break;
                    case UnaryKind::Log2:
                      out.f[c] = std::log2(x);
                      break;
                    case UnaryKind::Frc:
                      out.f[c] = x - std::floor(x);
                      break;
                    case UnaryKind::Sin:
                      out.f[c] = std::sin(x);
                      break;
                    case UnaryKind::Cos:
                      out.f[c] = std::cos(x);
                      break;
                    case UnaryKind::Floor:
                      out.f[c] = std::floor(x);
                      break;
                    case UnaryKind::Round:
                      out.f[c] = std::round(x);
                      break;
                    case UnaryKind::Saturate:
                      out.f[c] = std::clamp(x, 0.0f, 1.0f);
                      break;
                    case UnaryKind::Sgn:
                      out.f[c] = (x > 0.0f) ? 1.0f : ((x < 0.0f) ? -1.0f : 0.0f);
                      break;
                    case UnaryKind::Ddx:
                    case UnaryKind::Ddy:
                      out.f[c] = 0.0f;
                      break;
                    case UnaryKind::CastF32ToF16:
                    case UnaryKind::CastF16ToF32:
                      out.f[c] = x;
                      break;
                    case UnaryKind::FloatToInt:
                    case UnaryKind::IntToFloat:
                    case UnaryKind::Not:
                      break;
                  }
                }
              }
            } else if constexpr (std::is_same_v<T, BinaryOp>) {
              const auto& a = vals[p.lhs.id];
              const auto& b = vals[p.rhs.id];
              const bool isInt = (mod.instructions[p.lhs.id].type.scalar == ScalarType::Int32);
              switch (p.op) {
                case BinaryKind::Add:
                  for (u8 c = 0; c < 4u; ++c) {
                    if (isInt)
                      out.i[c] = a.i[c] + b.i[c];
                    else
                      out.f[c] = a.f[c] + b.f[c];
                  }
                  break;
                case BinaryKind::Sub:
                  for (u8 c = 0; c < 4u; ++c) {
                    if (isInt)
                      out.i[c] = a.i[c] - b.i[c];
                    else
                      out.f[c] = a.f[c] - b.f[c];
                  }
                  break;
                case BinaryKind::Mul:
                  for (u8 c = 0; c < 4u; ++c)
                    out.f[c] = a.f[c] * b.f[c];
                  break;
                case BinaryKind::Div:
                  for (u8 c = 0; c < 4u; ++c)
                    out.f[c] = a.f[c] / b.f[c];
                  break;
                case BinaryKind::Min:
                  for (u8 c = 0; c < 4u; ++c)
                    out.f[c] = std::min(a.f[c], b.f[c]);
                  break;
                case BinaryKind::Max:
                  for (u8 c = 0; c < 4u; ++c)
                    out.f[c] = std::max(a.f[c], b.f[c]);
                  break;
                case BinaryKind::Pow:
                  for (u8 c = 0; c < 4u; ++c)
                    out.f[c] = std::pow(a.f[c], b.f[c]);
                  break;
                case BinaryKind::Slt:
                  for (u8 c = 0; c < 4u; ++c)
                    out.f[c] = (a.f[c] < b.f[c]) ? 1.0f : 0.0f;
                  break;
                case BinaryKind::Sge:
                  for (u8 c = 0; c < 4u; ++c)
                    out.f[c] = (a.f[c] >= b.f[c]) ? 1.0f : 0.0f;
                  break;
                case BinaryKind::Eq:
                  out.b = (a.f[0] == b.f[0]);
                  break;
                case BinaryKind::Ne:
                  out.b = (a.f[0] != b.f[0]);
                  break;
                case BinaryKind::Gt:
                  out.b = (a.f[0] > b.f[0]);
                  break;
                case BinaryKind::Ge:
                  out.b = (a.f[0] >= b.f[0]);
                  break;
                case BinaryKind::Lt:
                  out.b = (a.f[0] < b.f[0]);
                  break;
                case BinaryKind::Le:
                  out.b = (a.f[0] <= b.f[0]);
                  break;
                case BinaryKind::Dp2:
                  out.f[0] = a.f[0] * b.f[0] + a.f[1] * b.f[1];
                  break;
                case BinaryKind::Dp3:
                  out.f[0] = a.f[0] * b.f[0] + a.f[1] * b.f[1] + a.f[2] * b.f[2];
                  break;
                case BinaryKind::Dp4:
                  out.f[0] = a.f[0] * b.f[0] + a.f[1] * b.f[1] + a.f[2] * b.f[2] + a.f[3] * b.f[3];
                  break;
                case BinaryKind::Crs:
                  out.f[0] = a.f[1] * b.f[2] - a.f[2] * b.f[1];
                  out.f[1] = a.f[2] * b.f[0] - a.f[0] * b.f[2];
                  out.f[2] = a.f[0] * b.f[1] - a.f[1] * b.f[0];
                  break;
                case BinaryKind::And:
                  out.b = a.b && b.b;
                  break;
                case BinaryKind::Or:
                  out.b = a.b || b.b;
                  break;
                case BinaryKind::BitAnd:
                  out.i[0] = a.i[0] & b.i[0];
                  break;
                case BinaryKind::Shr:
                  out.i[0] = static_cast<int32_t>(static_cast<uint32_t>(a.i[0]) >>
                                                  static_cast<uint32_t>(b.i[0] & 31));
                  break;
              }
            } else if constexpr (std::is_same_v<T, TernaryOp>) {
              const auto& a = vals[p.a.id];
              const auto& b = vals[p.b.id];
              const auto& c = vals[p.c.id];
              switch (p.op) {
                case TernaryKind::Mad:
                  for (u8 i = 0; i < 4u; ++i)
                    out.f[i] = a.f[i] * b.f[i] + c.f[i];
                  break;
                case TernaryKind::Lrp:
                  for (u8 i = 0; i < 4u; ++i)
                    out.f[i] = c.f[i] + (b.f[i] - c.f[i]) * a.f[i];
                  break;
                case TernaryKind::Cmp:
                  for (u8 i = 0; i < 4u; ++i)
                    out.f[i] = (a.f[i] >= 0.0f) ? b.f[i] : c.f[i];
                  break;
                case TernaryKind::Cnd:
                  for (u8 i = 0; i < 4u; ++i)
                    out.f[i] = (a.f[i] > 0.5f) ? b.f[i] : c.f[i];
                  break;
                case TernaryKind::Dp2Add:
                  out.f[0] = a.f[0] * b.f[0] + a.f[1] * b.f[1] + c.f[0];
                  break;
                case TernaryKind::Select:
                  out = a.b ? b : c;
                  break;
              }
            } else if constexpr (std::is_same_v<T, Swizzle>) {
              const auto& s = vals[p.src.id];
              for (u8 i = 0; i < p.outLanes; ++i)
                out.f[i] = s.f[p.lanes[i] & 3u];
            } else if constexpr (std::is_same_v<T, ExtractLane>) {
              out.f[0] = vals[p.src.id].f[p.lane & 3u];
            } else if constexpr (std::is_same_v<T, ConstructVec>) {
              for (u8 i = 0; i < p.count; ++i)
                out.f[i] = vals[p.elems[i].id].f[0];
            } else if constexpr (std::is_same_v<T, WriteMaskMerge>) {
              const auto& base = vals[p.base.id];
              const auto& v = vals[p.value.id];
              out.f = base.f;
              for (u8 c = 0; c < 4u; ++c) {
                if ((p.mask & (1u << c)) != 0u) out.f[c] = v.f[c];
              }
            } else if constexpr (std::is_same_v<T, SampleTex>) {
              res.ok = false;
            } else if constexpr (std::is_same_v<T, Discard>) {
              if (!p.condition || vals[p.condition->id].b) res.discarded = true;
            } else if constexpr (std::is_same_v<T, StoreOutput>) {
              res.outputs[p.output.id] = vals[p.value.id].f;
            } else if constexpr (std::is_same_v<T, Phi>) {
              for (const auto& [pred, valId] : p.incoming) {
                if (pred.id == prevBlock) {
                  out = vals[valId.id];
                  break;
                }
              }
            }
          },
          inst.payload);
      if (inst.result.valid()) {
        vals[inst.result.id] = out;
      }
    }
    if (std::holds_alternative<Return>(bb.terminator)) {
      return res;
    }
    prevBlock = curBlock;
    if (const auto* br = std::get_if<Branch>(&bb.terminator)) {
      curBlock = br->target.id;
    } else if (const auto* cbr = std::get_if<CondBranch>(&bb.terminator)) {
      curBlock = vals[cbr->cond.id].b ? cbr->thenBlock.id : cbr->elseBlock.id;
    }
  }
  res.ok = false;
  return res;
}

// --- Companion MSL Synthesis ------------------------------------------------

std::string fmtFloatLiteral(float v) {
  char buf[32];
  std::snprintf(buf, sizeof(buf), "%.6ff", v);
  return std::string(buf);
}

std::string synthesizeCompanionVsMsl(const IrModule& psIr) {
  std::set<u32> locs;
  for (const auto& in : psIr.inputs) {
    if (in.semantic == InputSemantic::VPos || in.semantic == InputSemantic::VFace) {
      continue;
    }
    locs.insert(in.locationIndex);
  }
  std::ostringstream out;
  out << "#include <metal_stdlib>\nusing namespace metal;\n"
      << "struct CompVSIn {\n"
      << "  float4 pos [[attribute(0)]];\n"
      << "  float4 uv [[attribute(1)]];\n"
      << "};\n"
      << "struct CompVSOut {\n"
      << "  float4 position [[position]];\n";
  for (u32 loc : locs) {
    out << "  float4 u" << loc << " [[user(locn" << loc << ")]];\n";
  }
  out << "};\n"
      << "vertex CompVSOut vertexMain(CompVSIn in [[stage_in]]) {\n"
      << "  CompVSOut out;\n"
      << "  out.position = in.pos;\n";
  for (u32 loc : locs) {
    const float k0 = 0.17f * static_cast<float>(loc + 1u);
    const float k1 = 0.23f * static_cast<float>((loc % 5u) + 1u);
    const float k2 = 0.05f * static_cast<float>(loc);
    out << "  out.u" << loc << " = float4("
        << "in.uv.x + " << fmtFloatLiteral(k0) << ", "
        << "in.uv.y + " << fmtFloatLiteral(k1) << ", "
        << "0.5f * in.uv.x + 0.5f * in.uv.y + " << fmtFloatLiteral(k2) << ", "
        << "1.0f + 0.35f * in.uv.x);\n";
  }
  out << "  return out;\n"
      << "}\n";
  return out.str();
}

std::string synthesizeCompanionFsMsl(const IrModule& vsIr, u32& outRtCount) {
  outRtCount = 2u;
  std::vector<OutputDecl> userOuts;
  std::set<u32> seenLoc;
  for (const auto& o : vsIr.outputs) {
    if (o.semantic == OutputSemantic::Position) continue;
    if (seenLoc.insert(o.locationIndex).second) {
      userOuts.push_back(o);
    }
  }
  std::ostringstream out;
  out << "#include <metal_stdlib>\nusing namespace metal;\n"
      << "struct CompFSIn {\n"
      << "  float4 position [[position]];\n";
  for (const auto& o : userOuts) {
    out << "  " << mslTypeFor(o.type) << " u" << o.locationIndex << " [[user(locn"
        << o.locationIndex << ")]];\n";
  }
  out << "};\n"
      << "struct CompFSOut {\n"
      << "  float4 color0 [[color(0)]];\n"
      << "  float4 color1 [[color(1)]];\n"
      << "};\n"
      << "fragment CompFSOut fragmentMain(CompFSIn in [[stage_in]]) {\n"
      << "  CompFSOut out;\n"
      << "  float4 a0 = float4(in.position.z, in.position.w, 0.25f, 0.75f);\n"
      << "  float4 a1 = float4(in.position.z * 0.5f, in.position.w * 0.5f, 0.125f, 1.0f);\n";
  for (size_t i = 0; i < userOuts.size(); ++i) {
    const auto& o = userOuts[i];
    const float w0 = 0.73f + 0.11f * static_cast<float>(i);
    const float w1 = 0.41f + 0.19f * static_cast<float>(i);
    std::string valExpr;
    if (o.type.lanes <= 1u) {
      valExpr = "float4(float(in.u" + std::to_string(o.locationIndex) + "))";
    } else if (o.type.lanes == 2u) {
      valExpr = "float4(float2(in.u" + std::to_string(o.locationIndex) + "), 0.0f, 0.0f)";
    } else if (o.type.lanes == 3u) {
      valExpr = "float4(float3(in.u" + std::to_string(o.locationIndex) + "), 0.0f)";
    } else {
      valExpr = "float4(in.u" + std::to_string(o.locationIndex) + ")";
    }
    out << "  {\n"
        << "    float4 v = " << valExpr << ";\n"
        << "    a0 += v * float4(" << fmtFloatLiteral(w0) << ", " << fmtFloatLiteral(w0 * 0.8f)
        << ", " << fmtFloatLiteral(w0 * 0.6f) << ", " << fmtFloatLiteral(w0 * 0.4f) << ");\n"
        << "    a1 += v.yzwx * float4(" << fmtFloatLiteral(w1) << ", " << fmtFloatLiteral(w1 * 0.7f)
        << ", " << fmtFloatLiteral(w1 * 0.5f) << ", " << fmtFloatLiteral(w1 * 0.3f) << ");\n"
        << "  }\n";
  }
  out << "  out.color0 = a0;\n"
      << "  out.color1 = a1;\n"
      << "  return out;\n"
      << "}\n";
  return out.str();
}

// --- Shared Metal Resources -------------------------------------------------

struct SharedGpuContext {
  id<MTLDevice> dev = nil;
  id<MTLCommandQueue> queue = nil;
  std::array<id<MTLTexture>, 4> rtF16{};
  std::array<id<MTLTexture>, 4> rtU8{};
  id<MTLTexture> depthTex = nil;
  id<MTLBuffer> depthReadback = nil;
  id<MTLTexture> tex2D = nil;
  id<MTLTexture> texCube = nil;
  id<MTLTexture> tex3D = nil;
  id<MTLSamplerState> sampler = nil;
  id<MTLBuffer> psVbo = nil;
  id<MTLBuffer> vsVbo = nil;
  id<MTLBuffer> constBuf = nil;

  void init(bool needRgba8) {
    dev = MTLCreateSystemDefaultDevice();
    if (!dev) {
      throw std::runtime_error("MTLCreateSystemDefaultDevice returned nil");
    }
    queue = [dev newCommandQueue];
    for (u32 i = 0; i < 4u; ++i) {
      MTLTextureDescriptor* fd =
          [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA16Float
                                                             width:kRtSize
                                                            height:kRtSize
                                                         mipmapped:NO];
      fd.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
      fd.storageMode = MTLStorageModeShared;
      rtF16[i] = [dev newTextureWithDescriptor:fd];
      if (needRgba8) {
        MTLTextureDescriptor* ud =
            [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                               width:kRtSize
                                                              height:kRtSize
                                                           mipmapped:NO];
        ud.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
        ud.storageMode = MTLStorageModeShared;
        rtU8[i] = [dev newTextureWithDescriptor:ud];
      }
    }

    MTLTextureDescriptor* dd =
        [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatDepth32Float
                                                           width:kRtSize
                                                          height:kRtSize
                                                       mipmapped:NO];
    dd.usage = MTLTextureUsageRenderTarget;
    dd.storageMode = MTLStorageModePrivate;
    depthTex = [dev newTextureWithDescriptor:dd];
    depthReadback = [dev newBufferWithLength:kRtSize * kRtSize * sizeof(float)
                                     options:MTLResourceStorageModeShared];

    // 32x32 6-mip Texture2D
    MTLTextureDescriptor* t2 =
        [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                           width:32u
                                                          height:32u
                                                       mipmapped:YES];
    t2.storageMode = MTLStorageModeShared;
    tex2D = [dev newTextureWithDescriptor:t2];
    for (u32 lvl = 0; lvl < 6u; ++lvl) {
      const u32 dim = 32u >> lvl;
      std::vector<u8> pix(dim * dim * 4u);
      for (u32 y = 0; y < dim; ++y) {
        for (u32 x = 0; x < dim; ++x) {
          const size_t idx = (y * dim + x) * 4u;
          pix[idx + 0] = static_cast<u8>((x * 255u) / std::max(1u, dim - 1u));
          pix[idx + 1] = static_cast<u8>((y * 255u) / std::max(1u, dim - 1u));
          pix[idx + 2] = static_cast<u8>(40u + lvl * 35u);
          pix[idx + 3] = static_cast<u8>(128u + ((x + y + lvl) * 19u) % 128u);
        }
      }
      [tex2D replaceRegion:MTLRegionMake2D(0, 0, dim, dim)
               mipmapLevel:lvl
                 withBytes:pix.data()
               bytesPerRow:dim * 4u];
    }

    // 16x16 Cube mipmapped
    MTLTextureDescriptor* tc =
        [MTLTextureDescriptor textureCubeDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                              size:16u
                                                         mipmapped:YES];
    tc.storageMode = MTLStorageModeShared;
    texCube = [dev newTextureWithDescriptor:tc];
    for (u32 face = 0; face < 6u; ++face) {
      for (u32 lvl = 0; lvl < 5u; ++lvl) {
        const u32 dim = 16u >> lvl;
        std::vector<u8> pix(dim * dim * 4u);
        for (u32 y = 0; y < dim; ++y) {
          for (u32 x = 0; x < dim; ++x) {
            const size_t idx = (y * dim + x) * 4u;
            pix[idx + 0] = static_cast<u8>(30u + face * 35u);
            pix[idx + 1] = static_cast<u8>(60u + (x * 160u) / std::max(1u, dim - 1u));
            pix[idx + 2] = static_cast<u8>(60u + (y * 160u) / std::max(1u, dim - 1u));
            pix[idx + 3] = static_cast<u8>(200u + lvl * 10u);
          }
        }
        [texCube replaceRegion:MTLRegionMake2D(0, 0, dim, dim)
                   mipmapLevel:lvl
                         slice:face
                     withBytes:pix.data()
                   bytesPerRow:dim * 4u
                 bytesPerImage:pix.size()];
      }
    }

    // 16x16x16 3D mipmapped
    MTLTextureDescriptor* t3 = [MTLTextureDescriptor new];
    t3.textureType = MTLTextureType3D;
    t3.pixelFormat = MTLPixelFormatRGBA8Unorm;
    t3.width = 16u;
    t3.height = 16u;
    t3.depth = 16u;
    t3.mipmapLevelCount = 5u;
    t3.storageMode = MTLStorageModeShared;
    tex3D = [dev newTextureWithDescriptor:t3];
    for (u32 lvl = 0; lvl < 5u; ++lvl) {
      const u32 dim = 16u >> lvl;
      std::vector<u8> pix(dim * dim * dim * 4u);
      for (u32 z = 0; z < dim; ++z) {
        for (u32 y = 0; y < dim; ++y) {
          for (u32 x = 0; x < dim; ++x) {
            const size_t idx = ((z * dim + y) * dim + x) * 4u;
            pix[idx + 0] = static_cast<u8>(20u + (x * 210u) / std::max(1u, dim - 1u));
            pix[idx + 1] = static_cast<u8>(20u + (y * 210u) / std::max(1u, dim - 1u));
            pix[idx + 2] = static_cast<u8>(20u + (z * 210u) / std::max(1u, dim - 1u));
            pix[idx + 3] = 255u;
          }
        }
      }
      [tex3D replaceRegion:MTLRegionMake3D(0, 0, 0, dim, dim, dim)
               mipmapLevel:lvl
                     slice:0
                 withBytes:pix.data()
               bytesPerRow:dim * 4u
             bytesPerImage:dim * dim * 4u];
    }

    MTLSamplerDescriptor* sd = [MTLSamplerDescriptor new];
    sd.minFilter = MTLSamplerMinMagFilterLinear;
    sd.magFilter = MTLSamplerMinMagFilterLinear;
    sd.mipFilter = MTLSamplerMipFilterLinear;
    sd.sAddressMode = MTLSamplerAddressModeRepeat;
    sd.tAddressMode = MTLSamplerAddressModeRepeat;
    sd.rAddressMode = MTLSamplerAddressModeRepeat;
    sampler = [dev newSamplerStateWithDescriptor:sd];

    // PS fullscreen split quad: left half CCW (front-facing), right half CW (back-facing)
    // Vertex stride = 8 floats: pos(float4), uv(float4)
    const float psVerts[12 * 8] = {
        // Left half CCW (x in [-1, 0])
        -1.0f,
        -1.0f,
        0.25f,
        1.0f,
        0.0f,
        0.0f,
        0.2f,
        1.0f,
        0.0f,
        -1.0f,
        0.25f,
        1.0f,
        0.5f,
        0.0f,
        0.4f,
        1.0f,
        0.0f,
        1.0f,
        0.25f,
        1.0f,
        0.5f,
        1.0f,
        0.6f,
        1.0f,
        -1.0f,
        -1.0f,
        0.25f,
        1.0f,
        0.0f,
        0.0f,
        0.2f,
        1.0f,
        0.0f,
        1.0f,
        0.25f,
        1.0f,
        0.5f,
        1.0f,
        0.6f,
        1.0f,
        -1.0f,
        1.0f,
        0.25f,
        1.0f,
        0.0f,
        1.0f,
        0.4f,
        1.0f,
        // Right half CW (x in [0, 1]) -> back-facing in Metal default CCW front
        0.0f,
        -1.0f,
        0.75f,
        1.0f,
        0.5f,
        0.0f,
        0.4f,
        1.0f,
        0.0f,
        1.0f,
        0.75f,
        1.0f,
        0.5f,
        1.0f,
        0.6f,
        1.0f,
        1.0f,
        1.0f,
        0.75f,
        1.0f,
        1.0f,
        1.0f,
        0.8f,
        1.0f,
        0.0f,
        -1.0f,
        0.75f,
        1.0f,
        0.5f,
        0.0f,
        0.4f,
        1.0f,
        1.0f,
        1.0f,
        0.75f,
        1.0f,
        1.0f,
        1.0f,
        0.8f,
        1.0f,
        1.0f,
        -1.0f,
        0.75f,
        1.0f,
        1.0f,
        0.0f,
        0.6f,
        1.0f,
    };
    psVbo = [dev newBufferWithBytes:psVerts
                             length:sizeof(psVerts)
                            options:MTLResourceStorageModeShared];

    // VS 4x4 grid (32 triangles = 96 vertices), up to 16 float4 attributes per vertex
    std::vector<float> vsVerts(96u * 16u * 4u, 0.0f);
    auto writeAttr = [&](u32 vIdx, float gx, float gy, u32 attrIdx, float val[4]) {
      float* dst = &vsVerts[(vIdx * 16u + attrIdx) * 4u];
      dst[0] = val[0];
      dst[1] = val[1];
      dst[2] = val[2];
      dst[3] = val[3];
      (void)gx;
      (void)gy;
    };
    auto setVertexGridAttrs = [&](u32 vIdx, float gx, float gy) {
      const float x = -0.95f + 1.90f * gx;
      const float y = -0.95f + 1.90f * gy;
      for (u32 a = 0; a < 16u; ++a) {
        float v[4];
        if (a == 0u) {
          v[0] = x;
          v[1] = y;
          v[2] = 0.25f + 0.15f * gx;
          v[3] = 1.0f;
        } else {
          v[0] = 0.2f + 0.6f * gx;
          v[1] = 0.2f + 0.6f * gy;
          v[2] = 0.1f * static_cast<float>(a);
          v[3] = 1.0f;
        }
        writeAttr(vIdx, gx, gy, a, v);
      }
    };
    u32 vCursor = 0u;
    for (u32 row = 0; row < 4u; ++row) {
      for (u32 col = 0; col < 4u; ++col) {
        const float x0 = static_cast<float>(col) / 4.0f;
        const float x1 = static_cast<float>(col + 1u) / 4.0f;
        const float y0 = static_cast<float>(row) / 4.0f;
        const float y1 = static_cast<float>(row + 1u) / 4.0f;
        setVertexGridAttrs(vCursor++, x0, y0);
        setVertexGridAttrs(vCursor++, x1, y0);
        setVertexGridAttrs(vCursor++, x1, y1);
        setVertexGridAttrs(vCursor++, x0, y0);
        setVertexGridAttrs(vCursor++, x1, y1);
        setVertexGridAttrs(vCursor++, x0, y1);
      }
    }
    vsVbo = [dev newBufferWithBytes:vsVerts.data()
                             length:vsVerts.size() * sizeof(float)
                            options:MTLResourceStorageModeShared];

    constBuf = [dev newBufferWithLength:kMaxConstSlots * 4u * sizeof(float)
                                options:MTLResourceStorageModeShared];
  }
};

void fillSyntheticConstants(u64 shaderHash, u32 seedIdx, bool isVertex, u32 vsPatternIdx,
                            std::array<std::array<float, 4>, kMaxConstSlots>& outFloats,
                            std::array<bool, 16>& outBools) {
  u64 rng = shaderHash ^ (0x9e3779b97f4a7c15ULL * (seedIdx + 1u)) ^
            (static_cast<u64>(vsPatternIdx) << 32);
  for (u32 i = 0; i < 16u; ++i) {
    outBools[i] = ((i + seedIdx) % 2u) == 0u;
  }
  if (!isVertex) {
    for (u32 c = 0; c < kMaxConstSlots; ++c) {
      if (seedIdx == 0u) {
        outFloats[c] = {randRange(rng, 0.25f, 1.35f), randRange(rng, 0.25f, 1.35f),
                        randRange(rng, 0.25f, 1.35f), randRange(rng, 0.55f, 1.85f)};
      } else {
        outFloats[c] = {
            randRange(rng, -1.75f, 1.75f), randRange(rng, -1.75f, 1.75f),
            randRange(rng, -1.75f, 1.75f),
            (splitmix64(rng) & 1u) ? randRange(rng, 0.5f, 1.8f) : randRange(rng, -1.8f, -0.5f)};
      }
    }
    return;
  }

  // Vertex shader conditioned 4x4 affine matrices across c[4*k .. 4*k+3]
  for (u32 c = 0; c < kMaxConstSlots; c += 4u) {
    const float eps =
        (vsPatternIdx == 0u && seedIdx == 0u) ? 0.03f : (vsPatternIdx == 1u ? 0.0f : 0.08f);
    const float p = vsPatternIdx == 2u ? 1.0f : 0.85f;
    outFloats[c + 0u] = {p, randRange(rng, -eps, eps), randRange(rng, -eps, eps), 0.0f};
    outFloats[c + 1u] = {randRange(rng, -eps, eps), p, randRange(rng, -eps, eps), 0.0f};
    outFloats[c + 2u] = {randRange(rng, -eps, eps), randRange(rng, -eps, eps), 0.45f, 0.25f};
    outFloats[c + 3u] = {0.0f, 0.0f, 0.0f, 1.0f};
    if (vsPatternIdx == 1u) {
      // Pure identity rows + unit constants fallback
      outFloats[c + 0u] = {1.0f, 0.0f, 0.0f, 0.0f};
      outFloats[c + 1u] = {0.0f, 1.0f, 0.0f, 0.0f};
      outFloats[c + 2u] = {0.0f, 0.0f, 0.5f, 0.25f};
      outFloats[c + 3u] = {0.0f, 0.0f, 0.0f, 1.0f};
    }
  }
}

bool psWrittenF16(const std::array<float, 4>& rgba) {
  return !(rgba[0] == kPsSentinel[0] && rgba[1] == kPsSentinel[1] && rgba[2] == kPsSentinel[2] &&
           rgba[3] == kPsSentinel[3]);
}

bool psWrittenU8(const std::array<u8, 4>& rgba) {
  return !(rgba[0] == kRgba8Sentinel[0] && rgba[1] == kRgba8Sentinel[1] &&
           rgba[2] == kRgba8Sentinel[2] && rgba[3] == kRgba8Sentinel[3]);
}

bool sameSignInf(float a, float b) {
  return std::isinf(a) && std::isinf(b) && (std::signbit(a) == std::signbit(b));
}

bool sameNonFiniteClass(float a, float b) {
  return (std::isnan(a) && std::isnan(b)) || sameSignInf(a, b);
}

id<MTLLibrary> compileMsl(id<MTLDevice> dev, const std::string& msl, std::string& errOut) {
  NSError* err = nil;
  NSString* src = [[NSString alloc] initWithBytes:msl.data()
                                           length:msl.size()
                                         encoding:NSUTF8StringEncoding];
  MTLCompileOptions* opts = [MTLCompileOptions new];
  id<MTLLibrary> lib = [dev newLibraryWithSource:src options:opts error:&err];
  if (!lib) {
    errOut = err ? [[err localizedDescription] UTF8String] : "MSL compile failed";
  }
  return lib;
}

id<MTLLibrary> loadAirLib(id<MTLDevice> dev, std::span<const u8> bytes, std::string& errOut) {
  NSError* err = nil;
  dispatch_data_t data =
      dispatch_data_create(bytes.data(), bytes.size(), nullptr, DISPATCH_DATA_DESTRUCTOR_DEFAULT);
  id<MTLLibrary> lib = [dev newLibraryWithData:data error:&err];
  if (!lib) {
    errOut = err ? [[err localizedDescription] UTF8String] : "AIR newLibraryWithData failed";
  }
  return lib;
}

std::vector<float> readbackRgba16Float(id<MTLTexture> tex) {
  std::vector<u16> raw(kRtSize * kRtSize * 4u);
  [tex getBytes:raw.data()
      bytesPerRow:kRtSize * 8u
       fromRegion:MTLRegionMake2D(0, 0, kRtSize, kRtSize)
      mipmapLevel:0];
  std::vector<float> out(raw.size());
  for (size_t i = 0; i < raw.size(); ++i) {
    out[i] = fp16ToFloat(raw[i]);
  }
  return out;
}

std::vector<u8> readbackRgba8(id<MTLTexture> tex) {
  std::vector<u8> out(kRtSize * kRtSize * 4u);
  [tex getBytes:out.data()
      bytesPerRow:kRtSize * 4u
       fromRegion:MTLRegionMake2D(0, 0, kRtSize, kRtSize)
      mipmapLevel:0];
  return out;
}

struct RenderedOutputs {
  std::array<std::vector<float>, 4> f16{};
  std::array<std::vector<u8>, 4> u8{};
  std::vector<float> depth;
};

void renderStagePass(SharedGpuContext& gpu, id<MTLRenderPipelineState> pso, bool isVertexShader,
                     u32 rtCount, bool useRgba8, bool hasDepth, const IrModule& ir,
                     const std::array<std::array<float, 4>, kMaxConstSlots>& consts,
                     RenderedOutputs& out) {
  std::memcpy([gpu.constBuf contents], consts.data(), kMaxConstSlots * 4u * sizeof(float));

  id<MTLCommandBuffer> cb = [gpu.queue commandBuffer];
  MTLRenderPassDescriptor* rpd = [MTLRenderPassDescriptor renderPassDescriptor];
  for (u32 i = 0; i < rtCount; ++i) {
    rpd.colorAttachments[i].texture = useRgba8 ? gpu.rtU8[i] : gpu.rtF16[i];
    rpd.colorAttachments[i].loadAction = MTLLoadActionClear;
    rpd.colorAttachments[i].storeAction = MTLStoreActionStore;
    if (useRgba8) {
      rpd.colorAttachments[i].clearColor =
          MTLClearColorMake(kRgba8Sentinel[0] / 255.0, kRgba8Sentinel[1] / 255.0,
                            kRgba8Sentinel[2] / 255.0, kRgba8Sentinel[3] / 255.0);
    } else {
      rpd.colorAttachments[i].clearColor =
          MTLClearColorMake(kPsSentinel[0], kPsSentinel[1], kPsSentinel[2], kPsSentinel[3]);
    }
  }
  if (hasDepth) {
    rpd.depthAttachment.texture = gpu.depthTex;
    rpd.depthAttachment.loadAction = MTLLoadActionClear;
    rpd.depthAttachment.clearDepth = 1.0;
    rpd.depthAttachment.storeAction = MTLStoreActionStore;
  }

  id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:rpd];
  [enc setRenderPipelineState:pso];
  [enc setCullMode:MTLCullModeNone];
  if (hasDepth) {
    MTLDepthStencilDescriptor* dsd = [MTLDepthStencilDescriptor new];
    dsd.depthCompareFunction = MTLCompareFunctionAlways;
    dsd.depthWriteEnabled = YES;
    [enc setDepthStencilState:[gpu.dev newDepthStencilStateWithDescriptor:dsd]];
  }
  if (isVertexShader) {
    [enc setVertexBuffer:gpu.constBuf offset:0 atIndex:0];
    if (!ir.inputs.empty()) {
      [enc setVertexBuffer:gpu.vsVbo offset:0 atIndex:1];
    }
    [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:96];
  } else {
    [enc setVertexBuffer:gpu.psVbo offset:0 atIndex:1];
    [enc setFragmentBuffer:gpu.constBuf offset:0 atIndex:3];
    for (const auto& s : ir.samplers) {
      id<MTLTexture> tex = gpu.tex2D;
      if (s.textureType == TextureType::Cube)
        tex = gpu.texCube;
      else if (s.textureType == TextureType::Volume)
        tex = gpu.tex3D;
      [enc setFragmentTexture:tex atIndex:s.index];
      [enc setFragmentSamplerState:gpu.sampler atIndex:s.index];
    }
    [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:12];
  }
  [enc endEncoding];

  if (hasDepth) {
    id<MTLBlitCommandEncoder> blit = [cb blitCommandEncoder];
    [blit copyFromTexture:gpu.depthTex
                     sourceSlice:0
                     sourceLevel:0
                    sourceOrigin:MTLOriginMake(0, 0, 0)
                      sourceSize:MTLSizeMake(kRtSize, kRtSize, 1)
                        toBuffer:gpu.depthReadback
               destinationOffset:0
          destinationBytesPerRow:kRtSize * sizeof(float)
        destinationBytesPerImage:kRtSize * kRtSize * sizeof(float)];
    [blit endEncoding];
  }
  [cb commit];
  [cb waitUntilCompleted];
  if ([cb status] != MTLCommandBufferStatusCompleted) {
    throw std::runtime_error("Metal command buffer failed during Stage 3 render");
  }
  for (u32 i = 0; i < rtCount; ++i) {
    if (useRgba8)
      out.u8[i] = readbackRgba8(gpu.rtU8[i]);
    else
      out.f16[i] = readbackRgba16Float(gpu.rtF16[i]);
  }
  if (hasDepth) {
    out.depth.resize(kRtSize * kRtSize);
    std::memcpy(out.depth.data(), [gpu.depthReadback contents], out.depth.size() * sizeof(float));
  }
}

void recordMismatch(GateReport& rep, MismatchRecord m) {
  ++rep.totalMismatchCount;
  if (rep.mismatches.size() < kMaxMismatchesRecorded) {
    rep.mismatches.push_back(std::move(m));
  }
}

bool compareRenderOutputs(GateReport& rep, const GateOptions& opts, const DiscoveredShader& sh,
                          u32 seed, u32 rtCount, bool useRgba8, bool hasDepth,
                          const RenderedOutputs& mslOut, const RenderedOutputs& airOut,
                          u64& outWrittenPixels) {
  bool ok = true;
  outWrittenPixels = 0u;
  const bool injectColor = (opts.injectMismatch == "color");
  const bool injectDiscard = (opts.injectMismatch == "discard");
  const bool injectDepth = (opts.injectMismatch == "depth");

  for (u32 rt = 0; rt < rtCount; ++rt) {
    for (u32 y = 0; y < kRtSize; ++y) {
      for (u32 x = 0; x < kRtSize; ++x) {
        const size_t idx = (y * kRtSize + x) * 4u;
        if (useRgba8) {
          std::array<u8, 4> m = {mslOut.u8[rt][idx], mslOut.u8[rt][idx + 1], mslOut.u8[rt][idx + 2],
                                 mslOut.u8[rt][idx + 3]};
          std::array<u8, 4> a = {airOut.u8[rt][idx], airOut.u8[rt][idx + 1], airOut.u8[rt][idx + 2],
                                 airOut.u8[rt][idx + 3]};
          if (injectColor && rt == 0u && x == 0u && y == 0u) a[0] ^= 0x20u;
          if (injectDiscard && rt == 0u && x == 0u && y == 0u) a = kRgba8Sentinel;
          const bool mw = psWrittenU8(m);
          const bool aw = psWrittenU8(a);
          if (mw != aw) {
            recordMismatch(rep, {sh.relPath,
                                 toHex64(sh.hash),
                                 sh.isVertex ? "vertex" : "pixel",
                                 sh.modelName,
                                 seed,
                                 sh.isVertex ? "clip_mismatch" : "discard_mismatch",
                                 x,
                                 y,
                                 "mrt" + std::to_string(rt) + "_u8",
                                 {m[0] / 255.0f, m[1] / 255.0f, m[2] / 255.0f, m[3] / 255.0f},
                                 {a[0] / 255.0f, a[1] / 255.0f, a[2] / 255.0f, a[3] / 255.0f},
                                 1.0f});
            return false;
          }
          if (!mw) continue;
          if (rt == 0u) ++outWrittenPixels;
          int maxL = 0;
          for (size_t c = 0; c < 4u; ++c) {
            maxL = std::max(maxL, std::abs(static_cast<int>(m[c]) - static_cast<int>(a[c])));
          }
          if (maxL > 1) {
            recordMismatch(rep, {sh.relPath,
                                 toHex64(sh.hash),
                                 sh.isVertex ? "vertex" : "pixel",
                                 sh.modelName,
                                 seed,
                                 "rgba8_delta",
                                 x,
                                 y,
                                 "mrt" + std::to_string(rt) + "_u8",
                                 {m[0] / 255.0f, m[1] / 255.0f, m[2] / 255.0f, m[3] / 255.0f},
                                 {a[0] / 255.0f, a[1] / 255.0f, a[2] / 255.0f, a[3] / 255.0f},
                                 static_cast<float>(maxL) / 255.0f});
            return false;
          }
        } else {
          std::array<float, 4> m = {mslOut.f16[rt][idx], mslOut.f16[rt][idx + 1],
                                    mslOut.f16[rt][idx + 2], mslOut.f16[rt][idx + 3]};
          std::array<float, 4> a = {airOut.f16[rt][idx], airOut.f16[rt][idx + 1],
                                    airOut.f16[rt][idx + 2], airOut.f16[rt][idx + 3]};
          if (injectColor && rt == 0u && x == 0u && y == 0u) a[0] += 0.25f;
          if (injectDiscard && rt == 0u && x == 0u && y == 0u) a = kPsSentinel;
          const bool mw = psWrittenF16(m);
          const bool aw = psWrittenF16(a);
          if (mw != aw) {
            recordMismatch(
                rep, {sh.relPath, toHex64(sh.hash), sh.isVertex ? "vertex" : "pixel", sh.modelName,
                      seed, sh.isVertex ? "clip_mismatch" : "discard_mismatch", x, y,
                      "mrt" + std::to_string(rt), m, a, 1.0f});
            return false;
          }
          if (!mw) continue;
          if (rt == 0u) ++outWrittenPixels;
          float maxD = 0.0f;
          for (size_t c = 0; c < 4u; ++c) {
            const bool mf = std::isfinite(m[c]);
            const bool af = std::isfinite(a[c]);
            if (!mf || !af) {
              if (sameNonFiniteClass(m[c], a[c])) {
                ++rep.gpuDiff.bothNonFiniteEvents;
                continue;
              }
              recordMismatch(rep, {sh.relPath, toHex64(sh.hash), sh.isVertex ? "vertex" : "pixel",
                                   sh.modelName, seed, "one_sided_nonfinite", x, y,
                                   "mrt" + std::to_string(rt), m, a, 1.0e9f});
              return false;
            }
            const float diff = std::fabs(m[c] - a[c]);
            const float limit =
                std::max(opts.absTol, opts.relTol * std::max(std::fabs(m[c]), std::fabs(a[c])));
            maxD = std::max(maxD, diff);
            if (diff > limit) {
              ok = false;
            }
          }
          if (!ok) {
            recordMismatch(
                rep, {sh.relPath, toHex64(sh.hash), sh.isVertex ? "vertex" : "pixel", sh.modelName,
                      seed, "rgba16f_delta", x, y, "mrt" + std::to_string(rt), m, a, maxD});
            return false;
          }
        }
      }
    }
  }

  if (hasDepth) {
    for (u32 y = 0; y < kRtSize; ++y) {
      for (u32 x = 0; x < kRtSize; ++x) {
        const size_t idx = y * kRtSize + x;
        const float md = mslOut.depth[idx];
        float ad = airOut.depth[idx];
        if (injectDepth && x == 0u && y == 0u) ad += 0.05f;
        const bool mdFin = std::isfinite(md);
        const bool adFin = std::isfinite(ad);
        if (!mdFin || !adFin) {
          if (sameNonFiniteClass(md, ad)) {
            ++rep.gpuDiff.bothNonFiniteEvents;
            continue;
          }
          recordMismatch(rep, {sh.relPath,
                               toHex64(sh.hash),
                               "pixel",
                               sh.modelName,
                               seed,
                               "one_sided_nonfinite",
                               x,
                               y,
                               "depth",
                               {md, 0, 0, 0},
                               {ad, 0, 0, 0},
                               1.0e9f});
          return false;
        }
        const float dd = std::fabs(md - ad);
        if (dd > 1.0e-4f) {
          recordMismatch(rep, {sh.relPath,
                               toHex64(sh.hash),
                               "pixel",
                               sh.modelName,
                               seed,
                               "depth_delta",
                               x,
                               y,
                               "depth",
                               {md, 0, 0, 0},
                               {ad, 0, 0, 0},
                               dd});
          return false;
        }
        if (rtCount == 0u && std::fabs(md - 1.0f) > 1.0e-5f) {
          ++outWrittenPixels;
        }
      }
    }
  }
  return ok;
}

bool saveBinaryArchive(id<MTLDevice> dev, MTLRenderPipelineDescriptor* desc,
                       const fs::path& outPath, std::string& errOut) {
  NSError* err = nil;
  id<MTLBinaryArchive> archive =
      [dev newBinaryArchiveWithDescriptor:[MTLBinaryArchiveDescriptor new] error:&err];
  if (!archive) {
    errOut =
        err ? [[err localizedDescription] UTF8String] : "newBinaryArchiveWithDescriptor failed";
    return false;
  }
  if (![archive addRenderPipelineFunctionsWithDescriptor:desc error:&err]) {
    errOut = err ? [[err localizedDescription] UTF8String]
                 : "addRenderPipelineFunctionsWithDescriptor failed";
    return false;
  }
  NSURL* url = [NSURL fileURLWithPath:[NSString stringWithUTF8String:outPath.c_str()]];
  if (![archive serializeToURL:url error:&err]) {
    errOut = err ? [[err localizedDescription] UTF8String] : "serializeToURL failed";
    return false;
  }
  return true;
}

void runAgxBatchAudit(const GateOptions& opts, const std::vector<AgxPairSpec>& pairs,
                      GateReport& rep) {
  if (pairs.empty()) return;
  if (opts.extractorPath.empty() || opts.pythonPath.empty() || opts.disasmPath.empty()) {
    throw std::runtime_error("--agx-audit requires --extractor, --python, and --disasm paths");
  }

  const fs::path tmpDir = fs::path(pairs[0].mslArcPath).parent_path();
  const fs::path manifestPath = tmpDir / "agx_pairs.json";
  {
    std::ofstream mOut(manifestPath, std::ios::binary | std::ios::trunc);
    mOut << "[\n";
    for (size_t i = 0; i < pairs.size(); ++i) {
      const auto& p = pairs[i];
      mOut << "  {\"label\": \"" << jsonEscape(p.label) << "\""
           << ", \"hash\": \"" << jsonEscape(p.hash) << "\""
           << ", \"stage\": \"" << jsonEscape(p.stage) << "\""
           << ", \"model\": \"" << jsonEscape(p.model) << "\""
           << ", \"msl_arc\": \"" << jsonEscape(p.mslArcPath) << "\""
           << ", \"air_arc\": \"" << jsonEscape(p.airArcPath) << "\""
           << ", \"expect_mask\": " << (p.expectSampleMask ? "true" : "false")
           << ", \"expect_zs\": " << (p.expectZsEmit ? "true" : "false") << "}"
           << (i + 1u < pairs.size() ? "," : "") << "\n";
    }
    mOut << "]\n";
  }

  const fs::path pyPath = tmpDir / "agx_batch_audit.py";
  {
    std::ofstream pyOut(pyPath, std::ios::binary | std::ios::trunc);
    pyOut << R"PY(
import io, json, os, re, subprocess, sys
from contextlib import redirect_stdout

manifest_path, extractor, disasm_path = sys.argv[1:4]
sys.path.insert(0, os.path.dirname(disasm_path))
import disassemble

UREG_RE = re.compile(r"\bu(\d+)([lh])\b")
UNIFORM_STORE_RE = re.compile(r"\b(?:u|r)(\d+)([lh])(?:_[ur]?\d+[lh])*")
CPROG_SAFE_UNIFORM_HALVES = 500

def uniform_store_end_half(operands):
    dest = operands.split(",", 1)[0]
    max_half = -1
    for tok in dest.replace("_", " ").split():
        m = UREG_RE.search(tok)
        if m:
            idx = int(m.group(1))
            max_half = max(max_half, idx * 2 + (0 if m.group(2) == "l" else 1))
    return max_half + 1

def inspect_archive(arc_path):
    res = {}
    for stage in ("vertex", "fragment"):
        blob = subprocess.check_output([extractor, f"--extract-{stage}", "-", arc_path])
        if not blob:
            continue
        listing = subprocess.check_output([extractor, "--list-shaders", "-"], input=blob).decode()
        stage_info = {
            "insns": 0,
            "stack_ops": 0,
            "todo_ops": 0,
            "sample_mask": 0,
            "zs_emit": 0,
            "cprog_uniform_halves": 0,
            "cprog_over_cap": 0,
        }
        saw_main = False
        for line in listing.splitlines():
            parts = line.strip().partition(" ")
            name = parts[2]
            if name not in ("_agc.main", "_agc.main.constant_program"):
                continue
            raw = subprocess.check_output([extractor, "--extract-named-shader", name, "--output", "-", "-"], input=blob)
            while len(raw) > 2 and raw[-2] == 8 and raw[-1] == 0:
                raw = raw[:-2]
            buf = io.StringIO()
            with redirect_stdout(buf):
                disassemble.disassemble(raw, code_offset=0)
            insns = stack_ops = todo_ops = sample_mask = zs_emit = 0
            u_read = u_written = 0
            for ln in buf.getvalue().splitlines():
                s = ln.strip()
                if not s or ":" not in s:
                    continue
                p = s.split(None, 3)
                if len(p) < 3 or not p[0].endswith(":"):
                    continue
                insns += 1
                m = p[2]
                ops = p[3] if len(p) > 3 else ""
                base = m.split(".", 1)[0]
                if "TODO" in m or "?" in m:
                    todo_ops += 1
                if m.startswith("stack_") or m.startswith("TODO.stack_"):
                    stack_ops += 1
                if base == "sample_mask":
                    sample_mask += 1
                if base == "zs_emit":
                    zs_emit += 1
                if base == "uniform_store":
                    u_written = max(u_written, uniform_store_end_half(ops))
                for tok in ops.replace("_", " ").split():
                    for um in UREG_RE.finditer(tok):
                        u_read = max(u_read, int(um.group(1)) * 2 + (0 if um.group(2) == "l" else 1) + 1)
            peak_u = max(u_read, u_written)
            if name == "_agc.main":
                saw_main = True
                stage_info["insns"] = insns
                stage_info["stack_ops"] = stack_ops
                stage_info["todo_ops"] = todo_ops
                stage_info["sample_mask"] = sample_mask
                stage_info["zs_emit"] = zs_emit
                stage_info["cprog_uniform_halves"] = max(stage_info["cprog_uniform_halves"], peak_u)
            else:
                stage_info["cprog_uniform_halves"] = max(stage_info["cprog_uniform_halves"], peak_u)
            if stage_info["cprog_uniform_halves"] > CPROG_SAFE_UNIFORM_HALVES:
                stage_info["cprog_over_cap"] = 1
        if saw_main:
            res[stage] = stage_info
    return res

pairs = json.load(open(manifest_path))
audited = passed = stack_reg = todo_reg = cprog_reg = mask_zs_reg = 0
ratios = []
mismatches = []
warnings = []
for item in pairs:
    audited += 1
    m = inspect_archive(item["msl_arc"])
    a = inspect_archive(item["air_arc"])
    st = item["stage"]
    ok = True
    if st not in m or st not in a:
        ok = False
        mismatches.append({"file": item["label"], "hash": item["hash"], "stage": st, "model": item["model"], "kind": "agx_missing_stage"})
    else:
        ms, ar = m[st], a[st]
        ratios.append(float(ar["insns"]) / float(max(1, ms["insns"])))
        if ar["stack_ops"] > ms["stack_ops"]:
            stack_reg += 1
            ok = False
            mismatches.append({"file": item["label"], "hash": item["hash"], "stage": st, "model": item["model"], "kind": "agx_stack_regression", "max_delta": float(ar["stack_ops"] - ms["stack_ops"])})
        if ar["cprog_over_cap"] > ms["cprog_over_cap"]:
            cprog_reg += 1
            ok = False
            mismatches.append({"file": item["label"], "hash": item["hash"], "stage": st, "model": item["model"], "kind": "agx_cprog_overflow_regression", "max_delta": float(ar["cprog_uniform_halves"] - ms["cprog_uniform_halves"])})
        if ar["todo_ops"] > ms["todo_ops"]:
            todo_reg += 1
            warnings.append({"file": item["label"], "hash": item["hash"], "stage": st, "model": item["model"], "kind": "agx_todo_warning", "max_delta": float(ar["todo_ops"] - ms["todo_ops"])})
        if st == "fragment":
            if ms["sample_mask"] > 0 and ar["sample_mask"] == 0:
                mask_zs_reg += 1
                ok = False
                mismatches.append({"file": item["label"], "hash": item["hash"], "stage": st, "model": item["model"], "kind": "agx_sample_mask_regression"})
            if ms["zs_emit"] > 0 and ar["zs_emit"] == 0:
                mask_zs_reg += 1
                ok = False
                mismatches.append({"file": item["label"], "hash": item["hash"], "stage": st, "model": item["model"], "kind": "agx_zs_emit_regression"})
    if ok:
        passed += 1

ratios.sort()
def pct(vals, p):
    if not vals:
        return 1.0
    idx = min(len(vals) - 1, int(p * (len(vals) - 1)))
    return vals[idx]

print(json.dumps({
    "audited": audited,
    "pass": passed,
    "stack_regressions": stack_reg,
    "todo_regressions": todo_reg,
    "cprog_overflow_regressions": cprog_reg,
    "mask_or_zs_regressions": mask_zs_reg,
    "insn_ratio_p50": pct(ratios, 0.50),
    "insn_ratio_p95": pct(ratios, 0.95),
    "insn_ratio_max": max(ratios) if ratios else 1.0,
    "mismatches": mismatches,
    "warnings": warnings,
}))
)PY";
  }

  const std::string cmd = "\"" + opts.pythonPath + "\" \"" + pyPath.string() + "\" \"" +
                          manifestPath.string() + "\" \"" + opts.extractorPath + "\" \"" +
                          opts.disasmPath + "\"";
  FILE* pipe = popen(cmd.c_str(), "r");
  if (!pipe) {
    throw std::runtime_error("failed to execute AGX batch audit Python script");
  }
  char buf[4096];
  std::string jsonOut;
  while (std::fgets(buf, sizeof(buf), pipe) != nullptr) {
    jsonOut += buf;
  }
  const int rc = pclose(pipe);
  if (rc != 0 || jsonOut.empty()) {
    throw std::runtime_error("AGX batch audit failed: " + jsonOut);
  }

  NSData* data = [NSData dataWithBytes:jsonOut.data() length:jsonOut.size()];
  NSError* jErr = nil;
  id parsed = [NSJSONSerialization JSONObjectWithData:data options:0 error:&jErr];
  if (![parsed isKindOfClass:[NSDictionary class]]) {
    throw std::runtime_error("invalid AGX batch audit JSON output: " + jsonOut);
  }
  NSDictionary* dict = (NSDictionary*)parsed;
  rep.agxAudit.audited = [dict[@"audited"] unsignedLongLongValue];
  rep.agxAudit.pass = [dict[@"pass"] unsignedLongLongValue];
  rep.agxAudit.stackRegressions = [dict[@"stack_regressions"] unsignedLongLongValue];
  rep.agxAudit.todoRegressions = [dict[@"todo_regressions"] unsignedLongLongValue];
  rep.agxAudit.cprogOverflowRegressions =
      [dict[@"cprog_overflow_regressions"] unsignedLongLongValue];
  rep.agxAudit.maskOrZsRegressions = [dict[@"mask_or_zs_regressions"] unsignedLongLongValue];
  if (NSArray* warnArr = dict[@"warnings"]) {
    for (NSDictionary* w in warnArr) {
      std::fprintf(stderr, "WARN: %s (%s) %s delta=%.1f\n",
                   w[@"file"] ? [w[@"file"] UTF8String] : "",
                   w[@"hash"] ? [w[@"hash"] UTF8String] : "",
                   w[@"kind"] ? [w[@"kind"] UTF8String] : "agx_todo_warning",
                   w[@"max_delta"] ? [w[@"max_delta"] doubleValue] : 0.0);
    }
  }
  rep.agxAudit.insnRatioP50 = [dict[@"insn_ratio_p50"] doubleValue];
  rep.agxAudit.insnRatioP95 = [dict[@"insn_ratio_p95"] doubleValue];
  rep.agxAudit.insnRatioMax = [dict[@"insn_ratio_max"] doubleValue];
  NSArray* mmArr = dict[@"mismatches"];
  for (NSDictionary* mm in mmArr) {
    MismatchRecord rec;
    rec.file = [mm[@"file"] UTF8String];
    rec.hash = [mm[@"hash"] UTF8String];
    rec.stage = [mm[@"stage"] UTF8String];
    rec.model = [mm[@"model"] UTF8String];
    rec.kind = [mm[@"kind"] UTF8String];
    if (mm[@"max_delta"]) {
      rec.maxDelta = [mm[@"max_delta"] floatValue];
    }
    recordMismatch(rep, std::move(rec));
  }
}

void writeReportJson(const fs::path& path, const GateReport& rep) {
  if (path.has_parent_path()) {
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
  }
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  if (!out) {
    throw std::runtime_error("failed to write JSON report to " + path.string());
  }
  out << "{\n"
      << "  \"schema\": \"dxmt9.d3dbc_batch_gate_report.v1\",\n"
      << "  \"bundle_provenance\": {\n"
      << "    \"manifested\": " << (rep.provenance.manifested ? "true" : "false") << ",\n"
      << "    \"bundle_id\": \"" << jsonEscape(rep.provenance.bundleId) << "\",\n"
      << "    \"app_id\": \"" << jsonEscape(rep.provenance.appId) << "\",\n"
      << "    \"scene\": \"" << jsonEscape(rep.provenance.scene) << "\",\n"
      << "    \"source_kind\": \"" << jsonEscape(rep.provenance.sourceKind) << "\",\n"
      << "    \"license_scope\": \"" << jsonEscape(rep.provenance.licenseScope) << "\",\n"
      << "    \"captured_at\": \"" << jsonEscape(rep.provenance.capturedAt) << "\",\n"
      << "    \"dxmt9_git_sha\": \"" << jsonEscape(rep.provenance.dxmt9GitSha) << "\"\n"
      << "  },\n"
      << "  \"input_dir\": \"" << jsonEscape(rep.inputDir) << "\",\n"
      << "  \"total_bin_files\": " << rep.totalBinFiles << ",\n"
      << "  \"unique_shaders\": " << rep.uniqueShaders << ",\n"
      << "  \"ingest_invalid\": " << rep.ingestInvalid << ",\n"
      << "  \"decode_failed\": " << rep.decodeFailed << ",\n"
      << "  \"stage_counts\": {\n"
      << "    \"vs_2_0\": " << rep.stages.vs_2_0 << ",\n"
      << "    \"vs_3_0\": " << rep.stages.vs_3_0 << ",\n"
      << "    \"ps_2_0\": " << rep.stages.ps_2_0 << ",\n"
      << "    \"ps_2_x\": " << rep.stages.ps_2_x << ",\n"
      << "    \"ps_3_0\": " << rep.stages.ps_3_0 << ",\n"
      << "    \"other\": " << rep.stages.other << "\n"
      << "  },\n"
      << "  \"ssa_verified\": " << rep.ssaVerified << ",\n"
      << "  \"air_emitted\": " << rep.airEmitted << ",\n"
      << "  \"air_load_mismatch\": " << rep.airLoadMismatch << ",\n"
      << "  \"fail_closed_violations\": " << rep.failClosedViolations << ",\n"
      << "  \"fallback_histogram\": [\n";
  for (size_t i = 0; i < rep.fallbacks.size(); ++i) {
    const auto& fb = rep.fallbacks[i];
    out << "    {\"reason\": \"" << jsonEscape(fb.reason) << "\", \"count\": " << fb.count
        << ", \"sample_hashes\": [";
    for (size_t h = 0; h < fb.sampleHashes.size(); ++h) {
      out << "\"" << jsonEscape(fb.sampleHashes[h]) << "\""
          << (h + 1u < fb.sampleHashes.size() ? ", " : "");
    }
    out << "]}" << (i + 1u < rep.fallbacks.size() ? "," : "") << "\n";
  }
  out << "  ],\n"
      << "  \"gpu_diff\": {\n"
      << "    \"attempted\": " << rep.gpuDiff.attempted << ",\n"
      << "    \"non_vacuous_passed\": " << rep.gpuDiff.nonVacuousPassed << ",\n"
      << "    \"all_discarded_both\": " << rep.gpuDiff.allDiscardedBoth << ",\n"
      << "    \"vs_vacuous_clipped\": " << rep.gpuDiff.vsVacuousClipped << ",\n"
      << "    \"both_nonfinite_events\": " << rep.gpuDiff.bothNonFiniteEvents << ",\n"
      << "    \"vm_checked\": " << rep.gpuDiff.vmChecked << ",\n"
      << "    \"mismatches_count\": " << rep.totalMismatchCount << "\n"
      << "  },\n"
      << "  \"agx_audit\": {\n"
      << "    \"audited\": " << rep.agxAudit.audited << ",\n"
      << "    \"pass\": " << rep.agxAudit.pass << ",\n"
      << "    \"stack_regressions\": " << rep.agxAudit.stackRegressions << ",\n"
      << "    \"todo_regressions\": " << rep.agxAudit.todoRegressions << ",\n"
      << "    \"cprog_overflow_regressions\": " << rep.agxAudit.cprogOverflowRegressions << ",\n"
      << "    \"mask_or_zs_regressions\": " << rep.agxAudit.maskOrZsRegressions << ",\n"
      << "    \"insn_ratio_p50\": " << rep.agxAudit.insnRatioP50 << ",\n"
      << "    \"insn_ratio_p95\": " << rep.agxAudit.insnRatioP95 << ",\n"
      << "    \"insn_ratio_max\": " << rep.agxAudit.insnRatioMax << "\n"
      << "  },\n"
      << "  \"d3dbc_certify\": {\n"
      << "    \"enabled\": " << (rep.d3dbcCertify.enabled ? "true" : "false") << ",\n"
      << "    \"attempted\": " << rep.d3dbcCertify.attempted << ",\n"
      << "    \"valid\": " << rep.d3dbcCertify.valid << ",\n"
      << "    \"rejected\": " << rep.d3dbcCertify.rejected << "\n"
      << "  },\n"
      << "  \"air_certify\": {\n"
      << "    \"enabled\": " << (rep.airCertify.enabled ? "true" : "false") << ",\n"
      << "    \"attempted\": " << rep.airCertify.attempted << ",\n"
      << "    \"valid\": " << rep.airCertify.valid << ",\n"
      << "    \"rejected\": " << rep.airCertify.rejected << "\n"
      << "  },\n"
      << "  \"msl_certify\": {\n"
      << "    \"enabled\": " << (rep.mslCertify.enabled ? "true" : "false") << ",\n"
      << "    \"attempted\": " << rep.mslCertify.attempted << ",\n"
      << "    \"valid\": " << rep.mslCertify.valid << ",\n"
      << "    \"rejected\": " << rep.mslCertify.rejected << ",\n"
      << "    \"opt_valid\": " << rep.mslCertify.optValid << ",\n"
      << "    \"abi_valid\": " << rep.mslCertify.abiValid << ",\n"
      << "    \"pp_valid\": " << rep.mslCertify.ppValid << ",\n"
      << "    \"msl_valid\": " << rep.mslCertify.mslValid << "\n"
      << "  },\n"
      << "  \"mismatches\": [\n";
  for (size_t i = 0; i < rep.mismatches.size(); ++i) {
    const auto& m = rep.mismatches[i];
    out << "    {"
        << "\"file\": \"" << jsonEscape(m.file) << "\", "
        << "\"hash\": \"" << jsonEscape(m.hash) << "\", "
        << "\"stage\": \"" << jsonEscape(m.stage) << "\", "
        << "\"model\": \"" << jsonEscape(m.model) << "\", "
        << "\"seed\": " << m.seed << ", "
        << "\"kind\": \"" << jsonEscape(m.kind) << "\", "
        << "\"x\": " << m.x << ", "
        << "\"y\": " << m.y << ", "
        << "\"attachment\": \"" << jsonEscape(m.attachment) << "\", "
        << "\"msl_rgba\": [" << m.mslRgba[0] << ", " << m.mslRgba[1] << ", " << m.mslRgba[2] << ", "
        << m.mslRgba[3] << "], "
        << "\"air_rgba\": [" << m.airRgba[0] << ", " << m.airRgba[1] << ", " << m.airRgba[2] << ", "
        << m.airRgba[3] << "], "
        << "\"max_delta\": " << m.maxDelta << "}" << (i + 1u < rep.mismatches.size() ? "," : "")
        << "\n";
  }
  out << "  ]\n"
      << "}\n";
}

GateOptions parseArgs(int argc, char** argv) {
  GateOptions opts;
  auto needVal = [&](int& i, const char* flag) -> std::string {
    if (i + 1 >= argc) {
      throw std::runtime_error(std::string("missing value for ") + flag);
    }
    return argv[++i];
  };
  for (int i = 1; i < argc; ++i) {
    const std::string_view arg(argv[i]);
    if (arg == "--dir")
      opts.dir = needVal(i, "--dir");
    else if (arg == "--report-json")
      opts.reportJson = needVal(i, "--report-json");
    else if (arg == "--synth-seeds")
      opts.synthSeeds = static_cast<u32>(std::stoul(needVal(i, "--synth-seeds")));
    else if (arg == "--skip-gpu-diff")
      opts.skipGpuDiff = true;
    else if (arg == "--rgba8-oracle")
      opts.rgba8Oracle = true;
    else if (arg == "--abs-tol")
      opts.absTol = std::stof(needVal(i, "--abs-tol"));
    else if (arg == "--rel-tol")
      opts.relTol = std::stof(needVal(i, "--rel-tol"));
    else if (arg == "--min-air-coverage-pct")
      opts.minAirCoveragePct = std::stod(needVal(i, "--min-air-coverage-pct"));
    else if (arg == "--allow-unmanifested")
      opts.allowUnmanifested = true;
    else if (arg == "--write-manifest")
      opts.writeManifest = true;
    else if (arg == "--strict-ingest")
      opts.strictIngest = true;
    else if (arg == "--agx-audit")
      opts.agxAudit = true;
    else if (arg == "--strict-agx-todo")
      opts.strictAgxTodo = true;
    else if (arg == "--agx-all") {
      opts.agxAudit = true;
      opts.agxAll = true;
    } else if (arg == "--agx-limit") {
      opts.agxAudit = true;
      opts.agxLimit = static_cast<u32>(std::stoul(needVal(i, "--agx-limit")));
    } else if (arg == "--extractor")
      opts.extractorPath = needVal(i, "--extractor");
    else if (arg == "--python")
      opts.pythonPath = needVal(i, "--python");
    else if (arg == "--disasm")
      opts.disasmPath = needVal(i, "--disasm");
    else if (arg == "--certify-d3dbc")
      opts.certifyD3dbcValidator = needVal(i, "--certify-d3dbc");
    else if (arg == "--certify-air")
      opts.certifyAirValidator = needVal(i, "--certify-air");
    else if (arg == "--certify-msl")
      opts.certifyMslValidator = needVal(i, "--certify-msl");
    else if (arg == "--filter-hash") {
      const std::string v = needVal(i, "--filter-hash");
      opts.filterHash = std::stoull(v, nullptr, 0);
    } else if (arg == "--limit")
      opts.limit = static_cast<u32>(std::stoul(needVal(i, "--limit")));
    else if (arg == "--shard") {
      const std::string v = needVal(i, "--shard");
      const auto sl = v.find('/');
      if (sl == std::string::npos) throw std::runtime_error("invalid --shard k/m format");
      opts.shardIndex = static_cast<u32>(std::stoul(v.substr(0, sl)));
      opts.shardCount = std::max(1u, static_cast<u32>(std::stoul(v.substr(sl + 1))));
    } else if (arg == "--bundle-id")
      opts.bundleId = needVal(i, "--bundle-id");
    else if (arg == "--app-id")
      opts.appId = needVal(i, "--app-id");
    else if (arg == "--scene")
      opts.scene = needVal(i, "--scene");
    else if (arg == "--wine-id")
      opts.wineId = needVal(i, "--wine-id");
    else if (arg == "--source-kind")
      opts.sourceKind = needVal(i, "--source-kind");
    else if (arg == "--license-scope")
      opts.licenseScope = needVal(i, "--license-scope");
    else if (arg == "--git-sha")
      opts.gitSha = needVal(i, "--git-sha");
    else if (arg == "--capture-cmd")
      opts.captureCmd = needVal(i, "--capture-cmd");
    else if (arg == "--notes")
      opts.notes = needVal(i, "--notes");
    else if (arg == "--selftest-inject-mismatch")
      opts.injectMismatch = needVal(i, "--selftest-inject-mismatch");
    else {
      throw std::runtime_error(std::string("unknown option: ") + std::string(arg));
    }
  }
  if (opts.dir.empty()) {
    throw std::runtime_error("missing required --dir <path>");
  }
  if (opts.agxAudit &&
      (opts.extractorPath.empty() || opts.pythonPath.empty() || opts.disasmPath.empty())) {
    throw std::runtime_error("--agx-audit requires --extractor, --python, and --disasm paths");
  }
  return opts;
}

int runBatchGate(const GateOptions& opts) {
  const fs::path rootDir(opts.dir);
  if (!fs::exists(rootDir) || !fs::is_directory(rootDir)) {
    throw std::runtime_error("directory does not exist: " + rootDir.string());
  }

  GateReport rep;
  rep.inputDir = rootDir.string();

  std::vector<fs::path> binFiles;
  for (fs::recursive_directory_iterator it(rootDir), end; it != end; ++it) {
    if (it->is_regular_file() && it->path().extension() == ".bin") {
      binFiles.push_back(it->path());
    }
  }
  std::sort(binFiles.begin(), binFiles.end());

  std::unordered_map<u64, size_t> seenByHash;
  std::vector<DiscoveredShader> uniqueShaders;
  std::vector<std::pair<std::string, std::string>> manifestFileDigests;

  for (const auto& p : binFiles) {
    ++rep.totalBinFiles;
    const std::string rel = fs::relative(p, rootDir).generic_string();
    std::ifstream f(p, std::ios::binary | std::ios::ate);
    if (!f) {
      ++rep.ingestInvalid;
      continue;
    }
    const auto sz = f.tellg();
    if (sz <= 0 || (static_cast<u64>(sz) % 4u) != 0u || static_cast<u64>(sz) > 65536u * 4u) {
      ++rep.ingestInvalid;
      if (opts.strictIngest) throw std::runtime_error("invalid .bin size bounds: " + rel);
      continue;
    }
    f.seekg(0, std::ios::beg);
    std::vector<u8> bytes(static_cast<size_t>(sz));
    if (!f.read(reinterpret_cast<char*>(bytes.data()), sz)) {
      ++rep.ingestInvalid;
      continue;
    }
    u32 verToken = 0u;
    std::memcpy(&verToken, bytes.data(), 4u);
    const u32 verHigh = verToken >> 16;
    if (verHigh != 0xfffeu && verHigh != 0xffffu) {
      ++rep.ingestInvalid;
      if (opts.strictIngest) throw std::runtime_error("invalid D3DBC version header: " + rel);
      continue;
    }
    const bool isVs = (verHigh == 0xfffeu);
    const u32 maj = (verToken >> 8) & 0xffu;
    const u32 min = verToken & 0xffu;
    const u64 hash = hashBytes(std::as_bytes(std::span(bytes)));
    manifestFileDigests.emplace_back(rel, sha256Hex(std::span(bytes)));

    if (seenByHash.find(hash) != seenByHash.end()) {
      continue;
    }
    if (opts.filterHash.has_value() && hash != *opts.filterHash) {
      continue;
    }
    if ((hash % opts.shardCount) != opts.shardIndex) {
      continue;
    }
    if (opts.limit > 0u && uniqueShaders.size() >= opts.limit) {
      continue;
    }
    seenByHash[hash] = uniqueShaders.size();
    uniqueShaders.push_back(DiscoveredShader{rel, hash, std::move(bytes), isVs, maj, min,
                                             shaderModelName(isVs, maj, min)});
    bumpStageCount(rep.stages, isVs, maj, min);
  }
  rep.uniqueShaders = uniqueShaders.size();

  if (opts.writeManifest) {
    writeManifestFile(rootDir, opts, rep.totalBinFiles, uniqueShaders, manifestFileDigests);
  }

  std::string mErr;
  if (!parseBundleManifest(rootDir / "MANIFEST.toml", rep.provenance, mErr)) {
    if (!opts.allowUnmanifested) {
      std::cerr << "dxmt9-shader-air-batch-gate: provenance gate failed: " << mErr << "\n";
      return 1;
    }
  }

  std::unordered_map<std::string, FallbackBucket> fallbackMap;
  auto noteFallback = [&](const std::string& reason, u64 hash) {
    auto& b = fallbackMap[reason.empty() ? "unspecified" : reason];
    b.reason = reason.empty() ? "unspecified" : reason;
    ++b.count;
    if (b.sampleHashes.size() < 5u) {
      b.sampleHashes.push_back(toHex64(hash));
    }
  };

  SharedGpuContext gpu{};
  if (!opts.skipGpuDiff || opts.agxAudit) {
    gpu.init(opts.rgba8Oracle);
  } else {
    gpu.dev = MTLCreateSystemDefaultDevice();
    if (!gpu.dev) throw std::runtime_error("MTLCreateSystemDefaultDevice returned nil");
  }

  fs::path agxTmpDir;
  std::vector<AgxPairSpec> agxPairs;
  if (opts.agxAudit) {
    agxTmpDir = fs::temp_directory_path() / ("dxmt9-agx-batch-" + std::to_string(getpid()));
    fs::create_directories(agxTmpDir);
  }

  AirValidatorClient certClient;
  bool injectedCertify = false;
  if (!opts.certifyAirValidator.empty()) {
    rep.airCertify.enabled = true;
    std::string cErr;
    if (!certClient.start(opts.certifyAirValidator, &cErr)) {
      throw std::runtime_error("failed to launch AIR validator '" + opts.certifyAirValidator +
                               "': " + cErr);
    }
  }

  dxmt9::d3dbc::D3dbcValidatorClient d3dbcCertClient;
  bool injectedD3dbcCertify = false;
  if (!opts.certifyD3dbcValidator.empty()) {
    rep.d3dbcCertify.enabled = true;
    std::string cErr;
    if (!d3dbcCertClient.start(opts.certifyD3dbcValidator, &cErr)) {
      throw std::runtime_error("failed to launch D3DBC validator '" + opts.certifyD3dbcValidator +
                               "': " + cErr);
    }
  }

  auto mutateFirstLowerRawWord = [](std::string& trace) -> bool {
    std::istringstream iss(trace);
    std::ostringstream oss;
    std::string line;
    bool mutated = false;
    while (std::getline(iss, line)) {
      if (!mutated && line.rfind("RAW_WORDS ", 0) == 0) {
        std::istringstream ls(line);
        std::vector<std::string> toks;
        std::string tok;
        while (ls >> tok)
          toks.push_back(tok);
        if (toks.size() >= 3u) {
          toks[2] = std::to_string(std::stoul(toks[2]) ^ 1u);
          for (size_t k = 0; k < toks.size(); ++k) {
            if (k > 0u) oss << ' ';
            oss << toks[k];
          }
          oss << '\n';
          mutated = true;
          continue;
        }
      }
      oss << line << '\n';
    }
    if (mutated) trace = oss.str();
    return mutated;
  };

  dxmt9::msl::MslValidatorClient mslCertClient;
  bool injectedMslCertify = false;
  if (!opts.certifyMslValidator.empty()) {
    rep.mslCertify.enabled = true;
    std::string cErr;
    if (!mslCertClient.start(opts.certifyMslValidator, &cErr)) {
      throw std::runtime_error("failed to launch MSL validator '" + opts.certifyMslValidator +
                               "': " + cErr);
    }
  }

  auto mutateFirstOptDemanded = [](std::string& trace) -> bool {
    std::istringstream iss(trace);
    std::ostringstream oss;
    std::string line;
    bool mutated = false;
    while (std::getline(iss, line)) {
      if (!mutated && line.rfind("DEMANDED_POST ", 0) == 0) {
        std::istringstream ls(line);
        std::vector<std::string> toks;
        std::string tok;
        while (ls >> tok)
          toks.push_back(tok);
        if (toks.size() >= 3u) {
          toks[2] = (toks[2] == "0") ? "1" : "0";
          for (size_t k = 0; k < toks.size(); ++k) {
            if (k > 0u) oss << ' ';
            oss << toks[k];
          }
          oss << '\n';
          mutated = true;
          continue;
        }
      }
      oss << line << '\n';
    }
    if (mutated) trace = oss.str();
    return mutated;
  };

  auto mutateFirstInsValField = [](std::string& trace) -> bool {
    std::istringstream iss(trace);
    std::ostringstream oss;
    std::string line;
    bool mutated = false;
    while (std::getline(iss, line)) {
      if (!mutated) {
        std::istringstream ls(line);
        std::vector<std::string> toks;
        std::string tok;
        while (ls >> tok)
          toks.push_back(tok);
        if (toks.size() == 5u && toks[1] == "INSVAL") {
          toks[4] = (toks[4] == "0") ? "1" : "0";
          for (size_t k = 0; k < toks.size(); ++k) {
            if (k > 0u) oss << ' ';
            oss << toks[k];
          }
          oss << '\n';
          mutated = true;
          continue;
        }
      }
      oss << line << '\n';
    }
    if (mutated) trace = oss.str();
    return mutated;
  };

  u64 decodedShaders = 0u;
  for (const auto& sh : uniqueShaders) {
    ShaderBytecode code;
    code.bytes = sh.bytes;
    code.hash = sh.hash;
    const ShaderRef ref = ShaderRef::makeBytecode(sh.hash, std::move(code));

    const auto decoded =
        dxmt9::translator::test::decodeD3DBytecodeForTest(ref, sh.isVertex, DrawDesc{});
    if (decoded.instructions.empty()) {
      ++rep.decodeFailed;
      continue;
    }
    ++decodedShaders;

    IrModule preOptIr;
    LowerTranslationTrace lowerTrace;
    if (rep.d3dbcCertify.enabled) {
      const size_t nWords = sh.bytes.size() / sizeof(u32);
      std::vector<u32> rawWords(nWords);
      if (nWords > 0u) {
        std::memcpy(rawWords.data(), sh.bytes.data(), nWords * sizeof(u32));
      }
      preOptIr = lowerD3dbcToSsaIrWithTrace(rawWords, decoded, lowerTrace);
    } else {
      preOptIr = lowerD3dbcToSsaIr(decoded);
    }
    IrModule ir = preOptIr;
    OptTranslationTrace optTrace;
    if (rep.mslCertify.enabled) {
      optimizeSsaIrWithTrace(ir, optTrace, {}, /*fastMath=*/true);
    } else {
      optimizeSsaIr(ir);
    }
    const VerifyResult vr = verifyIr(ir);
    if (!vr) {
      const auto sFail = emitSsaIrToMetallib(ir, {.abiMode = AirAbiMode::Standalone});
      const auto rFail = emitSsaIrToMetallib(ir, {.abiMode = AirAbiMode::RuntimeDirect});
      if (sFail || rFail) {
        ++rep.failClosedViolations;
      }
      noteFallback("ssa_verify:" + vr.error().message, sh.hash);
      continue;
    }
    ++rep.ssaVerified;

    if (rep.d3dbcCertify.enabled) {
      if (opts.injectMismatch == "certify-d3dbc" && !injectedD3dbcCertify &&
          !lowerTrace.lowerTraceV1Text.empty()) {
        injectedD3dbcCertify = mutateFirstLowerRawWord(lowerTrace.lowerTraceV1Text);
      }
      ++rep.d3dbcCertify.attempted;
      const auto verdict = d3dbcCertClient.validateLowerTrace(lowerTrace.lowerTraceV1Text);
      if (verdict.valid) {
        ++rep.d3dbcCertify.valid;
      } else {
        ++rep.d3dbcCertify.rejected;
        recordMismatch(rep, {sh.relPath,
                             toHex64(sh.hash),
                             sh.isVertex ? "vertex" : "pixel",
                             sh.modelName,
                             0u,
                             "d3dbc_certify_reject",
                             0u,
                             0u,
                             verdict.reason,
                             {},
                             {},
                             1.0f});
      }
    }

    if (rep.mslCertify.enabled) {
      if (opts.injectMismatch == "certify-msl" && !injectedMslCertify &&
          !optTrace.optTraceV1Text.empty()) {
        injectedMslCertify = mutateFirstOptDemanded(optTrace.optTraceV1Text);
      }
      auto recordMslVerdict = [&](const std::string& stageLabel,
                                  const dxmt9::msl::MslValidatorVerdict& verdict, u64* stageValid) {
        ++rep.mslCertify.attempted;
        if (verdict.valid) {
          ++rep.mslCertify.valid;
          if (stageValid) ++(*stageValid);
        } else {
          ++rep.mslCertify.rejected;
          recordMismatch(rep, {sh.relPath,
                               toHex64(sh.hash),
                               sh.isVertex ? "vertex" : "pixel",
                               sh.modelName,
                               0u,
                               "msl_certify_reject",
                               0u,
                               0u,
                               stageLabel + ":" + verdict.reason,
                               {},
                               {},
                               1.0f});
        }
      };
      recordMslVerdict("opt", mslCertClient.validateOptTrace(optTrace.optTraceV1Text),
                       &rep.mslCertify.optValid);
      IrModule abiIr = ir;
      dxmt9::drawshader::ShaderSourceContext abiCtx;
      if (sh.isVertex) {
        abiCtx.vertexShader = ref;
      } else {
        abiCtx.pixelShader = ref;
      }
      AbiTranslationTrace abiTrace;
      lowerRuntimeAbiWithTrace(abiIr, &decoded, abiCtx, abiTrace, /*fastMath=*/true);
      recordMslVerdict("abi", mslCertClient.validateAbiTrace(abiTrace.abiTraceV1Text),
                       &rep.mslCertify.abiValid);
      PpTranslationTrace ppTrace;
      narrowPartialPrecisionFp16(abiIr, partialPrecisionFp16Enabled(), /*fastMath=*/true,
                                 &ppTrace);
      recordMslVerdict("pp", mslCertClient.validatePpTrace(ppTrace.ppTraceV1Text),
                       &rep.mslCertify.ppValid);
      auto mslWt = tryEmitRuntimeMslWithTrace(abiIr, /*fastMath=*/true);
      if (!mslWt) {
        ++rep.mslCertify.attempted;
        ++rep.mslCertify.rejected;
        recordMismatch(rep, {sh.relPath,
                             toHex64(sh.hash),
                             sh.isVertex ? "vertex" : "pixel",
                             sh.modelName,
                             0u,
                             "msl_certify_reject",
                             0u,
                             0u,
                             "msl_emit:" + mslWt.error(),
                             {},
                             {},
                             1.0f});
      } else {
        recordMslVerdict("msl", mslCertClient.validateMslTrace(mslWt->trace.mslTraceV1Text),
                         &rep.mslCertify.mslValid);
      }
    }

    narrowPartialPrecisionFp16(ir, partialPrecisionFp16Enabled(), /*fastMath=*/true);

    AirEmitResult standalone;
    AirEmitResult runtimeDirect;
    std::string standaloneTrace;
    std::string runtimeTrace;
    if (rep.airCertify.enabled) {
      auto sWt = emitSsaIrToMetallibWithTrace(ir, {.abiMode = AirAbiMode::Standalone});
      if (sWt) {
        standalone = std::move(sWt->emit);
        standaloneTrace = std::move(sWt->trace.traceV1Text);
      } else {
        standalone = std::unexpected(sWt.error());
      }
      auto rWt = emitSsaIrToMetallibWithTrace(ir, {.abiMode = AirAbiMode::RuntimeDirect});
      if (rWt) {
        runtimeDirect = std::move(rWt->emit);
        runtimeTrace = std::move(rWt->trace.traceV1Text);
      } else {
        runtimeDirect = std::unexpected(rWt.error());
      }
    } else {
      standalone = emitSsaIrToMetallib(ir, {.abiMode = AirAbiMode::Standalone});
      runtimeDirect = emitSsaIrToMetallib(ir, {.abiMode = AirAbiMode::RuntimeDirect});
    }
    if (!standalone || !runtimeDirect) {
      noteFallback(!standalone ? standalone.error() : runtimeDirect.error(), sh.hash);
      continue;
    }
    if (rep.airCertify.enabled) {
      if (opts.injectMismatch == "certify" && !injectedCertify && !standaloneTrace.empty()) {
        injectedCertify = mutateFirstInsValField(standaloneTrace);
      }
      const auto certifyOne = [&](const std::string& abiLabel, std::string_view trace) {
        ++rep.airCertify.attempted;
        const AirValidatorVerdict verdict = certClient.validateTrace(trace);
        if (verdict.valid) {
          ++rep.airCertify.valid;
        } else {
          ++rep.airCertify.rejected;
          recordMismatch(rep, {sh.relPath,
                               toHex64(sh.hash),
                               sh.isVertex ? "vertex" : "pixel",
                               sh.modelName,
                               0u,
                               "air_certify_reject",
                               0u,
                               0u,
                               abiLabel + ":" + verdict.reason,
                               {},
                               {},
                               1.0f});
        }
      };
      certifyOne("standalone", standaloneTrace);
      certifyOne("runtime_direct", runtimeTrace);
    }
    ++rep.airEmitted;

    // Stage 2: Live MTLDevice library load & reflection for both ABIs
    std::string lErrS, lErrR;
    id<MTLLibrary> libStandalone = loadAirLib(gpu.dev, standalone->metallibBytes, lErrS);
    id<MTLLibrary> libRuntime = loadAirLib(gpu.dev, runtimeDirect->metallibBytes, lErrR);
    NSString* stName = sh.isVertex ? @"vertexMain" : @"fragmentMain";
    NSString* rtName = sh.isVertex ? @"dxmt9_vs" : @"dxmt9_fs";
    id<MTLFunction> fnStandalone = libStandalone ? [libStandalone newFunctionWithName:stName] : nil;
    id<MTLFunction> fnRuntime = libRuntime ? [libRuntime newFunctionWithName:rtName] : nil;
    const MTLFunctionType expectedType =
        sh.isVertex ? MTLFunctionTypeVertex : MTLFunctionTypeFragment;
    if (!libStandalone || !libRuntime || !fnStandalone || !fnRuntime ||
        [fnStandalone functionType] != expectedType || [fnRuntime functionType] != expectedType) {
      ++rep.airLoadMismatch;
      continue;
    }

    if (opts.skipGpuDiff && !opts.agxAudit) {
      continue;
    }

    // Build companion shader + paired MSL oracle for Stage 3 / Stage 4
    const std::string mslSrc = emitSsaIrToMsl(ir);
    std::string mslErr;
    id<MTLLibrary> mslLib = compileMsl(gpu.dev, mslSrc, mslErr);
    if (!mslLib) {
      recordMismatch(rep, {sh.relPath,
                           toHex64(sh.hash),
                           sh.isVertex ? "vertex" : "pixel",
                           sh.modelName,
                           0u,
                           "msl_compile_error",
                           0u,
                           0u,
                           "oracle:" + mslErr,
                           {},
                           {},
                           0.0f});
      continue;
    }
    id<MTLFunction> mslFn = [mslLib newFunctionWithName:stName];
    if (!mslFn) {
      recordMismatch(rep, {sh.relPath,
                           toHex64(sh.hash),
                           sh.isVertex ? "vertex" : "pixel",
                           sh.modelName,
                           0u,
                           "msl_missing_entry",
                           0u,
                           0u,
                           "oracle",
                           {},
                           {},
                           0.0f});
      continue;
    }

    bool hasColorOut = false;
    u32 maxColorReg = 0u;
    bool hasDepthOut = false;
    for (const auto& o : ir.outputs) {
      if (o.semantic == OutputSemantic::Depth) {
        hasDepthOut = true;
      } else if (o.semantic == OutputSemantic::Color) {
        hasColorOut = true;
        maxColorReg = std::max(maxColorReg, o.registerIndex);
      }
    }
    u32 rtCount = 1u;
    if (!sh.isVertex) {
      rtCount = hasColorOut ? std::min<u32>(4u, maxColorReg + 1u) : (ir.outputs.empty() ? 1u : 0u);
    }

    std::string compErr;
    id<MTLFunction> compFn = nil;
    if (sh.isVertex) {
      const std::string fsMsl = synthesizeCompanionFsMsl(ir, rtCount);
      id<MTLLibrary> compLib = compileMsl(gpu.dev, fsMsl, compErr);
      if (!compLib || !(compFn = [compLib newFunctionWithName:@"fragmentMain"])) {
        throw std::runtime_error("companion FS compile failed: " + compErr);
      }
    } else {
      const std::string vsMsl = synthesizeCompanionVsMsl(ir);
      id<MTLLibrary> compLib = compileMsl(gpu.dev, vsMsl, compErr);
      if (!compLib || !(compFn = [compLib newFunctionWithName:@"vertexMain"])) {
        throw std::runtime_error("companion VS compile failed: " + compErr);
      }
    }

    auto buildPipelineDesc = [&](id<MTLFunction> subFn,
                                 bool useRgba8) -> MTLRenderPipelineDescriptor* {
      MTLRenderPipelineDescriptor* desc = [MTLRenderPipelineDescriptor new];
      desc.vertexFunction = sh.isVertex ? subFn : compFn;
      desc.fragmentFunction = sh.isVertex ? compFn : subFn;
      for (u32 i = 0; i < rtCount; ++i) {
        desc.colorAttachments[i].pixelFormat =
            useRgba8 ? MTLPixelFormatRGBA8Unorm : MTLPixelFormatRGBA16Float;
      }
      if (!sh.isVertex && hasDepthOut) {
        desc.depthAttachmentPixelFormat = MTLPixelFormatDepth32Float;
      }
      MTLVertexDescriptor* vd = [MTLVertexDescriptor vertexDescriptor];
      if (sh.isVertex) {
        if (!ir.inputs.empty()) {
          u32 maxAttr = 0u;
          for (const auto& in : ir.inputs) {
            if (in.locationIndex >= 16u) continue;
            vd.attributes[in.locationIndex].format = MTLVertexFormatFloat4;
            vd.attributes[in.locationIndex].offset = in.locationIndex * 16u;
            vd.attributes[in.locationIndex].bufferIndex = 1u;
            maxAttr = std::max(maxAttr, in.locationIndex);
          }
          vd.layouts[1].stride = (maxAttr + 1u) * 16u;
          vd.layouts[1].stepFunction = MTLVertexStepFunctionPerVertex;
        }
      } else {
        vd.attributes[0].format = MTLVertexFormatFloat4;
        vd.attributes[0].offset = 0u;
        vd.attributes[0].bufferIndex = 1u;
        vd.attributes[1].format = MTLVertexFormatFloat4;
        vd.attributes[1].offset = 16u;
        vd.attributes[1].bufferIndex = 1u;
        vd.layouts[1].stride = 32u;
        vd.layouts[1].stepFunction = MTLVertexStepFunctionPerVertex;
      }
      desc.vertexDescriptor = vd;
      return desc;
    };

    MTLRenderPipelineDescriptor* mslDescF16 = buildPipelineDesc(mslFn, false);
    MTLRenderPipelineDescriptor* airDescF16 = buildPipelineDesc(fnStandalone, false);

    if (opts.agxAudit && (opts.agxAll || agxPairs.size() < opts.agxLimit)) {
      const u32 idx = static_cast<u32>(agxPairs.size());
      const fs::path mslArc = agxTmpDir / ("msl_" + std::to_string(idx) + ".mtlarc");
      const fs::path airArc = agxTmpDir / ("air_" + std::to_string(idx) + ".mtlarc");
      std::string aErr1, aErr2;
      if (saveBinaryArchive(gpu.dev, mslDescF16, mslArc, aErr1) &&
          saveBinaryArchive(gpu.dev, airDescF16, airArc, aErr2)) {
        agxPairs.push_back(
            AgxPairSpec{idx, sh.relPath, toHex64(sh.hash), sh.isVertex ? "vertex" : "fragment",
                        sh.modelName, mslArc.string(), airArc.string(), !sh.isVertex, hasDepthOut});
      }
    }

    if (opts.skipGpuDiff) {
      continue;
    }

    NSError* psoErr = nil;
    id<MTLRenderPipelineState> mslPso = [gpu.dev newRenderPipelineStateWithDescriptor:mslDescF16
                                                                                error:&psoErr];
    if (!mslPso) {
      recordMismatch(rep, {sh.relPath,
                           toHex64(sh.hash),
                           sh.isVertex ? "vertex" : "pixel",
                           sh.modelName,
                           0u,
                           "msl_pso_error",
                           0u,
                           0u,
                           "oracle",
                           {},
                           {},
                           0.0f});
      continue;
    }
    id<MTLRenderPipelineState> airPso = [gpu.dev newRenderPipelineStateWithDescriptor:airDescF16
                                                                                error:&psoErr];
    if (!airPso) {
      recordMismatch(rep, {sh.relPath,
                           toHex64(sh.hash),
                           sh.isVertex ? "vertex" : "pixel",
                           sh.modelName,
                           0u,
                           "air_pso_error",
                           0u,
                           0u,
                           "air",
                           {},
                           {},
                           0.0f});
      continue;
    }

    ++rep.gpuDiff.attempted;
    bool allSeedsOk = true;
    u64 maxWrittenAnySeed = 0u;
    std::array<std::array<float, 4>, kMaxConstSlots> consts{};
    std::array<bool, 16> constBools{};

    for (u32 seed = 0u; seed < std::max(1u, opts.synthSeeds); ++seed) {
      u64 seedWritten = 0u;
      if (sh.isVertex) {
        // Part A: Conditioned-MVP GPU pass with up to 3 fallback patterns for Seed 0
        const u32 maxPat = (seed == 0u) ? 3u : 1u;
        for (u32 pat = 0u; pat < maxPat; ++pat) {
          fillSyntheticConstants(sh.hash, seed, true, pat, consts, constBools);
          RenderedOutputs mslOut{}, airOut{};
          renderStagePass(gpu, mslPso, true, rtCount, false, false, ir, consts, mslOut);
          renderStagePass(gpu, airPso, true, rtCount, false, false, ir, consts, airOut);
          if (!compareRenderOutputs(rep, opts, sh, seed, rtCount, false, false, mslOut, airOut,
                                    seedWritten)) {
            allSeedsOk = false;
            break;
          }
          if (seedWritten > 0u) break;
        }
        maxWrittenAnySeed = std::max(maxWrittenAnySeed, seedWritten);
      } else {
        fillSyntheticConstants(sh.hash, seed, false, 0u, consts, constBools);
        RenderedOutputs mslOut{}, airOut{};
        renderStagePass(gpu, mslPso, false, rtCount, false, hasDepthOut, ir, consts, mslOut);
        renderStagePass(gpu, airPso, false, rtCount, false, hasDepthOut, ir, consts, airOut);
        if (!compareRenderOutputs(rep, opts, sh, seed, rtCount, false, hasDepthOut, mslOut, airOut,
                                  seedWritten)) {
          allSeedsOk = false;
          break;
        }
        maxWrittenAnySeed = std::max(maxWrittenAnySeed, seedWritten);

        if (opts.rgba8Oracle && seed == 0u) {
          MTLRenderPipelineDescriptor* m8 = buildPipelineDesc(mslFn, true);
          MTLRenderPipelineDescriptor* a8 = buildPipelineDesc(fnStandalone, true);
          id<MTLRenderPipelineState> mp8 = [gpu.dev newRenderPipelineStateWithDescriptor:m8
                                                                                   error:&psoErr];
          id<MTLRenderPipelineState> ap8 = [gpu.dev newRenderPipelineStateWithDescriptor:a8
                                                                                   error:&psoErr];
          if (!mp8 || !ap8) {
            recordMismatch(rep, {sh.relPath,
                                 toHex64(sh.hash),
                                 "pixel",
                                 sh.modelName,
                                 seed,
                                 "rgba8_pso_error",
                                 0u,
                                 0u,
                                 "mrt0_u8",
                                 {},
                                 {},
                                 0.0f});
            allSeedsOk = false;
            break;
          }
          RenderedOutputs m8Out{}, a8Out{};
          renderStagePass(gpu, mp8, false, rtCount, true, hasDepthOut, ir, consts, m8Out);
          renderStagePass(gpu, ap8, false, rtCount, true, hasDepthOut, ir, consts, a8Out);
          u64 u8W = 0u;
          if (!compareRenderOutputs(rep, opts, sh, seed, rtCount, true, hasDepthOut, m8Out, a8Out,
                                    u8W)) {
            allSeedsOk = false;
            break;
          }
        }
      }
      if (!allSeedsOk) break;
    }

    // Part B: Mandatory software VM check on VS (covers both clipped and unclipped VS)
    if (sh.isVertex && verifyIr(preOptIr).has_value()) {
      std::map<u32, std::array<float, 4>> vmInputs;
      for (const auto& in : ir.inputs) {
        vmInputs[in.locationIndex] = {0.25f, -0.35f, 0.45f, 1.0f};
      }
      fillSyntheticConstants(sh.hash, 0u, true, 0u, consts, constBools);
      const VmResult vmPre = evalSsaIrVm(preOptIr, vmInputs, consts, constBools);
      const VmResult vmPost = evalSsaIrVm(ir, vmInputs, consts, constBools);
      if (vmPre.ok && vmPost.ok) {
        ++rep.gpuDiff.vmChecked;
        bool vmOk = (vmPre.discarded == vmPost.discarded) &&
                    (vmPre.outputs.size() == vmPost.outputs.size());
        if (opts.injectMismatch == "vs") vmOk = false;
        if (vmOk) {
          for (const auto& [outId, mVal] : vmPre.outputs) {
            auto itP = vmPost.outputs.find(outId);
            if (itP == vmPost.outputs.end()) {
              vmOk = false;
              break;
            }
            for (u8 c = 0; c < 4u; ++c) {
              if (!sameNonFiniteClass(mVal[c], itP->second[c]) &&
                  std::fabs(mVal[c] - itP->second[c]) > 1.0e-4f) {
                vmOk = false;
                break;
              }
            }
            if (!vmOk) break;
          }
        }
        if (!vmOk) {
          allSeedsOk = false;
          recordMismatch(rep, {sh.relPath,
                               toHex64(sh.hash),
                               "vertex",
                               sh.modelName,
                               0u,
                               "vm_mismatch",
                               0u,
                               0u,
                               "vs_vm",
                               {},
                               {},
                               1.0f});
        }
      }
    }

    if (allSeedsOk) {
      if (maxWrittenAnySeed > 0u) {
        ++rep.gpuDiff.nonVacuousPassed;
      } else if (sh.isVertex) {
        ++rep.gpuDiff.vsVacuousClipped;
      } else {
        ++rep.gpuDiff.allDiscardedBoth;
      }
    }
  }

  for (auto& [_, bucket] : fallbackMap) {
    rep.fallbacks.push_back(std::move(bucket));
  }
  std::sort(rep.fallbacks.begin(), rep.fallbacks.end(),
            [](const FallbackBucket& a, const FallbackBucket& b) {
              if (a.count != b.count) return a.count > b.count;
              return a.reason < b.reason;
            });

  if (opts.agxAudit && !agxPairs.empty()) {
    runAgxBatchAudit(opts, agxPairs, rep);
  }
  if (!agxTmpDir.empty()) {
    std::error_code ec;
    fs::remove_all(agxTmpDir, ec);
  }

  if (!opts.reportJson.empty()) {
    writeReportJson(fs::path(opts.reportJson), rep);
  }

  const double coveragePct =
      decodedShaders > 0u
          ? (100.0 * static_cast<double>(rep.airEmitted) / static_cast<double>(decodedShaders))
          : 0.0;
  std::cout << "d3dbc-batch-gate:"
            << " total_bin=" << rep.totalBinFiles << " unique=" << rep.uniqueShaders
            << " decoded=" << decodedShaders << " ssa_verified=" << rep.ssaVerified
            << " air_emitted=" << rep.airEmitted << " (" << coveragePct << "%)"
            << " air_load_mismatch=" << rep.airLoadMismatch
            << " fail_closed_violations=" << rep.failClosedViolations
            << " gpu_attempted=" << rep.gpuDiff.attempted
            << " gpu_passed=" << rep.gpuDiff.nonVacuousPassed
            << " vs_clipped=" << rep.gpuDiff.vsVacuousClipped
            << " all_discarded=" << rep.gpuDiff.allDiscardedBoth
            << " vm_checked=" << rep.gpuDiff.vmChecked << " mismatches=" << rep.totalMismatchCount;
  if (rep.d3dbcCertify.enabled) {
    std::cout << " d3dbc_certify_valid=" << rep.d3dbcCertify.valid
              << " d3dbc_certify_rejected=" << rep.d3dbcCertify.rejected;
  }
  if (rep.airCertify.enabled) {
    std::cout << " air_certify_valid=" << rep.airCertify.valid
              << " air_certify_rejected=" << rep.airCertify.rejected;
  }
  if (rep.mslCertify.enabled) {
    std::cout << " msl_certify_valid=" << rep.mslCertify.valid
              << " msl_certify_rejected=" << rep.mslCertify.rejected
              << " (opt=" << rep.mslCertify.optValid << " abi=" << rep.mslCertify.abiValid
              << " pp=" << rep.mslCertify.ppValid << " msl=" << rep.mslCertify.mslValid << ")";
  }
  std::cout << "\n";

  if (rep.airLoadMismatch != 0u || rep.failClosedViolations != 0u || rep.totalMismatchCount != 0u ||
      rep.d3dbcCertify.rejected != 0u || rep.airCertify.rejected != 0u ||
      rep.mslCertify.rejected != 0u || rep.agxAudit.stackRegressions != 0u ||
      rep.agxAudit.cprogOverflowRegressions != 0u ||
      (opts.strictAgxTodo && rep.agxAudit.todoRegressions != 0u) ||
      rep.agxAudit.maskOrZsRegressions != 0u || coveragePct < opts.minAirCoveragePct) {
    return 1;
  }
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  try {
    const GateOptions opts = parseArgs(argc, argv);
    return runBatchGate(opts);
  } catch (const std::exception& ex) {
    std::cerr << "dxmt9-shader-air-batch-gate: " << ex.what() << "\n";
    return 1;
  }
}
