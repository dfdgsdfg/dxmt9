// @formal-binding: domain=pipeline lean=Dxmt9Semantics.PsoCacheNonInterferenceSemantics tla=formal/tla/pipeline/ShaderDualBackendCache.tla
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#include "dxmt9/thread_safety.hpp"
#include "pipeline/archive/dxmt9_archive_coordinator.hpp"
#include "pipeline/archive/dxmt9_archive_prewarm.hpp"
#include "metal_base/generated/dxmt9_pipeline_policy_tables.generated.hpp"

#include "pipeline/archive/dxmt9_metal_async_compile.hpp"
#include "metal_base/dxmt9_metal_direct.hpp"
#include "perf/dxmt9_perf_counters.hpp"
#include "config/config.hpp"
#include "config/runtime_config.hpp"
#include "log/log.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>
#include <limits>
#include <map>

namespace dxmt9::archive_prewarm {

namespace {

// 100 ms cap on the read-side flock retry loop, per design §6.1.
constexpr auto kReaderLockTimeout = std::chrono::milliseconds(100);

// Polling interval inside the lock retry loop; cheap because almost all
// production runs hit the very first attempt.
constexpr auto kReaderLockPoll = std::chrono::milliseconds(5);

bool fileExists(const std::string& path) {
  if (path.empty()) {
    return false;
  }
  struct stat st{};
  return ::stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

std::uint64_t fileSize(const std::string& path) {
  if (path.empty()) {
    return 0;
  }
  struct stat st{};
  if (::stat(path.c_str(), &st) != 0) {
    return 0;
  }
  return static_cast<std::uint64_t>(st.st_size);
}

// Best-effort recursive mkdir. Returns true if the directory exists at
// the end. Permissions match XDG-style 0700; cache files only need to
// be visible to the owning user.
bool mkdirRecursive(const std::string& path) {
  if (path.empty()) {
    return false;
  }
  if (::mkdir(path.c_str(), 0700) == 0) {
    return true;
  }
  if (errno == EEXIST) {
    struct stat st{};
    return ::stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
  }
  if (errno != ENOENT) {
    return false;
  }
  // Walk up to the parent.
  const auto slash = path.find_last_of('/');
  if (slash == std::string::npos || slash == 0) {
    return false;
  }
  if (!mkdirRecursive(path.substr(0, slash))) {
    return false;
  }
  return ::mkdir(path.c_str(), 0700) == 0 || errno == EEXIST;
}

// Ensure the parent directory of `filePath` exists.
bool ensureParentDir(const std::string& filePath) {
  const auto slash = filePath.find_last_of('/');
  if (slash == std::string::npos || slash == 0) {
    return true;
  }
  return mkdirRecursive(filePath.substr(0, slash));
}

// Append-without-trailing-slash helper.
std::string joinPath(std::string a, const char* b) {
  if (a.empty()) {
    return b ? std::string(b) : std::string{};
  }
  if (a.back() == '/') {
    a.pop_back();
  }
  if (!b || b[0] == '\0') {
    return a;
  }
  a.push_back('/');
  a.append(b);
  return a;
}

}  // namespace

const char* modeName(Mode mode) {
  switch (mode) {
    case Mode::Disabled:
      return "disabled";
    case Mode::Lazy:
      return "lazy";
    case Mode::Full:
      return "full";
  }
  return "unknown";
}

Mode buildDefaultMode() {
  // dxmt9 has no `dev_build` meson option at the time of writing, so
  // pick the build-default off the standard `NDEBUG` macro:
  //   * Release / shipping builds (`buildtype=release|releaseplus`)
  //     define NDEBUG → Mode::Full so the first-frame PSO compile
  //     ratio benefits from the on-disk archive.
  //   * Debug / unoptimized builds leave NDEBUG undefined → Mode::Lazy
  //     so device init is never blocked on archive I/O during dev
  //     iteration. The compile path still writes back on shutdown so
  //     subsequent runs can promote to Full via DXMT9_PREWARM.
  // The env var DXMT9_PREWARM=full|lazy|disabled overrides either.
#ifdef NDEBUG
  return Mode::Full;
#else
  return Mode::Lazy;
#endif
}

Mode resolveMode() {
  const auto env = util::getenvOptionalString("DXMT9_PREWARM");
  if (!env || env->empty()) {
    return buildDefaultMode();
  }
  // Case-insensitive token match. Stable tokens documented in design.
  std::string token(*env);
  std::transform(token.begin(), token.end(), token.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  if (token == "full" || token == "shipping" || token == "1" || token == "on") {
    return Mode::Full;
  }
  if (token == "lazy" || token == "dev") {
    return Mode::Lazy;
  }
  if (token == "disabled" || token == "off" || token == "0" || token == "none") {
    return Mode::Disabled;
  }
  return buildDefaultMode();
}

std::string resolveCacheRoot() {
  if (const auto explicitRoot = util::getenvOptionalString("DXMT9_CACHE_DIR");
      explicitRoot && !explicitRoot->empty()) {
    if (mkdirRecursive(*explicitRoot)) {
      return *explicitRoot;
    }
  }
  if (const auto xdg = util::getenvOptionalString("XDG_CACHE_HOME"); xdg && !xdg->empty()) {
    std::string root = joinPath(*xdg, "dxmt9");
    if (mkdirRecursive(root)) {
      return root;
    }
  }
  if (const auto home = util::getenvOptionalString("HOME"); home && !home->empty()) {
    std::string root = joinPath(joinPath(*home, "Library"), "Caches");
    root = joinPath(std::move(root), "dxmt9");
    if (mkdirRecursive(root)) {
      return root;
    }
  }
  return {};
}

std::string sanitizeGpuFamilyToken(metal_base::MtlDeviceRef device) {
  std::string raw;
  if (id<MTLDevice> mtlDev = metal_direct::mtlDevice(device)) {
    @autoreleasepool {
      if (NSString* name = [mtlDev name]) {
        raw = [name UTF8String];
      }
    }
  }
  if (raw.empty()) {
    return std::string("unknown_gpu");
  }
  std::string token;
  token.reserve(raw.size());
  for (char rawCh : raw) {
    auto ch = static_cast<unsigned char>(rawCh);
    if (std::isalnum(ch)) {
      token.push_back(static_cast<char>(std::tolower(ch)));
      continue;
    }
    if (ch == '_' || ch == '-' || ch == '.') {
      token.push_back(static_cast<char>(ch));
      continue;
    }
    if (std::isspace(ch)) {
      // Collapse runs of whitespace into a single underscore.
      if (!token.empty() && token.back() != '_') {
        token.push_back('_');
      }
      continue;
    }
    // Drop other punctuation.
  }
  // Trim trailing underscore.
  while (!token.empty() && token.back() == '_') {
    token.pop_back();
  }
  if (token.empty()) {
    return std::string("unknown_gpu");
  }
  return token;
}

std::string sanitizeAppToken(std::string_view exeBasename, std::uint64_t exeFileSize) {
  if (exeBasename.empty()) {
    return {};
  }
  const auto slashPos = exeBasename.find_last_of("/\\");
  if (slashPos != std::string_view::npos) {
    exeBasename.remove_prefix(slashPos + 1u);
  }
  if (exeBasename.size() >= 4u) {
    const std::string_view tail = exeBasename.substr(exeBasename.size() - 4u);
    if (tail[0] == '.' && std::tolower(static_cast<unsigned char>(tail[1])) == 'e' &&
        std::tolower(static_cast<unsigned char>(tail[2])) == 'x' &&
        std::tolower(static_cast<unsigned char>(tail[3])) == 'e') {
      exeBasename.remove_suffix(4u);
    }
  }
  constexpr std::size_t kMaxAppTokenLen = 48u;
  std::string token;
  token.reserve(std::min(exeBasename.size(), kMaxAppTokenLen) + 21u);
  for (char rawCh : exeBasename) {
    if (token.size() >= kMaxAppTokenLen) {
      break;
    }
    const auto ch = static_cast<unsigned char>(rawCh);
    if (std::isalnum(ch)) {
      token.push_back(static_cast<char>(std::tolower(ch)));
      continue;
    }
    if (ch == '-') {
      token.push_back('-');
      continue;
    }
    if (ch == '_' || ch == '.' || std::isspace(ch)) {
      if (!token.empty() && token.back() != '_') {
        token.push_back('_');
      }
      continue;
    }
  }
  while (!token.empty() && (token.back() == '_' || token.back() == '-')) {
    token.pop_back();
  }
  while (!token.empty() && (token.front() == '_' || token.front() == '-')) {
    token.erase(token.begin());
  }
  if (!token.empty() && exeFileSize > 0u) {
    token.push_back('-');
    token.append(std::to_string(exeFileSize));
  }
  return token;
}

std::string composeArchivePath(const std::string& cacheRoot, const std::string& gpuFamily,
                               std::uint32_t abiVersion, std::string_view appToken) {
  if (cacheRoot.empty()) {
    return {};
  }
  std::string filename = "dxmt9-shaders-v";
  filename.append(std::to_string(static_cast<unsigned>(abiVersion)));
  filename.push_back('.');
  filename.append(gpuFamily.empty() ? "unknown_gpu" : gpuFamily);
  if (!appToken.empty()) {
    filename.push_back('.');
    filename.append(appToken.data(), appToken.size());
  }
  filename.append(".metallib-archive");
  return joinPath(cacheRoot, filename.c_str());
}

std::string resolveArchivePath(metal_base::MtlDeviceRef device, Mode mode) {
  if (mode == Mode::Disabled) {
    return {};
  }
  // Legacy escape hatch — keeps the existing
  // DXMT9_DEBUG_DISABLE_SHADER_ARCHIVE behaviour: empty path → archive
  // module no-ops the open + serialize.
  if (util::getenvFlag("DXMT9_DEBUG_DISABLE_SHADER_ARCHIVE")) {
    return {};
  }
  const auto cacheRoot = resolveCacheRoot();
  if (cacheRoot.empty()) {
    return {};
  }
  const auto family = sanitizeGpuFamilyToken(device);
  const auto& cfg = util::runtimeConfig();
  const auto appToken = sanitizeAppToken(cfg.exeBasename, cfg.exeFileSize);
  return composeArchivePath(cacheRoot, family, kArchiveAbiVersion, appToken);
}

namespace {

std::string archiveLockFilePath(const std::string& archivePath) {
  return archivePath.empty() ? std::string{} : archivePath + ".lock";
}

bool readAbiStamp(const std::string& abiStampPath, std::uint32_t& outVersion) noexcept {
  outVersion = 0u;
  if (!fileExists(abiStampPath)) {
    return false;
  }
  FILE* fp = std::fopen(abiStampPath.c_str(), "r");
  if (!fp) {
    return false;
  }
  unsigned int parsed = 0u;
  const int got = std::fscanf(fp, "%u", &parsed);
  std::fclose(fp);
  if (got != 1) {
    return false;
  }
  outVersion = static_cast<std::uint32_t>(parsed);
  return true;
}

struct FileStatToken {
  bool valid = false;
  dev_t dev = 0;
  ino_t ino = 0;
  off_t size = 0;
  std::int64_t mtimeSec = 0;
  std::int64_t mtimeNsec = 0;
};

FileStatToken statFileToken(const std::string& path) noexcept {
  FileStatToken out{};
  if (path.empty()) return out;
  struct stat st{};
  if (::stat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) {
    return out;
  }
  out.valid = true;
  out.dev = st.st_dev;
  out.ino = st.st_ino;
  out.size = st.st_size;
  out.mtimeSec = static_cast<std::int64_t>(st.st_mtimespec.tv_sec);
  out.mtimeNsec = static_cast<std::int64_t>(st.st_mtimespec.tv_nsec);
  return out;
}

bool sameFileStatToken(const FileStatToken& a, const FileStatToken& b) noexcept {
  return a.valid && b.valid && a.dev == b.dev && a.ino == b.ino && a.size == b.size &&
         a.mtimeSec == b.mtimeSec && a.mtimeNsec == b.mtimeNsec;
}

// flock(LOCK_SH | LOCK_NB) on the immutable `<archivePath>.lock` sidecar so
// atomic ::rename() replacement of `archivePath` never splits readers/writers
// onto different inodes.
int acquireSharedLock(const std::string& path, std::chrono::milliseconds timeout) {
  const std::string lockPath = archiveLockFilePath(path);
  if (lockPath.empty()) {
    return -1;
  }
  int fd = ::open(lockPath.c_str(), O_RDONLY | O_CLOEXEC | O_CREAT, 0600);
  if (fd < 0) {
    return -1;
  }
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  while (true) {
    if (::flock(fd, LOCK_SH | LOCK_NB) == 0) {
      return fd;
    }
    if (errno != EWOULDBLOCK) {
      ::close(fd);
      return -1;
    }
    if (std::chrono::steady_clock::now() >= deadline) {
      ::close(fd);
      return -1;
    }
    std::this_thread::sleep_for(kReaderLockPoll);
  }
}

void releaseSharedLock(int fd) {
  if (fd < 0) {
    return;
  }
  ::flock(fd, LOCK_UN);
  ::close(fd);
}

// Atomically rename a damaged archive aside so the next attempt starts
// with an empty file. Best-effort — failures are silent.
void renameAside(const std::string& path, const char* suffix) {
  if (path.empty() || !suffix) {
    return;
  }
  std::string aside = path + suffix;
  // unlink any stale aside file from a prior session before rename so
  // ::rename does not silently overwrite different content on macOS.
  ::unlink(aside.c_str());
  ::rename(path.c_str(), aside.c_str());
}

void quarantineArchiveSet(const std::string& archivePath, const std::string& abiStamp,
                          const char* suffix, bool includeAbiStamp) {
  renameAside(archivePath, suffix);
  renameAside(archivePath + ".meta", suffix);
  if (includeAbiStamp) {
    renameAside(abiStamp, suffix);
  }
  for (std::uint32_t slot = 0u; slot < kMaxDeltaArchiveSlots; ++slot) {
    const std::string deltaPath = archivePath + ".delta." + std::to_string(slot);
    if (fileExists(deltaPath)) {
      renameAside(deltaPath, suffix);
    }
    const std::string deltaMeta = deltaPath + ".meta";
    if (fileExists(deltaMeta)) {
      renameAside(deltaMeta, suffix);
    }
  }
}

}  // namespace

namespace {

// Archive error code constants matching Metal's stable archive error enum
// (InvalidFile = 1 -> corrupt, UnexpectedElement = 2 -> schema mismatch).
constexpr int64_t kMetal4ArchiveErrorInvalidFile = 1;
constexpr int64_t kMetal4ArchiveErrorUnexpectedElement = 2;

enum class FailureClass {
  None,
  Corrupt,
  Schema,
};

FailureClass classifyArchiveError(int64_t errCode) {
  switch (errCode) {
    case kMetal4ArchiveErrorInvalidFile:
      return FailureClass::Corrupt;
    case kMetal4ArchiveErrorUnexpectedElement:
      return FailureClass::Schema;
    default:
      return FailureClass::None;
  }
}

}  // namespace

metal_base::MtlArchiveHandle run(metal_base::MtlDeviceRef device, const std::string& archivePath,
                                 Mode mode) {
  if (mode == Mode::Disabled || archivePath.empty()) {
    return {};
  }
  // Make sure the parent directory exists so the compile path can
  // serialize on shutdown. Cheap, idempotent.
  ensureParentDir(archivePath);

  if (mode == Mode::Lazy) {
    // Lazy: do not actively load. The compile path still writes the
    // archive on subsequent runs via shaders::Archive::~Archive.
    return {};
  }

  // Mode::Full from here on.

  if (!fileExists(archivePath)) {
    perf::countPrewarmFailureMissing();
    return {};
  }

  const int lockFd = acquireSharedLock(archivePath, kReaderLockTimeout);
  if (lockFd < 0) {
    perf::countPrewarmFailureLockBusy();
    return {};
  }

  const auto loadStart = std::chrono::steady_clock::now();
  const auto sizeBytes = fileSize(archivePath);
  const FileStatToken observedArchiveStat = statFileToken(archivePath);

  // Validate minimum archive size and dxmt9 ABI stamp BEFORE calling
  // loadMetal4Archive: MTL4ArchiveImpl::loadFromURL can crash on corrupt,
  // zero-filled, or incompatible archive files.
  constexpr std::uint64_t kMinArchiveBytes = 64;
  const std::string abiStamp = archivePath + ".abi";
  const bool fileTooSmall = (sizeBytes > 0 && sizeBytes < kMinArchiveBytes);
  const bool abiStampPresent = !fileTooSmall && fileExists(abiStamp);
  std::uint32_t stampedAbi = 0u;
  if (abiStampPresent) {
    (void)readAbiStamp(abiStamp, stampedAbi);
  }
  const bool abiMatches = !abiStampPresent || stampedAbi == kArchiveAbiVersion;
  bool outdatedFromStamp = abiStampPresent && !abiMatches;
  bool loadSucceeded = false;
  std::uint32_t failureKind = 0u;

  metal_base::MtlArchiveHandle archiveProbe;
  if (!fileTooSmall && abiMatches) {
    int64_t probeErrorCode = 0;
    if (auto loaded = metal_async::loadMetal4Archive(device, archivePath)) {
      archiveProbe = std::move(*loaded);
      loadSucceeded = static_cast<bool>(archiveProbe);
    } else if (loaded.error().kind == metal_async::ArchiveLoadError::Kind::MetalError) {
      probeErrorCode = loaded.error().code;
    }
    const auto failure = classifyArchiveError(probeErrorCode);
    if (failure == FailureClass::Corrupt) {
      failureKind = 1u;
    } else if (failure == FailureClass::Schema) {
      failureKind = 2u;
    }
  }

  const auto remediation = pipeline::generated::classifyArchiveRemediation(
      /*fileExists=*/true, fileTooSmall, abiStampPresent, abiMatches, loadSucceeded, failureKind);
  const bool classifiedFailure =
      remediation == pipeline::generated::ArchiveRemediationAction::RenameCorrupt ||
      remediation == pipeline::generated::ArchiveRemediationAction::RenameOutdated;
  if (remediation == pipeline::generated::ArchiveRemediationAction::RenameCorrupt) {
    perf::countPrewarmFailureCorrupt();
  } else if (remediation == pipeline::generated::ArchiveRemediationAction::RenameOutdated) {
    perf::countPrewarmFailureSchema();
  }

  if (!classifiedFailure) {
    const auto setBytes = totalArchiveSetBytes(archivePath);
    perf::countPrewarmEntriesLoaded(sizeBytes > 0 ? 1u : 0u);
    perf::countArchiveBytes(setBytes > 0u ? setBytes : sizeBytes);
    // Refresh base archive mtime so warm sessions that compile zero new PSOs
    // remain marked as recently used for LRU cache pruning.
    (void)::utimes(archivePath.c_str(), nullptr);
  }

  const auto loadEnd = std::chrono::steady_clock::now();
  perf::countPrewarmLoadCpuTime(static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::nanoseconds>(loadEnd - loadStart).count()));

  releaseSharedLock(lockFd);

  // Never mutate archive/stamp files while holding LOCK_SH: upgrade to an
  // exclusive lock on the immutable `<path>.lock` sidecar after releasing LOCK_SH.
  if (remediation != pipeline::generated::ArchiveRemediationAction::None) {
    ExclusiveArchiveLock exLock(archivePath);
    if (exLock.locked()) {
      if (remediation == pipeline::generated::ArchiveRemediationAction::RenameCorrupt) {
        // C37: re-validate under the exclusive lock so a concurrent writer that
        // finished between releasing LOCK_SH and acquiring LOCK_EX does not
        // have its newly written valid archive quarantined as `.corrupt`.
        if (!metal_async::validateArchiveFileIntegrity(archivePath)) {
          quarantineArchiveSet(archivePath, abiStamp, ".corrupt", /*includeAbiStamp=*/false);
        }
      } else if (remediation == pipeline::generated::ArchiveRemediationAction::RenameOutdated) {
        // W0.6: re-validate under LOCK_EX so a concurrent upgrade between
        // releasing LOCK_SH and acquiring LOCK_EX is not quarantined.
        bool stillOutdated = true;
        if (outdatedFromStamp) {
          std::uint32_t stampedNow = 0u;
          if (readAbiStamp(abiStamp, stampedNow) && stampedNow == kArchiveAbiVersion &&
              metal_async::validateArchiveFileIntegrity(archivePath)) {
            stillOutdated = false;
          }
        } else {
          const FileStatToken currentStat = statFileToken(archivePath);
          if (!sameFileStatToken(observedArchiveStat, currentStat) &&
              metal_async::validateArchiveFileIntegrity(archivePath)) {
            stillOutdated = false;
          }
        }
        if (stillOutdated) {
          quarantineArchiveSet(archivePath, abiStamp, ".outdated", /*includeAbiStamp=*/true);
        }
      } else if (remediation == pipeline::generated::ArchiveRemediationAction::WriteAbiStamp) {
        const std::string tmpStamp = abiStamp + ".tmp." + std::to_string(::getpid());
        if (FILE* fp = std::fopen(tmpStamp.c_str(), "w"); fp) {
          const int wrote = std::fprintf(fp, "%u", static_cast<unsigned>(kArchiveAbiVersion));
          const int flushed = std::fflush(fp);
          std::fclose(fp);
          if (wrote > 0 && flushed == 0) {
            (void)::rename(tmpStamp.c_str(), abiStamp.c_str());
          } else {
            (void)::unlink(tmpStamp.c_str());
          }
        }
      }
    }
  }

  if (classifiedFailure && archiveProbe) {
    metal_async::releaseMetal4ArchiveDeltas(metal_base::MtlArchiveRef{archiveProbe.handle});
    archiveProbe.reset();
  }

  // Prefer the stable `dxmt9-archive` log token so triage tools can
  // filter on it without grepping the prewarm internals.
  dxmt9::util::logf(dxmt9::util::LogLevel::Info, "dxmt9-archive",
                    "prewarm done: path=\"%s\" mode=%s bytes=%llu%s", archivePath.c_str(),
                    modeName(mode), static_cast<unsigned long long>(sizeBytes),
                    classifiedFailure ? " (renamed-aside)" : "");

  return classifiedFailure ? metal_base::MtlArchiveHandle{} : std::move(archiveProbe);
}

// ---------------------------------------------------------------------
// R-BACK-3.9 — size guard.
// ---------------------------------------------------------------------

std::optional<std::uint64_t> parseMaxPrewarmMb(const char* env) noexcept {
  if (!env || env[0] == '\0') {
    return std::nullopt;
  }
  char* end = nullptr;
  errno = 0;
  const auto parsed = std::strtoull(env, &end, 10);
  if (end == env || errno == ERANGE || parsed == 0) {
    return std::nullopt;
  }
  return static_cast<std::uint64_t>(parsed);
}

std::uint64_t resolveMaxPrewarmBytes() {
  const auto env = util::getenvOptionalString("DXMT9_ARCHIVE_MAX_PREWARM_MB");
  const auto mb = parseMaxPrewarmMb(env ? env->c_str() : nullptr).value_or(kDefaultMaxPrewarmMb);
  return mb * (1ull << 20);
}

bool shouldDemoteForSize(std::uint64_t archiveBytes, std::uint64_t maxPrewarmBytes) noexcept {
  return archiveBytes > maxPrewarmBytes;
}

bool shouldEnableSessionCompaction(const CompactionTriggerInput& input) noexcept {
  return pipeline::generated::shouldEnableSessionCompaction(
      input.explicitRequest, input.populatedDeltaSlots, kMaxDeltaArchiveSlots,
      input.totalDeltaBytes, input.baseBytes);
}

bool shouldCommitCompactedBase(const CompactionCommitInput& input) noexcept {
  return pipeline::generated::shouldCommitCompactedBase(
      input.compactionSessionActive, input.capturedPipelines, input.minCapturedForCommit);
}

bool shouldPromoteCompactedBaseBytes(const CompactionPromoteBytesInput& input) noexcept {
  return pipeline::generated::shouldPromoteCompactedBaseBytes(
      input.candidateBytes, input.existingBaseBytes, input.maxExistingDeltaBytes,
      input.minRetentionPercent);
}

std::uint64_t computeCompactionMinCapturedForArchive(const std::string& basePath,
                                                     std::uint64_t minCapturedBase,
                                                     std::uint64_t minRetentionPercent) noexcept {
  if (basePath.empty()) {
    return minCapturedBase;
  }
  const std::uint64_t existingBaseBytes = fileSize(basePath);
  const std::uint64_t existingBasePsoCount = metal_async::readArchiveMetaPsoCount(basePath);
  std::uint64_t maxExistingDeltaBytes = 0u;
  std::uint64_t maxExistingDeltaPsoCount = 0u;
  for (std::uint32_t slot = 0u; slot < kMaxDeltaArchiveSlots; ++slot) {
    const std::string deltaPath = basePath + ".delta." + std::to_string(slot);
    const std::uint64_t dBytes = fileSize(deltaPath);
    if (dBytes > maxExistingDeltaBytes) {
      maxExistingDeltaBytes = dBytes;
    }
    const std::uint64_t dPso = metal_async::readArchiveMetaPsoCount(deltaPath);
    if (dPso > maxExistingDeltaPsoCount) {
      maxExistingDeltaPsoCount = dPso;
    }
  }
  return pipeline::generated::compactionMinCapturedForCommit(
      minCapturedBase, existingBasePsoCount, maxExistingDeltaPsoCount, existingBaseBytes,
      maxExistingDeltaBytes, minRetentionPercent);
}

std::uint64_t totalArchiveSetBytes(const std::string& basePath) noexcept {
  if (basePath.empty()) {
    return 0u;
  }
  std::uint64_t total = fileSize(basePath);
  for (std::uint32_t slot = 0u; slot < kMaxDeltaArchiveSlots; ++slot) {
    total += fileSize(basePath + ".delta." + std::to_string(slot));
  }
  return total;
}

// ---------------------------------------------------------------------
// R-BACK-3.9 — async load orchestration delegated to ArchiveCoordinator.
// ---------------------------------------------------------------------

bool archiveLoadInFlight() noexcept {
  return pipeline::ArchiveCoordinator::instance().anyLoadInFlight();
}

bool archiveLoadInFlightForDevice(metal_base::MtlDeviceRef device) noexcept {
  return pipeline::ArchiveCoordinator::instance().loadInFlightForDevice(device);
}

void waitForInFlightLoad(std::uint32_t maxWaitMs) noexcept {
  pipeline::ArchiveCoordinator::instance().waitForInFlightLoad(maxWaitMs);
}

metal_base::MtlArchiveHandle loadedArchiveForDevice(metal_base::MtlDeviceRef device) noexcept {
  return pipeline::ArchiveCoordinator::instance().loadedArchiveForDevice(device);
}

void clearLoadedArchiveForDevice(metal_base::MtlDeviceRef device) noexcept {
  metal_base::MtlArchiveHandle released =
      pipeline::ArchiveCoordinator::instance().takeLoadedArchiveForDevice(device);
  if (released) {
    metal_async::releaseMetal4ArchiveDeltas(metal_base::MtlArchiveRef{released.handle});
  }
}

void noteArchiveEntryCompiled() noexcept {
  pipeline::ArchiveCoordinator::instance().noteEntryCompiled();
}

void noteArchiveEntryCompiled(metal_base::MtlDeviceRef device) noexcept {
  pipeline::ArchiveCoordinator::instance().noteEntryCompiled(device);
}

std::uint64_t archiveEntriesCompiledTotal() noexcept {
  return pipeline::ArchiveCoordinator::instance().entriesCompiledTotal();
}

std::uint64_t archiveEntriesCompiledForDevice(metal_base::MtlDeviceRef device) noexcept {
  return pipeline::ArchiveCoordinator::instance().entriesCompiledForDevice(device);
}

std::thread beginAsyncFullLoad(metal_base::MtlDeviceRef device, std::string archivePath,
                               std::function<void(metal_base::MtlArchiveHandle)> onAttach,
                               bool* outDemotedBySize) {
  if (outDemotedBySize) {
    *outDemotedBySize = false;
  }
  if (archivePath.empty()) {
    if (onAttach) {
      onAttach({});
    }
    return {};
  }
  ensureParentDir(archivePath);
  pipeline::ArchiveCoordinator::instance().beginAsyncLoad(device);

  const auto maxPrewarmBytes = resolveMaxPrewarmBytes();
  const auto sizeBytes = totalArchiveSetBytes(archivePath);
  if (shouldDemoteForSize(sizeBytes, maxPrewarmBytes)) {
    if (outDemotedBySize) {
      *outDemotedBySize = true;
    }
    perf::countPrewarmDemotedBySize();
    dxmt9::util::logf(dxmt9::util::LogLevel::Warn, "dxmt9-archive",
                      "prewarm demoted: path=\"%s\" bytes=%llu max_bytes=%llu "
                      "(DXMT9_ARCHIVE_MAX_PREWARM_MB) — skipping Full load, "
                      "falling back to lazy-equivalent compile-and-write",
                      archivePath.c_str(), static_cast<unsigned long long>(sizeBytes),
                      static_cast<unsigned long long>(maxPrewarmBytes));
    if (onAttach) {
      onAttach({});
    }
    pipeline::ArchiveCoordinator::instance().finishAsyncLoadWithoutAttach(device);
    return {};
  }

  return std::thread(
      [device, archivePath = std::move(archivePath), onAttach = std::move(onAttach)]() mutable {
        const auto start = std::chrono::steady_clock::now();
        auto loaded = run(device, archivePath, Mode::Full);
        metal_base::MtlArchiveHandle coordCopy = loaded;
        if (onAttach) {
          onAttach(std::move(loaded));
        }
        const auto elapsed = std::chrono::steady_clock::now() - start;
        perf::countPrewarmAsyncCompletionCpuTime(static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed).count()));
        pipeline::ArchiveCoordinator::instance().finishAsyncLoad(device, std::move(coordCopy));
        pruneCacheOnceForArchive(archivePath);
      });
}

// ---------------------------------------------------------------------
// R-BACK-3.10 — milestone save.
// ---------------------------------------------------------------------

bool shouldMilestoneSave(const MilestoneState& state, std::uint64_t presentMilestone,
                         std::uint64_t quiescencePresents,
                         std::uint64_t reArmBatchEntries) noexcept {
  return pipeline::generated::shouldMilestoneSave(
      state.savePoisoned, state.presentCount, state.lastNewEntryPresent,
      state.entriesAddedThisSession, state.entriesAddedAtLastSave,
      static_cast<std::uint64_t>(state.savesPerformed), presentMilestone, quiescencePresents,
      reArmBatchEntries);
}

// ---------------------------------------------------------------------
// R-BACK-3.10 — write-side POSIX flock (LOCK_EX).
// ---------------------------------------------------------------------

int acquireArchiveWriteLock(const std::string& path) {
  const std::string lockPath = archiveLockFilePath(path);
  if (lockPath.empty()) {
    return -1;
  }
  // Lock the immutable `<archivePath>.lock` sidecar so atomic ::rename() of
  // `path` never drops cross-process mutual exclusion onto a stale inode.
  int fd = ::open(lockPath.c_str(), O_RDONLY | O_CLOEXEC | O_CREAT, 0600);
  if (fd < 0) {
    return -1;
  }
  const auto deadline = std::chrono::steady_clock::now() + kReaderLockTimeout;
  while (true) {
    if (::flock(fd, LOCK_EX | LOCK_NB) == 0) {
      return fd;
    }
    if (errno != EWOULDBLOCK) {
      ::close(fd);
      return -1;
    }
    if (std::chrono::steady_clock::now() >= deadline) {
      ::close(fd);
      return -1;
    }
    std::this_thread::sleep_for(kReaderLockPoll);
  }
}

void releaseArchiveWriteLock(int fd) {
  if (fd < 0) {
    return;
  }
  ::flock(fd, LOCK_UN);
  ::close(fd);
}

ClearCacheResult clearShaderArchiveCache(const std::string& archivePath) {
  ClearCacheResult result{};
  if (archivePath.empty()) {
    return result;
  }
  result.attempted = true;

  std::error_code ec;
  const std::filesystem::path target(archivePath);
  const std::filesystem::path dir = target.parent_path();
  if (dir.empty() || !std::filesystem::is_directory(dir, ec) || ec) {
    return result;
  }

  // Acquire a non-blocking exclusive lock on the immutable `<archivePath>.lock`
  // sidecar so we never delete an archive another live process is reading/writing.
  const std::string lockPath = archiveLockFilePath(archivePath);
  int lockFd = -1;
  if (!lockPath.empty()) {
    lockFd = ::open(lockPath.c_str(), O_RDONLY | O_CLOEXEC | O_CREAT, 0600);
    if (lockFd >= 0) {
      if (::flock(lockFd, LOCK_EX | LOCK_NB) != 0) {
        const int err = errno;
        ::close(lockFd);
        if (err == EWOULDBLOCK) {
          result.contended = true;
          util::logf(util::LogLevel::Warn, "dxmt9-archive",
                     "shader cache clear skipped: archive lock busy for \"%s\"; "
                     "falling back to compile-only",
                     archivePath.c_str());
          return result;
        }
        lockFd = -1;
      }
    }
  }

  for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
    if (ec) {
      break;
    }
    if (!entry.is_regular_file(ec) || ec) {
      continue;
    }
    const std::string name = entry.path().filename().string();
    if (!name.starts_with("dxmt9-shaders-v") ||
        name.find(".metallib-archive") == std::string::npos ||
        name.ends_with(".metallib-archive.lock")) {
      continue;
    }
    std::uint64_t bytes = entry.file_size(ec);
    if (ec) {
      bytes = 0;
      ec.clear();
    }
    if (::unlink(entry.path().c_str()) == 0) {
      ++result.filesRemoved;
      result.bytesFreed += bytes;
    }
  }

  if (lockFd >= 0) {
    ::flock(lockFd, LOCK_UN);
    ::close(lockFd);
  }
  util::logf(util::LogLevel::Info, "dxmt9-archive",
             "shader cache cleared in \"%s\": removed=%u freed_bytes=%llu", dir.string().c_str(),
             static_cast<unsigned>(result.filesRemoved),
             static_cast<unsigned long long>(result.bytesFreed));
  return result;
}

namespace {

constexpr std::string_view kArchivePrefix = "dxmt9-shaders-v";
constexpr std::string_view kArchiveMarker = ".metallib-archive";

std::string canonicalArchiveBaseName(std::string_view filename) {
  if (!filename.starts_with(kArchivePrefix)) {
    return {};
  }
  const auto markerPos = filename.find(kArchiveMarker);
  if (markerPos == std::string_view::npos) {
    return {};
  }
  return std::string(filename.substr(0u, markerPos + kArchiveMarker.size()));
}

bool isQuarantinedArchiveFile(std::string_view filename) noexcept {
  return filename.ends_with(".corrupt") || filename.ends_with(".outdated");
}

}  // namespace

std::optional<std::uint64_t> parseMaxCacheTotalMb(const char* env) noexcept {
  if (!env || env[0] == '\0') {
    return std::nullopt;
  }
  if (!std::isdigit(static_cast<unsigned char>(env[0]))) {
    return std::nullopt;
  }
  char* end = nullptr;
  errno = 0;
  const unsigned long long parsed = std::strtoull(env, &end, 10);
  if (end == env || errno == ERANGE || (end && *end != '\0')) {
    return std::nullopt;
  }
  return static_cast<std::uint64_t>(parsed);
}

std::uint64_t resolveMaxCacheTotalBytes() {
  const auto env = util::getenvOptionalString("DXMT9_CACHE_MAX_TOTAL_MB");
  const auto mb =
      parseMaxCacheTotalMb(env ? env->c_str() : nullptr).value_or(kDefaultMaxCacheTotalMb);
  if (mb == 0u) {
    return 0u;
  }
  constexpr std::uint64_t kBytesPerMb = 1ull << 20;
  if (mb > std::numeric_limits<std::uint64_t>::max() / kBytesPerMb) {
    return std::numeric_limits<std::uint64_t>::max();
  }
  return mb * kBytesPerMb;
}

PruneCacheResult pruneShaderArchiveCacheLru(const std::string& cacheDir,
                                            std::uint64_t maxTotalBytes,
                                            const std::string& protectedArchivePath) {
  PruneCacheResult result{};
  if (cacheDir.empty()) {
    return result;
  }
  std::error_code ec;
  const std::filesystem::path dir(cacheDir);
  if (!std::filesystem::is_directory(dir, ec) || ec) {
    return result;
  }
  result.attempted = true;

  std::string protectedBase;
  if (!protectedArchivePath.empty()) {
    protectedBase =
        canonicalArchiveBaseName(std::filesystem::path(protectedArchivePath).filename().string());
  }

  struct ArchiveGroup {
    std::string baseName;
    std::vector<std::pair<std::filesystem::path, std::uint64_t>> files;
    std::uint64_t totalBytes = 0u;
    std::int64_t maxMtimeSec = 0;
    std::int64_t maxMtimeNsec = 0;
    bool hasMtime = false;
    bool hasLiveArchiveFile = false;
    bool isProtected = false;
  };

  std::map<std::string, ArchiveGroup> groups;
  std::uint64_t totalBytesBefore = 0u;

  for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
    if (ec) {
      break;
    }
    if (!entry.is_regular_file(ec) || ec) {
      ec.clear();
      continue;
    }
    const std::string name = entry.path().filename().string();
    if (name.ends_with(".metallib-archive.lock")) {
      continue;
    }
    const std::string baseName = canonicalArchiveBaseName(name);
    if (baseName.empty()) {
      continue;
    }
    struct stat st{};
    if (::stat(entry.path().c_str(), &st) != 0 || !S_ISREG(st.st_mode)) {
      continue;
    }
    const auto bytes = static_cast<std::uint64_t>(st.st_size > 0 ? st.st_size : 0);
    const auto mSec = static_cast<std::int64_t>(st.st_mtimespec.tv_sec);
    const auto mNsec = static_cast<std::int64_t>(st.st_mtimespec.tv_nsec);

    auto& group = groups[baseName];
    if (group.baseName.empty()) {
      group.baseName = baseName;
      group.isProtected = (!protectedBase.empty() && baseName == protectedBase);
    }
    group.files.emplace_back(entry.path(), bytes);
    group.totalBytes += bytes;
    totalBytesBefore += bytes;
    if (!group.hasMtime || mSec > group.maxMtimeSec ||
        (mSec == group.maxMtimeSec && mNsec > group.maxMtimeNsec)) {
      group.hasMtime = true;
      group.maxMtimeSec = mSec;
      group.maxMtimeNsec = mNsec;
    }
    if (!isQuarantinedArchiveFile(name)) {
      group.hasLiveArchiveFile = true;
    }
  }

  result.totalBytesBefore = totalBytesBefore;
  result.totalBytesAfter = totalBytesBefore;
  if (maxTotalBytes == 0u || totalBytesBefore <= maxTotalBytes) {
    return result;
  }

  std::vector<ArchiveGroup*> candidates;
  candidates.reserve(groups.size());
  for (auto& [_, group] : groups) {
    if (!group.isProtected) {
      candidates.push_back(&group);
    }
  }
  std::sort(candidates.begin(), candidates.end(), [](const ArchiveGroup* a, const ArchiveGroup* b) {
    if (a->hasLiveArchiveFile != b->hasLiveArchiveFile) {
      return !a->hasLiveArchiveFile;
    }
    if (a->maxMtimeSec != b->maxMtimeSec) {
      return a->maxMtimeSec < b->maxMtimeSec;
    }
    if (a->maxMtimeNsec != b->maxMtimeNsec) {
      return a->maxMtimeNsec < b->maxMtimeNsec;
    }
    return a->baseName < b->baseName;
  });

  std::uint64_t remainingBytes = totalBytesBefore;
  for (const ArchiveGroup* group : candidates) {
    if (remainingBytes <= maxTotalBytes) {
      break;
    }
    const std::string basePath = (dir / group->baseName).string();
    const std::string lockPath = archiveLockFilePath(basePath);
    const int lockFd = ::open(lockPath.c_str(), O_RDONLY | O_CLOEXEC | O_CREAT, 0600);
    if (lockFd < 0) {
      ++result.setsSkippedLocked;
      continue;
    }
    if (::flock(lockFd, LOCK_EX | LOCK_NB) != 0) {
      ::close(lockFd);
      ++result.setsSkippedLocked;
      continue;
    }
    std::uint32_t removedInSet = 0u;
    for (const auto& [filePath, bytes] : group->files) {
      if (::unlink(filePath.c_str()) == 0) {
        ++removedInSet;
        ++result.filesRemoved;
        result.bytesFreed += bytes;
        remainingBytes = (remainingBytes >= bytes) ? (remainingBytes - bytes) : 0u;
      }
    }
    if (removedInSet > 0u) {
      ++result.setsRemoved;
    }
    ::flock(lockFd, LOCK_UN);
    ::close(lockFd);
  }

  result.totalBytesAfter = remainingBytes;
  if (result.filesRemoved > 0u) {
    util::logf(util::LogLevel::Info, "dxmt9-archive",
               "shader cache LRU prune: dir=\"%s\" sets=%u files=%u skipped_locked=%u "
               "freed_bytes=%llu remaining_bytes=%llu limit_bytes=%llu",
               cacheDir.c_str(), static_cast<unsigned>(result.setsRemoved),
               static_cast<unsigned>(result.filesRemoved),
               static_cast<unsigned>(result.setsSkippedLocked),
               static_cast<unsigned long long>(result.bytesFreed),
               static_cast<unsigned long long>(result.totalBytesAfter),
               static_cast<unsigned long long>(maxTotalBytes));
  }
  return result;
}

void pruneCacheOnceForArchive(const std::string& archivePath) noexcept {
  if (archivePath.empty()) {
    return;
  }
  static std::atomic<bool> prunedOnce{false};
  if (prunedOnce.exchange(true, std::memory_order_acq_rel)) {
    return;
  }
  try {
    const std::uint64_t limitBytes = resolveMaxCacheTotalBytes();
    if (limitBytes == 0u) {
      return;
    }
    const std::string dir = std::filesystem::path(archivePath).parent_path().string();
    if (!dir.empty()) {
      (void)pruneShaderArchiveCacheLru(dir, limitBytes, archivePath);
    }
  } catch (...) {
  }
}

}  // namespace dxmt9::archive_prewarm
