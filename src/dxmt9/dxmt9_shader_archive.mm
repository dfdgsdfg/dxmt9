#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#include "dxmt9_shader_archive.hpp"

#include "dxmt9_metal_async_compile.hpp"
#include "dxmt9_metal_direct.hpp"
#include "dxmt9_perf_counters.hpp"
#include "dxmt9_shader_sources.hpp"
#include "../winemetal/unix/winemetal_shader_compile_profile.hpp"
#include "util/log/log.hpp"

#include <cstdlib>
#include <dispatch/dispatch.h>
#include <string_view>
#include <utility>

namespace dxmt9::shaders {

WMT::Reference<WMT::Library> makeLibrary(WMT::Device& device, const std::string& source) {
  id<MTLDevice> mtlDev = metal_direct::mtlDevice(device);
  if (!mtlDev || source.empty()) {
    return {};
  }
  @autoreleasepool {
    NSString* nsSrc = [[NSString alloc] initWithBytes:source.data()
                                               length:source.size()
                                             encoding:NSUTF8StringEncoding];
    if (!nsSrc) {
      return {};
    }
    MTLCompileOptions* options = [MTLCompileOptions new];
    constexpr auto profile = dxmt9::shader::kCompileProfile;
    if (@available(macOS 15.0, *)) {
      options.languageVersion = static_cast<MTLLanguageVersion>(profile.languageVersion);
      options.mathMode = static_cast<MTLMathMode>(profile.mathMode);
      options.mathFloatingPointFunctions =
          static_cast<MTLMathFloatingPointFunctions>(profile.mathFunctions);
    } else {
      if (@available(macOS 14.0, *)) {
        options.languageVersion = MTLLanguageVersion3_1;
      } else if (@available(macOS 13.0, *)) {
        options.languageVersion = MTLLanguageVersion3_0;
      } else {
        options.languageVersion = MTLLanguageVersion2_4;
      }
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
      options.fastMathEnabled = YES;
#pragma clang diagnostic pop
    }
    options.preserveInvariance = profile.preserveInvariance;
    NSError* error = nil;
    id<MTLLibrary> lib = [mtlDev newLibraryWithSource:nsSrc options:options error:&error];
    [nsSrc release];
    [options release];
    return metal_direct::adoptNewRetained<WMT::Library>(lib);
  }
}

WMT::Reference<WMT::Library> makeLibraryFromData(WMT::Device& device,
                                                 std::span<const std::uint8_t> metallibData) {
  id<MTLDevice> mtlDev = metal_direct::mtlDevice(device);
  if (!mtlDev || metallibData.empty()) {
    return {};
  }
  @autoreleasepool {
    dispatch_data_t data = dispatch_data_create(metallibData.data(), metallibData.size(), nullptr,
                                                DISPATCH_DATA_DESTRUCTOR_DEFAULT);
    if (!data) {
      return {};
    }
    NSError* error = nil;
    id<MTLLibrary> lib = [mtlDev newLibraryWithData:data error:&error];
    dispatch_release(data);
    return metal_direct::adoptNewRetained<WMT::Library>(lib);
  }
}

bool useAirShaderBackend() {
  const char* env = std::getenv("DXMT9_SHADER_AIR_BACKEND");
  return env != nullptr && std::string_view(env) == "1";
}

bool validateMetallibLoadOnSystemDevice(std::span<const std::uint8_t> metallibData) {
  if (metallibData.empty()) {
    return false;
  }
  @autoreleasepool {
    id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
    if (!dev) {
      return false;
    }
    dispatch_data_t data = dispatch_data_create(metallibData.data(), metallibData.size(), nullptr,
                                                DISPATCH_DATA_DESTRUCTOR_DEFAULT);
    if (!data) {
      [dev release];
      return false;
    }
    NSError* error = nil;
    id<MTLLibrary> lib = [dev newLibraryWithData:data error:&error];
    const bool ok = (lib != nil);
    if (lib) {
      [lib release];
    }
    dispatch_release(data);
    [dev release];
    return ok;
  }
}

WMT::Reference<WMT::BinaryArchive> initShaderArchive(WMT::Device device, const std::string& path) {
  id<MTLDevice> mtlDev = metal_direct::mtlDevice(device);
  if (!mtlDev) {
    return {};
  }
  @autoreleasepool {
    MTLBinaryArchiveDescriptor* desc = [[MTLBinaryArchiveDescriptor alloc] init];
    if (!desc) {
      return {};
    }
    if (!path.empty()) {
      if (NSString* nsPath = [NSString stringWithUTF8String:path.c_str()]) {
        desc.url = [NSURL fileURLWithPath:nsPath];
      }
    }
    NSError* err = nil;
    id<MTLBinaryArchive> arch = [mtlDev newBinaryArchiveWithDescriptor:desc error:&err];
    if (!arch && !path.empty()) {
      desc.url = nil;
      arch = [mtlDev newBinaryArchiveWithDescriptor:desc error:&err];
    }
    [desc release];
    return metal_direct::adoptNewRetained<WMT::BinaryArchive>(arch);
  }
}

void initShaderArchive(WMT::Device& device, const std::string& path,
                       WMT::Reference<WMT::BinaryArchive>& archiveOut) {
  archiveOut = initShaderArchive(device, path);
}

void persistShaderArchive(WMT::BinaryArchive& archive, const std::string& path) {
  if (!archive || path.empty()) {
    return;
  }
  const int lockFd = archive_prewarm::acquireArchiveWriteLock(path);
  if (lockFd < 0) {
    return;
  }
  std::string errMsg;
  const bool ok = metal_async::serializeBinaryArchive(archive, path, errMsg);
  archive_prewarm::releaseArchiveWriteLock(lockFd);
  if (!ok) {
    dxmt9::util::logf(dxmt9::util::LogLevel::Warn, "dxmt9-archive",
                      "persistShaderArchive failed: path=\"%s\" err=\"%s\"", path.c_str(),
                      errMsg.empty() ? "unknown" : errMsg.c_str());
  }
}

namespace {

void persistArchiveSerialized(WMT::Reference<WMT::BinaryArchive>& ref, const std::string& path) {
  if (!ref || path.empty()) {
    return;
  }
  if (!metal_async::useDirectAsyncMetalCompile()) {
    persistShaderArchive(ref, path);
    return;
  }
  const int lockFd = archive_prewarm::acquireArchiveWriteLock(path);
  if (lockFd < 0) {
    return;
  }
  std::string errMsg;
  const bool ok = metal_async::serializeBinaryArchive(WMT::BinaryArchive{ref.handle}, path, errMsg);
  archive_prewarm::releaseArchiveWriteLock(lockFd);
  if (!ok) {
    dxmt9::util::logf(dxmt9::util::LogLevel::Warn, "dxmt9-archive",
                      "serializeBinaryArchive failed: path=\"%s\" err=\"%s\"", path.c_str(),
                      errMsg.empty() ? "unknown" : errMsg.c_str());
  }
}

}  // namespace

Archive::Archive(WMT::Device device, std::string path) : path_(std::move(path)) {
  if (path_.empty()) {
    return;
  }
  ref_ = initShaderArchive(device, path_);
}

Archive::~Archive() {
  // Joining first establishes a happens-before edge for the unguarded
  // ref_/path_ reads below: once loadThread_ (whose body calls the
  // beginAsyncFullLoad() completion callback that writes ref_ under
  // mutex_) and saveThread_ (which reads ref_/path_ to persist) have
  // both returned, no other thread can still be touching this Archive.
  if (loadThread_.joinable()) {
    loadThread_.join();
  }
  if (saveThread_.joinable()) {
    saveThread_.join();
  }
  if (!ref_) {
    return;
  }
  if (savePoisoned_) {
    // R-BACK-3.11 — this session ran with a non-default shader debug-env
    // key; do not let a probe/diagnostic build's variants pollute the
    // shared production archive. Load already happened normally (only
    // save is gated).
    perf::countPrewarmSaveSkippedDebugEnv();
    dxmt9::util::logf(dxmt9::util::LogLevel::Info, "dxmt9-archive",
                      "shutdown save skipped: path=\"%s\" reason=debug_env_non_default",
                      path_.c_str());
    return;
  }
  persistArchiveSerialized(ref_, path_);
}

void Archive::beginAsyncFullLoad(WMT::Device device, std::string path) {
  path_ = std::move(path);
  if (path_.empty()) {
    return;
  }
  loadThread_ = archive_prewarm::beginAsyncFullLoad(
      device, path_, [this](WMT::Reference<WMT::BinaryArchive> loaded) {
        std::lock_guard<std::mutex> lock(mutex_);
        ref_ = std::move(loaded);
      });
}

void Archive::notePresent() {
  // R-BACK-3.9 interplay: while the async load is still in flight there
  // is nothing valid to evaluate yet (ref_ may still be empty, or about
  // to be overwritten by the attach callback) — skip this present's
  // milestone bookkeeping rather than take mutex_ and race the attach.
  // The next Present after attach picks the tracker back up; the
  // presentCount undercount this causes is bounded by how long the load
  // itself takes, which R-BACK-3.9's size guard already bounds.
  if (archive_prewarm::archiveLoadInFlight()) {
    return;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  if (!ref_) {
    // Disabled mode, or a Full/Lazy load that produced no usable archive
    // (no cache root, DXMT_DEBUG_DISABLE_SHADER_ARCHIVE, etc). Nothing to
    // persist regardless of present cadence.
    return;
  }
  milestone_.presentCount++;
  milestone_.savePoisoned = savePoisoned_;
  const auto totalEntries = archive_prewarm::archiveEntriesCompiledTotal();
  if (totalEntries != milestone_.entriesAddedThisSession) {
    milestone_.entriesAddedThisSession = totalEntries;
    milestone_.lastNewEntryPresent = milestone_.presentCount;
  }
  if (!archive_prewarm::shouldMilestoneSave(milestone_)) {
    return;
  }
  milestone_.entriesAddedAtLastSave = milestone_.entriesAddedThisSession;
  milestone_.savesPerformed++;
  perf::countPrewarmMilestoneSave();
  triggerSave("milestone");
}

void Archive::poisonSave() {
  std::lock_guard<std::mutex> lock(mutex_);
  savePoisoned_ = true;
}

void Archive::triggerSave(const char* reason) {
  // At most two milestone saves per process (shouldMilestoneSave's
  // savesPerformed >= 2 gate), so this reassignment happens at most
  // once; join defensively rather than assume the prior save finished —
  // reassigning over a still-joinable std::thread calls std::terminate.
  if (saveThread_.joinable()) {
    saveThread_.join();
  }
  saveThread_ = std::thread([this, reasonTag = std::string(reason)]() {
    // ref_/path_ are read here without mutex_: triggerSave() is only
    // reached from notePresent() after it already confirmed
    // !archiveLoadInFlight() and took mutex_ to observe ref_ as valid,
    // and ref_ is never mutated again after the async-load attach for
    // the remaining lifetime of this Archive — so no concurrent writer
    // can race this read.
    persistArchiveSerialized(ref_, path_);
    dxmt9::util::logf(dxmt9::util::LogLevel::Info, "dxmt9-archive",
                      "mid-session save: path=\"%s\" reason=%s", path_.c_str(), reasonTag.c_str());
  });
}

}  // namespace dxmt9::shaders
