// @formal-binding: domain=present lean=Dxmt9Semantics.TexturePolicyPresentSemantics
#import <Foundation/Foundation.h>
#import <objc/message.h>
#import <objc/runtime.h>

#include "dxmt9/thread_safety.hpp"
#include "present/wsi/dxmt9_hud.hpp"
#include "metal_base/dxmt9_metal_direct.hpp"
#include "metal_base/generated/dxmt9_pipeline_policy_tables.generated.hpp"
#include "config/config.hpp"
#include "perf/dxmt9_perf_counters.hpp"

#include <chrono>
#include <cstdio>
#include <mutex>
#include <string>

namespace dxmt9 {

namespace {

constexpr const char* kAnchorDefaultGraph = "com.apple.hud-graph.default";
constexpr const char* kLabelStatus = "com.dxmt9.status";
constexpr const char* kLabelMetrics = "com.dxmt9.metrics";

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
  Class cls = Nil;
  SEL selInstance = nullptr;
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
    s.selAddLabel = sel_registerName("addLabel:after:");
    s.selUpdateLabel = sel_registerName("updateLabel:value:");
    s.selRemove = sel_registerName("remove:");
    if (!class_respondsToSelector(object_getClass((id)s.cls), s.selInstance)) {
      return s;
    }
    if (!class_respondsToSelector(s.cls, s.selAddLabel) ||
        !class_respondsToSelector(s.cls, s.selUpdateLabel) ||
        !class_respondsToSelector(s.cls, s.selRemove)) {
      return s;
    }
    s.valid = true;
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

void hudAddLabel(id props, const char* label, const char* after) noexcept
    DXMT9_REQUIRES(gHudSpiMutex) {
  const HudSpi& spi = resolveHudSpi();
  if (!spi.valid || !props) {
    return;
  }
  ((void (*)(id, SEL, NSString*, NSString*))objc_msgSend)(props, spi.selAddLabel,
                                                          nsStringUtf8(label), nsStringUtf8(after));
}

void hudUpdateLabel(id props, const char* label, const char* value) noexcept
    DXMT9_REQUIRES(gHudSpiMutex) {
  const HudSpi& spi = resolveHudSpi();
  if (!spi.valid || !props) {
    return;
  }
  ((void (*)(id, SEL, NSString*, NSString*))objc_msgSend)(props, spi.selUpdateLabel,
                                                          nsStringUtf8(label), nsStringUtf8(value));
}

void hudRemoveLabel(id props, const char* label) noexcept DXMT9_REQUIRES(gHudSpiMutex) {
  const HudSpi& spi = resolveHudSpi();
  if (!spi.valid || !props) {
    return;
  }
  ((void (*)(id, SEL, NSString*))objc_msgSend)(props, spi.selRemove, nsStringUtf8(label));
}

std::uint64_t saturatingDelta(std::uint64_t curr, std::uint64_t prev) noexcept {
  return pipeline::generated::hudSaturatingDelta(curr, prev);
}

}  // namespace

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
                            bool airBackend, bool metalFxActive, bool hdrActive) noexcept {
  shutdown();
  if (!pipeline::generated::hudShouldActivate(hudEnabled, util::getenvFlag("MTL_HUD_ENABLED"))) {
    return;
  }
  @autoreleasepool {
    std::lock_guard<std::mutex> lock(gHudSpiMutex);
    id props = hudPropertiesInstance();
    if (!props) {
      return;
    }
    hudProps_ = metal_direct::retainObjC<metal_base::ObjcObjectTag>(props);
    detail_ = detail;
    if (gHudActiveOwners == 0u) {
      const std::string header = formatHudHeader(version, airBackend, metalFxActive, hdrActive);
      hudAddLabel(props, kLabelStatus, kAnchorDefaultGraph);
      hudUpdateLabel(props, kLabelStatus, header.c_str());
    }
    ++gHudActiveOwners;
    if (detail_ == util::HudDetailMode::Full) {
      if (gHudFullDetailOwners == 0u) {
        perf::setHudMetricsEnabled(true);
        hudAddLabel(props, kLabelMetrics, kLabelStatus);
        hudUpdateLabel(props, kLabelMetrics,
                       "Draws: 0 | Passes: 0 | CB: 0 | GPU: 0.0ms | Wait: 0.0ms");
      }
      ++gHudFullDetailOwners;
      lastSnapshot_ = perf::snapshot();
    }
    lastRefreshNs_ = steadyNowNs();
    active_ = true;
  }
}

void HudOverlay::tickPresent() noexcept {
  if (!active_ || detail_ != util::HudDetailMode::Full) {
    return;
  }
  const std::uint64_t nowNs = steadyNowNs();
  if (!shouldRefreshHud(nowNs, lastRefreshNs_)) {
    return;
  }
  @autoreleasepool {
    std::lock_guard<std::mutex> lock(gHudSpiMutex);
    id props = metal_direct::objcGet<id>(hudProps_);
    if (!props) {
      return;
    }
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
    const std::string line = formatHudMetricsLine(metrics);
    hudUpdateLabel(props, kLabelMetrics, line.c_str());
    lastSnapshot_ = curr;
    lastRefreshNs_ = nowNs;
  }
}

void HudOverlay::shutdown() noexcept {
  if (!active_) {
    return;
  }
  @autoreleasepool {
    std::lock_guard<std::mutex> lock(gHudSpiMutex);
    id props = metal_direct::objcGet<id>(hudProps_);
    if (detail_ == util::HudDetailMode::Full && gHudFullDetailOwners > 0u) {
      --gHudFullDetailOwners;
      if (gHudFullDetailOwners == 0u) {
        if (props) {
          hudRemoveLabel(props, kLabelMetrics);
        }
        perf::setHudMetricsEnabled(false);
      }
    }
    if (gHudActiveOwners > 0u) {
      --gHudActiveOwners;
      if (gHudActiveOwners == 0u && props) {
        hudRemoveLabel(props, kLabelStatus);
      }
    }
    hudProps_.reset();
  }
  active_ = false;
  lastRefreshNs_ = 0;
}

}  // namespace dxmt9
