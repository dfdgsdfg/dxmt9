// @formal-binding: domain=configuration lean=Dxmt9Semantics.ConfigPrecedenceSemantics

#include "runtime_config.hpp"

#include "config.hpp"
#include "generated/dxmt9_config_policy_tables.generated.hpp"
#include "log/log.hpp"
#include "util_string.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>
#include <utility>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#elif defined(__APPLE__)
#include <mach-o/dyld.h>
#endif

namespace dxmt9::util {

namespace {

std::string trimAscii(std::string_view sv) {
  std::size_t start = 0;
  while (start < sv.size() && std::isspace(static_cast<unsigned char>(sv[start]))) {
    ++start;
  }
  std::size_t end = sv.size();
  while (end > start && std::isspace(static_cast<unsigned char>(sv[end - 1]))) {
    --end;
  }
  return std::string(sv.substr(start, end - start));
}

std::string stripCommentAndQuotes(std::string_view line, bool* unclosedQuote = nullptr) {
  std::string out;
  out.reserve(line.size());
  bool inQuotes = false;
  for (std::size_t i = 0; i < line.size(); ++i) {
    const char ch = line[i];
    if (ch == '"') {
      inQuotes = !inQuotes;
      out.push_back(ch);
      continue;
    }
    if (ch == '#' && !inQuotes) {
      break;
    }
    out.push_back(ch);
  }
  if (unclosedQuote) {
    *unclosedQuote = inQuotes;
  }
  return out;
}

std::string unquoteValue(std::string_view raw) {
  std::string trimmed = trimAscii(raw);
  if (trimmed.size() >= 2 && trimmed.front() == '"' && trimmed.back() == '"') {
    return trimmed.substr(1, trimmed.size() - 2);
  }
  return trimmed;
}

std::optional<bool> parseBoolValue(std::string_view raw) {
  const std::string lower = str::toLowerAscii(unquoteValue(raw));
  if (lower == "true" || lower == "1" || lower == "yes" || lower == "on") {
    return true;
  }
  if (lower == "false" || lower == "0" || lower == "no" || lower == "off") {
    return false;
  }
  return std::nullopt;
}

std::optional<std::int64_t> parseSignedAuto(std::string_view raw) {
  const std::string val = unquoteValue(raw);
  if (val.empty()) {
    return std::nullopt;
  }
  char* end = nullptr;
  const long long parsed = std::strtoll(val.c_str(), &end, 0);
  if (!end || *end != '\0') {
    return std::nullopt;
  }
  return static_cast<std::int64_t>(parsed);
}

std::optional<std::uint64_t> parseUnsignedAuto(std::string_view raw) {
  const std::string val = unquoteValue(raw);
  if (val.empty() || val[0] == '-') {
    return std::nullopt;
  }
  char* end = nullptr;
  const unsigned long long parsed = std::strtoull(val.c_str(), &end, 0);
  if (!end || *end != '\0') {
    return std::nullopt;
  }
  return static_cast<std::uint64_t>(parsed);
}

std::optional<float> parseFiniteFloat(std::string_view raw) {
  const std::string val = unquoteValue(raw);
  if (val.empty()) {
    return std::nullopt;
  }
  char* end = nullptr;
  const float parsed = std::strtof(val.c_str(), &end);
  if (!end || *end != '\0' || !std::isfinite(parsed)) {
    return std::nullopt;
  }
  return parsed;
}

template <std::size_t N>
void copyBoundedString(char (&dst)[N], std::string_view src) noexcept {
  const std::size_t len = std::min(src.size(), N - 1);
  if (len > 0) {
    std::memcpy(dst, src.data(), len);
  }
  dst[len] = '\0';
}

void pushWarning(std::vector<std::string>* warnings, std::string msg) {
  if (warnings) {
    warnings->push_back(std::move(msg));
  }
}

bool applyKeyValue(RuntimeConfig& cfg, std::string_view rawKey, std::string_view rawVal,
                   std::vector<std::string>* warnings) {
  const std::string key = str::toLowerAscii(trimAscii(rawKey));
  const std::string val = unquoteValue(rawVal);

  const auto ns = generated::classifyConfigKeyNamespace(key);
  if (!generated::isAcceptedConfigNamespace(ns)) {
    pushWarning(warnings, "unknown config key '" + std::string(trimAscii(rawKey)) + "'");
    return false;
  }

  if (key == "d3d9.presentinterval") {
    const auto parsed = parseSignedAuto(val);
    if (!parsed || !generated::isValidPresentInterval(*parsed)) {
      pushWarning(warnings, "invalid d3d9.presentInterval value '" + val + "'");
      return false;
    }
    cfg.presentInterval = static_cast<std::int32_t>(*parsed);
    return true;
  }
  if (key == "d3d9.maxframerate" || key == "dxmt9.preferredmaxframerate") {
    const auto parsed = parseUnsignedAuto(val);
    if (!parsed || !generated::isValidMaxFrameRate(*parsed)) {
      pushWarning(warnings, "invalid frame rate value '" + val + "'");
      return false;
    }
    cfg.maxFrameRate = static_cast<std::uint32_t>(*parsed);
    return true;
  }
  if (key == "dxmt9.framelimitermode") {
    const std::string lower = str::toLowerAscii(val);
    if (lower == "auto") {
      cfg.frameLimiterMode = static_cast<std::uint8_t>(FrameLimiterMode::Auto);
      return true;
    }
    if (lower == "metal") {
      cfg.frameLimiterMode = static_cast<std::uint8_t>(FrameLimiterMode::Metal);
      return true;
    }
    if (lower == "cpu") {
      cfg.frameLimiterMode = static_cast<std::uint8_t>(FrameLimiterMode::Cpu);
      return true;
    }
    if (lower == "clock") {
      cfg.frameLimiterMode = static_cast<std::uint8_t>(FrameLimiterMode::Clock);
      return true;
    }
    pushWarning(warnings, "invalid dxmt9.frameLimiterMode value '" + val + "'");
    return false;
  }
  if (key == "d3d9.maxframelatency") {
    const auto parsed = parseUnsignedAuto(val);
    if (!parsed || !generated::isValidMaxFrameLatency(*parsed)) {
      pushWarning(warnings, "invalid d3d9.maxFrameLatency value '" + val + "'");
      return false;
    }
    cfg.maxFrameLatency = static_cast<std::uint32_t>(*parsed);
    return true;
  }
  if (key == "d3d9.handlealttab") {
    const auto parsed = parseBoolValue(val);
    if (!parsed) {
      pushWarning(warnings, "invalid d3d9.handleAltTab value '" + val + "'");
      return false;
    }
    cfg.handleAltTab = *parsed;
    return true;
  }
  if (key == "dxmt9.hud") {
    const auto parsed = parseBoolValue(val);
    if (!parsed) {
      pushWarning(warnings, "invalid dxmt9.hud value '" + val + "'");
      return false;
    }
    cfg.hud = *parsed;
    return true;
  }
  if (key == "dxmt9.huddetail") {
    const std::string lower = str::toLowerAscii(val);
    if (lower == "minimal") {
      cfg.hudDetail = static_cast<std::uint8_t>(HudDetailMode::Minimal);
      return true;
    }
    if (lower == "full") {
      cfg.hudDetail = static_cast<std::uint8_t>(HudDetailMode::Full);
      return true;
    }
    pushWarning(warnings, "invalid dxmt9.hudDetail value '" + val + "'");
    return false;
  }
  if (key == "d3d9.customvendorid") {
    const auto parsed = parseUnsignedAuto(val);
    if (!parsed || *parsed > 0xffffu) {
      pushWarning(warnings, "invalid d3d9.customVendorId value '" + val + "'");
      return false;
    }
    if (*parsed == 0u) {
      cfg.customVendorId = 0u;
      cfg.hasCustomVendorId = false;
    } else {
      cfg.customVendorId = static_cast<std::uint32_t>(*parsed);
      cfg.hasCustomVendorId = true;
    }
    return true;
  }
  if (key == "d3d9.customdeviceid") {
    const auto parsed = parseUnsignedAuto(val);
    if (!parsed || *parsed > 0xffffu) {
      pushWarning(warnings, "invalid d3d9.customDeviceId value '" + val + "'");
      return false;
    }
    if (*parsed == 0u) {
      cfg.customDeviceId = 0u;
      cfg.hasCustomDeviceId = false;
    } else {
      cfg.customDeviceId = static_cast<std::uint32_t>(*parsed);
      cfg.hasCustomDeviceId = true;
    }
    return true;
  }
  if (key == "d3d9.customdevicedesc") {
    copyBoundedString(cfg.customDeviceDesc, val);
    return true;
  }
  if (key == "d3d9.customdriver") {
    copyBoundedString(cfg.customDriver, val);
    return true;
  }
  if (key == "d3d9.hidenvidiagpu") {
    const auto parsed = parseBoolValue(val);
    if (!parsed) {
      pushWarning(warnings, "invalid d3d9.hideNvidiaGpu value '" + val + "'");
      return false;
    }
    cfg.hideNvidiaGpu = *parsed;
    return true;
  }
  if (key == "d3d9.hideamdgpu") {
    const auto parsed = parseBoolValue(val);
    if (!parsed) {
      pushWarning(warnings, "invalid d3d9.hideAmdGpu value '" + val + "'");
      return false;
    }
    cfg.hideAmdGpu = *parsed;
    return true;
  }
  if (key == "d3d9.hideintelgpu") {
    const auto parsed = parseBoolValue(val);
    if (!parsed) {
      pushWarning(warnings, "invalid d3d9.hideIntelGpu value '" + val + "'");
      return false;
    }
    cfg.hideIntelGpu = *parsed;
    return true;
  }
  if (key == "d3d9.maxavailablememory") {
    const auto parsed = parseUnsignedAuto(val);
    if (!parsed || *parsed < 64u || *parsed > 4095u) {
      pushWarning(warnings, "invalid d3d9.maxAvailableMemory value '" + val + "'");
      return false;
    }
    cfg.maxAvailableMemoryMiB = static_cast<std::uint32_t>(*parsed);
    return true;
  }
  if (key == "d3d9.shadermodel") {
    const auto parsed = parseUnsignedAuto(val);
    if (!parsed || !generated::isValidShaderModel(*parsed)) {
      pushWarning(warnings, "invalid d3d9.shaderModel value '" + val + "'");
      return false;
    }
    cfg.shaderModel = static_cast<std::uint8_t>(*parsed);
    return true;
  }
  if (key == "d3d9.dpiaware") {
    const auto parsed = parseBoolValue(val);
    if (!parsed) {
      pushWarning(warnings, "invalid d3d9.dpiAware value '" + val + "'");
      return false;
    }
    cfg.dpiAware = *parsed;
    return true;
  }
  if (key == "d3d9.defersurfacecreation") {
    const auto parsed = parseBoolValue(val);
    if (!parsed) {
      pushWarning(warnings, "invalid d3d9.deferSurfaceCreation value '" + val + "'");
      return false;
    }
    cfg.deferSurfaceCreation = *parsed;
    return true;
  }
  if (key == "d3d9.supportdfformats") {
    const auto parsed = parseBoolValue(val);
    if (!parsed) {
      pushWarning(warnings, "invalid d3d9.supportDFFormats value '" + val + "'");
      return false;
    }
    cfg.supportDFFormats = *parsed;
    return true;
  }
  if (key == "d3d9.forceaspectratio") {
    if (!val.empty() && !parseAspectRatio(val)) {
      pushWarning(warnings, "invalid d3d9.forceAspectRatio value '" + val + "'");
      return false;
    }
    copyBoundedString(cfg.forceAspectRatio, val);
    return true;
  }
  if (key == "dxmt9.clearshadercache") {
    const auto parsed = parseBoolValue(val);
    if (!parsed) {
      pushWarning(warnings, "invalid dxmt9.clearShaderCache value '" + val + "'");
      return false;
    }
    cfg.clearShaderCache = *parsed;
    return true;
  }
  if (key == "dxmt9.borderless") {
    const auto parsed = parseBoolValue(val);
    if (!parsed) {
      pushWarning(warnings, "invalid dxmt9.borderless value '" + val + "'");
      return false;
    }
    cfg.borderless = *parsed;
    return true;
  }
  if (key == "dxmt9.retinamode" || key == "dxmt9.retina") {
    const auto parsed = parseBoolValue(val);
    if (!parsed) {
      pushWarning(warnings, "invalid dxmt9.retinaMode value '" + val + "'");
      return false;
    }
    cfg.retinaMode = *parsed;
    return true;
  }
  if (key == "d3d9.sampleranisotropy") {
    const auto parsed = parseSignedAuto(val);
    if (!parsed || *parsed < -1 || *parsed > 16) {
      pushWarning(warnings, "invalid d3d9.samplerAnisotropy value '" + val + "'");
      return false;
    }
    cfg.samplerAnisotropy = static_cast<std::int32_t>(*parsed);
    return true;
  }
  if (key == "d3d9.samplerlodbias") {
    const auto parsed = parseFiniteFloat(val);
    if (!parsed) {
      pushWarning(warnings, "invalid d3d9.samplerLodBias value '" + val + "'");
      return false;
    }
    cfg.samplerLodBias = *parsed;
    return true;
  }
  if (key == "d3d9.clampnegativelodbias") {
    const auto parsed = parseBoolValue(val);
    if (!parsed) {
      pushWarning(warnings, "invalid d3d9.clampNegativeLodBias value '" + val + "'");
      return false;
    }
    cfg.clampNegativeLodBias = *parsed;
    return true;
  }
  if (key == "dxmt9.metalfxspatial") {
    const auto parsed = parseBoolValue(val);
    if (!parsed) {
      pushWarning(warnings, "invalid dxmt9.metalFxSpatial value '" + val + "'");
      return false;
    }
    cfg.metalFxSpatial = *parsed;
    return true;
  }
  if (key == "dxmt9.metalfxspatialfactor") {
    const auto parsed = parseFiniteFloat(val);
    if (!parsed || *parsed <= 0.0f) {
      pushWarning(warnings, "invalid dxmt9.metalFxSpatialFactor value '" + val + "'");
      return false;
    }
    cfg.metalFxSpatialFactor = std::clamp(*parsed, 1.0f, 4.0f);
    return true;
  }
  if (key == "dxmt9.hdr") {
    const auto parsed = parseBoolValue(val);
    if (!parsed) {
      pushWarning(warnings, "invalid dxmt9.hdr value '" + val + "'");
      return false;
    }
    cfg.hdr = *parsed;
    return true;
  }
  if (key == "dxmt9.hdrpaperwhitenits") {
    const auto parsed = parseFiniteFloat(val);
    if (!parsed || *parsed <= 0.0f) {
      pushWarning(warnings, "invalid dxmt9.hdrPaperWhiteNits value '" + val + "'");
      return false;
    }
    cfg.hdrPaperWhiteNits =
        static_cast<float>(generated::clampHdrPaperWhiteNits(static_cast<std::uint32_t>(*parsed)));
    return true;
  }
  if (key == "dxmt9.hdrmaxnits") {
    const auto parsed = parseFiniteFloat(val);
    if (!parsed || *parsed <= 0.0f) {
      pushWarning(warnings, "invalid dxmt9.hdrMaxNits value '" + val + "'");
      return false;
    }
    cfg.hdrMaxNits =
        static_cast<float>(generated::clampHdrMaxNits(static_cast<std::uint32_t>(*parsed)));
    return true;
  }
  if (key == "dxmt9.presentclockhz") {
    const auto parsed = parseFiniteFloat(val);
    if (!parsed || *parsed < 0.0f) {
      pushWarning(warnings, "invalid dxmt9.presentClockHz value '" + val + "'");
      return false;
    }
    if (*parsed == 0.0f) {
      cfg.presentClockHz = 0.0f;
      return true;
    }
    const auto milli = static_cast<std::uint32_t>(*parsed * 1000.0f + 0.5f);
    if (!generated::isValidPresentClockMilli(milli)) {
      pushWarning(warnings, "invalid dxmt9.presentClockHz value '" + val + "'");
      return false;
    }
    cfg.presentClockHz = *parsed;
    return true;
  }
  if (key == "dxmt9.asyncpresent") {
    const auto parsed = parseBoolValue(val);
    if (!parsed) {
      pushWarning(warnings, "invalid dxmt9.asyncPresent value '" + val + "'");
      return false;
    }
    cfg.asyncPresent = *parsed;
    return true;
  }
  if (key == "dxmt9.lowlatencypacer") {
    const std::string lower = str::toLowerAscii(val);
    if (lower == "off" || lower == "0" || lower == "false") {
      cfg.lowLatencyPacer = static_cast<std::uint8_t>(LowLatencyPacerMode::Off);
      return true;
    }
    if (lower == "vsync_jit" || lower == "jit") {
      cfg.lowLatencyPacer = static_cast<std::uint8_t>(LowLatencyPacerMode::VsyncJit);
      return true;
    }
    if (lower == "ema") {
      cfg.lowLatencyPacer = static_cast<std::uint8_t>(LowLatencyPacerMode::Ema);
      return true;
    }
    pushWarning(warnings, "invalid dxmt9.lowLatencyPacer value '" + val + "'");
    return false;
  }

  pushWarning(warnings, "unknown config key '" + std::string(trimAscii(rawKey)) + "'");
  return false;
}

void applyBuiltInAppProfile(RuntimeConfig& cfg, std::string_view exeBasename) {
  const std::string exeLower = str::toLowerAscii(std::string(exeBasename));
  if (exeLower.empty()) {
    return;
  }
  // Built-in per-app defaults (tier 4, overridable by dxmt9.conf / DXMT9_CONFIG / env).
  // Legacy D3D9 titles with physics tied to frame rate or 2 GiB VRAM checks:
  if (exeLower == "gta_sa.exe" || exeLower == "gta-sa.exe" || exeLower == "bully.exe") {
    cfg.maxFrameRate = 60u;
    cfg.maxAvailableMemoryMiB = 1024u;
  }
}

struct IniEntry {
  std::string key;
  std::string value;
};

void parseIniDocument(std::string_view iniText, std::string_view exeLower,
                      std::vector<IniEntry>& globalEntries, std::vector<IniEntry>& sectionEntries,
                      std::vector<std::string>* warnings) {
  std::string currentSection;
  std::size_t lineNo = 0;
  std::size_t pos = 0;
  while (pos <= iniText.size()) {
    const auto nl = iniText.find('\n', pos);
    const std::size_t end = (nl == std::string_view::npos) ? iniText.size() : nl;
    std::string_view rawLine = iniText.substr(pos, end - pos);
    if (!rawLine.empty() && rawLine.back() == '\r') {
      rawLine.remove_suffix(1);
    }
    ++lineNo;

    bool unclosedQuote = false;
    const std::string stripped = trimAscii(stripCommentAndQuotes(rawLine, &unclosedQuote));
    if (!stripped.empty()) {
      if (unclosedQuote) {
        pushWarning(warnings, "malformed quoted string at config line " + std::to_string(lineNo));
      } else if (stripped.front() == '[' && stripped.back() == ']') {
        currentSection =
            str::toLowerAscii(trimAscii(std::string_view(stripped).substr(1, stripped.size() - 2)));
      } else {
        const auto eq = stripped.find('=');
        if (eq == std::string::npos || eq == 0) {
          pushWarning(warnings, "malformed config line " + std::to_string(lineNo));
        } else {
          IniEntry entry{trimAscii(std::string_view(stripped).substr(0, eq)),
                         trimAscii(std::string_view(stripped).substr(eq + 1))};
          if (currentSection.empty()) {
            globalEntries.push_back(std::move(entry));
          } else if (!exeLower.empty() && currentSection == exeLower) {
            sectionEntries.push_back(std::move(entry));
          }
        }
      }
    }

    if (nl == std::string_view::npos) {
      break;
    }
    pos = nl + 1;
  }
}

void applyInlineConfig(RuntimeConfig& cfg, std::string_view inlineConfig,
                       std::vector<std::string>* warnings) {
  if (inlineConfig.empty()) {
    return;
  }
  std::vector<IniEntry> deferredMaxFrameRate;
  std::size_t pos = 0;
  while (pos <= inlineConfig.size()) {
    const auto semi = inlineConfig.find(';', pos);
    const std::size_t end = (semi == std::string_view::npos) ? inlineConfig.size() : semi;
    const std::string item = trimAscii(inlineConfig.substr(pos, end - pos));
    if (!item.empty()) {
      const auto eq = item.find('=');
      if (eq == std::string::npos || eq == 0) {
        pushWarning(warnings, "malformed DXMT9_CONFIG entry '" + item + "'");
      } else {
        const std::string k = trimAscii(std::string_view(item).substr(0, eq));
        const std::string v = trimAscii(std::string_view(item).substr(eq + 1));
        if (str::toLowerAscii(k) == "d3d9.maxframerate") {
          deferredMaxFrameRate.push_back({k, v});
        } else {
          applyKeyValue(cfg, k, v, warnings);
        }
      }
    }
    if (semi == std::string_view::npos) {
      break;
    }
    pos = semi + 1;
  }
  for (const auto& entry : deferredMaxFrameRate) {
    applyKeyValue(cfg, entry.key, entry.value, warnings);
  }
}

void applyOrderedEntries(RuntimeConfig& cfg, const std::vector<IniEntry>& entries,
                         std::vector<std::string>* warnings) {
  std::vector<IniEntry> deferredMaxFrameRate;
  for (const auto& entry : entries) {
    if (str::toLowerAscii(entry.key) == "d3d9.maxframerate") {
      deferredMaxFrameRate.push_back(entry);
    } else {
      applyKeyValue(cfg, entry.key, entry.value, warnings);
    }
  }
  for (const auto& entry : deferredMaxFrameRate) {
    applyKeyValue(cfg, entry.key, entry.value, warnings);
  }
}

std::filesystem::path currentExecutablePath() {
#if defined(_WIN32)
  std::array<wchar_t, MAX_PATH * 4> path{};
  const DWORD len = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
  if (len != 0 && len < path.size()) {
    return std::filesystem::path(std::wstring(path.data(), len));
  }
#elif defined(__APPLE__)
  uint32_t size = 0;
  (void)_NSGetExecutablePath(nullptr, &size);
  if (size != 0) {
    std::string path(size, '\0');
    if (_NSGetExecutablePath(path.data(), &size) == 0) {
      return std::filesystem::path(path.c_str());
    }
  }
#endif
  return {};
}

std::string readTextFileBestEffort(const std::filesystem::path& path,
                                   std::vector<std::string>* warnings) {
  if (path.empty()) {
    return {};
  }
  std::error_code ec;
  if (!std::filesystem::exists(path, ec) || ec) {
    return {};
  }
  std::ifstream file(path, std::ios::binary);
  if (!file) {
    pushWarning(warnings, "failed to open config file '" + path.string() + "'");
    return {};
  }
  std::ostringstream ss;
  ss << file.rdbuf();
  return ss.str();
}

std::mutex& processConfigMutex() {
  static std::mutex mutex;
  return mutex;
}

RuntimeConfig& processConfigStorage() {
  static RuntimeConfig cfg = [] {
    const auto exePath = currentExecutablePath();
    const std::string exeBase = exePath.empty() ? std::string() : exePath.filename().string();

    std::vector<std::string> warnings;
    std::filesystem::path confPath;
    if (const auto explicitPath = getenvOptionalString("DXMT9_CONFIG_FILE");
        explicitPath && !explicitPath->empty()) {
      confPath = *explicitPath;
    } else if (!exePath.empty()) {
      confPath = exePath.parent_path() / "dxmt9.conf";
    }

    const std::string iniText = readTextFileBestEffort(confPath, &warnings);
    const std::string inlineCfg = getenvString("DXMT9_CONFIG");
    auto resolved = parseRuntimeConfig(
        iniText, inlineCfg, exeBase,
        [](std::string_view name) { return getenvOptionalString(std::string(name).c_str()); },
        &warnings);
    if (!exePath.empty()) {
      std::error_code sizeEc;
      const auto exeSize = std::filesystem::file_size(exePath, sizeEc);
      if (!sizeEc) {
        resolved.exeFileSize = static_cast<std::uint64_t>(exeSize);
      }
    }

    for (const auto& w : warnings) {
      logf(LogLevel::Warn, "dxmt9-config", "%s", w.c_str());
    }
    return resolved;
  }();
  return cfg;
}

}  // namespace

RuntimeConfig parseRuntimeConfig(std::string_view iniText, std::string_view inlineConfig,
                                 std::string_view exeBasename, const EnvLookupFn& envLookup,
                                 std::vector<std::string>* warnings) {
  RuntimeConfig cfg{};
  cfg.structSize = sizeof(RuntimeConfig);
  copyBoundedString(cfg.exeBasename, exeBasename);

  // Tier 4: built-in per-app compatibility defaults.
  applyBuiltInAppProfile(cfg, exeBasename);

  // Tier 3: dxmt9.conf global keys, then matching [exeBasename] section.
  const std::string exeLower = str::toLowerAscii(std::string(exeBasename));
  std::vector<IniEntry> globalEntries;
  std::vector<IniEntry> sectionEntries;
  if (!iniText.empty()) {
    parseIniDocument(iniText, exeLower, globalEntries, sectionEntries, warnings);
    applyOrderedEntries(cfg, globalEntries, warnings);
    applyOrderedEntries(cfg, sectionEntries, warnings);
  }

  // Tier 2: DXMT9_CONFIG inline overrides.
  applyInlineConfig(cfg, inlineConfig, warnings);

  // Tier 1: Individual DXMT9_* environment variables.
  auto lookupNonEmpty = [&](std::string_view name) -> std::optional<std::string> {
    if (!envLookup) {
      return std::nullopt;
    }
    auto value = envLookup(name);
    if (!value || value->empty()) {
      return std::nullopt;
    }
    return value;
  };

  if (const auto val = lookupNonEmpty("DXMT9_DISABLE_VSYNC")) {
    if (*val != "0") {
      cfg.presentInterval = 0;
    }
  }
  if (const auto val = lookupNonEmpty("DXMT9_MAX_FRAME_LATENCY")) {
    applyKeyValue(cfg, "d3d9.maxFrameLatency", *val, warnings);
  }
  if (const auto val = lookupNonEmpty("DXMT9_ADAPTER_VENDOR_ID")) {
    applyKeyValue(cfg, "d3d9.customVendorId", *val, warnings);
  }
  if (const auto val = lookupNonEmpty("DXMT9_ADAPTER_DEVICE_ID")) {
    applyKeyValue(cfg, "d3d9.customDeviceId", *val, warnings);
  }
  if (const auto val = lookupNonEmpty("DXMT9_ADAPTER_NAME")) {
    applyKeyValue(cfg, "d3d9.customDeviceDesc", *val, warnings);
  }
  if (const auto val = lookupNonEmpty("DXMT9_ADAPTER_DRIVER")) {
    applyKeyValue(cfg, "d3d9.customDriver", *val, warnings);
  }
  if (const auto val = lookupNonEmpty("DXMT9_CLEAR_SHADER_CACHE")) {
    const std::optional<bool> envOverride =
        (*val != "0") ? std::optional<bool>{true} : std::nullopt;
    cfg.clearShaderCache = generated::resolveFiveTierOption<bool>(
        cfg.clearShaderCache, std::nullopt, std::nullopt, std::nullopt, std::nullopt, envOverride);
  }
  if (const auto val = lookupNonEmpty("DXMT9_BORDERLESS")) {
    applyKeyValue(cfg, "dxmt9.borderless", *val, warnings);
  }
  if (const auto val = lookupNonEmpty("DXMT9_RETINA_MODE")) {
    applyKeyValue(cfg, "dxmt9.retinaMode", *val, warnings);
  } else if (const auto wineVal = lookupNonEmpty("DXMT9_WINE_RETINA_MODE")) {
    applyKeyValue(cfg, "dxmt9.retinaMode", *wineVal, warnings);
  }
  if (const auto val = lookupNonEmpty("DXMT9_METALFX_SPATIAL")) {
    applyKeyValue(cfg, "dxmt9.metalFxSpatial", *val, warnings);
  }
  if (const auto val = lookupNonEmpty("DXMT9_METALFX_SPATIAL_FACTOR")) {
    applyKeyValue(cfg, "dxmt9.metalFxSpatialFactor", *val, warnings);
  }
  if (const auto val = lookupNonEmpty("DXMT9_HDR")) {
    applyKeyValue(cfg, "dxmt9.hdr", *val, warnings);
  }
  if (const auto val = lookupNonEmpty("DXMT9_HDR_PAPER_WHITE_NITS")) {
    applyKeyValue(cfg, "dxmt9.hdrPaperWhiteNits", *val, warnings);
  }
  if (const auto val = lookupNonEmpty("DXMT9_HDR_MAX_NITS")) {
    applyKeyValue(cfg, "dxmt9.hdrMaxNits", *val, warnings);
  }
  if (const auto val = lookupNonEmpty("DXMT9_PRESENT_CLOCK_HZ")) {
    applyKeyValue(cfg, "dxmt9.presentClockHz", *val, warnings);
  }
  if (const auto val = lookupNonEmpty("DXMT9_ASYNC_PRESENT")) {
    applyKeyValue(cfg, "dxmt9.asyncPresent", *val, warnings);
  }
  if (const auto val = lookupNonEmpty("DXMT9_LOW_LATENCY_PACER")) {
    applyKeyValue(cfg, "dxmt9.lowLatencyPacer", *val, warnings);
  }

  return cfg;
}

const RuntimeConfig& runtimeConfig() noexcept {
  std::lock_guard lock(processConfigMutex());
  return processConfigStorage();
}

void setProcessRuntimeConfig(const RuntimeConfig& cfg) noexcept {
  if (cfg.structSize != sizeof(RuntimeConfig)) {
    return;
  }
  {
    std::lock_guard lock(processConfigMutex());
    processConfigStorage() = cfg;
  }
  if (cfg.exeBasename[0] != '\0') {
    setLogExecutableBaseName(cfg.exeBasename);
  }
}

std::uint32_t computeAvailableTextureMem(std::uint32_t maxAvailableMemoryMiB,
                                         std::uint64_t usedBytes) noexcept {
  return generated::computeAvailableTextureMem(maxAvailableMemoryMiB, usedBytes);
}

bool allowsDefaultPoolVidmemAlloc(bool extended, bool isDefaultPool,
                                  std::uint32_t maxAvailableMemoryMiB, std::uint64_t usedBytes,
                                  std::uint64_t allocBytes) noexcept {
  return generated::allowsDefaultPoolVidmemAlloc(extended, isDefaultPool, maxAvailableMemoryMiB,
                                                 usedBytes, allocBytes);
}

std::optional<AspectRatio> parseAspectRatio(std::string_view spec) noexcept {
  const auto colon = spec.find(':');
  if (colon == std::string_view::npos || colon == 0 || colon + 1 >= spec.size()) {
    return std::nullopt;
  }
  const auto wStr = trimAscii(spec.substr(0, colon));
  const auto hStr = trimAscii(spec.substr(colon + 1));
  if (wStr.empty() || hStr.empty() || wStr[0] == '-' || hStr[0] == '-') {
    return std::nullopt;
  }
  char* wEnd = nullptr;
  char* hEnd = nullptr;
  const unsigned long w = std::strtoul(wStr.c_str(), &wEnd, 10);
  const unsigned long h = std::strtoul(hStr.c_str(), &hEnd, 10);
  if (!wEnd || *wEnd != '\0' || !hEnd || *hEnd != '\0' || w == 0 || h == 0) {
    return std::nullopt;
  }
  AspectRatio ratio{static_cast<std::uint32_t>(w), static_cast<std::uint32_t>(h)};
  return ratio;
}

}  // namespace dxmt9::util
