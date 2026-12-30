#pragma once

// R-BACK-3.7 / R-BACK-3.8 / R-BACK-3.9 / R-BACK-3.10 / R-BACK-3.11 /
// R-BACK-4.8 — MTL4Archive prewarming with cross-process safety.
//
// This module owns:
//   * Resolution of the per-(ABI, GPU-family) archive path under cache_root.
//   * Selection of the prewarm mode (full / lazy / disabled) from build
//     defaults overridable by the DXMT9_PREWARM env var.
//   * Cross-process POSIX flock contract (LOCK_EX for serializeToURL,
//     LOCK_SH with bounded retry for the load read).
//   * Graceful failure handling per design §6.1: missing → empty start;
//     corrupt/schema → rename to *.corrupt / *.outdated and start empty;
//     lock_busy beyond 100 ms → fall through to compile-only.
//   * R-BACK-3.9 — a configurable size guard (DXMT9_ARCHIVE_MAX_PREWARM_MB)
//     plus the async-load orchestration that keeps a successful `Full`
//     prewarm off the device-init critical path, and the process-scoped
//     backfill queue that preserves pipeline-cache archive writes which
//     raced the in-flight load.
//   * R-BACK-3.10 — the pure `shouldMilestoneSave` decision plus the
//     write-side LOCK_EX helpers `dxmt9::shaders::Archive` uses to persist
//     the archive mid-session without waiting for clean shutdown.
//   * Calls into the pre-existing perf::countPrewarm* counter slots.
//
// R-BACK-3.9 contract: device init must never block on archive I/O for a
// successful `Full` prewarm. Deserializing the Metal 4 `.metallib-archive`
// runs on a background thread started by beginAsyncFullLoad(). Until that
// thread calls its completion callback, the archive handle stays empty/falsy,
// falling back cleanly to fresh MTL4Compiler compilation. Once loaded,
// `dxmt9::shaders::Archive` attaches the MTL4Archive and rolling `.delta.0..3`
// compaction persists new PSOs under `SerializerGate` (shared/exclusive R/W
// lock) and cross-process POSIX `flock`.

#include "metal_base/dxmt9_objc_handle.hpp"

#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <thread>

namespace dxmt9::archive_prewarm {

// dxmt9 archive ABI version. Bump whenever the MSL emitter output, the
// variant-key encoding, the MTL4Archive schema we depend on, or the
// FFP key bit layout changes. Embedded into the filename so a version
// drift never reads from a stale archive. Keep this in step with
// pipeline::kShaderEmitterVersion / kShaderSourceLayoutVersion when those
// source-identity fields change the generated MSL contract.
inline constexpr std::uint32_t kArchiveAbiVersion = 24;

// R-BACK-3.8 — prewarm mode selection.
enum class Mode {
  Disabled,  // never read or write the archive (debug)
  Lazy,      // skip the load step, but still configure path/lock; compile
             // path writes the archive on subsequent runs (dev default)
  Full,      // load the archive at device init and populate caches
             // (shipping default)
};

// Build-default prewarm mode. dxmt9's meson tree has no `dev_build`
// option at the time of writing, so we branch on the standard `NDEBUG`
// macro that release builds normally `#define`: shipping builds default
// to Mode::Full (warm caches → fewer cold compiles on the first frame),
// debug / unoptimized builds default to Mode::Lazy (skip the load step,
// keeps device init off the I/O critical path while still letting the
// compile path write the archive on shutdown). The DXMT9_PREWARM env
// var continues to override either default.
Mode buildDefaultMode();

// Final mode: env DXMT9_PREWARM=full|lazy|disabled overrides the build
// default. Unknown values fall back to the build default.
Mode resolveMode();

// Resolve `${cache_root}` per design §6.1:
//   $DXMT9_CACHE_DIR → $XDG_CACHE_HOME/dxmt9 → $HOME/Library/Caches/dxmt9
// Creates the directory (and any missing parents) on demand. Returns an
// empty string if no candidate is usable.
std::string resolveCacheRoot();

// Sanitize an executable basename (e.g. "xrEngine.exe" or
// "StreetFighterIV_Benchmark.exe") plus optional executable byte size into a
// compact lowercase filename token (e.g. "xrengine-1589248"). Including the
// executable size isolates distinct games that share generic executable names
// (e.g. "game.exe", "xrEngine.exe") while remaining invariant across install
// directory moves and Wine prefix changes. Returns an empty string when no
// usable basename token can be extracted.
std::string sanitizeAppToken(std::string_view exeBasename, std::uint64_t exeFileSize = 0u);

// Compose the archive filename:
//   ${cache_root}/dxmt9-shaders-v${ABI}.${gpu_family}[.${app_token}].metallib-archive
// `gpuFamily` should be the sanitized device-name token (lowercase,
// spaces → underscores, ASCII-only). When `appToken` is non-empty, each app
// gets an isolated archive so switching titles never exhausts another title's
// rolling delta slots or overwrites its base archive on compaction.
// `cacheRoot` may be empty, in which case the returned path is empty.
std::string composeArchivePath(const std::string& cacheRoot, const std::string& gpuFamily,
                               std::uint32_t abiVersion = kArchiveAbiVersion,
                               std::string_view appToken = {});

// Read MTLDevice.name() and sanitize it: lowercase, replace whitespace
// with '_', drop non-[a-z0-9_-.] characters. Empty input yields
// "unknown_gpu". Used as the gpu_family token in the archive filename.
std::string sanitizeGpuFamilyToken(metal_base::MtlDeviceRef device);

// Resolve the archive path for a given device using all of the above.
// Returns an empty string when prewarm is Disabled or when no cache root
// could be resolved (e.g. unwritable HOME). The returned path is also
// suitable for the existing shaders::Archive ctor.
std::string resolveArchivePath(metal_base::MtlDeviceRef device, Mode mode);

// Prewarm the archive at the given path against the given device. This
// runs the design §6.1 failure-mode table:
//   * Mode::Disabled → no-op.
//   * File missing → countPrewarmFailureMissing(); leave archive empty.
//   * File present but corrupt / schema mismatch → rename *.corrupt /
//     *.outdated, count failure class, start empty.
//   * Lock unavailable beyond 100 ms → countPrewarmFailureLockBusy();
//     fall through to compile-only.
//   * Mode::Lazy → skip load, but still validate that path is writable.
//     The compile path will write the archive on subsequent runs.
// On a successful Full load it calls countPrewarmEntriesLoaded(),
// countPrewarmLoadCpuTime(), and countArchiveBytes(). It never throws.
//
// Returns the loaded `MTL4Archive` reference produced by the
// classification probe itself — the probe already performs the real
// `loadMetal4Archive(device, path)` deserialize, so R-BACK-3.9's async caller
// (beginAsyncFullLoad) reuses this single load instead of paying for a
// second one. Mode::Disabled, Mode::Lazy, an empty path, a missing file,
// or a lock_busy timeout all return an empty reference (caller treats
// that as "archive unavailable this session", exactly like today's
// disabled/lazy behavior).
metal_base::MtlArchiveHandle run(metal_base::MtlDeviceRef device, const std::string& archivePath,
                                 Mode mode);

// Convert mode to a human-readable token for diagnostic logs. Stable
// strings: "full", "lazy", "disabled".
const char* modeName(Mode mode);

// ---------------------------------------------------------------------
// R-BACK-3.9 — size guard.
// ---------------------------------------------------------------------

// Default guard when DXMT9_ARCHIVE_MAX_PREWARM_MB is unset/unparseable/0:
// generous enough that a healthy per-app archive never trips it, but
// bounded so a probe-campaign-bloated archive (the 125 MB incident) can't
// re-block device init once Full prewarm becomes async.
inline constexpr std::uint64_t kDefaultMaxPrewarmMb = 512;

// Pure parse of the DXMT9_ARCHIVE_MAX_PREWARM_MB value. Returns nullopt
// for a null/empty/unparseable/zero string — callers substitute
// kDefaultMaxPrewarmMb in that case (matches the repo's "0/unparseable
// falls back to default" numeric-env convention).
std::optional<std::uint64_t> parseMaxPrewarmMb(const char* env) noexcept;

// Reads DXMT9_ARCHIVE_MAX_PREWARM_MB once and returns the guard in bytes
// (parseMaxPrewarmMb() result, or kDefaultMaxPrewarmMb, times 1<<20).
std::uint64_t resolveMaxPrewarmBytes();

// Pure decision: true when `archiveBytes` exceeds `maxPrewarmBytes` and
// the Full-mode load should demote to lazy behavior (skip the load,
// diagnostic log, keep the same path so an eventual save self-heals the
// oversized file) instead of paying for the deserialize.
bool shouldDemoteForSize(std::uint64_t archiveBytes, std::uint64_t maxPrewarmBytes) noexcept;

// Rolling companion delta archive slot count (`basePath + ".delta.0..7"`).
// Eight slots let a multi-scene title (milestone + shutdown deltas across
// several levels) accumulate warm PSOs without prematurely triggering base
// compaction and evicting earlier scenes' pipelines.
inline constexpr std::uint32_t kMaxDeltaArchiveSlots = 8u;

// Default minimum number of pipelines captured by MTL4PipelineDataSetSerializer
// in a compacting session before atomic base promotion is permitted (prevents a
// short-lived session from truncating a populated base archive).
inline constexpr std::uint64_t kDefaultCompactionMinCaptured = 8u;

// Default minimum fraction (percent) of the largest existing base/delta file
// that a compacted replacement base archive must reach before atomic promotion
// is allowed (prevents a short menu-only session that compiles >= 8 PSOs from
// overwriting a multi-MB gameplay archive).
inline constexpr std::uint64_t kDefaultCompactionMinRetentionPercent = 50u;

struct CompactionTriggerInput {
  std::uint32_t populatedDeltaSlots = 0u;
  std::uint64_t totalDeltaBytes = 0u;
  std::uint64_t baseBytes = 0u;
  bool explicitRequest = false;
};

struct CompactionCommitInput {
  bool compactionSessionActive = false;
  std::uint64_t capturedPipelines = 0u;
  std::uint64_t minCapturedForCommit = kDefaultCompactionMinCaptured;
};

struct CompactionPromoteBytesInput {
  std::uint64_t candidateBytes = 0u;
  std::uint64_t existingBaseBytes = 0u;
  std::uint64_t maxExistingDeltaBytes = 0u;
  std::uint64_t minRetentionPercent = kDefaultCompactionMinRetentionPercent;
};

// Pure decision: true when a session loading `base + .delta.0..3` should route
// PSO lookups through MTL4Compiler+lookupArchives so the serializer captures a
// compacted replacement base archive for shutdown promotion.
bool shouldEnableSessionCompaction(const CompactionTriggerInput& input) noexcept;

// Pure decision: true when a compacting session captured enough pipelines to
// atomically replace `base` and reclaim `.delta.0..3` without truncating a warm
// archive on a short-lived run.
bool shouldCommitCompactedBase(const CompactionCommitInput& input) noexcept;

// Pure decision: true when a serialized replacement base archive meets the
// byte-retention floor relative to the existing base and delta files.
bool shouldPromoteCompactedBaseBytes(const CompactionPromoteBytesInput& input) noexcept;

// Computes the scaled minimum captured PSO count required before committing a
// compacted replacement base archive, using `.meta` PSO counts when present
// and falling back to existing archive byte sizes otherwise.
std::uint64_t computeCompactionMinCapturedForArchive(
    const std::string& basePath, std::uint64_t minCapturedBase = kDefaultCompactionMinCaptured,
    std::uint64_t minRetentionPercent = kDefaultCompactionMinRetentionPercent) noexcept;

// Sums the on-disk byte size of `basePath` plus any populated `.delta.0..3`
// companion files. Missing/unreadable files contribute 0.
std::uint64_t totalArchiveSetBytes(const std::string& basePath) noexcept;

// ---------------------------------------------------------------------
// R-BACK-3.9 — async load orchestration.
// ---------------------------------------------------------------------

// Begins the async Full-mode prewarm. Synchronously stat()s `archivePath`
// (cheap) and, when shouldDemoteForSize() trips, counts
// countPrewarmDemotedBySize(), logs one warning, and invokes `onAttach`
// with an empty reference without spawning a thread (the demoted case
// never attempts the expensive deserialize). Otherwise spawns and RETURNS
// a joinable std::thread that calls run(device, archivePath, Mode::Full)
// and invokes `onAttach` with the result. The caller
// (dxmt9::shaders::Archive) owns the returned thread and MUST join() it
// before the object that `onAttach` captures is destroyed — join()ing at
// shutdown may block briefly on in-flight I/O, which is an accepted
// trade-off (shutdown, not device-init, per R-BACK-3.9's scope).
//
// Sets archiveLoadInFlight() to true for the duration (from this call
// until `onAttach` completes), including the synchronous demoted-by-size path.
std::thread beginAsyncFullLoad(metal_base::MtlDeviceRef device, std::string archivePath,
                               std::function<void(metal_base::MtlArchiveHandle)> onAttach,
                               bool* outDemotedBySize = nullptr);

// True while a beginAsyncFullLoad() call has not yet finished attaching.
// Process-scoped: dxmt9 hosts one shader archive per device, letting
// pipeline-cache workers query load state without needing a reference back to
// the owning `shaders::Archive` object.
bool archiveLoadInFlight() noexcept;
bool archiveLoadInFlightForDevice(metal_base::MtlDeviceRef device) noexcept;
// Bounded wait for an in-flight async archive load before triggering cold PSO
// compilation on early startup draws. Returns immediately if no load is active.
void waitForInFlightLoad(std::uint32_t maxWaitMs) noexcept;
// Returns a retained handle to the archive most recently loaded via
// beginAsyncFullLoad() for `device`, or empty if none is loaded for `device`.
// Thread-safe and lifetime-safe for detached compile/prefetch workers.
metal_base::MtlArchiveHandle loadedArchiveForDevice(metal_base::MtlDeviceRef device) noexcept;
void clearLoadedArchiveForDevice(metal_base::MtlDeviceRef device) noexcept;

// R-BACK-3.10 quiescence-window activity signal. Called once per
// pipeline-cache compile-miss submission (regardless of pending/attached
// archive state or eventual compile success) so `Archive::notePresent()`
// can tell "new archive entries are still arriving" apart from "the
// compile set has stabilized".
void noteArchiveEntryCompiled() noexcept;
void noteArchiveEntryCompiled(metal_base::MtlDeviceRef device) noexcept;
std::uint64_t archiveEntriesCompiledTotal() noexcept;
std::uint64_t archiveEntriesCompiledForDevice(metal_base::MtlDeviceRef device) noexcept;

// ---------------------------------------------------------------------
// R-BACK-3.10 — milestone save.
// ---------------------------------------------------------------------

inline constexpr std::uint64_t kDefaultMilestonePresents = 300;
inline constexpr std::uint64_t kDefaultQuiescencePresents = 120;
// Minimum count of newly-compiled entries since the first mid-session
// save required to arm a second one ("a later large batch of new entries
// arrives" per R-BACK-3.10). Chosen well above normal per-scene trickle
// (a handful of one-off PSOs) so the second save is reserved for a
// genuinely new content area (level load, new effect), not steady-state
// noise.
inline constexpr std::uint64_t kDefaultReArmBatchEntries = 50;

// Pure value-transform state for the milestone-save decision. Owned by
// `dxmt9::shaders::Archive` (one instance per archive); passed by value
// so the decision function has no side effects and is unit-testable
// without a live Archive/Metal device.
struct MilestoneState {
  // Presents observed since this Archive was constructed.
  std::uint64_t presentCount = 0;
  // presentCount value the last time archiveEntriesCompiledTotal() moved
  // (0 = never observed a new entry yet).
  std::uint64_t lastNewEntryPresent = 0;
  // Snapshot of archiveEntriesCompiledTotal() as of the most recent
  // notePresent() call.
  std::uint64_t entriesAddedThisSession = 0;
  // entriesAddedThisSession value as of the most recent successful save.
  std::uint64_t entriesAddedAtLastSave = 0;
  // Saves already performed by this Archive instance this process.
  std::uint32_t savesPerformed = 0;
  // R-BACK-3.11 — true when this session's shader debug-env key is
  // non-default; all saves must be skipped regardless of the other
  // fields.
  bool savePoisoned = false;
};

// True when a mid-session save is due right now, given `state`. Rules
// (R-BACK-3.10):
//   * savePoisoned → never (R-BACK-3.11).
//   * No new entries since the last save → never (nothing to persist).
//   * presentCount must have reached `presentMilestone`.
//   * The compile set must be quiescent: at least `quiescencePresents`
//     presents must have elapsed since the last new entry arrived.
//   * savesPerformed == 0 → yes (the first bounded mid-session save).
//   * savesPerformed == 1 → yes only if at least `reArmBatchEntries` new
//     entries arrived since the first save (a genuinely new batch).
//   * savesPerformed >= 2 → never (bounded to at most two per process).
bool shouldMilestoneSave(const MilestoneState& state,
                         std::uint64_t presentMilestone = kDefaultMilestonePresents,
                         std::uint64_t quiescencePresents = kDefaultQuiescencePresents,
                         std::uint64_t reArmBatchEntries = kDefaultReArmBatchEntries) noexcept;

// ---------------------------------------------------------------------
// R-BACK-3.10 — write-side POSIX flock (LOCK_EX). Mirrors the existing
// LOCK_SH reader contract (see run()'s implementation) but for writers,
// filling the gap between specs/backend/spec.md §6.1's documented
// "Writers acquire LOCK_EX on the archive file before serializeToURL:"
// design intent and the pre-R-BACK-3.10 code, which had no writer-side
// lock at all. `serializeToURL:`'s own atomic temp-file-plus-rename
// behavior (also documented in spec.md §6.1) is unchanged — this only
// adds the missing cross-process mutual exclusion around it.
// ---------------------------------------------------------------------

// Same bounded-retry contract as the reader lock (100 ms, 5 ms poll).
// Returns an owned fd on success, or -1 if the lock could not be
// acquired within `timeout` (or the path is empty / can't be opened).
// The fd must later be passed to releaseArchiveWriteLock().
int acquireArchiveWriteLock(const std::string& path);
void releaseArchiveWriteLock(int fd);

class ExclusiveArchiveLock {
public:
  explicit ExclusiveArchiveLock(const std::string& path) noexcept
      : fd_(acquireArchiveWriteLock(path)) {}
  ExclusiveArchiveLock(ExclusiveArchiveLock&& other) noexcept : fd_(other.fd_) { other.fd_ = -1; }
  ExclusiveArchiveLock& operator=(ExclusiveArchiveLock&& other) noexcept {
    if (this != &other) {
      reset();
      fd_ = other.fd_;
      other.fd_ = -1;
    }
    return *this;
  }
  ~ExclusiveArchiveLock() { reset(); }

  ExclusiveArchiveLock(const ExclusiveArchiveLock&) = delete;
  ExclusiveArchiveLock& operator=(const ExclusiveArchiveLock&) = delete;

  bool locked() const noexcept { return fd_ >= 0; }
  int fd() const noexcept { return fd_; }

private:
  void reset() noexcept {
    if (fd_ >= 0) {
      releaseArchiveWriteLock(fd_);
      fd_ = -1;
    }
  }

  int fd_ = -1;
};

// R-BACK-3.25 — cold startup shader cache clearing before prewarm/load.
// Unlinks only dxmt9-owned shader archive artifacts (`dxmt9-shaders-v*
// .metallib-archive*`) under `archivePath`'s parent directory unless another
// process holds the archive flock.
struct ClearCacheResult {
  bool attempted = false;
  bool contended = false;
  std::uint32_t filesRemoved = 0;
  std::uint64_t bytesFreed = 0;
};

ClearCacheResult clearShaderArchiveCache(const std::string& archivePath);

// Total shader-archive cache budget in MiB for background LRU pruning across
// per-app archive sets under DXMT9_CACHE_DIR (`0` disables pruning).
inline constexpr std::uint64_t kDefaultMaxCacheTotalMb = 2048;

// Pure parse of DXMT9_CACHE_MAX_TOTAL_MB: null/empty/unparseable returns
// nullopt (caller substitutes kDefaultMaxCacheTotalMb); "0" returns 0
// (explicit unlimited / pruning disabled).
std::optional<std::uint64_t> parseMaxCacheTotalMb(const char* env) noexcept;

// Resolves DXMT9_CACHE_MAX_TOTAL_MB into bytes (0 = unlimited).
std::uint64_t resolveMaxCacheTotalBytes();

struct PruneCacheResult {
  bool attempted = false;
  std::uint32_t setsRemoved = 0;
  std::uint32_t filesRemoved = 0;
  std::uint32_t setsSkippedLocked = 0;
  std::uint64_t bytesFreed = 0;
  std::uint64_t totalBytesBefore = 0;
  std::uint64_t totalBytesAfter = 0;
};

// Stateless LRU pruner for dxmt9-owned shader archive sets under `cacheDir`.
// Groups files by canonical `dxmt9-shaders-v*.metallib-archive` base name,
// never unlinks `.lock` sidecars, skips `protectedArchivePath` and any set
// whose flock is busy, and evicts quarantined-only sets before live sets.
PruneCacheResult pruneShaderArchiveCacheLru(const std::string& cacheDir,
                                            std::uint64_t maxTotalBytes,
                                            const std::string& protectedArchivePath = {});

// Runs pruneShaderArchiveCacheLru() at most once per process for the parent
// directory of `archivePath` (no-op if already pruned or budget is unlimited).
void pruneCacheOnceForArchive(const std::string& archivePath) noexcept;

}  // namespace dxmt9::archive_prewarm
