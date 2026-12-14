#include "config/runtime_config.hpp"
#include "core/core_private.hpp"
#include "dxmt9/core.hpp"
#include "log/log.hpp"

#include <iostream>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

struct TestFailure : std::runtime_error {
  using std::runtime_error::runtime_error;
};

void check(bool cond, const char* msg) {
  if (!cond) {
    throw TestFailure(msg);
  }
}

void testIniParsingAndPrecedence() {
  const std::string ini = R"(# Global comment
d3d9.maxFrameRate = 120 # trailing comment
d3d9.presentInterval = 1
d3d9.customDeviceDesc = "Custom # Hash Card"
d3d9.dpiAware = False

[OtherGame.exe]
d3d9.maxFrameRate = 30

[Game.EXE]
dxmt9.preferredMaxFrameRate = 75
d3d9.shaderModel = 2
d3d9.forceAspectRatio = 16:9
)";

  std::map<std::string, std::string> envMap = {
      {"DXMT9_ADAPTER_VENDOR_ID", "0x1002"},
      {"DXMT"
       "_CONFIG",
       "d3d9.maxFrameRate=10"},  // upstream DXMT key must be ignored
  };
  auto envLookup = [&](std::string_view key) -> std::optional<std::string> {
    const auto it = envMap.find(std::string(key));
    if (it == envMap.end()) return std::nullopt;
    return it->second;
  };

  std::vector<std::string> warnings;
  // Section [Game.EXE] matches case-insensitively (75); inline DXMT9_CONFIG overrides to 90;
  // individual env overrides vendorId to 0x1002.
  const auto cfg = dxmt9::util::parseRuntimeConfig(
      ini, "d3d9.maxFrameRate=90; d3d9.presentInterval=2", "game.exe", envLookup, &warnings);
  check(warnings.empty(), "expected zero warnings on valid config");
  check(cfg.maxFrameRate == 90u, "DXMT9_CONFIG must override dxmt9.conf");
  check(cfg.presentInterval == 2, "presentInterval must be 2 from DXMT9_CONFIG");
  check(std::string(cfg.customDeviceDesc) == "Custom # Hash Card",
        "quoted # must not be treated as comment");
  check(!cfg.dpiAware, "dpiAware must be false");
  check(cfg.shaderModel == 2u, "matching [Game.EXE] section must set shaderModel=2");
  check(std::string(cfg.forceAspectRatio) == "16:9", "forceAspectRatio must be 16:9");
  check(cfg.hasCustomVendorId && cfg.customVendorId == 0x1002u,
        "DXMT9_ADAPTER_VENDOR_ID env must set customVendorId");

  // Individual DXMT9_DISABLE_VSYNC overrides DXMT9_CONFIG presentInterval=2.
  envMap["DXMT9_DISABLE_VSYNC"] = "1";
  const auto cfgEnv = dxmt9::util::parseRuntimeConfig(ini, "d3d9.presentInterval=2", "game.exe",
                                                      envLookup, &warnings);
  check(cfgEnv.presentInterval == 0, "DXMT9_DISABLE_VSYNC must override DXMT9_CONFIG");
}

void testBuiltInAppProfileAndOverride() {
  std::vector<std::string> warnings;
  const auto profileCfg = dxmt9::util::parseRuntimeConfig("", "", "GTA_SA.EXE", nullptr, &warnings);
  check(profileCfg.maxFrameRate == 60u, "built-in profile must set maxFrameRate=60");
  check(profileCfg.maxAvailableMemoryMiB == 1024u,
        "built-in profile must set maxAvailableMemoryMiB=1024");

  const auto overridden =
      dxmt9::util::parseRuntimeConfig("d3d9.maxFrameRate = 144\nd3d9.maxAvailableMemory = 2048\n",
                                      "", "gta_sa.exe", nullptr, &warnings);
  check(overridden.maxFrameRate == 144u, "dxmt9.conf must override built-in profile");
  check(overridden.maxAvailableMemoryMiB == 2048u, "dxmt9.conf must override VRAM cap");
}

void testMalformedIsolationAndDefaults() {
  const std::string badIni =
      "broken_line_without_equals\n"
      "unknown.key = 123\n"
      "d3d9.shaderModel = 99\n"
      "d3d9.maxAvailableMemory = 99999\n"
      "d3d9.forceAspectRatio = bad_ratio\n"
      "d3d9.presentInterval = 4\n";
  std::vector<std::string> warnings;
  const auto cfg =
      dxmt9::util::parseRuntimeConfig(badIni, "bad_entry", "app.exe", nullptr, &warnings);
  check(warnings.size() == 6u, "malformed/unknown/out-of-range lines must emit warnings");
  check(cfg.shaderModel == 3u, "out-of-range shaderModel must fall back to default 3");
  check(cfg.maxAvailableMemoryMiB == 2048u, "out-of-range VRAM must fall back to default 2048");
  check(cfg.forceAspectRatio[0] == '\0', "invalid forceAspectRatio must stay empty");
  check(cfg.presentInterval == 4, "valid key after malformed lines must still apply");
}

void testCompatibilityHelpers() {
  // VRAM ceiling & monotonicity (R-CORE-2.9)
  check(dxmt9::util::computeAvailableTextureMem(16u, 0ull) == 64u * 1024u * 1024u,
        "VRAM floor must clamp to 64 MiB");
  check(dxmt9::util::computeAvailableTextureMem(8192u, 0ull) == 4095u * 1024u * 1024u,
        "VRAM ceiling must clamp to 4095 MiB to avoid 32-bit overflow");
  const auto a = dxmt9::util::computeAvailableTextureMem(2048u, 1024u * 1024u);
  const auto b = dxmt9::util::computeAvailableTextureMem(2048u, 2u * 1024u * 1024u);
  check(a > b, "GetAvailableTextureMem budget must strictly decrease");

  // Adapter spoofing (R-CORE-1.17)
  dxmt9::util::RuntimeConfig cfg{};
  cfg.hideNvidiaGpu = true;
  const auto hidden = dxmt9::core::resolveAdapterIdentity(cfg);
  check(hidden.vendorId == 0x1002u, "hideNvidiaGpu must switch vendor to AMD 0x1002");

  // Shader model cap (R-CAPS-10)
  dxmt9::core::DeviceCaps caps{};
  caps.vertexShaderVersion = 0xfffe0300u;
  caps.pixelShaderVersion = 0xffff0300u;
  dxmt9::core::applyShaderModelCap(caps, 2u);
  check(caps.vertexShaderVersion == 0xfffe0200u && caps.pixelShaderVersion == 0xffff0200u,
        "shaderModel=2 must cap VS/PS to 2_0");
  dxmt9::core::applyShaderModelCap(caps, 0u);
  check(caps.vertexShaderVersion == 0u && caps.pixelShaderVersion == 0u,
        "shaderModel=0 must cap VS/PS to 0");

  // Aspect ratio mode filtering (R-CORE-1.16)
  const std::vector<dxmt9::core::DisplayMode> modes = {
      {640u, 480u, 60u, dxmt9::core::Format::X8R8G8B8},
      {1280u, 720u, 60u, dxmt9::core::Format::X8R8G8B8},
      {1366u, 768u, 60u, dxmt9::core::Format::X8R8G8B8},
      {1920u, 1080u, 60u, dxmt9::core::Format::X8R8G8B8},
  };
  const dxmt9::core::DisplayMode desktop{1920u, 1080u, 60u, dxmt9::core::Format::X8R8G8B8};
  const auto wide = dxmt9::core::filterModesByAspectRatio(modes, "16:9", desktop);
  check(wide.size() == 3u, "16:9 filter must match 1280x720, 1366x768, and 1920x1080");
  const auto narrow = dxmt9::core::filterModesByAspectRatio(modes, "4:3", desktop);
  check(narrow.size() == 1u && narrow[0].width == 640u, "4:3 filter must match 640x480");
  const auto emptyFallback = dxmt9::core::filterModesByAspectRatio(modes, "21:9", desktop);
  check(emptyFallback.size() == 1u && emptyFallback[0].width == 1920u,
        "empty filter result must fall back to desktop mode");

  // Directory-mode vs file-mode log path (R-CFG-2.1)
  check(dxmt9::util::resolveLogFileTarget("/tmp/logs", "Game", true, false) ==
            "/tmp/logs/Game_dxmt9.log",
        "existing dir DXMT9_LOG_PATH must emit <exe>_dxmt9.log");
  check(
      dxmt9::util::resolveLogFileTarget("/tmp/dxmt9.log", "Game", false, false) == "/tmp/dxmt9.log",
      ".log path must remain an explicit log file");
}

}  // namespace

int main() {
  try {
    testIniParsingAndPrecedence();
    testBuiltInAppProfileAndOverride();
    testMalformedIsolationAndDefaults();
    testCompatibilityHelpers();
  } catch (const std::exception& ex) {
    std::cerr << "FAIL: " << ex.what() << '\n';
    return 1;
  }
  return 0;
}
