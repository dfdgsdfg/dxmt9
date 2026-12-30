// @formal-binding: domain=present lean=Dxmt9Semantics.TexturePolicyPresentSemantics
#import <Foundation/Foundation.h>
#import <objc/message.h>
#import <objc/runtime.h>

#include "dxmt9/thread_safety.hpp"
#include "present/hud/dxmt9_hud.hpp"
#include "metal_base/dxmt9_metal_direct.hpp"
#include "metal_base/generated/dxmt9_pipeline_policy_tables.generated.hpp"
#include "config/config.hpp"
#include "perf/dxmt9_perf_counters.hpp"
#include "tracing/dxmt9_trace_triggers.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <mutex>
#include <string>
#include <vector>

namespace dxmt9 {

namespace {

constexpr const char* kAnchorDefaultGraph = "com.apple.hud-graph.default";
constexpr const char* kMetricStatus = "com.dxmt9.status";
constexpr const char* kMetricPresent = "com.dxmt9.present";
constexpr const char* kMetricOptions = "com.dxmt9.options";
constexpr const char* kMetricActualFps = "com.dxmt9.actual_fps";
constexpr const char* kMetricDrawPass = "com.dxmt9.draw_pass";
constexpr const char* kMetricGpuWait = "com.dxmt9.gpu_wait";
constexpr const char* kMetricTrace = "com.dxmt9.trace";
constexpr const char* kLabelMetrics = "com.dxmt9.metrics";
constexpr std::uint32_t kHudColorWhite = 0xFFFFFFFFu;
constexpr std::uint32_t kHudVisualTypeLabel = 1u;

std::uint64_t steadyNowNs() noexcept {
  return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                        std::chrono::steady_clock::now().time_since_epoch())
                                        .count());
}

NSString* nsStringUtf8(const char* text) {
  return [NSString stringWithUTF8String:text ? text : ""];
}

struct HudSpi {
  bool valid = false;
  bool hasModernMetrics = false;
  bool hasLegacyLabels = false;
  Class cls = Nil;
  SEL selInstance = nullptr;
  SEL selAddMetric = nullptr;
  SEL selUpdateLabelMetric = nullptr;
  SEL selRemoveMetric = nullptr;
  SEL selAddLabel = nullptr;
  SEL selUpdateLabel = nullptr;
  SEL selRemove = nullptr;
};

const HudSpi& resolveHudSpi() noexcept {
  static const HudSpi spi = [] {
    HudSpi s{};
    s.cls = objc_lookUpClass("_CADeveloperHUDProperties");
    if (!s.cls) {
      return s;
    }
    s.selInstance = sel_registerName("instance");
    if (!class_respondsToSelector(object_getClass((id)s.cls), s.selInstance)) {
      return s;
    }
    s.selAddMetric =
        sel_registerName("addMetric:name:unit:nameColor:valueColor:visualType:options:");
    s.selUpdateLabelMetric = sel_registerName("updateLabelMetric:label:");
    s.selRemoveMetric = sel_registerName("removeMetric:");
    s.hasModernMetrics = class_respondsToSelector(s.cls, s.selAddMetric) &&
                         class_respondsToSelector(s.cls, s.selUpdateLabelMetric) &&
                         class_respondsToSelector(s.cls, s.selRemoveMetric);

    s.selAddLabel = sel_registerName("addLabel:after:");
    s.selUpdateLabel = sel_registerName("updateLabel:value:");
    s.selRemove = sel_registerName("remove:");
    s.hasLegacyLabels = class_respondsToSelector(s.cls, s.selAddLabel) &&
                        class_respondsToSelector(s.cls, s.selUpdateLabel) &&
                        class_respondsToSelector(s.cls, s.selRemove);
    s.valid = s.hasModernMetrics || s.hasLegacyLabels;
    return s;
  }();
  return spi;
}

id hudPropertiesInstance() noexcept {
  const HudSpi& spi = resolveHudSpi();
  if (!spi.valid) {
    return nil;
  }
  return ((id (*)(Class, SEL))objc_msgSend)(spi.cls, spi.selInstance);
}

std::mutex gHudSpiMutex;
std::uint32_t gHudActiveOwners DXMT9_GUARDED_BY(gHudSpiMutex) = 0u;
std::uint32_t gHudFullDetailOwners DXMT9_GUARDED_BY(gHudSpiMutex) = 0u;
std::uint32_t gHudTraceMetricOwners DXMT9_GUARDED_BY(gHudSpiMutex) = 0u;

void hudAddModernLabelMetric(id props, const char* identifier, const char* name) noexcept
    DXMT9_REQUIRES(gHudSpiMutex) {
  const HudSpi& spi = resolveHudSpi();
  if (!spi.hasModernMetrics || !props) {
    return;
  }
  (void)((BOOL (*)(id, SEL, NSString*, NSString*, NSString*, std::uint32_t, std::uint32_t,
                   std::uint32_t, std::uint64_t))objc_msgSend)(
      props, spi.selAddMetric, nsStringUtf8(identifier), nsStringUtf8(name), @"", kHudColorWhite,
      kHudColorWhite, kHudVisualTypeLabel, 0ull);
}

void hudUpdateModernLabelMetric(id props, const char* identifier, const char* value) noexcept
    DXMT9_REQUIRES(gHudSpiMutex) {
  const HudSpi& spi = resolveHudSpi();
  if (!spi.hasModernMetrics || !props) {
    return;
  }
  ((void (*)(id, SEL, NSString*, NSString*))objc_msgSend)(
      props, spi.selUpdateLabelMetric, nsStringUtf8(identifier), nsStringUtf8(value));
}

void hudRemoveModernMetric(id props, const char* identifier) noexcept DXMT9_REQUIRES(gHudSpiMutex) {
  const HudSpi& spi = resolveHudSpi();
  if (!spi.hasModernMetrics || !props) {
    return;
  }
  ((void (*)(id, SEL, NSString*))objc_msgSend)(props, spi.selRemoveMetric,
                                               nsStringUtf8(identifier));
}

void hudAddLabel(id props, const char* label, const char* after) noexcept
    DXMT9_REQUIRES(gHudSpiMutex) {
  const HudSpi& spi = resolveHudSpi();
  if (!spi.hasLegacyLabels || !props) {
    return;
  }
  (void)((BOOL (*)(id, SEL, NSString*, NSString*))objc_msgSend)(
      props, spi.selAddLabel, nsStringUtf8(label), nsStringUtf8(after));
}

void hudUpdateLabel(id props, const char* label, const char* value) noexcept
    DXMT9_REQUIRES(gHudSpiMutex) {
  const HudSpi& spi = resolveHudSpi();
  if (!spi.hasLegacyLabels || !props) {
    return;
  }
  ((void (*)(id, SEL, NSString*, NSString*))objc_msgSend)(props, spi.selUpdateLabel,
                                                          nsStringUtf8(label), nsStringUtf8(value));
}

void hudRemoveLabel(id props, const char* label) noexcept DXMT9_REQUIRES(gHudSpiMutex) {
  const HudSpi& spi = resolveHudSpi();
  if (!spi.hasLegacyLabels || !props) {
    return;
  }
  ((void (*)(id, SEL, NSString*))objc_msgSend)(props, spi.selRemove, nsStringUtf8(label));
}

std::uint64_t saturatingDelta(std::uint64_t curr, std::uint64_t prev) noexcept {
  return pipeline::generated::hudSaturatingDelta(curr, prev);
}

bool eqIgnoreCaseAscii(const char* a, const char* b) noexcept {
  while (*a && *b) {
    char ca = *a++;
    char cb = *b++;
    if (ca >= 'A' && ca <= 'Z') {
      ca = static_cast<char>(ca - 'A' + 'a');
    }
    if (cb >= 'A' && cb <= 'Z') {
      cb = static_cast<char>(cb - 'A' + 'a');
    }
    if (ca != cb) {
      return false;
    }
  }
  return *a == '\0' && *b == '\0';
}

}  // namespace

bool resolveHudPassLoweringTbdr(const char* env) noexcept {
  if (!env || env[0] == '\0') {
    return true;
  }
  if (eqIgnoreCaseAscii(env, "conservative") || eqIgnoreCaseAscii(env, "0") ||
      eqIgnoreCaseAscii(env, "off") || eqIgnoreCaseAscii(env, "imr")) {
    return false;
  }
  return true;
}

std::string formatHudHeader(std::string_view version, bool airBackend, bool metalFxActive,
                            bool hdrActive) {
  std::string out = "dxmt9 ";
  out += version.empty() ? std::string_view("0.1.0") : version;
  out += airBackend ? " (Metal4/AIR" : " (Metal4/MSL";
  if (metalFxActive) {
    out += " | MetalFX";
  }
  if (hdrActive) {
    out += " | HDR";
  }
  out += ")";
  return out;
}

std::string formatHudStatusName(bool airBackend, bool metalFxActive, bool hdrActive) {
  std::string out = airBackend ? "dxmt9 Metal4/AIR" : "dxmt9 Metal4/MSL";
  if (metalFxActive) {
    out += " | MetalFX";
  }
  if (hdrActive) {
    out += " | HDR";
  }
  return out;
}

std::string formatHudVersionValue(std::string_view version) {
  if (version.empty()) {
    return "0.1.0";
  }
  if (version.size() > 16u) {
    const std::size_t firstDash = version.find('-');
    if (firstDash != std::string_view::npos) {
      const std::size_t secondDash = version.find('-', firstDash + 1u);
      if (secondDash != std::string_view::npos) {
        return std::string(version.substr(0u, secondDash));
      }
    }
  }
  return std::string(version);
}

std::string formatHudPresentModeValue(const HudPresentSnapshot& snapshot) {
  const auto appendPacer = [&](std::string& out) {
    if (snapshot.lowLatencyPacer == util::LowLatencyPacerMode::VsyncJit) {
      out += "+JIT";
    } else if (snapshot.lowLatencyPacer == util::LowLatencyPacerMode::Ema) {
      out += "+EMA";
    }
  };

  std::string out;
  switch (snapshot.kind) {
    case HudPresentKind::AsyncDisplaySync:
      out = "Async+DSync";
      if (snapshot.targetHz > 0u) {
        out += " ";
        out += std::to_string(snapshot.targetHz);
        out += "Hz";
      }
      return out;
    case HudPresentKind::AsyncUnsynced:
      return "Async Unsynced";
    case HudPresentKind::Clock:
      out = "Clock";
      if (snapshot.targetHz > 0u) {
        out += " ";
        out += std::to_string(snapshot.targetHz);
        out += "Hz";
      }
      return out;
    case HudPresentKind::VSync:
      out = "VSync";
      appendPacer(out);
      if (snapshot.maxFrameRate > 0u) {
        out += " Cap";
        out += std::to_string(snapshot.maxFrameRate);
      }
      if (snapshot.preAcquire) {
        out += "+Pre";
      }
      return out;
    case HudPresentKind::MetalCap:
      if (snapshot.maxFrameRate > 0u) {
        out = "Cap ";
        out += std::to_string(snapshot.maxFrameRate);
      } else {
        out = "VSync Paced";
      }
      appendPacer(out);
      if (snapshot.preAcquire) {
        out += "+Pre";
      }
      return out;
    case HudPresentKind::CpuCap:
      if (snapshot.maxFrameRate > 0u) {
        out = "Cap ";
        out += std::to_string(snapshot.maxFrameRate);
        out += " (CPU)";
      } else {
        out = "CPU Cap";
      }
      if (snapshot.lowLatencyPacer == util::LowLatencyPacerMode::Ema) {
        out += "+EMA";
      }
      return out;
    case HudPresentKind::Sync:
    default:
      out = "Sync";
      if (snapshot.lowLatencyPacer == util::LowLatencyPacerMode::Ema) {
        out += "+EMA";
      }
      if (snapshot.preAcquire) {
        out += snapshot.lowLatencyPacer == util::LowLatencyPacerMode::Ema ? "+Pre" : "+PreAcq";
      }
      return out;
  }
}

std::string formatHudOptionsValue(const HudRuntimeOptions& options, std::size_t maxChars) {
  std::vector<std::string> tokens;
  tokens.reserve(14u);

  if (options.validationActive) {
    tokens.emplace_back("VAL");
  }
  tokens.emplace_back(options.tbdrLowering ? "TBDR" : "Cons");
  if (options.hdrActive) {
    tokens.emplace_back("HDR");
  }
  if (options.metalFxActive) {
    const float rawFactor = std::isfinite(options.metalFxFactor) ? options.metalFxFactor : 2.0f;
    const float clamped = std::clamp(rawFactor, 1.0f, 4.0f);
    const int tenths = static_cast<int>(std::lround(clamped * 10.0f));
    if (tenths % 10 == 0) {
      tokens.push_back("FX" + std::to_string(tenths / 10) + "x");
    } else {
      tokens.push_back("FX" + std::to_string(tenths / 10) + "." + std::to_string(tenths % 10) +
                       "x");
    }
  }
  if (options.samplerAnisotropy >= 0) {
    const std::int32_t level =
        std::clamp(options.samplerAnisotropy == 0 ? 1 : options.samplerAnisotropy, 1, 16);
    tokens.push_back("AF" + std::to_string(level));
  }
  if (std::isfinite(options.samplerLodBias) && std::fabs(options.samplerLodBias) >= 0.05f) {
    char buf[32]{};
    std::snprintf(buf, sizeof(buf), "LOD%+.1f", static_cast<double>(options.samplerLodBias));
    tokens.emplace_back(buf);
  }
  if (options.clampNegativeLodBias) {
    tokens.emplace_back("LOD>=0");
  }
  if (options.shaderModel < 3u) {
    tokens.push_back("SM" + std::to_string(options.shaderModel));
  }
  if (options.floatEmulation == util::FloatEmulationMode::Strict) {
    tokens.emplace_back("FP:Strict");
  } else if (options.floatEmulation == util::FloatEmulationMode::Off) {
    tokens.emplace_back("FP:Off");
  }
  if (options.prewarm == HudPrewarmKind::Disabled) {
    tokens.emplace_back("Cache:Off");
  } else if (options.prewarm == HudPrewarmKind::Lazy) {
    tokens.emplace_back("Cache:Lazy");
  }
  if (!options.appProfile.empty()) {
    tokens.push_back("@" + options.appProfile);
  }
  if (options.aliasSameSizeDepth) {
    tokens.emplace_back("DAlias");
  }
  if (options.drawTimeUpload) {
    tokens.emplace_back("DTUp");
  }
  if (options.lenientClear) {
    tokens.emplace_back("LenClr");
  }
  if (!options.allowDiscard) {
    tokens.emplace_back("NoDisc");
  }
  if (!options.allowDirectBufferMapping) {
    tokens.emplace_back("NoUMA");
  }
  if (!options.framebufferOnly) {
    tokens.emplace_back("NoFBO");
  }

  std::string out = tokens[0];
  std::size_t included = 1u;
  for (std::size_t i = 1u; i < tokens.size(); ++i) {
    const std::size_t rem = tokens.size() - (i + 1u);
    const std::string suffix = rem > 0u ? (" +" + std::to_string(rem)) : std::string{};
    if (out.size() + 3u + tokens[i].size() + suffix.size() <= maxChars) {
      out += " | ";
      out += tokens[i];
      ++included;
    } else {
      break;
    }
  }
  if (included < tokens.size()) {
    const std::string more = " +" + std::to_string(tokens.size() - included);
    if (out.size() + more.size() <= maxChars) {
      out += more;
    }
  } else if (options.prewarm == HudPrewarmKind::Full && out.size() + 13u <= maxChars) {
    out += " | Cache:Full";
  }
  return out;
}

std::string formatHudActualFps(std::uint64_t centiFps) {
  char buf[32]{};
  std::snprintf(buf, sizeof(buf), "%llu.%02llu", static_cast<unsigned long long>(centiFps / 100ull),
                static_cast<unsigned long long>(centiFps % 100ull));
  return std::string(buf);
}

std::string formatHudDrawPassValue(const HudFrameMetrics& metrics) {
  const std::uint64_t divisor = pipeline::generated::hudAvgDivisor(metrics.frames);
  const std::uint64_t avgDraws = metrics.drawCalls / divisor;
  const std::uint64_t avgPasses = metrics.renderPasses / divisor;
  const std::uint64_t avgCbs = metrics.commandBuffers / divisor;
  char buf[96]{};
  std::snprintf(buf, sizeof(buf), "%llu / %llu / %llu", static_cast<unsigned long long>(avgDraws),
                static_cast<unsigned long long>(avgPasses),
                static_cast<unsigned long long>(avgCbs));
  return std::string(buf);
}

std::string formatHudGpuWaitValue(const HudFrameMetrics& metrics) {
  const std::uint64_t divisor = pipeline::generated::hudAvgDivisor(metrics.frames);
  const double avgGpuMs =
      metrics.gpuSamples > 0
          ? (static_cast<double>(metrics.gpuTimeNs) / static_cast<double>(metrics.gpuSamples)) /
                1.0e6
          : 0.0;
  const double avgWaitMs =
      (static_cast<double>(metrics.presentWaitNs) / static_cast<double>(divisor)) / 1.0e6;
  char buf[96]{};
  std::snprintf(buf, sizeof(buf), "%.1fms / %.1fms", avgGpuMs, avgWaitMs);
  return std::string(buf);
}

std::string formatHudMetricsLine(const HudFrameMetrics& metrics) {
  const std::uint64_t divisor = pipeline::generated::hudAvgDivisor(metrics.frames);
  const std::uint64_t avgDraws = metrics.drawCalls / divisor;
  const std::uint64_t avgPasses = metrics.renderPasses / divisor;
  const std::uint64_t avgCbs = metrics.commandBuffers / divisor;
  const double avgGpuMs =
      metrics.gpuSamples > 0
          ? (static_cast<double>(metrics.gpuTimeNs) / static_cast<double>(metrics.gpuSamples)) /
                1.0e6
          : 0.0;
  const double avgWaitMs =
      (static_cast<double>(metrics.presentWaitNs) / static_cast<double>(divisor)) / 1.0e6;
  char buf[192]{};
  std::snprintf(
      buf, sizeof(buf), "Draws: %llu | Passes: %llu | CB: %llu | GPU: %.1fms | Wait: %.1fms",
      static_cast<unsigned long long>(avgDraws), static_cast<unsigned long long>(avgPasses),
      static_cast<unsigned long long>(avgCbs), avgGpuMs, avgWaitMs);
  return std::string(buf);
}

bool shouldRefreshHud(std::uint64_t nowNs, std::uint64_t lastRefreshNs,
                      std::uint64_t minIntervalNs) noexcept {
  return pipeline::generated::shouldRefreshHudNs(nowNs, lastRefreshNs, minIntervalNs);
}

HudOverlay::~HudOverlay() {
  shutdown();
}

void HudOverlay::initialize(bool hudEnabled, util::HudDetailMode detail, std::string_view version,
                            const HudRuntimeOptions& options,
                            const HudPresentSnapshot& initialPresent) noexcept {
  shutdown();
  if (!pipeline::generated::hudShouldActivate(hudEnabled, util::getenvFlag("MTL_HUD_ENABLED"))) {
    return;
  }
  @autoreleasepool {
    std::lock_guard<std::mutex> lock(gHudSpiMutex);
    const HudSpi& spi = resolveHudSpi();
    id props = hudPropertiesInstance();
    if (!props) {
      return;
    }
    hudProps_ = metal_direct::retainObjC<metal_base::ObjcObjectTag>(props);
    detail_ = detail;
    options_ = options;
    lastPresent_ = initialPresent;
    statusValue_ = spi.hasModernMetrics
                       ? formatHudVersionValue(version)
                       : formatHudHeader(version, options_.airBackend, options_.metalFxActive,
                                         options_.hdrActive);
    presentValue_ = formatHudPresentModeValue(lastPresent_);
    optionsValue_ = formatHudOptionsValue(options_);
    if (gHudActiveOwners == 0u) {
      if (spi.hasModernMetrics) {
        const std::string statusName = formatHudStatusName(options_.airBackend, false, false);
        hudAddModernLabelMetric(props, kMetricStatus, statusName.c_str());
        hudUpdateModernLabelMetric(props, kMetricStatus, statusValue_.c_str());
        hudAddModernLabelMetric(props, kMetricPresent, "Present");
        hudUpdateModernLabelMetric(props, kMetricPresent, presentValue_.c_str());
        hudAddModernLabelMetric(props, kMetricOptions, "Options");
        hudUpdateModernLabelMetric(props, kMetricOptions, optionsValue_.c_str());
        hudAddModernLabelMetric(props, kMetricActualFps, "Actual FPS");
        hudUpdateModernLabelMetric(props, kMetricActualFps, "0.00");
      } else {
        hudAddLabel(props, kMetricStatus, kAnchorDefaultGraph);
        hudUpdateLabel(props, kMetricStatus, statusValue_.c_str());
        hudAddLabel(props, kMetricPresent, kMetricStatus);
        hudUpdateLabel(props, kMetricPresent, ("Present: " + presentValue_).c_str());
        hudAddLabel(props, kMetricOptions, kMetricPresent);
        hudUpdateLabel(props, kMetricOptions, ("Options: " + optionsValue_).c_str());
        hudAddLabel(props, kMetricActualFps, kMetricOptions);
        hudUpdateLabel(props, kMetricActualFps, "Actual FPS: 0.00");
      }
    }
    ++gHudActiveOwners;
    if (detail_ == util::HudDetailMode::Full) {
      if (gHudFullDetailOwners == 0u) {
        perf::setHudMetricsEnabled(true);
        if (spi.hasModernMetrics) {
          hudAddModernLabelMetric(props, kMetricDrawPass, "Draws / Passes / CB");
          hudUpdateModernLabelMetric(props, kMetricDrawPass, "0 / 0 / 0");
          hudAddModernLabelMetric(props, kMetricGpuWait, "GPU / Present Wait");
          hudUpdateModernLabelMetric(props, kMetricGpuWait, "0.0ms / 0.0ms");
        } else {
          hudAddLabel(props, kLabelMetrics, kMetricActualFps);
          hudUpdateLabel(props, kLabelMetrics,
                         "Draws: 0 | Passes: 0 | CB: 0 | GPU: 0.0ms | Wait: 0.0ms");
        }
      }
      ++gHudFullDetailOwners;
      lastSnapshot_ = perf::snapshot();
    }
    lastRefreshNs_ = steadyNowNs();
    framesSinceRefresh_ = 0u;
    hasPresentedFrame_ = false;
    active_ = true;
  }
}

void HudOverlay::initialize(bool hudEnabled, util::HudDetailMode detail, std::string_view version,
                            bool airBackend, bool metalFxActive, bool hdrActive) noexcept {
  HudRuntimeOptions opts{};
  opts.airBackend = airBackend;
  opts.metalFxActive = metalFxActive;
  opts.hdrActive = hdrActive;
  initialize(hudEnabled, detail, version, opts, HudPresentSnapshot{});
}

void HudOverlay::tickPresent() noexcept {
  tickPresent(lastPresent_);
}

void HudOverlay::tickPresent(const HudPresentSnapshot& presentState) noexcept {
  if (!active_) {
    return;
  }
  lastPresent_ = presentState;
  options_.hdrActive = presentState.hdrActive;
  options_.metalFxActive = presentState.metalFxActive;
  const std::uint64_t nowNs = steadyNowNs();
  if (!hasPresentedFrame_) {
    hasPresentedFrame_ = true;
    lastRefreshNs_ = nowNs;
    framesSinceRefresh_ = 0u;
    if (detail_ == util::HudDetailMode::Full) {
      lastSnapshot_ = perf::snapshot();
    }
    return;
  }
  ++framesSinceRefresh_;
  if (!shouldRefreshHud(nowNs, lastRefreshNs_)) {
    return;
  }
  @autoreleasepool {
    std::lock_guard<std::mutex> lock(gHudSpiMutex);
    const HudSpi& spi = resolveHudSpi();
    id props = metal_direct::objcGet<id>(hudProps_);
    if (!props) {
      return;
    }
    const std::uint64_t elapsedNs = saturatingDelta(nowNs, lastRefreshNs_);
    const std::uint64_t centiFps =
        pipeline::generated::hudActualFpsCenti(framesSinceRefresh_, elapsedNs);
    const std::string fpsStr = formatHudActualFps(centiFps);
    presentValue_ = formatHudPresentModeValue(lastPresent_);
    optionsValue_ = formatHudOptionsValue(options_);
    framesSinceRefresh_ = 0u;
    lastRefreshNs_ = nowNs;
    if (!statusValue_.empty()) {
      if (spi.hasModernMetrics) {
        hudUpdateModernLabelMetric(props, kMetricStatus, statusValue_.c_str());
      } else {
        hudUpdateLabel(props, kMetricStatus, statusValue_.c_str());
      }
    }
    if (spi.hasModernMetrics) {
      hudUpdateModernLabelMetric(props, kMetricPresent, presentValue_.c_str());
      hudUpdateModernLabelMetric(props, kMetricOptions, optionsValue_.c_str());
      hudUpdateModernLabelMetric(props, kMetricActualFps, fpsStr.c_str());
    } else {
      hudUpdateLabel(props, kMetricPresent, ("Present: " + presentValue_).c_str());
      hudUpdateLabel(props, kMetricOptions, ("Options: " + optionsValue_).c_str());
      const std::string legacyFps = "Actual FPS: " + fpsStr;
      hudUpdateLabel(props, kMetricActualFps, legacyFps.c_str());
    }
    if (detail_ == util::HudDetailMode::Full) {
      const perf::CounterSnapshot curr = perf::snapshot();
      HudFrameMetrics metrics{};
      metrics.frames = saturatingDelta(curr.presentEncoded, lastSnapshot_.presentEncoded);
      metrics.drawCalls = saturatingDelta(curr.drawCalls, lastSnapshot_.drawCalls);
      metrics.renderPasses = saturatingDelta(curr.renderPassBegin, lastSnapshot_.renderPassBegin);
      metrics.commandBuffers = saturatingDelta(curr.commandBuffers, lastSnapshot_.commandBuffers);
      metrics.gpuTimeNs =
          saturatingDelta(curr.gpuCommandBufferTimeNs, lastSnapshot_.gpuCommandBufferTimeNs);
      metrics.gpuSamples = saturatingDelta(curr.gpuCommandBufferTimeSamples,
                                           lastSnapshot_.gpuCommandBufferTimeSamples);
      metrics.presentWaitNs =
          saturatingDelta(curr.presentAcquireWaitNs, lastSnapshot_.presentAcquireWaitNs);
      if (spi.hasModernMetrics) {
        const std::string dpStr = formatHudDrawPassValue(metrics);
        const std::string gwStr = formatHudGpuWaitValue(metrics);
        hudUpdateModernLabelMetric(props, kMetricDrawPass, dpStr.c_str());
        hudUpdateModernLabelMetric(props, kMetricGpuWait, gwStr.c_str());
      } else {
        const std::string line = formatHudMetricsLine(metrics);
        hudUpdateLabel(props, kLabelMetrics, line.c_str());
      }
      lastSnapshot_ = curr;
    }
    const tracing::HudTraceStatusSnapshot traceStatus = tracing::read_hud_trace_status();
    if (traceStatus.active) {
      const std::string traceLabel = tracing::format_hud_trace_status(traceStatus);
      if (!traceMetricAdded_) {
        if (gHudTraceMetricOwners == 0u) {
          if (spi.hasModernMetrics) {
            hudAddModernLabelMetric(props, kMetricTrace, "Trace");
          } else {
            hudAddLabel(props, kMetricTrace,
                        detail_ == util::HudDetailMode::Full ? kLabelMetrics : kMetricActualFps);
          }
        }
        ++gHudTraceMetricOwners;
        traceMetricAdded_ = true;
      }
      if (spi.hasModernMetrics) {
        hudUpdateModernLabelMetric(props, kMetricTrace, traceLabel.c_str());
      } else {
        hudUpdateLabel(props, kMetricTrace, ("Trace: " + traceLabel).c_str());
      }
    } else if (traceMetricAdded_) {
      traceMetricAdded_ = false;
      if (gHudTraceMetricOwners > 0u) {
        --gHudTraceMetricOwners;
        if (gHudTraceMetricOwners == 0u) {
          if (spi.hasModernMetrics) {
            hudRemoveModernMetric(props, kMetricTrace);
          } else {
            hudRemoveLabel(props, kMetricTrace);
          }
        }
      }
    }
  }
}

void HudOverlay::shutdown() noexcept {
  if (!active_) {
    return;
  }
  @autoreleasepool {
    std::lock_guard<std::mutex> lock(gHudSpiMutex);
    const HudSpi& spi = resolveHudSpi();
    id props = metal_direct::objcGet<id>(hudProps_);
    if (traceMetricAdded_) {
      traceMetricAdded_ = false;
      if (gHudTraceMetricOwners > 0u) {
        --gHudTraceMetricOwners;
        if (gHudTraceMetricOwners == 0u && props) {
          if (spi.hasModernMetrics) {
            hudRemoveModernMetric(props, kMetricTrace);
          } else {
            hudRemoveLabel(props, kMetricTrace);
          }
        }
      }
    }
    if (detail_ == util::HudDetailMode::Full && gHudFullDetailOwners > 0u) {
      --gHudFullDetailOwners;
      if (gHudFullDetailOwners == 0u) {
        if (props) {
          if (spi.hasModernMetrics) {
            hudRemoveModernMetric(props, kMetricGpuWait);
            hudRemoveModernMetric(props, kMetricDrawPass);
          } else {
            hudRemoveLabel(props, kLabelMetrics);
          }
        }
        perf::setHudMetricsEnabled(false);
      }
    }
    if (gHudActiveOwners > 0u) {
      --gHudActiveOwners;
      if (gHudActiveOwners == 0u && props) {
        if (spi.hasModernMetrics) {
          hudRemoveModernMetric(props, kMetricActualFps);
          hudRemoveModernMetric(props, kMetricOptions);
          hudRemoveModernMetric(props, kMetricPresent);
          hudRemoveModernMetric(props, kMetricStatus);
        } else {
          hudRemoveLabel(props, kMetricActualFps);
          hudRemoveLabel(props, kMetricOptions);
          hudRemoveLabel(props, kMetricPresent);
          hudRemoveLabel(props, kMetricStatus);
        }
      }
    }
    hudProps_.reset();
  }
  active_ = false;
  hasPresentedFrame_ = false;
  lastRefreshNs_ = 0;
  framesSinceRefresh_ = 0;
  options_ = {};
  lastPresent_ = {};
  statusValue_.clear();
  presentValue_.clear();
  optionsValue_.clear();
}

}  // namespace dxmt9
