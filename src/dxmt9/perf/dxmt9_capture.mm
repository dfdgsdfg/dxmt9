#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#include "dxmt9_capture.hpp"

#include "../metal/dxmt9_metal_direct.hpp"
#include "../metal/dxmt9_metal_handle.hpp"
#include "util/util_bmp.hpp"
#include "util/log/log.hpp"

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <sstream>
#include <utility>

#ifndef _WIN32
#include <unistd.h>
#endif

namespace dxmt9::core::metalcapture {

namespace {

std::optional<u64> parseEnvU64(const char* name) {
  const char* env = std::getenv(name);
  if (!env || env[0] == '\0') {
    return std::nullopt;
  }
  errno = 0;
  char* end = nullptr;
  const auto value = std::strtoull(env, &end, 0);
  if (errno != 0 || end == env || (end && *end != '\0')) {
    return std::nullopt;
  }
  return static_cast<u64>(value);
}

std::string optionalEnvString(const char* name) {
  const char* env = std::getenv(name);
  return env && env[0] != '\0' ? std::string(env) : std::string{};
}

WMTCaptureDestination parseCaptureDestination() {
  const char* env = std::getenv("DXMT_METAL_CAPTURE_DESTINATION");
  if (!env || env[0] == '\0' || std::strcmp(env, "gpuTraceDocument") == 0 ||
      std::strcmp(env, "gputrace") == 0 || std::strcmp(env, "file") == 0) {
    return WMTCaptureDestinationGPUTraceDocument;
  }
  if (std::strcmp(env, "developerTools") == 0 || std::strcmp(env, "xcode") == 0) {
    return WMTCaptureDestinationDeveloperTools;
  }
  dxmt9::util::logf(dxmt9::util::LogLevel::Warn, "dxmt9-capture",
                    "unknown DXMT_METAL_CAPTURE_DESTINATION=%s; using gpuTraceDocument", env);
  return WMTCaptureDestinationGPUTraceDocument;
}

}  // namespace

u64 gpuDumpTextureHandle() {
  static const u64 handle = [] {
    const char* env = std::getenv("DXMT_DUMP_GPU_TEXTURE_HANDLE");
    if (!env || env[0] == '\0') {
      return 0ull;
    }
    return static_cast<u64>(std::strtoull(env, nullptr, 0));
  }();
  return handle;
}

const char* gpuDumpTexturePath() {
  static const char* path = std::getenv("DXMT_DUMP_GPU_TEXTURE_PATH");
  return path && path[0] != '\0' ? path : nullptr;
}

namespace {

dxmt9::util::BmpPixelFormat toBmpPixelFormat(Format format) noexcept {
  using dxmt9::util::BmpPixelFormat;
  switch (format) {
    case Format::A8R8G8B8:
      return BmpPixelFormat::A8R8G8B8;
    case Format::X8R8G8B8:
      return BmpPixelFormat::X8R8G8B8;
    case Format::A8B8G8R8:
      return BmpPixelFormat::A8B8G8R8;
    case Format::X8B8G8R8:
      return BmpPixelFormat::X8B8G8R8;
    case Format::R5G6B5:
      return BmpPixelFormat::R5G6B5;
    case Format::A1R5G5B5:
      return BmpPixelFormat::A1R5G5B5;
    case Format::X1R5G5B5:
      return BmpPixelFormat::X1R5G5B5;
    case Format::A4R4G4B4:
      return BmpPixelFormat::A4R4G4B4;
    case Format::A8:
      return BmpPixelFormat::A8;
    case Format::L8:
      return BmpPixelFormat::L8;
    case Format::A8L8:
      return BmpPixelFormat::A8L8;
    case Format::A2R10G10B10:
      return BmpPixelFormat::A2R10G10B10;
    case Format::A2B10G10R10:
      return BmpPixelFormat::A2B10G10R10;
    default:
      return BmpPixelFormat::Unknown;
  }
}

}  // namespace

bool writeTextureBmp(const std::string& path, Format format, u32 width, u32 height, u32 pitch,
                     std::span<const u8> bytes) {
  return dxmt9::util::writeBmp(path, toBmpPixelFormat(format), width, height, pitch, bytes);
}

MetalCaptureConfig metalCaptureConfigFromEnv() {
  MetalCaptureConfig config;
  config.targetFrame = parseEnvU64("DXMT_METAL_CAPTURE_FRAME").value_or(0);
  config.path = optionalEnvString("DXMT_METAL_CAPTURE_PATH");
  config.destination = parseCaptureDestination();
  return config;
}

std::string defaultMetalCapturePath(u64 frame, u64 seqId) {
  std::ostringstream name;
  name << "dxmt9_frame_" << frame << "_seq_" << seqId << ".gputrace";
#ifndef _WIN32
  char cwd[4096]{};
  if (getcwd(cwd, sizeof(cwd)) && cwd[0] != '\0') {
    return std::string(cwd) + "/" + name.str();
  }
#endif
  return name.str();
}

MetalCaptureController::MetalCaptureController()
    : MetalCaptureController(metalCaptureConfigFromEnv()) {}

MetalCaptureController::MetalCaptureController(MetalCaptureConfig config)
    : config_(std::move(config)) {}

std::optional<MetalCaptureRequest> MetalCaptureController::maybeCaptureAtChunkBegin(u64 seqId) {
  if (!enabled() || requested_ || !armedForChunkBegin_) {
    return std::nullopt;
  }
  // First chunk after observedPresentFrames_ == targetFrame - 1.
  armedForChunkBegin_ = false;
  requested_ = true;
  activeSession_ = MetalCaptureRequest{
      .frame = config_.targetFrame,
      .seqId = seqId,
      .path =
          config_.path.empty() ? defaultMetalCapturePath(config_.targetFrame, seqId) : config_.path,
      .destination = config_.destination,
  };
  return activeSession_;
}

std::optional<MetalCaptureRequest> MetalCaptureController::maybePresentChunkClosesSession(
    u64 seqId) {
  (void)seqId;
  if (!enabled()) {
    return std::nullopt;
  }
  ++observedPresentFrames_;
  // Arm the next chunk-begin if this present is the (targetFrame - 1)-th.
  if (config_.targetFrame > 0 && observedPresentFrames_ == config_.targetFrame - 1) {
    armedForChunkBegin_ = true;
  }
  // Close session on the targetFrame-th Present chunk.
  if (observedPresentFrames_ != config_.targetFrame || !activeSession_) {
    return std::nullopt;
  }
  auto closing = std::move(activeSession_);
  activeSession_.reset();
  return closing;
}

std::optional<MetalCaptureRequest> MetalCaptureController::maybeCapturePresentChunk(u64 seqId) {
  // Back-compat path: bump the frame counter and, when the target frame
  // hits, return a one-shot request just like the original implementation
  // (capture starts and stops within this same chunk). Used by callers
  // that haven't migrated to the begin+close pair. `armedForChunkBegin_`
  // and `activeSession_` are still maintained so a parallel chunk-begin
  // call sees the right state.
  if (!enabled() || requested_) {
    return std::nullopt;
  }
  ++observedPresentFrames_;
  if (config_.targetFrame > 0 && observedPresentFrames_ == config_.targetFrame - 1) {
    armedForChunkBegin_ = true;
  }
  if (observedPresentFrames_ != config_.targetFrame) {
    return std::nullopt;
  }
  requested_ = true;
  return MetalCaptureRequest{
      .frame = observedPresentFrames_,
      .seqId = seqId,
      .path = config_.path.empty() ? defaultMetalCapturePath(observedPresentFrames_, seqId)
                                   : config_.path,
      .destination = config_.destination,
  };
}

bool perDrawDebugGroupsEnabled() {
  static const bool enabled = [] {
    // Explicit override wins in both directions, so a capture-less run can turn
    // the labels on and a capture run can turn them off.
    if (const char* env = std::getenv("DXMT9_PER_DRAW_DEBUG_GROUPS"); env && env[0] != '\0') {
      return env[0] != '0';
    }
    if (metalCaptureConfigFromEnv().targetFrame != 0) {
      return true;
    }
    // Apple's capture-layer spellings: if the layer is inserted, someone is
    // capturing even without dxmt9's own frame trigger.
    for (const char* name : {"MTL_CAPTURE_ENABLED", "METAL_CAPTURE_ENABLED"}) {
      const char* value = std::getenv(name);
      if (value && value[0] != '\0' && value[0] != '0') {
        return true;
      }
    }
    return false;
  }();
  return enabled;
}

bool startMetalCapture(const WMT::Device& device, const MetalCaptureRequest& request) {
  id<MTLDevice> mtlDev = metal_direct::mtlDevice(WMT::Device{device.handle});
  if (!mtlDev) {
    return false;
  }
  if (request.destination == WMTCaptureDestinationGPUTraceDocument && request.path.empty()) {
    return false;
  }

  @autoreleasepool {
    MTLCaptureManager* captureManager = [MTLCaptureManager sharedCaptureManager];
    if (!captureManager) {
      dxmt9::util::logf(dxmt9::util::LogLevel::Warn, "dxmt9-capture",
                        "Metal capture frame=%llu seq=%llu unavailable: no capture manager",
                        static_cast<unsigned long long>(request.frame),
                        static_cast<unsigned long long>(request.seqId));
      return false;
    }

    MTLCaptureDescriptor* desc = [[MTLCaptureDescriptor alloc] init];
    desc.captureObject = mtlDev;
    desc.destination = static_cast<MTLCaptureDestination>(request.destination);
    if (request.destination == WMTCaptureDestinationGPUTraceDocument) {
      if (NSString* nsPath = [NSString stringWithUTF8String:request.path.c_str()]) {
        desc.outputURL = [NSURL fileURLWithPath:nsPath];
      }
    }
    NSError* error = nil;
    const bool started = [captureManager startCaptureWithDescriptor:desc error:&error] != NO;
    [desc release];
    if (!started && error) {
      dxmt9::util::logf(dxmt9::util::LogLevel::Warn, "dxmt9-capture",
                        "Metal capture startCapture failed domain=%s code=%ld msg=%s",
                        error.domain ? [error.domain UTF8String] : "(none)",
                        static_cast<long>(error.code),
                        error.localizedDescription ? [error.localizedDescription UTF8String] : "");
    }
    dxmt9::util::logf(
        started ? dxmt9::util::LogLevel::Info : dxmt9::util::LogLevel::Warn, "dxmt9-capture",
        "Metal capture frame=%llu seq=%llu destination=%u %s path=%s",
        static_cast<unsigned long long>(request.frame),
        static_cast<unsigned long long>(request.seqId), static_cast<unsigned>(request.destination),
        started ? "started" : "failed", request.path.c_str());
    return started;
  }
}

void stopMetalCapture(const MetalCaptureRequest& request) {
  MTLCaptureManager* captureManager = [MTLCaptureManager sharedCaptureManager];
  if (!captureManager) {
    return;
  }
  [captureManager stopCapture];
  dxmt9::util::logf(dxmt9::util::LogLevel::Info, "dxmt9-capture",
                    "Metal capture frame=%llu seq=%llu destination=%u stopped path=%s",
                    static_cast<unsigned long long>(request.frame),
                    static_cast<unsigned long long>(request.seqId),
                    static_cast<unsigned>(request.destination), request.path.c_str());
}

}  // namespace dxmt9::core::metalcapture
