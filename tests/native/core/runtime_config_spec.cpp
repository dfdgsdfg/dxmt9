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
  const auto defaults = dxmt9::util::parseRuntimeConfig("", "", "game.exe", nullptr, nullptr);
  check(defaults.borderless, "borderless must default to true");
  check(!defaults.retinaMode, "retinaMode must default to false");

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
  check(cfg.borderless && !cfg.retinaMode, "borderless/retinaMode must keep defaults when unset");

  // Individual DXMT9_DISABLE_VSYNC overrides DXMT9_CONFIG presentInterval=2.
  envMap["DXMT9_DISABLE_VSYNC"] = "1";
  const auto cfgEnv = dxmt9::util::parseRuntimeConfig(ini, "d3d9.presentInterval=2", "game.exe",
                                                      envLookup, &warnings);
  check(cfgEnv.presentInterval == 0, "DXMT9_DISABLE_VSYNC must override DXMT9_CONFIG");

  // dxmt9.conf -> DXMT9_CONFIG -> DXMT9_BORDERLESS / DXMT9_RETINA_MODE precedence.
  const std::string iniWindow = "dxmt9.borderless = False\ndxmt9.retinaMode = True\n";
  const auto cfgWindowIni =
      dxmt9::util::parseRuntimeConfig(iniWindow, "", "game.exe", nullptr, &warnings);
  check(warnings.empty(), "valid borderless/retinaMode ini must emit zero warnings");
  check(!cfgWindowIni.borderless, "dxmt9.borderless=False must set borderless=false");
  check(cfgWindowIni.retinaMode, "dxmt9.retinaMode=True must set retinaMode=true");

  const auto cfgWindowInline = dxmt9::util::parseRuntimeConfig(
      iniWindow, "dxmt9.borderless=True; dxmt9.retina=False", "game.exe", nullptr, &warnings);
  check(warnings.empty(), "valid borderless/retina inline must emit zero warnings");
  check(cfgWindowInline.borderless, "DXMT9_CONFIG must override dxmt9.borderless");
  check(!cfgWindowInline.retinaMode, "DXMT9_CONFIG dxmt9.retina alias must override retinaMode");

  envMap["DXMT9_BORDERLESS"] = "0";
  envMap["DXMT9_RETINA_MODE"] = "1";
  const auto cfgWindowEnv = dxmt9::util::parseRuntimeConfig(
      ini, "dxmt9.borderless=True; dxmt9.retinaMode=False", "game.exe", envLookup, &warnings);
  check(warnings.empty(), "valid borderless/retina env must emit zero warnings");
  check(!cfgWindowEnv.borderless, "DXMT9_BORDERLESS=0 must override DXMT9_CONFIG");
  check(cfgWindowEnv.retinaMode, "DXMT9_RETINA_MODE=1 must override DXMT9_CONFIG");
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
      "dxmt9.borderless = maybe\n"
      "dxmt9.retinaMode = invalid\n"
      "d3d9.presentInterval = 4\n";
  std::vector<std::string> warnings;
  const auto cfg =
      dxmt9::util::parseRuntimeConfig(badIni, "bad_entry", "app.exe", nullptr, &warnings);
  check(warnings.size() == 8u, "malformed/unknown/out-of-range lines must emit warnings");
  check(cfg.borderless, "invalid borderless must fall back to default true");
  check(!cfg.retinaMode, "invalid retinaMode must fall back to default false");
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

  // Default-pool VRAM admission gate (F-CORE-3.3): bounded probe termination
  const std::uint64_t probeTexBytes = 256ull * 256ull * 4ull;
  const std::uint64_t ceilingBytes = 2048ull * 1024ull * 1024ull;
  check(dxmt9::util::allowsDefaultPoolVidmemAlloc(false, true, 2048u, 0ull, probeTexBytes),
        "fresh non-Ex DEFAULT pool allocation within budget must be admitted");
  check(!dxmt9::util::allowsDefaultPoolVidmemAlloc(false, true, 2048u, ceilingBytes, probeTexBytes),
        "non-Ex DEFAULT pool allocation at VRAM ceiling must reject with OUTOFVIDEOMEMORY");
  check(dxmt9::util::allowsDefaultPoolVidmemAlloc(true, true, 2048u, ceilingBytes, probeTexBytes),
        "D3D9Ex DEFAULT pool allocation must never reject on VRAM ceiling");
  check(dxmt9::util::allowsDefaultPoolVidmemAlloc(false, false, 2048u, ceilingBytes, probeTexBytes),
        "non-DEFAULT (MANAGED/SYSTEMMEM) pool allocation must not reject on VRAM ceiling");

  // Adapter spoofing (R-CORE-1.17)
  dxmt9::util::RuntimeConfig cfg{};
  const auto defaultIdentity = dxmt9::core::resolveAdapterIdentity(cfg);
  check(defaultIdentity.vendorId == 0x10deu && defaultIdentity.deviceId == 0x06c0u &&
            defaultIdentity.description == "NVIDIA GeForce GTX 480" &&
            defaultIdentity.driver == "nvd3dum.dll",
        "default adapter identity must report NVIDIA GeForce GTX 480 (0x10de / 0x06c0)");

  const auto customCfg = dxmt9::util::parseRuntimeConfig(
      "d3d9.customDeviceId = 0x0041\nd3d9.customDeviceDesc = \"NVIDIA GeForce 6800\"\n", "",
      "game.exe", nullptr, nullptr);
  const auto customIdentity = dxmt9::core::resolveAdapterIdentity(customCfg);
  check(customIdentity.vendorId == 0x10deu && customIdentity.deviceId == 0x0041u &&
            customIdentity.description == "NVIDIA GeForce 6800",
        "dxmt9.conf customDeviceId/customDeviceDesc must override default adapter identity");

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

  // Sampler overrides (R-BACK-3.23..3.24) & MetalFX Spatial (R-BACK-6.15)
  std::vector<std::string> samplerWarnings;
  const auto samplerCfg = dxmt9::util::parseRuntimeConfig(
      "d3d9.samplerAnisotropy = 16\n"
      "d3d9.samplerLodBias = -0.5\n"
      "d3d9.clampNegativeLodBias = True\n"
      "dxmt9.metalFxSpatial = True\n"
      "dxmt9.metalFxSpatialFactor = 2.5\n",
      "", "game.exe", nullptr, &samplerWarnings);
  check(samplerWarnings.empty(), "valid sampler/MetalFX config must emit no warnings");
  check(samplerCfg.samplerAnisotropy == 16 && samplerCfg.samplerLodBias == -0.5f &&
            samplerCfg.clampNegativeLodBias && samplerCfg.metalFxSpatial &&
            samplerCfg.metalFxSpatialFactor == 2.5f,
        "sampler and MetalFX config values must parse accurately");

  std::vector<std::string> badSamplerWarnings;
  const auto badSamplerCfg = dxmt9::util::parseRuntimeConfig(
      "d3d9.samplerAnisotropy = 32\n"
      "d3d9.samplerLodBias = nan\n"
      "dxmt9.metalFxSpatialFactor = 8.0\n",
      "", "game.exe",
      [](std::string_view key) -> std::optional<std::string> {
        if (key == "DXMT9_METALFX_SPATIAL") return "1";
        return std::nullopt;
      },
      &badSamplerWarnings);
  check(badSamplerCfg.samplerAnisotropy == -1 && badSamplerCfg.samplerLodBias == 0.0f,
        "invalid anisotropy/lodBias must preserve defaults");
  check(badSamplerCfg.metalFxSpatial && badSamplerCfg.metalFxSpatialFactor == 4.0f,
        "DXMT9_METALFX_SPATIAL env alias and factor clamp [1.0, 4.0] must apply");
  check(badSamplerWarnings.size() == 2u, "out-of-range anisotropy and NaN lodBias must warn");
}

void testHdrAndClockPacingConfig() {
  std::vector<std::string> warnings;
  const auto cfg = dxmt9::util::parseRuntimeConfig(
      "dxmt9.hdr = True\n"
      "dxmt9.hdrPaperWhiteNits = 250\n"
      "dxmt9.hdrMaxNits = 1600\n"
      "dxmt9.frameLimiterMode = clock\n"
      "dxmt9.presentClockHz = 120\n",
      "", "game.exe", nullptr, &warnings);
  check(warnings.empty(), "valid HDR/clock config must emit no warnings");
  check(cfg.hdr && cfg.hdrPaperWhiteNits == 250.0f && cfg.hdrMaxNits == 1600.0f,
        "HDR config values must parse accurately");
  check(cfg.frameLimiterMode == static_cast<std::uint8_t>(dxmt9::util::FrameLimiterMode::Clock),
        "frameLimiterMode=clock must select Clock mode");
  check(cfg.presentClockHz == 120.0f, "presentClockHz must parse accurately");

  // Clamping & env overrides.
  std::vector<std::string> envWarnings;
  const auto clampedCfg = dxmt9::util::parseRuntimeConfig(
      "dxmt9.hdr = False\n"
      "dxmt9.hdrPaperWhiteNits = 20\n"
      "dxmt9.hdrMaxNits = 99999\n"
      "dxmt9.presentClockHz = 10\n",
      "", "game.exe",
      [](std::string_view key) -> std::optional<std::string> {
        if (key == "DXMT9_HDR") return "1";
        if (key == "DXMT9_HDR_PAPER_WHITE_NITS") return "400";
        if (key == "DXMT9_HDR_MAX_NITS") return "2000";
        if (key == "DXMT9_PRESENT_CLOCK_HZ") return "60";
        return std::nullopt;
      },
      &envWarnings);
  check(clampedCfg.hdr && clampedCfg.hdrPaperWhiteNits == 400.0f &&
            clampedCfg.hdrMaxNits == 2000.0f && clampedCfg.presentClockHz == 60.0f,
        "DXMT9_HDR* / DXMT9_PRESENT_CLOCK_HZ env vars must override ini");

  // Bounds clamping via Lean-proved helpers when no env overrides.
  std::vector<std::string> boundsWarnings;
  const auto boundsCfg = dxmt9::util::parseRuntimeConfig(
      "dxmt9.hdrPaperWhiteNits = 10\n"
      "dxmt9.hdrMaxNits = 50000\n",
      "", "game.exe", nullptr, &boundsWarnings);
  check(boundsCfg.hdrPaperWhiteNits == 80.0f && boundsCfg.hdrMaxNits == 10000.0f,
        "HDR nits must clamp to [80, 1000] / [203, 10000]");

  // HedgehogWSI-inspired opt-in asyncPresent & lowLatencyPacer config keys.
  const auto defCfg = dxmt9::util::parseRuntimeConfig("", "", "game.exe", nullptr, nullptr);
  check(!defCfg.asyncPresent &&
            defCfg.lowLatencyPacer ==
                static_cast<std::uint8_t>(dxmt9::util::LowLatencyPacerMode::Off),
        "asyncPresent and lowLatencyPacer must default to off");

  std::vector<std::string> asyncWarnings;
  const auto asyncCfg = dxmt9::util::parseRuntimeConfig(
      "dxmt9.asyncPresent = True\n"
      "dxmt9.lowLatencyPacer = vsync_jit\n",
      "", "game.exe", nullptr, &asyncWarnings);
  check(asyncWarnings.empty(), "valid asyncPresent/lowLatencyPacer must emit no warnings");
  check(asyncCfg.asyncPresent &&
            asyncCfg.lowLatencyPacer ==
                static_cast<std::uint8_t>(dxmt9::util::LowLatencyPacerMode::VsyncJit),
        "asyncPresent=True and lowLatencyPacer=vsync_jit must parse accurately");

  std::vector<std::string> asyncEnvWarnings;
  const auto asyncEnvCfg = dxmt9::util::parseRuntimeConfig(
      "dxmt9.asyncPresent = False\n"
      "dxmt9.lowLatencyPacer = invalid_mode\n",
      "", "game.exe",
      [](std::string_view key) -> std::optional<std::string> {
        if (key == "DXMT9_ASYNC_PRESENT") return "1";
        if (key == "DXMT9_LOW_LATENCY_PACER") return "ema";
        return std::nullopt;
      },
      &asyncEnvWarnings);
  check(asyncEnvCfg.asyncPresent &&
            asyncEnvCfg.lowLatencyPacer ==
                static_cast<std::uint8_t>(dxmt9::util::LowLatencyPacerMode::Ema),
        "DXMT9_ASYNC_PRESENT / DXMT9_LOW_LATENCY_PACER env vars must override ini");
  check(asyncEnvWarnings.size() == 1u, "invalid lowLatencyPacer ini value must warn");
}

}  // namespace

int main() {
  try {
    testIniParsingAndPrecedence();
    testBuiltInAppProfileAndOverride();
    testMalformedIsolationAndDefaults();
    testCompatibilityHelpers();
    testHdrAndClockPacingConfig();
  } catch (const std::exception& ex) {
    std::cerr << "FAIL: " << ex.what() << '\n';
    return 1;
  }
  return 0;
}
