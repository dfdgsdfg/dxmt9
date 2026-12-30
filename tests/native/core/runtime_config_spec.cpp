#include "config/runtime_config.hpp"
#include "core/core_private.hpp"
#include "dxmt9/core.hpp"
#include "log/log.hpp"
#include "wire/d3d9_vidmem_accounting.hpp"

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

  // HedgehogWSI-inspired default-on asyncPresent & opt-in lowLatencyPacer config keys.
  const auto defCfg = dxmt9::util::parseRuntimeConfig("", "", "game.exe", nullptr, nullptr);
  check(defCfg.asyncPresent && defCfg.asyncPresentDisplaySync &&
            defCfg.lowLatencyPacer ==
                static_cast<std::uint8_t>(dxmt9::util::LowLatencyPacerMode::Off),
        "asyncPresent and asyncPresentDisplaySync must default on and lowLatencyPacer must default "
        "to off");

  std::vector<std::string> asyncWarnings;
  const auto asyncCfg = dxmt9::util::parseRuntimeConfig(
      "dxmt9.asyncPresent = False\n"
      "dxmt9.asyncPresentDisplaySync = False\n"
      "dxmt9.lowLatencyPacer = vsync_jit\n",
      "", "game.exe", nullptr, &asyncWarnings);
  check(asyncWarnings.empty(),
        "valid asyncPresent/asyncPresentDisplaySync/lowLatencyPacer must emit no warnings");
  check(!asyncCfg.asyncPresent && !asyncCfg.asyncPresentDisplaySync &&
            asyncCfg.lowLatencyPacer ==
                static_cast<std::uint8_t>(dxmt9::util::LowLatencyPacerMode::VsyncJit),
        "asyncPresent=False, asyncPresentDisplaySync=False, and lowLatencyPacer=vsync_jit must "
        "parse accurately");

  std::vector<std::string> asyncEnvOffWarnings;
  const auto asyncEnvOffCfg = dxmt9::util::parseRuntimeConfig(
      "dxmt9.asyncPresent = True\n"
      "dxmt9.asyncPresentDisplaySync = True\n",
      "", "game.exe",
      [](std::string_view key) -> std::optional<std::string> {
        if (key == "DXMT9_ASYNC_PRESENT") return "0";
        if (key == "DXMT9_ASYNC_PRESENT_DISPLAY_SYNC") return "0";
        return std::nullopt;
      },
      &asyncEnvOffWarnings);
  check(asyncEnvOffWarnings.empty() && !asyncEnvOffCfg.asyncPresent &&
            !asyncEnvOffCfg.asyncPresentDisplaySync,
        "DXMT9_ASYNC_PRESENT=0 and DXMT9_ASYNC_PRESENT_DISPLAY_SYNC=0 must override True");

  std::vector<std::string> asyncEnvWarnings;
  const auto asyncEnvCfg = dxmt9::util::parseRuntimeConfig(
      "dxmt9.asyncPresent = False\n"
      "dxmt9.asyncPresentDisplaySync = invalid_bool\n"
      "dxmt9.lowLatencyPacer = invalid_mode\n",
      "", "game.exe",
      [](std::string_view key) -> std::optional<std::string> {
        if (key == "DXMT9_ASYNC_PRESENT") return "1";
        if (key == "DXMT9_ASYNC_PRESENT_DISPLAY_SYNC") return "1";
        if (key == "DXMT9_LOW_LATENCY_PACER") return "ema";
        return std::nullopt;
      },
      &asyncEnvWarnings);
  check(asyncEnvCfg.asyncPresent && asyncEnvCfg.asyncPresentDisplaySync &&
            asyncEnvCfg.lowLatencyPacer ==
                static_cast<std::uint8_t>(dxmt9::util::LowLatencyPacerMode::Ema),
        "DXMT9_ASYNC_PRESENT / DXMT9_ASYNC_PRESENT_DISPLAY_SYNC / DXMT9_LOW_LATENCY_PACER env "
        "vars must override ini");
  check(asyncEnvWarnings.size() == 2u,
        "invalid asyncPresentDisplaySync and lowLatencyPacer ini values must warn");
}

void testCompatWorkaroundsAndSteamOptionalDetection() {
  using namespace dxmt9::util;
  // 1. General title defaults: all 5 workarounds OFF, profile=none.
  const auto def = parseRuntimeConfig("", "", "random_game.exe", nullptr, nullptr);
  check(!def.ignoreLockBounds && !def.drawTimeUpload && !def.aliasSameSizeDepth &&
            !def.queryEventImmediate && !def.queryFlushImmediate && def.maxDisplayResolutions == 0u,
        "all 5 legacy compatibility workarounds must default to OFF");
  check(std::string(appProfileName(def.detectedAppProfile)) == "none",
        "unknown game must resolve to profile 'none'");
  check(def.appDetectSource == static_cast<std::uint8_t>(AppDetectSource::None),
        "unknown game must report detect source None");

  // 2. Steam-optional exe basename detection for DXVK-aligned built-in profiles.
  const auto gta4 = parseRuntimeConfig("", "", "GTAIV.exe", nullptr, nullptr);
  check(std::string(gta4.detectedAppProfileName) == "gta-iv" && gta4.hideNvidiaGpu &&
            !gta4.supportDFFormats && gta4.deviceLossOnFocusLoss && !gta4.aliasSameSizeDepth,
        "GTAIV.exe must apply DXVK gta-iv defaults without forcing aliasSameSizeDepth");

  const auto csgo = parseRuntimeConfig("", "", "csgo.exe", nullptr, nullptr);
  check(std::string(csgo.detectedAppProfileName) == "csgo" && csgo.hideNvidiaGpu &&
            !csgo.drawTimeUpload,
        "csgo.exe must apply DXVK csgo defaults without forcing drawTimeUpload");

  // 3. Steam-absent generic hl2.exe + -game command line detection.
  ProcessIdentity hl2Csgo{};
  hl2Csgo.exeBasename = "hl2.exe";
  hl2Csgo.commandLine = R"("C:\Games\CSGO\hl2.exe" -steam -game csgo -novid)";
  const auto hl2Cfg = parseRuntimeConfig("", "", hl2Csgo, nullptr, nullptr);
  check(std::string(hl2Cfg.detectedAppProfileName) == "csgo" &&
            hl2Cfg.appDetectSource == static_cast<std::uint8_t>(AppDetectSource::CommandLine) &&
            hl2Cfg.hideNvidiaGpu,
        "hl2.exe -game csgo must detect csgo profile via CommandLine");

  // 4. Steam-absent renamed executable + O(1) directory marker detection.
  ProcessIdentity renamedCsgo{};
  renamedCsgo.exeBasename = "CustomLauncher.exe";
  renamedCsgo.dirMarkers = kDirMarkerCsgoGameInfo;
  const auto markerCfg = parseRuntimeConfig("", "", renamedCsgo, nullptr, nullptr);
  check(std::string(markerCfg.detectedAppProfileName) == "csgo" &&
            markerCfg.appDetectSource == static_cast<std::uint8_t>(AppDetectSource::DirMarker) &&
            markerCfg.hideNvidiaGpu,
        "renamed exe with csgo/gameinfo.txt marker must detect csgo profile");

  ProcessIdentity renamedGta{};
  renamedGta.exeBasename = "launcher.exe";
  renamedGta.dirMarkers = kDirMarkerGtaIvData;
  const auto gtaMarker = parseRuntimeConfig("", "", renamedGta, nullptr, nullptr);
  check(std::string(gtaMarker.detectedAppProfileName) == "gta-iv" &&
            gtaMarker.deviceLossOnFocusLoss && !gtaMarker.supportDFFormats,
        "renamed exe with common/data/gta.dat marker must detect gta-iv profile");

  // 5. Renamed executable + parent directory fallback.
  ProcessIdentity parentGta{};
  parentGta.exeBasename = "custom.exe";
  parentGta.parentDirName = "Grand Theft Auto IV";
  const auto parentCfg = parseRuntimeConfig("", "", parentGta, nullptr, nullptr);
  check(std::string(parentCfg.detectedAppProfileName) == "gta-iv" &&
            parentCfg.appDetectSource == static_cast<std::uint8_t>(AppDetectSource::ParentDir),
        "parent dir fallback must detect gta-iv profile");

  // 6. Optional Steam AppID outranks exe basename, while explicit override/disable outranks all.
  ProcessIdentity steamVsExe{};
  steamVsExe.exeBasename = "csgo.exe";
  steamVsExe.steamAppId = 12210u;  // GTA IV
  const auto steamWins = parseRuntimeConfig("", "", steamVsExe, nullptr, nullptr);
  check(std::string(steamWins.detectedAppProfileName) == "gta-iv" &&
            steamWins.appDetectSource == static_cast<std::uint8_t>(AppDetectSource::SteamAppId),
        "Steam AppID must outrank exe basename when present");

  const auto disabledCfg =
      parseRuntimeConfig("dxmt9.appProfile = none\n", "", steamVsExe, nullptr, nullptr);
  check(std::string(disabledCfg.detectedAppProfileName) == "none" &&
            !disabledCfg.deviceLossOnFocusLoss && disabledCfg.supportDFFormats,
        "dxmt9.appProfile = none must disable auto-detection");

  const auto forcedCfg =
      parseRuntimeConfig("", "dxmt9.appProfile=borderlands2",
                         ProcessIdentity{.exeBasename = "unknown.exe"}, nullptr, nullptr);
  check(std::string(forcedCfg.detectedAppProfileName) == "borderlands2" &&
            forcedCfg.appDetectSource == static_cast<std::uint8_t>(AppDetectSource::Explicit) &&
            forcedCfg.lenientClear,
        "dxmt9.appProfile=borderlands2 must force profile on unknown exe");

  // 7. [profile:<id>] INI section precedence: global < [profile:<id>] < [exeBasename] < inline < env.
  const std::string ini = R"(
d3d9.maxDisplayResolutions = 16
[profile:gta-iv]
d3d9.maxDisplayResolutions = 24
d3d9.aliasSameSizeDepth = True
[GTAIV.exe]
d3d9.maxDisplayResolutions = 48
)";
  std::vector<std::string> warnings;
  const auto secCfg = parseRuntimeConfig(ini, "", "GTAIV.exe", nullptr, &warnings);
  check(warnings.empty(), "valid profile/compat INI must emit no warnings");
  check(secCfg.maxDisplayResolutions == 48u && secCfg.aliasSameSizeDepth &&
            secCfg.deviceLossOnFocusLoss,
        "[profile:gta-iv] and [GTAIV.exe] section precedence must hold");

  // 8. Individual DXMT9_* env overrides and validation bounds.
  std::vector<std::string> badWarnings;
  const auto envCfg = parseRuntimeConfig(
      "d3d9.maxDisplayResolutions = 9999\n"
      "dxmt9.appProfile = unknown_id\n",
      "", "game.exe",
      [](std::string_view key) -> std::optional<std::string> {
        if (key == "DXMT9_IGNORE_LOCK_BOUNDS") return "1";
        if (key == "DXMT9_DRAW_TIME_UPLOAD") return "1";
        if (key == "DXMT9_ALIAS_SAME_SIZE_DEPTH") return "1";
        if (key == "DXMT9_QUERY_EVENT_IMMEDIATE") return "1";
        if (key == "DXMT9_QUERY_FLUSH_IMMEDIATE") return "1";
        if (key == "DXMT9_MAX_DISPLAY_RESOLUTIONS") return "32";
        return std::nullopt;
      },
      &badWarnings);
  check(badWarnings.size() == 2u, "invalid maxDisplayResolutions and appProfile must warn");
  check(envCfg.ignoreLockBounds && envCfg.drawTimeUpload && envCfg.aliasSameSizeDepth &&
            envCfg.queryEventImmediate && envCfg.queryFlushImmediate &&
            envCfg.maxDisplayResolutions == 32u,
        "all 6 compatibility env overrides must apply");
}

void testDxvkOptionsAndProfileCatalog() {
  using namespace dxmt9::util;
  // 1. Defaults for DXVK compatibility options.
  const auto def = parseRuntimeConfig("", "", "unlisted_title.exe", nullptr, nullptr);
  check(def.floatEmulation == static_cast<std::uint8_t>(FloatEmulationMode::Auto) &&
            !def.lenientClear && def.countLosableResources && !def.deviceLossOnFocusLoss &&
            def.allowDiscard && def.allowDirectBufferMapping && !def.modeCountCompatibility &&
            def.textureMemoryMiB == -1 && !def.memoryTrackTest && !def.disableA8RT &&
            def.supportX4R4G4B4 && !def.cachedWriteOnlyBuffers &&
            !def.forceSamplerTypeSpecConstants && !def.extraFrontbuffer,
        "DXVK compatibility options must retain strict defaults");
  const auto noX4 = parseRuntimeConfig("d3d9.supportX4R4G4B4 = False\n", "", "unlisted_title.exe",
                                       nullptr, nullptr);
  check(!noX4.supportX4R4G4B4, "d3d9.supportX4R4G4B4 = False must disable X4R4G4B4");

  // 2. Steam-optional DXVK catalog lookups.
  const auto bl2 = parseRuntimeConfig("", "", "Borderlands2.exe", nullptr, nullptr);
  check(std::string(bl2.detectedAppProfileName) == "borderlands2" &&
            bl2.floatEmulation == static_cast<std::uint8_t>(FloatEmulationMode::Strict) &&
            bl2.lenientClear && !bl2.supportDFFormats,
        "Borderlands2.exe must enable strict float, lenient clear, and disable DF formats");

  const auto bf2 = parseRuntimeConfig("", "", "BF2.exe", nullptr, nullptr);
  check(std::string(bf2.detectedAppProfileName) == "battlefield-2" && !bf2.countLosableResources &&
            bf2.deviceLossOnFocusLoss,
        "BF2.exe must disable countLosableResources and enable deviceLossOnFocusLoss");

  const auto scarface = parseRuntimeConfig("", "", "Scarface.exe", nullptr, nullptr);
  check(std::string(scarface.detectedAppProfileName) == "scarface" && !scarface.allowDiscard,
        "Scarface.exe must disable allowDiscard");

  const auto dm2001 = parseRuntimeConfig("", "", "3DMark2001SE.exe", nullptr, nullptr);
  check(std::string(dm2001.detectedAppProfileName) == "3dmark2001" &&
            !dm2001.allowDirectBufferMapping,
        "3DMark2001SE.exe must disable allowDirectBufferMapping");

  const auto aqua = parseRuntimeConfig("", "", "Aqua.exe", nullptr, nullptr);
  check(std::string(aqua.detectedAppProfileName) == "aqua" && aqua.modeCountCompatibility,
        "Aqua.exe must enable modeCountCompatibility");

  const auto sh2 = parseRuntimeConfig("", "", "sh2pc.exe", nullptr, nullptr);
  check(std::string(sh2.detectedAppProfileName) == "silent-hill-2" && sh2.extraFrontbuffer,
        "sh2pc.exe must enable extraFrontbuffer");

  const auto vampire = parseRuntimeConfig("", "", "vampire.exe", nullptr, nullptr);
  check(std::string(vampire.detectedAppProfileName) == "vampire-bloodlines" &&
            vampire.deferSurfaceCreation && vampire.memoryTrackTest &&
            vampire.maxAvailableMemoryMiB == 1024u,
        "vampire.exe must apply DXVK defaults");

  const auto tesv = parseRuntimeConfig("", "", "TESV.exe", nullptr, nullptr);
  check(std::string(tesv.detectedAppProfileName) == "skyrim" && tesv.hideNvidiaGpu,
        "TESV.exe must hide NVIDIA GPU");

  // 3. Generic executable disambiguation via parent directory.
  ProcessIdentity sa2{};
  sa2.exeBasename = "launcher.exe";
  sa2.parentDirName = "Sonic Adventure 2";
  const auto sa2Cfg = parseRuntimeConfig("", "", sa2, nullptr, nullptr);
  check(std::string(sa2Cfg.detectedAppProfileName) == "sonic-adventure-2" &&
            sa2Cfg.floatEmulation == static_cast<std::uint8_t>(FloatEmulationMode::Strict) &&
            sa2Cfg.maxFrameRate == 60u,
        "Sonic Adventure 2/launcher.exe must resolve via parent directory");

  ProcessIdentity unrelatedLauncher{};
  unrelatedLauncher.exeBasename = "launcher.exe";
  unrelatedLauncher.parentDirName = "Some Other Game";
  const auto unrelatedCfg = parseRuntimeConfig("", "", unrelatedLauncher, nullptr, nullptr);
  check(std::string(unrelatedCfg.detectedAppProfileName) == "none",
        "unrelated launcher.exe must not match Sonic Adventure 2");

  ProcessIdentity derby{};
  derby.exeBasename = "cars.exe";
  derby.parentDirName = "Smash up Derby";
  const auto derbyCfg = parseRuntimeConfig("", "", derby, nullptr, nullptr);
  check(std::string(derbyCfg.detectedAppProfileName) == "smash-up-derby" &&
            !derbyCfg.allowDirectBufferMapping,
        "Smash up Derby/cars.exe must resolve via parent directory");

  // 4. [profile:<slug>] override and dxmt9.appProfile=none disable for catalog entries.
  std::vector<std::string> profWarnings;
  const auto overridden = parseRuntimeConfig(
      "[profile:borderlands2]\nd3d9.floatEmulation = false\nd3d9.lenientClear = False\n", "",
      "Borderlands2.exe", nullptr, &profWarnings);
  check(profWarnings.empty(), "valid [profile:borderlands2] must emit no warnings");
  check(overridden.floatEmulation == static_cast<std::uint8_t>(FloatEmulationMode::Off) &&
            !overridden.lenientClear && !overridden.supportDFFormats,
        "[profile:borderlands2] must override selected Tier 4 keys while keeping others");

  const auto disabled =
      parseRuntimeConfig("dxmt9.appProfile = none\n", "", "Borderlands2.exe", nullptr, nullptr);
  check(std::string(disabled.detectedAppProfileName) == "none" && !disabled.lenientClear &&
            disabled.floatEmulation == static_cast<std::uint8_t>(FloatEmulationMode::Auto),
        "dxmt9.appProfile=none must disable catalog profile");

  // 5. Env overrides & validation for DXVK keys.
  std::vector<std::string> envWarnings;
  const auto envCfg = parseRuntimeConfig(
      "d3d9.floatEmulation = bogus\nd3d9.textureMemory = 99999\n", "", "game.exe",
      [](std::string_view key) -> std::optional<std::string> {
        if (key == "DXMT9_FLOAT_EMULATION") return "Strict";
        if (key == "DXMT9_LENIENT_CLEAR") return "1";
        if (key == "DXMT9_COUNT_LOSABLE_RESOURCES") return "0";
        if (key == "DXMT9_DEVICE_LOSS_ON_FOCUS_LOSS") return "1";
        if (key == "DXMT9_ALLOW_DISCARD") return "0";
        if (key == "DXMT9_ALLOW_DIRECT_BUFFER_MAPPING") return "0";
        if (key == "DXMT9_MODE_COUNT_COMPATIBILITY") return "1";
        if (key == "DXMT9_TEXTURE_MEMORY") return "512";
        if (key == "DXMT9_MEMORY_TRACK_TEST") return "1";
        if (key == "DXMT9_EXTRA_FRONTBUFFER") return "1";
        return std::nullopt;
      },
      &envWarnings);
  check(envWarnings.size() == 2u, "invalid floatEmulation and textureMemory must warn");
  check(envCfg.floatEmulation == static_cast<std::uint8_t>(FloatEmulationMode::Strict) &&
            envCfg.lenientClear && !envCfg.countLosableResources && envCfg.deviceLossOnFocusLoss &&
            !envCfg.allowDiscard && !envCfg.allowDirectBufferMapping &&
            envCfg.modeCountCompatibility && envCfg.textureMemoryMiB == 512 &&
            envCfg.maxAvailableMemoryMiB == 512u && envCfg.memoryTrackTest &&
            envCfg.extraFrontbuffer,
        "all DXVK compatibility env overrides must apply");
}

void testTextureVidmemAccounting() {
  using dxmt9::d3d9::chargedDefaultPoolTexture2DVidmemBytes;
  using dxmt9::d3d9::estimateTexture2DVidmemBytes;
  constexpr std::uint32_t kD3dFmtX8R8G8B8 = 22u;
  constexpr std::uint32_t kD3dFmtA8R8G8B8 = 21u;
  constexpr std::uint32_t kD3dFmtDxt1 = 0x31545844u;
  constexpr std::uint32_t kD3dFmtDxt5 = 0x35545844u;
  constexpr std::uint32_t kD3dFmtAti1 = 0x31495441u;
  constexpr std::uint32_t kD3dFmtAti2 = 0x32495441u;

  check(estimateTexture2DVidmemBytes(2048u, 2048u, 12u, kD3dFmtDxt1) == 2796216ull,
        "2048x2048 12-mip DXT1 must match exact block-compressed mip-chain size");
  check(estimateTexture2DVidmemBytes(2048u, 2048u, 0u, kD3dFmtDxt1) == 2796216ull,
        "levels=0 must resolve to the full mip-chain size");
  check(estimateTexture2DVidmemBytes(2048u, 2048u, 10u, kD3dFmtAti1) == 2796200ull,
        "2048x2048 10-mip ATI1 must match exact block-compressed mip-chain size");
  check(estimateTexture2DVidmemBytes(2048u, 2048u, 10u, kD3dFmtAti2) == 5592400ull,
        "2048x2048 10-mip ATI2 must match exact block-compressed mip-chain size");
  check(estimateTexture2DVidmemBytes(2048u, 2048u, 12u, kD3dFmtDxt5) == 5592432ull,
        "2048x2048 12-mip DXT5 must match exact block-compressed mip-chain size");
  check(estimateTexture2DVidmemBytes(1024u, 1024u, 1u, kD3dFmtX8R8G8B8) == 4194304ull,
        "1024x1024 1-mip X8R8G8B8 must charge 4 MiB");
  check(estimateTexture2DVidmemBytes(1u, 1u, 1u, kD3dFmtDxt1) == 8ull,
        "1x1 DXT1 must charge one 8-byte block");
  check(estimateTexture2DVidmemBytes(256u, 256u, 1u, 0xDEADBEEFu) == 262144ull,
        "unknown format must fall back to 4 bytes per pixel");
  check(chargedDefaultPoolTexture2DVidmemBytes(true, true, 2048u, 2048u, 12u, kD3dFmtDxt1) == 0ull,
        "D3D9Ex textures must charge 0 bytes");
  check(
      chargedDefaultPoolTexture2DVidmemBytes(false, false, 2048u, 2048u, 12u, kD3dFmtDxt1) == 0ull,
      "non-DEFAULT pool textures must charge 0 bytes");

  const std::uint64_t heavenPairBytes =
      chargedDefaultPoolTexture2DVidmemBytes(false, true, 2048u, 2048u, 12u, kD3dFmtDxt1) +
      chargedDefaultPoolTexture2DVidmemBytes(false, true, 2048u, 2048u, 12u, kD3dFmtAti2);
  const std::uint64_t heavenTotalBytes = heavenPairBytes * 250ull;
  const std::uint64_t rtBytes =
      chargedDefaultPoolTexture2DVidmemBytes(false, true, 1280u, 720u, 1u, kD3dFmtA8R8G8B8);
  check(rtBytes == 3686400ull, "1280x720 A8R8G8B8 RT must charge 3,686,400 bytes");
  check(dxmt9::util::allowsDefaultPoolVidmemAlloc(false, true, 2048u, heavenTotalBytes, rtBytes),
        "250 DXT1+ATI2 2048x2048 mip-chain pairs must still leave headroom for a 1280x720 RT");

  const std::uint64_t probeBytes =
      chargedDefaultPoolTexture2DVidmemBytes(false, true, 256u, 256u, 1u, kD3dFmtA8R8G8B8);
  std::uint64_t usedBytes = 0ull;
  std::uint32_t accepted = 0u;
  while (dxmt9::util::allowsDefaultPoolVidmemAlloc(false, true, 2048u, usedBytes, probeBytes)) {
    usedBytes += probeBytes;
    ++accepted;
    check(accepted <= 8192u, "256x256 A8R8G8B8 DEFAULT probes must terminate at 2048 MiB");
  }
  check(accepted == 8192u, "exactly 8192 256 KiB probes must fit in 2048 MiB");
}

void testQuotedInlineConfigSemicolons() {
  std::vector<std::string> warnings;
  const auto cfg = dxmt9::util::parseRuntimeConfig(
      "", "dxmt9.trace.trigger=\"frame>=10;hitch:cause=gpu_bound\";dxmt9.hud=1", "game.exe",
      nullptr, &warnings);
  check(cfg.hud, "trailing key after quoted semicolon must apply");
  // Unknown auxiliary key dxmt9.trace.trigger emits one warning (or zero if recognized), never a
  // bogus warning for the split fragment 'hitch:cause=gpu_bound'.
  for (const auto& w : warnings) {
    check(w.find("hitch:cause=gpu_bound") == std::string::npos,
          "quoted semicolon inside DXMT9_CONFIG must not split entry");
  }

  const char* prevCfg = std::getenv("DXMT9_CONFIG");
  const std::string savedCfg = prevCfg ? prevCfg : "";
  const bool hadCfg = prevCfg != nullptr;
  const char* prevFile = std::getenv("DXMT9_CONFIG_FILE");
  const std::string savedFile = prevFile ? prevFile : "";
  const bool hadFile = prevFile != nullptr;
  ::setenv("DXMT9_CONFIG_FILE", "/nonexistent/dxmt9-test.conf", 1);

  ::setenv("DXMT9_CONFIG", "dxmt9.trace.trigger=\"frame>=10;hitch:cause=gpu_bound\";dxmt9.hud=1",
           1);
  const auto dq = dxmt9::util::lookupAuxiliaryConfigValue("dxmt9.trace.trigger", "game.exe");
  check(dq.has_value() && *dq == "frame>=10;hitch:cause=gpu_bound",
        "double-quoted semicolon must stay intact in lookupAuxiliaryConfigValue");

  ::setenv("DXMT9_CONFIG", "dxmt9.trace.trigger='gpu_ms>16;elapsed_ms>=1000'", 1);
  const auto sq = dxmt9::util::lookupAuxiliaryConfigValue("dxmt9.trace.trigger", "game.exe");
  check(sq.has_value() && *sq == "gpu_ms>16;elapsed_ms>=1000",
        "single-quoted semicolon must stay intact in lookupAuxiliaryConfigValue");

  if (hadCfg) {
    ::setenv("DXMT9_CONFIG", savedCfg.c_str(), 1);
  } else {
    ::unsetenv("DXMT9_CONFIG");
  }
  if (hadFile) {
    ::setenv("DXMT9_CONFIG_FILE", savedFile.c_str(), 1);
  } else {
    ::unsetenv("DXMT9_CONFIG_FILE");
  }
}

}  // namespace

int main() {
  try {
    testIniParsingAndPrecedence();
    testBuiltInAppProfileAndOverride();
    testMalformedIsolationAndDefaults();
    testCompatibilityHelpers();
    testTextureVidmemAccounting();
    testHdrAndClockPacingConfig();
    testCompatWorkaroundsAndSteamOptionalDetection();
    testDxvkOptionsAndProfileCatalog();
    testQuotedInlineConfigSemicolons();
  } catch (const std::exception& ex) {
    std::cerr << "FAIL: " << ex.what() << '\n';
    return 1;
  }
  return 0;
}
