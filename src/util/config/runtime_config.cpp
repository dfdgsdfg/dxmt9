// @formal-binding: domain=configuration lean=Dxmt9Semantics.ConfigPrecedenceSemantics

#include "runtime_config.hpp"

#include "app_profiles.hpp"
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
  if (trimmed.size() >= 2 && ((trimmed.front() == '"' && trimmed.back() == '"') ||
                              (trimmed.front() == '\'' && trimmed.back() == '\''))) {
    return trimmed.substr(1, trimmed.size() - 2);
  }
  return trimmed;
}

template <typename Fn>
void forEachInlineConfigEntry(std::string_view inlineConfig, Fn&& fn) {
  if (inlineConfig.empty()) return;
  std::size_t start = 0u;
  char activeQuote = '\0';
  bool escaped = false;
  for (std::size_t i = 0u; i < inlineConfig.size(); ++i) {
    const char ch = inlineConfig[i];
    if (activeQuote != '\0') {
      if (escaped) {
        escaped = false;
      } else if (ch == '\\' && activeQuote == '"') {
        escaped = true;
      } else if (ch == activeQuote) {
        activeQuote = '\0';
      }
      continue;
    }
    if (ch == '"' || ch == '\'') {
      activeQuote = ch;
    } else if (ch == ';') {
      fn(inlineConfig.substr(start, i - start));
      start = i + 1u;
    }
  }
  fn(inlineConfig.substr(start));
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
  if (key == "dxmt9.asyncpresentdisplaysync") {
    const auto parsed = parseBoolValue(val);
    if (!parsed) {
      pushWarning(warnings, "invalid dxmt9.asyncPresentDisplaySync value '" + val + "'");
      return false;
    }
    cfg.asyncPresentDisplaySync = *parsed;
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
  if (key == "dxmt9.appprofile") {
    const std::string lower = str::toLowerAscii(val);
    if (lower.empty() || lower == "auto" || lower == "none" ||
        findAppProfileById(lower) != nullptr) {
      copyBoundedString(cfg.appProfileOverride, lower);
      return true;
    }
    pushWarning(warnings, "invalid dxmt9.appProfile value '" + val + "'");
    return false;
  }
  if (key == "d3d9.ignorelockbounds") {
    const auto parsed = parseBoolValue(val);
    if (!parsed) {
      pushWarning(warnings, "invalid d3d9.ignoreLockBounds value '" + val + "'");
      return false;
    }
    cfg.ignoreLockBounds = *parsed;
    return true;
  }
  if (key == "d3d9.drawtimeupload") {
    const auto parsed = parseBoolValue(val);
    if (!parsed) {
      pushWarning(warnings, "invalid d3d9.drawTimeUpload value '" + val + "'");
      return false;
    }
    cfg.drawTimeUpload = *parsed;
    return true;
  }
  if (key == "d3d9.aliassamesizedepth") {
    const auto parsed = parseBoolValue(val);
    if (!parsed) {
      pushWarning(warnings, "invalid d3d9.aliasSameSizeDepth value '" + val + "'");
      return false;
    }
    cfg.aliasSameSizeDepth = *parsed;
    return true;
  }
  if (key == "d3d9.queryeventimmediate") {
    const auto parsed = parseBoolValue(val);
    if (!parsed) {
      pushWarning(warnings, "invalid d3d9.queryEventImmediate value '" + val + "'");
      return false;
    }
    cfg.queryEventImmediate = *parsed;
    return true;
  }
  if (key == "d3d9.queryflushimmediate") {
    const auto parsed = parseBoolValue(val);
    if (!parsed) {
      pushWarning(warnings, "invalid d3d9.queryFlushImmediate value '" + val + "'");
      return false;
    }
    cfg.queryFlushImmediate = *parsed;
    return true;
  }
  if (key == "d3d9.maxdisplayresolutions") {
    const auto parsed = parseUnsignedAuto(val);
    if (!parsed || *parsed > 0xffffffffull ||
        !generated::isValidMaxDisplayResolutions(static_cast<std::uint32_t>(*parsed))) {
      pushWarning(warnings, "invalid d3d9.maxDisplayResolutions value '" + val + "'");
      return false;
    }
    cfg.maxDisplayResolutions = static_cast<std::uint32_t>(*parsed);
    return true;
  }
  if (key == "d3d9.floatemulation") {
    const std::string lower = str::toLowerAscii(val);
    if (lower == "auto") {
      cfg.floatEmulation = static_cast<std::uint8_t>(FloatEmulationMode::Auto);
      return true;
    }
    if (lower == "strict" || lower == "true" || lower == "1") {
      cfg.floatEmulation = static_cast<std::uint8_t>(FloatEmulationMode::Strict);
      return true;
    }
    if (lower == "false" || lower == "off" || lower == "0") {
      cfg.floatEmulation = static_cast<std::uint8_t>(FloatEmulationMode::Off);
      return true;
    }
    pushWarning(warnings, "invalid d3d9.floatEmulation value '" + val + "'");
    return false;
  }
  if (key == "d3d9.lenientclear") {
    const auto parsed = parseBoolValue(val);
    if (!parsed) {
      pushWarning(warnings, "invalid d3d9.lenientClear value '" + val + "'");
      return false;
    }
    cfg.lenientClear = *parsed;
    return true;
  }
  if (key == "d3d9.countlosableresources") {
    const auto parsed = parseBoolValue(val);
    if (!parsed) {
      pushWarning(warnings, "invalid d3d9.countLosableResources value '" + val + "'");
      return false;
    }
    cfg.countLosableResources = *parsed;
    return true;
  }
  if (key == "d3d9.devicelussonfocusloss" || key == "d3d9.devicelossonfocusloss") {
    const auto parsed = parseBoolValue(val);
    if (!parsed) {
      pushWarning(warnings, "invalid d3d9.deviceLossOnFocusLoss value '" + val + "'");
      return false;
    }
    cfg.deviceLossOnFocusLoss = *parsed;
    return true;
  }
  if (key == "d3d9.allowdiscard") {
    const auto parsed = parseBoolValue(val);
    if (!parsed) {
      pushWarning(warnings, "invalid d3d9.allowDiscard value '" + val + "'");
      return false;
    }
    cfg.allowDiscard = *parsed;
    return true;
  }
  if (key == "d3d9.allowdirectbuffermapping") {
    const auto parsed = parseBoolValue(val);
    if (!parsed) {
      pushWarning(warnings, "invalid d3d9.allowDirectBufferMapping value '" + val + "'");
      return false;
    }
    cfg.allowDirectBufferMapping = *parsed;
    return true;
  }
  if (key == "d3d9.modecountcompatibility") {
    const auto parsed = parseBoolValue(val);
    if (!parsed) {
      pushWarning(warnings, "invalid d3d9.modeCountCompatibility value '" + val + "'");
      return false;
    }
    cfg.modeCountCompatibility = *parsed;
    return true;
  }
  if (key == "d3d9.texturememory") {
    const auto parsed = parseSignedAuto(val);
    if (!parsed || *parsed < -1 || *parsed > 4095) {
      pushWarning(warnings, "invalid d3d9.textureMemory value '" + val + "'");
      return false;
    }
    cfg.textureMemoryMiB = static_cast<std::int32_t>(*parsed);
    if (*parsed >= 0) {
      cfg.maxAvailableMemoryMiB =
          generated::clampAvailableVramMiB(static_cast<std::uint32_t>(*parsed));
    }
    return true;
  }
  if (key == "d3d9.memorytracktest") {
    const auto parsed = parseBoolValue(val);
    if (!parsed) {
      pushWarning(warnings, "invalid d3d9.memoryTrackTest value '" + val + "'");
      return false;
    }
    cfg.memoryTrackTest = *parsed;
    return true;
  }
  if (key == "d3d9.disablea8rt") {
    const auto parsed = parseBoolValue(val);
    if (!parsed) {
      pushWarning(warnings, "invalid d3d9.disableA8RT value '" + val + "'");
      return false;
    }
    cfg.disableA8RT = *parsed;
    return true;
  }
  if (key == "d3d9.supportx4r4g4b4") {
    const auto parsed = parseBoolValue(val);
    if (!parsed) {
      pushWarning(warnings, "invalid d3d9.supportX4R4G4B4 value '" + val + "'");
      return false;
    }
    cfg.supportX4R4G4B4 = *parsed;
    return true;
  }
  if (key == "d3d9.cachedwriteonlybuffers") {
    const auto parsed = parseBoolValue(val);
    if (!parsed) {
      pushWarning(warnings, "invalid d3d9.cachedWriteOnlyBuffers value '" + val + "'");
      return false;
    }
    cfg.cachedWriteOnlyBuffers = *parsed;
    return true;
  }
  if (key == "d3d9.forcesamplertypespecconstants") {
    const auto parsed = parseBoolValue(val);
    if (!parsed) {
      pushWarning(warnings, "invalid d3d9.forceSamplerTypeSpecConstants value '" + val + "'");
      return false;
    }
    cfg.forceSamplerTypeSpecConstants = *parsed;
    return true;
  }
  if (key == "d3d9.extrafrontbuffer") {
    const auto parsed = parseBoolValue(val);
    if (!parsed) {
      pushWarning(warnings, "invalid d3d9.extraFrontbuffer value '" + val + "'");
      return false;
    }
    cfg.extraFrontbuffer = *parsed;
    return true;
  }

  pushWarning(warnings, "unknown config key '" + std::string(trimAscii(rawKey)) + "'");
  return false;
}

using generated::AppProfileId;

std::string extractCommandLineGameArg(std::string_view cmdLine) {
  std::size_t i = 0;
  const std::size_t n = cmdLine.size();
  while (i < n) {
    while (i < n && std::isspace(static_cast<unsigned char>(cmdLine[i])))
      ++i;
    if (i >= n) break;
    std::string token;
    if (cmdLine[i] == '"') {
      ++i;
      while (i < n && cmdLine[i] != '"')
        token.push_back(cmdLine[i++]);
      if (i < n) ++i;
    } else {
      while (i < n && !std::isspace(static_cast<unsigned char>(cmdLine[i]))) {
        token.push_back(cmdLine[i++]);
      }
    }
    const std::string lower = str::toLowerAscii(token);
    if (lower == "-game") {
      while (i < n && std::isspace(static_cast<unsigned char>(cmdLine[i])))
        ++i;
      if (i >= n) break;
      std::string mod;
      if (cmdLine[i] == '"') {
        ++i;
        while (i < n && cmdLine[i] != '"')
          mod.push_back(cmdLine[i++]);
      } else {
        while (i < n && !std::isspace(static_cast<unsigned char>(cmdLine[i]))) {
          mod.push_back(cmdLine[i++]);
        }
      }
      return str::toLowerAscii(mod);
    }
  }
  return {};
}

AppProfileId detectFromCommandLine(std::string_view cmdLine) noexcept {
  if (cmdLine.empty()) {
    return AppProfileId::None;
  }
  const std::string gameArg = extractCommandLineGameArg(cmdLine);
  if (gameArg == "csgo") {
    return AppProfileId::Csgo;
  }
  return AppProfileId::None;
}

AppProfileId detectFromDirMarkers(std::uint32_t markers, std::string_view,
                                  std::string_view) noexcept {
  if ((markers & kDirMarkerCsgoGameInfo) != 0u) {
    return AppProfileId::Csgo;
  }
  if ((markers & kDirMarkerGtaIvData) != 0u) {
    return AppProfileId::GtaIv;
  }
  return AppProfileId::None;
}

AppProfileId detectFromParentDir(std::string_view parentLower) noexcept {
  if (parentLower.empty()) {
    return AppProfileId::None;
  }
  if (parentLower.find("grand theft auto iv") != std::string_view::npos ||
      parentLower.find("gta iv") != std::string_view::npos ||
      parentLower.find("gtaiv") != std::string_view::npos) {
    return AppProfileId::GtaIv;
  }
  if (parentLower.find("counter-strike global offensive") != std::string_view::npos) {
    return AppProfileId::Csgo;
  }
  return AppProfileId::None;
}

struct DetectedProfile {
  const AppProfileEntry* entry = nullptr;
  AppProfileId id = AppProfileId::None;
  AppDetectSource source = AppDetectSource::None;
};

const AppProfileEntry* entryFromCoreId(AppProfileId id) noexcept {
  if (id == AppProfileId::None) return nullptr;
  return findAppProfileById(appProfileName(static_cast<std::uint8_t>(id)));
}

DetectedProfile detectAppProfile(const ProcessIdentity& identity,
                                 std::string_view explicitOverride) {
  const std::string overrideLower = str::toLowerAscii(trimAscii(explicitOverride));
  const bool explicitDisable = (overrideLower == "none");
  const AppProfileEntry* explicitEntry = nullptr;
  if (!explicitDisable && !overrideLower.empty() && overrideLower != "auto") {
    explicitEntry = findAppProfileById(overrideLower);
  }
  const std::string exeLower = str::toLowerAscii(identity.exeBasename);
  const std::string parentLower = str::toLowerAscii(identity.parentDirName);
  const AppProfileEntry* steamEntry = findAppProfileBySteamAppId(identity.steamAppId);
  const AppProfileEntry* exeEntry = findAppProfileByExe(exeLower, parentLower);
  const AppProfileId cmdId = detectFromCommandLine(identity.commandLine);
  const AppProfileId markerId = detectFromDirMarkers(identity.dirMarkers, exeLower, parentLower);
  const AppProfileId parentId = detectFromParentDir(parentLower);
  const auto toCoreId = [](const AppProfileEntry* entry) noexcept {
    if (!entry) return AppProfileId::None;
    const auto coreId = parseAppProfileId(entry->id);
    return coreId ? static_cast<AppProfileId>(*coreId) : AppProfileId::None;
  };
  const AppProfileId corePriorityId = dxmt9::util::generated::resolveAppProfilePriority(
      explicitDisable, toCoreId(explicitEntry), toCoreId(steamEntry), toCoreId(exeEntry), cmdId,
      markerId, parentId);
  if (explicitDisable) {
    return {nullptr, AppProfileId::None, AppDetectSource::None};
  }
  if (explicitEntry) {
    return {explicitEntry, toCoreId(explicitEntry), AppDetectSource::Explicit};
  }
  if (steamEntry) {
    return {steamEntry, toCoreId(steamEntry), AppDetectSource::SteamAppId};
  }
  if (exeEntry) {
    return {exeEntry, toCoreId(exeEntry), AppDetectSource::ExeBasename};
  }
  if (corePriorityId != AppProfileId::None) {
    const AppDetectSource source = (cmdId != AppProfileId::None)      ? AppDetectSource::CommandLine
                                   : (markerId != AppProfileId::None) ? AppDetectSource::DirMarker
                                                                      : AppDetectSource::ParentDir;
    return {entryFromCoreId(corePriorityId), corePriorityId, source};
  }
  return {nullptr, AppProfileId::None, AppDetectSource::None};
}

void applyBuiltInAppProfile(RuntimeConfig& cfg, const AppProfileEntry* entry) noexcept {
  // Built-in per-app defaults (tier 4, overridable by dxmt9.conf / DXMT9_CONFIG / env).
  if (entry && entry->apply) {
    entry->apply(cfg);
  }
}

struct IniEntry {
  std::string key;
  std::string value;
};

void parseIniDocumentRaw(std::string_view iniText, std::string_view exeLower,
                         std::vector<IniEntry>& globalEntries,
                         std::vector<std::pair<std::string, IniEntry>>& profileSectionEntries,
                         std::vector<IniEntry>& exeEntries, std::vector<std::string>* warnings) {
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
          } else if (currentSection.starts_with("profile:")) {
            const std::string profToken = trimAscii(
                std::string_view(currentSection).substr(std::string_view("profile:").size()));
            profileSectionEntries.emplace_back(profToken, std::move(entry));
          } else if (!exeLower.empty() && currentSection == exeLower) {
            exeEntries.push_back(std::move(entry));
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

std::string resolveExplicitProfileOverride(const std::vector<IniEntry>& globalEntries,
                                           const std::vector<IniEntry>& exeEntries,
                                           std::string_view inlineConfig,
                                           const EnvLookupFn& envLookup) {
  std::string result;
  auto maybeUpdate = [&](std::string_view key, std::string_view rawVal) {
    if (str::toLowerAscii(trimAscii(key)) != "dxmt9.appprofile") {
      return;
    }
    const std::string lower = str::toLowerAscii(unquoteValue(rawVal));
    if (lower.empty() || lower == "auto" || lower == "none" ||
        findAppProfileById(lower) != nullptr) {
      result = lower;
    }
  };
  for (const auto& entry : globalEntries) {
    maybeUpdate(entry.key, entry.value);
  }
  for (const auto& entry : exeEntries) {
    maybeUpdate(entry.key, entry.value);
  }
  forEachInlineConfigEntry(inlineConfig, [&](std::string_view rawItem) {
    const std::string item = trimAscii(rawItem);
    if (!item.empty()) {
      const auto eq = item.find('=');
      if (eq != std::string::npos && eq > 0) {
        maybeUpdate(std::string_view(item).substr(0, eq), std::string_view(item).substr(eq + 1));
      }
    }
  });
  if (envLookup) {
    if (const auto envVal = envLookup("DXMT9_APP_PROFILE"); envVal && !envVal->empty()) {
      maybeUpdate("dxmt9.appProfile", *envVal);
    }
  }
  return result;
}

void applyInlineConfig(RuntimeConfig& cfg, std::string_view inlineConfig,
                       std::vector<std::string>* warnings) {
  if (inlineConfig.empty()) {
    return;
  }
  std::vector<IniEntry> deferredMaxFrameRate;
  forEachInlineConfigEntry(inlineConfig, [&](std::string_view rawItem) {
    const std::string item = trimAscii(rawItem);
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
  });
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

bool regularFileExistsBestEffort(const std::filesystem::path& path) noexcept {
  if (path.empty()) {
    return false;
  }
#if defined(_WIN32)
  const DWORD attrs = GetFileAttributesW(path.c_str());
  return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0u;
#else
  std::error_code ec;
  return std::filesystem::is_regular_file(path, ec) && !ec;
#endif
}

std::string readTextFileBestEffort(const std::filesystem::path& path,
                                   std::vector<std::string>* warnings) {
  if (!regularFileExistsBestEffort(path)) {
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

std::string currentProcessCommandLine() {
#if defined(_WIN32)
  const wchar_t* cmdW = GetCommandLineW();
  if (!cmdW || cmdW[0] == L'\0') {
    return {};
  }
  const int needed = WideCharToMultiByte(CP_UTF8, 0, cmdW, -1, nullptr, 0, nullptr, nullptr);
  if (needed <= 1) {
    return {};
  }
  std::string out(static_cast<std::size_t>(needed - 1), '\0');
  WideCharToMultiByte(CP_UTF8, 0, cmdW, -1, out.data(), needed, nullptr, nullptr);
  return out;
#else
  return {};
#endif
}

std::uint32_t detectOptionalSteamAppId(const std::filesystem::path& exeDir) noexcept {
  auto parseId = [](std::string_view raw) noexcept -> std::uint32_t {
    const std::string trimmed = trimAscii(raw);
    if (trimmed.empty() || trimmed[0] == '-') {
      return 0u;
    }
    char* end = nullptr;
    const unsigned long val = std::strtoul(trimmed.c_str(), &end, 10);
    if (end == trimmed.c_str() || val == 0ul || val > 0xfffffffful) {
      return 0u;
    }
    return static_cast<std::uint32_t>(val);
  };
  if (const auto envApp = getenvOptionalString("SteamAppId"); envApp && !envApp->empty()) {
    if (const std::uint32_t id = parseId(*envApp); id != 0u) return id;
  }
  if (const auto envGame = getenvOptionalString("SteamGameId"); envGame && !envGame->empty()) {
    if (const std::uint32_t id = parseId(*envGame); id != 0u) return id;
  }
  if (!exeDir.empty()) {
    const auto appIdPath = exeDir / "steam_appid.txt";
    if (regularFileExistsBestEffort(appIdPath)) {
      std::ifstream file(appIdPath);
      if (file) {
        std::string line;
        if (std::getline(file, line)) {
          return parseId(line);
        }
      }
    }
  }
  return 0u;
}

std::uint32_t probeDirMarkers(const std::filesystem::path& exeDir) noexcept {
  if (exeDir.empty()) {
    return 0u;
  }
  auto hasFile = [&](std::string_view rel) noexcept {
    return regularFileExistsBestEffort(exeDir / rel);
  };
  std::uint32_t markers = 0u;
  if (hasFile("WTF/Config.wtf") || hasFile("Data/common.MPQ") || hasFile("Data/dbc.MPQ")) {
    markers |= kDirMarkerWowConfig;
  }
  if (hasFile("csgo/gameinfo.txt")) {
    markers |= kDirMarkerCsgoGameInfo;
  }
  if (hasFile("left4dead/gameinfo.txt") || hasFile("left4dead2/gameinfo.txt")) {
    markers |= kDirMarkerL4dGameInfo;
  }
  if (hasFile("common/data/gta.dat")) {
    markers |= kDirMarkerGtaIvData;
  }
  if (hasFile("maps/mainmenu.map")) {
    markers |= kDirMarkerHalo2Maps;
  }
  return markers;
}

RuntimeConfig& processConfigStorage() {
  static RuntimeConfig cfg = [] {
    const auto exePath = currentExecutablePath();
    const auto exeDir = exePath.empty() ? std::filesystem::path() : exePath.parent_path();
    ProcessIdentity identity{};
    identity.exeBasename = exePath.empty() ? std::string() : exePath.filename().string();
    identity.parentDirName = exeDir.empty() ? std::string() : exeDir.filename().string();
    identity.commandLine = currentProcessCommandLine();
    identity.steamAppId = detectOptionalSteamAppId(exeDir);
    identity.dirMarkers = probeDirMarkers(exeDir);

    std::vector<std::string> warnings;
    std::filesystem::path confPath;
    if (const auto explicitPath = getenvOptionalString("DXMT9_CONFIG_FILE");
        explicitPath && !explicitPath->empty()) {
      confPath = *explicitPath;
    } else if (!exeDir.empty()) {
      confPath = exeDir / "dxmt9.conf";
    }

    const std::string iniText = readTextFileBestEffort(confPath, &warnings);
    const std::string inlineCfg = getenvString("DXMT9_CONFIG");
    auto resolved = parseRuntimeConfig(
        iniText, inlineCfg, identity,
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

const char* appProfileName(std::uint8_t profileId) noexcept {
  switch (static_cast<generated::AppProfileId>(profileId)) {
    case generated::AppProfileId::GtaSa:
      return "gta-sa";
    case generated::AppProfileId::Wow:
      return "wow";
    case generated::AppProfileId::GtaIv:
      return "gta-iv";
    case generated::AppProfileId::Csgo:
      return "csgo";
    case generated::AppProfileId::Left4Dead:
      return "left4dead";
    case generated::AppProfileId::Halo2:
      return "halo2";
    case generated::AppProfileId::Oblivion:
      return "oblivion";
    case generated::AppProfileId::Fallout3:
      return "fallout3";
    case generated::AppProfileId::FalloutNv:
      return "falloutnv";
    case generated::AppProfileId::Postal2:
      return "postal2";
    case generated::AppProfileId::None:
    default:
      return "none";
  }
}

const char* appDetectSourceName(std::uint8_t source) noexcept {
  switch (static_cast<AppDetectSource>(source)) {
    case AppDetectSource::Explicit:
      return "explicit";
    case AppDetectSource::SteamAppId:
      return "steam";
    case AppDetectSource::ExeBasename:
      return "exe";
    case AppDetectSource::CommandLine:
      return "cmdline";
    case AppDetectSource::DirMarker:
      return "marker";
    case AppDetectSource::ParentDir:
      return "parent";
    case AppDetectSource::None:
    default:
      return "none";
  }
}

std::optional<std::uint8_t> parseAppProfileId(std::string_view name) noexcept {
  const std::string lower = str::toLowerAscii(trimAscii(name));
  if (lower == "gta-sa" || lower == "gta_sa" || lower == "gtasa") {
    return static_cast<std::uint8_t>(generated::AppProfileId::GtaSa);
  }
  if (lower == "wow" || lower == "worldofwarcraft" || lower == "world-of-warcraft") {
    return static_cast<std::uint8_t>(generated::AppProfileId::Wow);
  }
  if (lower == "gta-iv" || lower == "gta_iv" || lower == "gta4" || lower == "gtaiv") {
    return static_cast<std::uint8_t>(generated::AppProfileId::GtaIv);
  }
  if (lower == "csgo" || lower == "cs-go") {
    return static_cast<std::uint8_t>(generated::AppProfileId::Csgo);
  }
  if (lower == "left4dead" || lower == "left4dead2" || lower == "l4d" || lower == "l4d2") {
    return static_cast<std::uint8_t>(generated::AppProfileId::Left4Dead);
  }
  if (lower == "halo2" || lower == "halo-2") {
    return static_cast<std::uint8_t>(generated::AppProfileId::Halo2);
  }
  if (lower == "oblivion") {
    return static_cast<std::uint8_t>(generated::AppProfileId::Oblivion);
  }
  if (lower == "fallout3" || lower == "fo3") {
    return static_cast<std::uint8_t>(generated::AppProfileId::Fallout3);
  }
  if (lower == "falloutnv" || lower == "fnv") {
    return static_cast<std::uint8_t>(generated::AppProfileId::FalloutNv);
  }
  if (lower == "postal2") {
    return static_cast<std::uint8_t>(generated::AppProfileId::Postal2);
  }
  return std::nullopt;
}

RuntimeConfig parseRuntimeConfig(std::string_view iniText, std::string_view inlineConfig,
                                 const ProcessIdentity& identity, const EnvLookupFn& envLookup,
                                 std::vector<std::string>* warnings) {
  RuntimeConfig cfg{};
  cfg.structSize = sizeof(RuntimeConfig);
  copyBoundedString(cfg.exeBasename, identity.exeBasename);

  // Parse INI once to allow pre-scanning explicit dxmt9.appProfile override
  // before applying Tier 4 built-in defaults and [profile:<id>] sections.
  const std::string exeLower = str::toLowerAscii(identity.exeBasename);
  std::vector<IniEntry> globalEntries;
  std::vector<std::pair<std::string, IniEntry>> profileSectionEntries;
  std::vector<IniEntry> exeEntries;
  if (!iniText.empty()) {
    parseIniDocumentRaw(iniText, exeLower, globalEntries, profileSectionEntries, exeEntries,
                        warnings);
  }

  const std::string explicitOverride =
      resolveExplicitProfileOverride(globalEntries, exeEntries, inlineConfig, envLookup);
  const DetectedProfile detected = detectAppProfile(identity, explicitOverride);
  cfg.detectedAppProfile = static_cast<std::uint8_t>(detected.id);
  cfg.appDetectSource = static_cast<std::uint8_t>(detected.source);
  copyBoundedString(cfg.detectedAppProfileName, detected.entry ? detected.entry->id : "none");
  if (!explicitOverride.empty()) {
    copyBoundedString(cfg.appProfileOverride, explicitOverride);
  }

  // Tier 4: built-in per-app compatibility defaults.
  applyBuiltInAppProfile(cfg, detected.entry);

  // Tier 3: dxmt9.conf global keys, matching [profile:<id>], then [exeBasename].
  applyOrderedEntries(cfg, globalEntries, warnings);
  if (detected.entry != nullptr) {
    std::vector<IniEntry> matchedProfileEntries;
    for (const auto& [sectionToken, entry] : profileSectionEntries) {
      const AppProfileEntry* secEntry = findAppProfileById(sectionToken);
      if (secEntry != nullptr && std::strcmp(secEntry->id, detected.entry->id) == 0) {
        matchedProfileEntries.push_back(entry);
      }
    }
    applyOrderedEntries(cfg, matchedProfileEntries, warnings);
  }
  applyOrderedEntries(cfg, exeEntries, warnings);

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
  if (const auto val = lookupNonEmpty("DXMT9_ASYNC_PRESENT_DISPLAY_SYNC")) {
    applyKeyValue(cfg, "dxmt9.asyncPresentDisplaySync", *val, warnings);
  }
  if (const auto val = lookupNonEmpty("DXMT9_LOW_LATENCY_PACER")) {
    applyKeyValue(cfg, "dxmt9.lowLatencyPacer", *val, warnings);
  }
  if (const auto val = lookupNonEmpty("DXMT9_APP_PROFILE")) {
    applyKeyValue(cfg, "dxmt9.appProfile", *val, warnings);
  }
  if (const auto val = lookupNonEmpty("DXMT9_IGNORE_LOCK_BOUNDS")) {
    applyKeyValue(cfg, "d3d9.ignoreLockBounds", *val, warnings);
  }
  if (const auto val = lookupNonEmpty("DXMT9_DRAW_TIME_UPLOAD")) {
    applyKeyValue(cfg, "d3d9.drawTimeUpload", *val, warnings);
  }
  if (const auto val = lookupNonEmpty("DXMT9_ALIAS_SAME_SIZE_DEPTH")) {
    applyKeyValue(cfg, "d3d9.aliasSameSizeDepth", *val, warnings);
  }
  if (const auto val = lookupNonEmpty("DXMT9_QUERY_EVENT_IMMEDIATE")) {
    applyKeyValue(cfg, "d3d9.queryEventImmediate", *val, warnings);
  }
  if (const auto val = lookupNonEmpty("DXMT9_QUERY_FLUSH_IMMEDIATE")) {
    applyKeyValue(cfg, "d3d9.queryFlushImmediate", *val, warnings);
  }
  if (const auto val = lookupNonEmpty("DXMT9_MAX_DISPLAY_RESOLUTIONS")) {
    applyKeyValue(cfg, "d3d9.maxDisplayResolutions", *val, warnings);
  }
  if (const auto val = lookupNonEmpty("DXMT9_FLOAT_EMULATION")) {
    applyKeyValue(cfg, "d3d9.floatEmulation", *val, warnings);
  }
  if (const auto val = lookupNonEmpty("DXMT9_LENIENT_CLEAR")) {
    applyKeyValue(cfg, "d3d9.lenientClear", *val, warnings);
  }
  if (const auto val = lookupNonEmpty("DXMT9_COUNT_LOSABLE_RESOURCES")) {
    applyKeyValue(cfg, "d3d9.countLosableResources", *val, warnings);
  }
  if (const auto val = lookupNonEmpty("DXMT9_DEVICE_LOSS_ON_FOCUS_LOSS")) {
    applyKeyValue(cfg, "d3d9.deviceLossOnFocusLoss", *val, warnings);
  }
  if (const auto val = lookupNonEmpty("DXMT9_ALLOW_DISCARD")) {
    applyKeyValue(cfg, "d3d9.allowDiscard", *val, warnings);
  }
  if (const auto val = lookupNonEmpty("DXMT9_ALLOW_DIRECT_BUFFER_MAPPING")) {
    applyKeyValue(cfg, "d3d9.allowDirectBufferMapping", *val, warnings);
  }
  if (const auto val = lookupNonEmpty("DXMT9_MODE_COUNT_COMPATIBILITY")) {
    applyKeyValue(cfg, "d3d9.modeCountCompatibility", *val, warnings);
  }
  if (const auto val = lookupNonEmpty("DXMT9_TEXTURE_MEMORY")) {
    applyKeyValue(cfg, "d3d9.textureMemory", *val, warnings);
  }
  if (const auto val = lookupNonEmpty("DXMT9_MEMORY_TRACK_TEST")) {
    applyKeyValue(cfg, "d3d9.memoryTrackTest", *val, warnings);
  }
  if (const auto val = lookupNonEmpty("DXMT9_EXTRA_FRONTBUFFER")) {
    applyKeyValue(cfg, "d3d9.extraFrontbuffer", *val, warnings);
  }

  return cfg;
}

RuntimeConfig parseRuntimeConfig(std::string_view iniText, std::string_view inlineConfig,
                                 std::string_view exeBasename, const EnvLookupFn& envLookup,
                                 std::vector<std::string>* warnings) {
  ProcessIdentity identity{};
  identity.exeBasename = std::string(exeBasename);
  return parseRuntimeConfig(iniText, inlineConfig, identity, envLookup, warnings);
}

const RuntimeConfig& runtimeConfig() noexcept {
  std::lock_guard lock(processConfigMutex());
  return processConfigStorage();
}

std::optional<std::string> lookupAuxiliaryConfigValue(std::string_view key,
                                                      std::string_view exeBasename) {
  const std::string keyLower = str::toLowerAscii(std::string(key));
  std::optional<std::string> result;
  const auto exePath = currentExecutablePath();
  const auto exeDir = exePath.empty() ? std::filesystem::path() : exePath.parent_path();
  std::string resolvedExe = exeBasename.empty()
                                ? (exePath.empty() ? std::string() : exePath.filename().string())
                                : std::string(exeBasename);
  const std::string exeLower = str::toLowerAscii(resolvedExe);

  std::filesystem::path confPath;
  if (const auto explicitPath = getenvOptionalString("DXMT9_CONFIG_FILE");
      explicitPath && !explicitPath->empty()) {
    confPath = *explicitPath;
  } else if (!exeDir.empty()) {
    confPath = exeDir / "dxmt9.conf";
  }
  const std::string iniText = readTextFileBestEffort(confPath, nullptr);
  if (!iniText.empty()) {
    std::vector<IniEntry> globalEntries;
    std::vector<std::pair<std::string, IniEntry>> profileSectionEntries;
    std::vector<IniEntry> exeEntries;
    parseIniDocumentRaw(iniText, exeLower, globalEntries, profileSectionEntries, exeEntries,
                        nullptr);
    for (const auto& entry : globalEntries) {
      if (str::toLowerAscii(entry.key) == keyLower) result = unquoteValue(entry.value);
    }
    for (const auto& entry : exeEntries) {
      if (str::toLowerAscii(entry.key) == keyLower) result = unquoteValue(entry.value);
    }
  }
  const std::string inlineCfg = getenvString("DXMT9_CONFIG");
  forEachInlineConfigEntry(inlineCfg, [&](std::string_view rawItem) {
    const std::string item = trimAscii(rawItem);
    if (!item.empty()) {
      const std::size_t eq = item.find('=');
      if (eq != std::string::npos) {
        const std::string k = str::toLowerAscii(trimAscii(item.substr(0u, eq)));
        if (k == keyLower) {
          result = unquoteValue(item.substr(eq + 1u));
        }
      }
    }
  });
  return result;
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
