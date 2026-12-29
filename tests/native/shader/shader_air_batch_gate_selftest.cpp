#include "shader/abi/dxmt9_d3d9_bytecode.hpp"

#include <bit>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unistd.h>
#include <vector>

namespace fs = std::filesystem;
using namespace dxmt9::d3d9bc;

namespace {

[[noreturn]] void fail(std::string msg) {
  throw std::runtime_error(std::move(msg));
}

void check(bool cond, std::string_view msg) {
  if (!cond) {
    fail(std::string(msg));
  }
}

constexpr u32 makeVersionToken(bool vertex, u32 major, u32 minor) {
  return (vertex ? 0xfffeu : 0xffffu) << 16 | (major << 8) | minor;
}
constexpr u32 makeInst(u32 op, u32 operandCount, u32 control = 0u) {
  return (op & 0xffffu) | ((control & 0xffu) << 16) | ((operandCount & 0xfu) << 24);
}
constexpr u32 makeDcl(u32 usage, u32 usageIndex, u32 texType = 2u) {
  return (1u << 31) | (usage & 0xfu) | ((usageIndex & 0xfu) << 16) | ((texType & 0xfu) << 27);
}
constexpr u32 makeDst(u32 regType, u32 regNum, u32 mask = 0xfu, u32 resultMod = 0u) {
  return (1u << 31) | ((regType & 0x7u) << 28) | (((regType >> 3) & 0x3u) << 11) |
         (regNum & 0x7ffu) | ((mask & 0xfu) << 16) | ((resultMod & 0xfu) << 20);
}
constexpr u32 makeSrc(u32 regType, u32 regNum, u32 swizzle = 0xe4u, u32 srcMod = 0u) {
  return (1u << 31) | ((regType & 0x7u) << 28) | (((regType >> 3) & 0x3u) << 11) |
         (regNum & 0x7ffu) | ((swizzle & 0xffu) << 16) | ((srcMod & 0xfu) << 24);
}

void emitDef(std::vector<u32>& out, u32 regIdx, float x, float y, float z, float w) {
  out.push_back(makeInst(kD3DSIO_DEF, 5u));
  out.push_back(makeDst(kD3DSPR_CONST, regIdx));
  out.push_back(std::bit_cast<u32>(x));
  out.push_back(std::bit_cast<u32>(y));
  out.push_back(std::bit_cast<u32>(z));
  out.push_back(std::bit_cast<u32>(w));
}

void writeBinWords(const fs::path& path, const std::vector<u32>& words) {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  check(static_cast<bool>(out), "failed to write " + path.string());
  out.write(reinterpret_cast<const char*>(words.data()),
            static_cast<std::streamsize>(words.size() * sizeof(u32)));
}

int runCommandCapture(const std::string& cmd, std::string& out) {
  FILE* pipe = popen((cmd + " 2>&1").c_str(), "r");
  check(pipe != nullptr, "popen failed");
  char buf[1024];
  out.clear();
  while (std::fgets(buf, sizeof(buf), pipe) != nullptr) {
    out += buf;
  }
  const int raw = pclose(pipe);
  return WIFEXITED(raw) ? WEXITSTATUS(raw) : 1;
}

std::string readFile(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  check(static_cast<bool>(in), "failed to read " + path.string());
  return std::string(std::istreambuf_iterator<char>(in), {});
}

struct ToolPaths {
  std::string gate;
  std::string extractor;
  std::string python;
  std::string disasm;
  std::string certifyAir;
  std::string certifyMsl;
  std::string certifyD3dbc;
};

ToolPaths parseTools(int argc, char** argv) {
  ToolPaths t;
  for (int i = 1; i + 1 < argc; i += 2) {
    const std::string_view k(argv[i]);
    if (k == "--gate")
      t.gate = argv[i + 1];
    else if (k == "--extractor")
      t.extractor = argv[i + 1];
    else if (k == "--python")
      t.python = argv[i + 1];
    else if (k == "--disasm")
      t.disasm = argv[i + 1];
    else if (k == "--certify-d3dbc")
      t.certifyD3dbc = argv[i + 1];
    else if (k == "--certify-air")
      t.certifyAir = argv[i + 1];
    else if (k == "--certify-msl")
      t.certifyMsl = argv[i + 1];
  }
  check(!t.gate.empty() && !t.extractor.empty() && !t.python.empty() && !t.disasm.empty(),
        "missing required --gate / --extractor / --python / --disasm args");
  return t;
}

}  // namespace

int main(int argc, char** argv) {
  try {
    const ToolPaths tools = parseTools(argc, argv);
    const fs::path tmpDir =
        fs::temp_directory_path() / ("dxmt9-batch-gate-selftest-" + std::to_string(getpid()));
    std::error_code ec;
    fs::remove_all(tmpDir, ec);
    fs::create_directories(tmpDir / "sub");

    // 1. PS ALU + IF/ELSE + TEXKILL (partially discards across gradient)
    std::vector<u32> psIfKill;
    psIfKill.push_back(makeVersionToken(false, 3u, 0u));
    psIfKill.push_back(makeInst(kD3DSIO_DCL, 2u));
    psIfKill.push_back(makeDcl(5u, 0u));
    psIfKill.push_back(makeDst(kD3DSPR_INPUT, 0u));
    emitDef(psIfKill, 0u, 0.65f, 0.25f, 0.9f, 1.0f);
    psIfKill.push_back(makeInst(kD3DSIO_SLT, 3u));
    psIfKill.push_back(makeDst(kD3DSPR_TEMP, 1u, 0x1u));
    psIfKill.push_back(makeSrc(kD3DSPR_INPUT, 0u, 0x00u));
    psIfKill.push_back(makeSrc(kD3DSPR_CONST, 0u, 0x00u));
    psIfKill.push_back(makeInst(kD3DSIO_IFC, 2u, 2u));  // GT
    psIfKill.push_back(makeSrc(kD3DSPR_TEMP, 1u, 0x00u));
    psIfKill.push_back(makeSrc(kD3DSPR_CONST, 0u, 0x55u));
    psIfKill.push_back(makeInst(kD3DSIO_ADD, 3u));
    psIfKill.push_back(makeDst(kD3DSPR_TEMP, 0u));
    psIfKill.push_back(makeSrc(kD3DSPR_INPUT, 0u));
    psIfKill.push_back(makeSrc(kD3DSPR_CONST, 1u));
    psIfKill.push_back(makeInst(kD3DSIO_ELSE, 0u));
    psIfKill.push_back(makeInst(kD3DSIO_SUB, 3u));
    psIfKill.push_back(makeDst(kD3DSPR_TEMP, 0u));
    psIfKill.push_back(makeSrc(kD3DSPR_INPUT, 0u));
    psIfKill.push_back(makeSrc(kD3DSPR_CONST, 0u, 0x55u));
    psIfKill.push_back(makeInst(kD3DSIO_ENDIF, 0u));
    psIfKill.push_back(makeInst(kD3DSIO_SUB, 3u));
    psIfKill.push_back(makeDst(kD3DSPR_TEMP, 2u));
    psIfKill.push_back(makeSrc(kD3DSPR_INPUT, 0u));
    psIfKill.push_back(makeSrc(kD3DSPR_CONST, 0u));
    psIfKill.push_back(makeInst(kD3DSIO_TEXKILL, 1u));
    psIfKill.push_back(makeDst(kD3DSPR_TEMP, 2u));
    psIfKill.push_back(makeInst(kD3DSIO_MOV, 2u));
    psIfKill.push_back(makeDst(kD3DSPR_COLOROUT, 0u));
    psIfKill.push_back(makeSrc(kD3DSPR_TEMP, 0u));
    psIfKill.push_back(makeInst(kD3DSIO_END, 0u));
    writeBinWords(tmpDir / "ps_if_texkill.bin", psIfKill);

    // 1b. Exact duplicate of ps_if_texkill under sub/ (must deduplicate)
    writeBinWords(tmpDir / "sub" / "ps_if_texkill_dup.bin", psIfKill);

    // 2. PS SampleTex 2D + Cube + Volume
    const std::vector<u32> psSamplers = {
        makeVersionToken(false, 3u, 0u), makeInst(kD3DSIO_DCL, 2u),    makeDcl(5u, 0u),
        makeDst(kD3DSPR_INPUT, 0u),      makeInst(kD3DSIO_DCL, 2u),    makeDcl(0u, 0u, 2u),
        makeDst(kD3DSPR_SAMPLER, 0u),    makeInst(kD3DSIO_DCL, 2u),    makeDcl(0u, 0u, 3u),
        makeDst(kD3DSPR_SAMPLER, 1u),    makeInst(kD3DSIO_DCL, 2u),    makeDcl(0u, 0u, 4u),
        makeDst(kD3DSPR_SAMPLER, 2u),    makeInst(kD3DSIO_TEX, 3u),    makeDst(kD3DSPR_TEMP, 0u),
        makeSrc(kD3DSPR_INPUT, 0u),      makeSrc(kD3DSPR_SAMPLER, 0u), makeInst(kD3DSIO_TEX, 3u),
        makeDst(kD3DSPR_TEMP, 1u),       makeSrc(kD3DSPR_INPUT, 0u),   makeSrc(kD3DSPR_SAMPLER, 1u),
        makeInst(kD3DSIO_TEX, 3u),       makeDst(kD3DSPR_TEMP, 2u),    makeSrc(kD3DSPR_INPUT, 0u),
        makeSrc(kD3DSPR_SAMPLER, 2u),    makeInst(kD3DSIO_ADD, 3u),    makeDst(kD3DSPR_TEMP, 0u),
        makeSrc(kD3DSPR_TEMP, 0u),       makeSrc(kD3DSPR_TEMP, 1u),    makeInst(kD3DSIO_ADD, 3u),
        makeDst(kD3DSPR_COLOROUT, 0u),   makeSrc(kD3DSPR_TEMP, 0u),    makeSrc(kD3DSPR_TEMP, 2u),
        makeInst(kD3DSIO_END, 0u),
    };
    writeBinWords(tmpDir / "ps_samplers_2d_cube_3d.bin", psSamplers);

    // 3. PS VFace + MRT (color0, color1) + oDepth
    const std::vector<u32> psVFaceMrtDepth = {
        makeVersionToken(false, 3u, 0u),
        makeInst(kD3DSIO_DCL, 2u),
        makeDcl(5u, 0u),
        makeDst(kD3DSPR_INPUT, 0u),
        makeInst(kD3DSIO_DCL, 2u),
        makeDcl(0u, 0u),
        makeDst(kD3DSPR_MISCTYPE, 1u),
        makeInst(kD3DSIO_ADD, 3u),
        makeDst(kD3DSPR_COLOROUT, 0u),
        makeSrc(kD3DSPR_INPUT, 0u),
        makeSrc(kD3DSPR_MISCTYPE, 1u),
        makeInst(kD3DSIO_MUL, 3u),
        makeDst(kD3DSPR_COLOROUT, 1u),
        makeSrc(kD3DSPR_INPUT, 0u),
        makeSrc(kD3DSPR_CONST, 0u),
        makeInst(kD3DSIO_MOV, 2u),
        makeDst(kD3DSPR_DEPTHOUT, 0u, 0x1u),
        makeSrc(kD3DSPR_INPUT, 0u, 0x00u),
        makeInst(kD3DSIO_END, 0u),
    };
    writeBinWords(tmpDir / "ps_vface_mrt_depth.bin", psVFaceMrtDepth);

    // 4. VS conditioned-MVP matrix transform + oColor + oTexcoord0 + oFog
    const std::vector<u32> vsMvp = {
        makeVersionToken(true, 3u, 0u),
        makeInst(kD3DSIO_DCL, 2u),
        makeDcl(0u, 0u),
        makeDst(kD3DSPR_INPUT, 0u),
        makeInst(kD3DSIO_DCL, 2u),
        makeDcl(5u, 0u),
        makeDst(kD3DSPR_INPUT, 1u),
        makeInst(kD3DSIO_DCL, 2u),
        makeDcl(0u, 0u),
        makeDst(kD3DSPR_TEXCRDOUT, 0u),
        makeInst(kD3DSIO_DCL, 2u),
        makeDcl(10u, 0u),
        makeDst(kD3DSPR_TEXCRDOUT, 1u),
        makeInst(kD3DSIO_DCL, 2u),
        makeDcl(5u, 0u),
        makeDst(kD3DSPR_TEXCRDOUT, 2u),
        makeInst(kD3DSIO_DCL, 2u),
        makeDcl(11u, 0u),
        makeDst(kD3DSPR_TEXCRDOUT, 3u, 0x1u),
        makeInst(kD3DSIO_M4x4, 3u),
        makeDst(kD3DSPR_TEXCRDOUT, 0u),
        makeSrc(kD3DSPR_INPUT, 0u),
        makeSrc(kD3DSPR_CONST, 0u),
        makeInst(kD3DSIO_MOV, 2u),
        makeDst(kD3DSPR_TEXCRDOUT, 1u),
        makeSrc(kD3DSPR_INPUT, 1u),
        makeInst(kD3DSIO_MUL, 3u),
        makeDst(kD3DSPR_TEXCRDOUT, 2u),
        makeSrc(kD3DSPR_INPUT, 1u),
        makeSrc(kD3DSPR_CONST, 4u),
        makeInst(kD3DSIO_MOV, 2u),
        makeDst(kD3DSPR_TEXCRDOUT, 3u, 0x1u),
        makeSrc(kD3DSPR_INPUT, 1u, 0x00u),
        makeInst(kD3DSIO_END, 0u),
    };
    writeBinWords(tmpDir / "vs_mvp_mrt.bin", vsMvp);

    // 5. VS guaranteed-clipped (vacuous clip telemetry + software VM must still run & pass)
    std::vector<u32> vsClipped = {
        makeVersionToken(true, 3u, 0u), makeInst(kD3DSIO_DCL, 2u), makeDcl(0u, 0u),
        makeDst(kD3DSPR_INPUT, 0u),     makeInst(kD3DSIO_DCL, 2u), makeDcl(0u, 0u),
        makeDst(kD3DSPR_TEXCRDOUT, 0u), makeInst(kD3DSIO_DCL, 2u), makeDcl(10u, 0u),
        makeDst(kD3DSPR_TEXCRDOUT, 1u),
    };
    emitDef(vsClipped, 0u, 5.0f, 5.0f, 5.0f, 1.0f);
    vsClipped.push_back(makeInst(kD3DSIO_MOV, 2u));
    vsClipped.push_back(makeDst(kD3DSPR_TEXCRDOUT, 0u));
    vsClipped.push_back(makeSrc(kD3DSPR_CONST, 0u));
    vsClipped.push_back(makeInst(kD3DSIO_MOV, 2u));
    vsClipped.push_back(makeDst(kD3DSPR_TEXCRDOUT, 1u));
    vsClipped.push_back(makeSrc(kD3DSPR_INPUT, 0u));
    vsClipped.push_back(makeInst(kD3DSIO_END, 0u));
    writeBinWords(tmpDir / "vs_clipped_vm.bin", vsClipped);

    // 6. Unsupported PS opcode (TEXM3x3DIFF) -> must fail closed in fallback_histogram
    const std::vector<u32> psUnsupported = {
        makeVersionToken(false, 2u, 0u),
        makeInst(kD3DSIO_DCL, 2u),
        makeDcl(5u, 0u),
        makeDst(kD3DSPR_INPUT, 0u),
        makeInst(kD3DSIO_TEXM3x3DIFF, 2u),
        makeDst(kD3DSPR_TEMP, 0u),
        makeSrc(kD3DSPR_INPUT, 0u),
        makeInst(kD3DSIO_MOV, 2u),
        makeDst(kD3DSPR_COLOROUT, 0u),
        makeSrc(kD3DSPR_TEMP, 0u),
        makeInst(kD3DSIO_END, 0u),
    };
    writeBinWords(tmpDir / "ps_unsupported_op.bin", psUnsupported);

    // 7. Malformed 3-byte .bin -> ingest_invalid == 1
    {
      std::ofstream bad(tmpDir / "malformed.bin", std::ios::binary | std::ios::trunc);
      const u8 junk[3] = {0x11u, 0x22u, 0x33u};
      bad.write(reinterpret_cast<const char*>(junk), 3);
    }

    const fs::path reportPath = tmpDir / "report.json";
    std::string out;

    // A) Fail-closed when MANIFEST.toml is absent
    {
      const int rc =
          runCommandCapture("\"" + tools.gate + "\" --dir \"" + tmpDir.string() + "\"", out);
      check(rc != 0, "expected non-zero exit without MANIFEST.toml");
    }

    // B) Write MANIFEST.toml provenance via --write-manifest + full Stages 1-4 run
    {
      const std::string certifyFlag =
          (tools.certifyD3dbc.empty() ? std::string()
                                      : (" --certify-d3dbc \"" + tools.certifyD3dbc + "\"")) +
          (tools.certifyAir.empty() ? std::string()
                                    : (" --certify-air \"" + tools.certifyAir + "\"")) +
          (tools.certifyMsl.empty() ? std::string()
                                    : (" --certify-msl \"" + tools.certifyMsl + "\""));
      const std::string cmd = "\"" + tools.gate +
                              "\""
                              " --dir \"" +
                              tmpDir.string() +
                              "\""
                              " --write-manifest"
                              " --bundle-id selftest-bundle"
                              " --app-id selftest-app"
                              " --source-kind synthetic-selftest"
                              " --license-scope local-only-third-party"
                              " --git-sha selftest"
                              " --rgba8-oracle"
                              " --agx-audit"
                              " --extractor \"" +
                              tools.extractor +
                              "\""
                              " --python \"" +
                              tools.python +
                              "\""
                              " --disasm \"" +
                              tools.disasm + "\"" + certifyFlag + " --report-json \"" +
                              reportPath.string() + "\"";
      const int rc = runCommandCapture(cmd, out);
      if (rc != 0 && fs::exists(reportPath)) {
        out += "\nreport=" + readFile(reportPath);
      }
      check(rc == 0, "full batch gate selftest failed (rc=" + std::to_string(rc) + "): " + out);
    }

    // Parse & validate report JSON via Python
    {
      const fs::path pyVerify = tmpDir / "verify_report.py";
      {
        std::ofstream pf(pyVerify, std::ios::binary | std::ios::trunc);
        pf << R"PY(
import json, sys
r = json.load(open(sys.argv[1]))
assert r["schema"] == "dxmt9.d3dbc_batch_gate_report.v1", r
assert r["bundle_provenance"]["manifested"] is True, r["bundle_provenance"]
assert r["bundle_provenance"]["bundle_id"] == "selftest-bundle"
assert r["total_bin_files"] == 8, r["total_bin_files"]
assert r["ingest_invalid"] == 1, r["ingest_invalid"]
assert r["unique_shaders"] == 6, r["unique_shaders"]
assert r["air_emitted"] == 5, r["air_emitted"]
assert r["air_load_mismatch"] == 0, r["air_load_mismatch"]
assert r["fail_closed_violations"] == 0, r["fail_closed_violations"]
assert len(r["fallback_histogram"]) == 1 and r["fallback_histogram"][0]["count"] == 1, r["fallback_histogram"]
g = r["gpu_diff"]
assert g["attempted"] == 5, g
assert g["non_vacuous_passed"] == 4, g
assert g["vs_vacuous_clipped"] == 1, g
assert g["vm_checked"] == 2, g
assert g["mismatches_count"] == 0, g
a = r["agx_audit"]
assert a["audited"] == 5, a
assert a["pass"] == 5, a
assert a["stack_regressions"] == 0, a
assert a["todo_regressions"] == 0, a
assert a["mask_or_zs_regressions"] == 0, a
expect_certify = sys.argv[2] == "1"
c = r["air_certify"]
assert c["enabled"] is expect_certify, c
if expect_certify:
    assert c["attempted"] == 10 and c["valid"] == 10 and c["rejected"] == 0, c
expect_msl = sys.argv[3] == "1"
m = r["msl_certify"]
assert m["enabled"] is expect_msl, m
if expect_msl:
    assert m["attempted"] == 20 and m["valid"] == 20 and m["rejected"] == 0, m
    assert m["opt_valid"] == 5 and m["abi_valid"] == 5 and m["pp_valid"] == 5 and m["msl_valid"] == 5, m
expect_d3dbc = sys.argv[4] == "1"
d = r["d3dbc_certify"]
assert d["enabled"] is expect_d3dbc, d
if expect_d3dbc:
    assert d["attempted"] == 5 and d["valid"] == 5 and d["rejected"] == 0, d
print("SELFTEST_JSON_OK")
)PY";
      }
      const std::string expectCert = tools.certifyAir.empty() ? "0" : "1";
      const std::string expectMsl = tools.certifyMsl.empty() ? "0" : "1";
      const std::string expectD3dbc = tools.certifyD3dbc.empty() ? "0" : "1";
      const int rc = runCommandCapture("\"" + tools.python + "\" \"" + pyVerify.string() + "\" \"" +
                                           reportPath.string() + "\" " + expectCert + " " +
                                           expectMsl + " " + expectD3dbc,
                                       out);
      check(rc == 0 && out.find("SELFTEST_JSON_OK") != std::string::npos,
            "JSON assertion failed: " + out);
    }

    // C) Negative mutation checks: color, discard, depth, vs (+ certify / certify-msl / certify-d3dbc when enabled)
    std::vector<std::string> mutKinds = {"color", "discard", "depth", "vs"};
    if (!tools.certifyAir.empty()) {
      mutKinds.push_back("certify");
    }
    if (!tools.certifyMsl.empty()) {
      mutKinds.push_back("certify-msl");
    }
    if (!tools.certifyD3dbc.empty()) {
      mutKinds.push_back("certify-d3dbc");
    }
    for (const std::string& kind : mutKinds) {
      const fs::path mutReport = tmpDir / ("mut_" + kind + ".json");
      const std::string certifyFlag =
          (kind == "certify") ? (" --certify-air \"" + tools.certifyAir + "\"")
                              : ((kind == "certify-msl")
                                     ? (" --certify-msl \"" + tools.certifyMsl + "\"")
                                     : ((kind == "certify-d3dbc")
                                            ? (" --certify-d3dbc \"" + tools.certifyD3dbc + "\"")
                                            : std::string()));
      const std::string cmd = "\"" + tools.gate +
                              "\""
                              " --dir \"" +
                              tmpDir.string() +
                              "\""
                              " --synth-seeds 1" +
                              certifyFlag + " --selftest-inject-mismatch " + kind +
                              " --report-json \"" + mutReport.string() + "\"";
      const int rc = runCommandCapture(cmd, out);
      check(rc != 0, "expected injected mismatch (" + kind + ") to fail non-zero");
      const std::string repStr = readFile(mutReport);
      check(repStr.find("\"mismatches_count\": 0") == std::string::npos,
            "injected mismatch (" + kind + ") must report non-zero mismatches_count");
      auto checkSectionRejectedNonZero = [&](const std::string& sectionKey,
                                             const std::string& errMsg) {
        const size_t pos = repStr.find("\"" + sectionKey + "\"");
        check(pos != std::string::npos, "missing " + sectionKey + " section in report");
        const size_t end = repStr.find('}', pos);
        const std::string sub =
            (end != std::string::npos) ? repStr.substr(pos, end - pos) : repStr.substr(pos);
        check(sub.find("\"rejected\": 0") == std::string::npos, errMsg);
      };
      if (kind == "certify") {
        checkSectionRejectedNonZero(
            "air_certify", "injected certify mismatch must report non-zero air_certify.rejected");
      }
      if (kind == "certify-msl") {
        checkSectionRejectedNonZero(
            "msl_certify",
            "injected certify-msl mismatch must report non-zero msl_certify.rejected");
      }
      if (kind == "certify-d3dbc") {
        checkSectionRejectedNonZero(
            "d3dbc_certify",
            "injected certify-d3dbc mismatch must report non-zero d3dbc_certify.rejected");
      }
    }

    fs::remove_all(tmpDir, ec);
    std::cout << "dxmt9-shader-air-batch-gate-selftest: PASS\n";
    return 0;
  } catch (const std::exception& ex) {
    std::cerr << "dxmt9-shader-air-batch-gate-selftest: FAIL: " << ex.what() << "\n";
    return 1;
  }
}
