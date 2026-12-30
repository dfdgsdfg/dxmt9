// @formal-binding: domain=pipeline lean=Dxmt9Semantics.PsoCacheNonInterferenceSemantics tla=formal/tla/pipeline/ShaderDualBackendCache.tla
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#include "pipeline/archive/dxmt9_shader_archive.hpp"

#include "pipeline/archive/dxmt9_metal_async_compile.hpp"
#include "metal_base/dxmt9_metal_direct.hpp"
#include "perf/dxmt9_perf_counters.hpp"
#include "shader/msl/dxmt9_shader_sources.hpp"
#include "pipeline/policy/dxmt9_shader_compile_profile.hpp"
#include "config/config.hpp"
#include "log/log.hpp"

#include <cstdlib>
#include <dispatch/dispatch.h>
#include <string_view>
#include <sys/stat.h>
#include <utility>

namespace dxmt9::shaders {

metal_base::MtlLibraryHandle makeLibrary(metal_base::MtlDeviceRef& device,
                                         const std::string& source) {
  return metal_async::compileLibrarySync(device, source);
}

// macOS 26 MTL4LibraryDescriptor accepts only MSL source strings (`source`,
// `options`, `name`); loading precompiled binary `.metallib` bitcode (emitted
// by the clean-room Direct AIR backend) uses MTLDevice::newLibraryWithData:.
metal_base::MtlLibraryHandle makeLibraryFromData(metal_base::MtlDeviceRef& device,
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
    return metal_direct::adoptNewRetained<metal_base::MtlLibraryHandle>(lib);
  }
}

bool useAirShaderBackend() {
  return util::getenvFlagDefault("DXMT9_SHADER_AIR_BACKEND", true);
}

bool validateMetallibLoadOnSystemDevice(std::span<const std::uint8_t> metallibData) {
  if (metallibData.empty()) {
    return false;
  }
  @autoreleasepool {
    auto dev = metal_direct::adoptObjC(MTLCreateSystemDefaultDevice());
    if (!dev) {
      return false;
    }
    dispatch_data_t data = dispatch_data_create(metallibData.data(), metallibData.size(), nullptr,
                                                DISPATCH_DATA_DESTRUCTOR_DEFAULT);
    if (!data) {
      return false;
    }
    NSError* error = nil;
    auto lib = metal_direct::adoptObjC([dev.get() newLibraryWithData:data error:&error]);
    dispatch_release(data);
    return static_cast<bool>(lib);
  }
}

metal_base::MtlArchiveHandle initShaderArchive(metal_base::MtlDeviceRef device,
                                               const std::string& path) {
  if (auto loaded = metal_async::loadMetal4Archive(device, path)) {
    return std::move(*loaded);
  }
  return {};
}

void initShaderArchive(metal_base::MtlDeviceRef& device, const std::string& path,
                       metal_base::MtlArchiveHandle& archiveOut) {
  archiveOut = initShaderArchive(device, path);
}

namespace {

bool archiveFileExistsOnDisk(const std::string& path) noexcept {
  if (path.empty()) {
    return false;
  }
  struct stat st{};
  return ::stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0;
}

bool persistArchiveSerialized(metal_base::MtlDeviceRef device, const std::string& path,
                              bool writeDelta) {
  if (!device || path.empty()) {
    return false;
  }
  archive_prewarm::ExclusiveArchiveLock lock(path);
  if (!lock.locked()) {
    return false;
  }
  const auto res = metal_async::serializeMetal4Archive(device, path, writeDelta);
  if (!res) {
    dxmt9::util::logf(dxmt9::util::LogLevel::Warn, "dxmt9-archive",
                      "serializeMetal4Archive failed: path=\"%s\" delta=%u err=\"%s\"",
                      path.c_str(), writeDelta ? 1u : 0u,
                      res.error().empty() ? "unknown" : res.error().c_str());
    return false;
  }
  return true;
}

}  // namespace

Archive::Archive(metal_base::MtlDeviceRef device, std::string path)
    : device_(device), path_(std::move(path)) {
  if (path_.empty()) {
    return;
  }
  ref_ = initShaderArchive(device, path_);
  published_.store(true, std::memory_order_release);
  baseExistedOnLoad_.store(static_cast<bool>(ref_), std::memory_order_release);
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
  const bool compactionActive =
      ref_ && metal_async::isMetal4ArchiveCompactionActive(metal_base::MtlArchiveRef{ref_.handle});
  if (device_) {
    archive_prewarm::clearLoadedArchiveForDevice(metal_base::MtlDeviceRef{device_.handle});
  }
  if (ref_) {
    metal_async::releaseMetal4ArchiveDeltas(metal_base::MtlArchiveRef{ref_.handle});
  }
  if (!device_ || path_.empty()) {
    return;
  }
  const auto devRef = metal_base::MtlDeviceRef{device_.handle};
  const std::uint64_t pendingCount = metal_async::metal4SerializerPendingCount(devRef);
  const std::uint64_t minCaptured = archive_prewarm::computeCompactionMinCapturedForArchive(path_);
  const bool commitCompactedBase =
      archive_prewarm::shouldCommitCompactedBase(archive_prewarm::CompactionCommitInput{
          .compactionSessionActive = compactionActive,
          .capturedPipelines = pendingCount,
          .minCapturedForCommit = minCaptured,
      });
  if (archive_prewarm::archiveEntriesCompiledForDevice(devRef) == 0u &&
      archive_prewarm::archiveEntriesCompiledTotal() == 0u && !commitCompactedBase) {
    return;
  }
  if (savePoisoned_.load(std::memory_order_acquire)) {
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
  if (persistArchiveSerialized(devRef, path_, computeWriteDelta(commitCompactedBase))) {
    archive_prewarm::pruneCacheOnceForArchive(path_);
  }
}

void Archive::beginAsyncFullLoad(metal_base::MtlDeviceRef device, std::string path) {
  device_ = metal_base::MtlDeviceHandle(device);
  path_ = std::move(path);
  if (path_.empty()) {
    return;
  }
  bool demoted = false;
  loadThread_ = archive_prewarm::beginAsyncFullLoad(
      device, path_,
      [this](metal_base::MtlArchiveHandle loaded) {
        std::lock_guard<std::mutex> lock(mutex_);
        baseExistedOnLoad_.store(static_cast<bool>(loaded), std::memory_order_release);
        ref_ = std::move(loaded);
        published_.store(true, std::memory_order_release);
      },
      &demoted);
  if (demoted) {
    std::lock_guard<std::mutex> lock(mutex_);
    demotedBySize_.store(true, std::memory_order_release);
    baseExistedOnLoad_.store(false, std::memory_order_release);
  }
}

void Archive::notePresent() {
  // R-BACK-3.9 interplay: while the async load is still in flight there
  // is nothing valid to evaluate yet (ref_ may still be empty, or about
  // to be overwritten by the attach callback) — skip this present's
  // milestone bookkeeping rather than take mutex_ and race the attach.
  // The next Present after attach picks the tracker back up; the
  // presentCount undercount this causes is bounded by how long the load
  // itself takes, which R-BACK-3.9's size guard already bounds.
  if (archive_prewarm::archiveLoadInFlightForDevice(metal_base::MtlDeviceRef{device_.handle}) ||
      saveInFlight_.load(std::memory_order_acquire)) {
    return;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  if (!device_ || path_.empty() || saveInFlight_.load(std::memory_order_acquire)) {
    // Disabled mode, no device/cache path, or prior save still running.
    return;
  }
  const bool compactionActive =
      ref_ && metal_async::isMetal4ArchiveCompactionActive(metal_base::MtlArchiveRef{ref_.handle});
  milestone_.presentCount++;
  milestone_.savePoisoned = savePoisoned_.load(std::memory_order_acquire);
  const auto devRef = metal_base::MtlDeviceRef{device_.handle};
  const auto deviceEntries = archive_prewarm::archiveEntriesCompiledForDevice(devRef);
  const auto totalEntries =
      deviceEntries != 0u ? deviceEntries : archive_prewarm::archiveEntriesCompiledTotal();
  if (totalEntries != milestone_.entriesAddedThisSession) {
    milestone_.entriesAddedThisSession = totalEntries;
    milestone_.lastNewEntryPresent = milestone_.presentCount;
  }
  if (!archive_prewarm::shouldMilestoneSave(milestone_)) {
    return;
  }
  if (compactionActive) {
    // Never run a second destructive compaction attempt after the serializer
    // was already drained by an earlier milestone compaction attempt.
    if (milestone_.savesPerformed != 0u) {
      return;
    }
    // Games that exit without calling IDirect3DDevice9::Release() (e.g. Wine
    // TerminateProcess paths) never run ~Archive(). Promote the compacted base
    // at milestone quiescence once the scaled coverage guard is met, then clear
    // compaction so subsequent lookups resume direct MTL4Archive fast hits.
    const auto devRef = metal_base::MtlDeviceRef{device_.handle};
    const std::uint64_t pendingCount = metal_async::metal4SerializerPendingCount(devRef);
    const std::uint64_t minCaptured =
        archive_prewarm::computeCompactionMinCapturedForArchive(path_);
    if (!archive_prewarm::shouldCommitCompactedBase(archive_prewarm::CompactionCommitInput{
            .compactionSessionActive = true,
            .capturedPipelines = pendingCount,
            .minCapturedForCommit = minCaptured,
        })) {
      return;
    }
    milestone_.entriesAddedAtLastSave = milestone_.entriesAddedThisSession;
    milestone_.savesPerformed++;
    perf::countPrewarmMilestoneSave();
    triggerSave("milestone-compact", /*forceCompactedBase=*/true);
    return;
  }
  milestone_.entriesAddedAtLastSave = milestone_.entriesAddedThisSession;
  milestone_.savesPerformed++;
  perf::countPrewarmMilestoneSave();
  triggerSave("milestone", /*forceCompactedBase=*/false);
}

void Archive::poisonSave() {
  std::lock_guard lock(mutex_);
  savePoisoned_.store(true, std::memory_order_release);
}

bool Archive::computeWriteDelta(bool forceCompactedBase) const noexcept {
  return (forceCompactedBase || demotedBySize_.load(std::memory_order_acquire))
             ? false
             : (baseExistedOnLoad_.load(std::memory_order_acquire) ||
                archiveFileExistsOnDisk(path_));
}

void Archive::triggerSave(const char* reason, bool forceCompactedBase) {
  // notePresent() skips whenever saveInFlight_ is true, so join() only reaps an
  // already-finished std::thread handle before reassigning it.
  if (saveThread_.joinable()) {
    saveThread_.join();
  }
  const bool writeDelta = computeWriteDelta(forceCompactedBase);
  saveInFlight_.store(true, std::memory_order_release);
  saveThread_ =
      std::thread([this, writeDelta, forceCompactedBase, reasonTag = std::string(reason)]() {
        struct ClearInFlight {
          std::atomic<bool>& flag;
          ~ClearInFlight() { flag.store(false, std::memory_order_release); }
        } clearGuard{saveInFlight_};
        const bool ok =
            persistArchiveSerialized(metal_base::MtlDeviceRef{device_.handle}, path_, writeDelta);
        if (ok) {
          archive_prewarm::pruneCacheOnceForArchive(path_);
        }
        if (ok && !writeDelta) {
          baseExistedOnLoad_.store(true, std::memory_order_release);
          demotedBySize_.store(false, std::memory_order_release);
          if (forceCompactedBase && ref_) {
            metal_async::clearMetal4ArchiveCompactionActive(metal_base::MtlArchiveRef{ref_.handle});
          }
        } else if (!ok && forceCompactedBase && ref_) {
          // serializeAsArchiveAndFlushToURL: already drained the serializer on
          // rejection; resume fast direct lookups against intact base+deltas.
          metal_async::clearMetal4ArchiveCompactionActive(metal_base::MtlArchiveRef{ref_.handle});
        }
        dxmt9::util::logf(dxmt9::util::LogLevel::Info, "dxmt9-archive",
                          "mid-session save: path=\"%s\" delta=%u reason=%s ok=%u", path_.c_str(),
                          writeDelta ? 1u : 0u, reasonTag.c_str(), ok ? 1u : 0u);
      });
}

}  // namespace dxmt9::shaders
