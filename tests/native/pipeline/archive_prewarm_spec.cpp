// Pure-data spec for the R-BACK-3.9 / R-BACK-3.10 archive-prewarm-
// hardening value transforms declared in dxmt9_archive_prewarm.hpp:
//   * parseMaxPrewarmMb() / shouldDemoteForSize() — the
//     DXMT9_ARCHIVE_MAX_PREWARM_MB size guard.
//   * shouldMilestoneSave() — the bounded mid-session save decision,
//     including the R-BACK-3.11 savePoisoned short-circuit.
// None of these functions touch a Metal device or the filesystem, so
// this spec runs without a GPU.

#include "pipeline/archive/dxmt9_archive_coordinator.hpp"
#include "pipeline/archive/dxmt9_archive_prewarm.hpp"
#include "pipeline/archive/dxmt9_metal_async_compile.hpp"
#include "metal_base/generated/dxmt9_pipeline_policy_tables.generated.hpp"

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <fcntl.h>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

namespace {

using dxmt9::archive_prewarm::CompactionCommitInput;
using dxmt9::archive_prewarm::CompactionPromoteBytesInput;
using dxmt9::archive_prewarm::CompactionTriggerInput;
using dxmt9::archive_prewarm::composeArchivePath;
using dxmt9::archive_prewarm::kArchiveAbiVersion;
using dxmt9::archive_prewarm::kDefaultCompactionMinCaptured;
using dxmt9::archive_prewarm::kDefaultCompactionMinRetentionPercent;
using dxmt9::archive_prewarm::kDefaultMilestonePresents;
using dxmt9::archive_prewarm::kDefaultQuiescencePresents;
using dxmt9::archive_prewarm::kDefaultReArmBatchEntries;
using dxmt9::archive_prewarm::kMaxDeltaArchiveSlots;
using dxmt9::archive_prewarm::MilestoneState;
using dxmt9::archive_prewarm::parseMaxPrewarmMb;
using dxmt9::archive_prewarm::sanitizeAppToken;
using dxmt9::archive_prewarm::shouldCommitCompactedBase;
using dxmt9::archive_prewarm::shouldDemoteForSize;
using dxmt9::archive_prewarm::shouldEnableSessionCompaction;
using dxmt9::archive_prewarm::shouldMilestoneSave;
using dxmt9::archive_prewarm::shouldPromoteCompactedBaseBytes;
using dxmt9::archive_prewarm::totalArchiveSetBytes;

struct TestFailure : std::runtime_error {
  using std::runtime_error::runtime_error;
};

[[noreturn]] void fail(std::string message) {
  throw TestFailure(std::move(message));
}

void check(bool condition, std::string_view message) {
  if (!condition) {
    fail(std::string(message));
  }
}

// ---------------------------------------------------------------------
// parseMaxPrewarmMb — DXMT9_ARCHIVE_MAX_PREWARM_MB pure parse.
// ---------------------------------------------------------------------

void testParseNullIsNullopt() {
  check(parseMaxPrewarmMb(nullptr) == std::nullopt,
        "null env parses to nullopt (falls back to default)");
}

void testParseEmptyIsNullopt() {
  check(parseMaxPrewarmMb("") == std::nullopt, "empty-string env parses to nullopt");
}

void testParseZeroIsNullopt() {
  // "0" is documented as falling back to the default, matching the
  // repo's "0/unparseable falls back to default" numeric-env convention
  // rather than meaning "no cap".
  check(parseMaxPrewarmMb("0") == std::nullopt,
        "\"0\" parses to nullopt (falls back to default, not \"uncapped\")");
}

void testParseGarbageIsNullopt() {
  check(parseMaxPrewarmMb("not-a-number") == std::nullopt, "non-numeric env parses to nullopt");
}

void testParseValidNumber() {
  check(parseMaxPrewarmMb("256") == std::optional<std::uint64_t>(256), "\"256\" parses to 256");
}

void testParseLeadingDigitsStopAtFirstNonDigit() {
  // strtoull semantics: parses the numeric prefix, ignores trailing
  // garbage, matching every other numeric env parser in this codebase.
  check(parseMaxPrewarmMb("128MB") == std::optional<std::uint64_t>(128),
        "\"128MB\" parses the numeric prefix 128");
}

// ---------------------------------------------------------------------
// shouldDemoteForSize
// ---------------------------------------------------------------------

void testDemoteWhenOverGuard() {
  check(shouldDemoteForSize(600ull * (1ull << 20), 512ull * (1ull << 20)),
        "600 MiB archive with a 512 MiB guard demotes");
}

void testNoDemoteWhenUnderGuard() {
  check(!shouldDemoteForSize(100ull * (1ull << 20), 512ull * (1ull << 20)),
        "100 MiB archive with a 512 MiB guard does not demote");
}

void testNoDemoteWhenExactlyAtGuard() {
  // Strictly-greater comparison: exactly-at-guard is allowed through.
  check(!shouldDemoteForSize(512ull * (1ull << 20), 512ull * (1ull << 20)),
        "archive exactly at the guard does not demote");
}

void testNoDemoteWhenMissingFile() {
  check(!shouldDemoteForSize(0, 512ull * (1ull << 20)),
        "zero-byte (missing) archive never demotes");
}

// ---------------------------------------------------------------------
// shouldMilestoneSave — R-BACK-3.10 bounded mid-session save decision.
// ---------------------------------------------------------------------

MilestoneState baseState() {
  MilestoneState s{};
  s.presentCount = kDefaultMilestonePresents;
  s.lastNewEntryPresent = 1;  // quiescent: milestone - 1 >> quiescencePresents
  s.entriesAddedThisSession = 10;
  s.entriesAddedAtLastSave = 0;
  s.savesPerformed = 0;
  s.savePoisoned = false;
  return s;
}

void testNoSaveBeforeMilestonePresents() {
  MilestoneState s = baseState();
  s.presentCount = kDefaultMilestonePresents - 1;
  check(!shouldMilestoneSave(s), "present count below the milestone never saves");
}

void testNoSaveWhileStillActivelyCompiling() {
  MilestoneState s = baseState();
  // Only a handful of presents since the last new entry -> not quiescent.
  s.lastNewEntryPresent = s.presentCount - (kDefaultQuiescencePresents - 1);
  check(!shouldMilestoneSave(s), "compile set still active (not quiescent) never saves");
}

void testNoSaveWhenNoNewEntriesEver() {
  MilestoneState s = baseState();
  s.entriesAddedThisSession = 0;
  s.entriesAddedAtLastSave = 0;
  check(!shouldMilestoneSave(s), "no archive entries compiled this session -> nothing to save");
}

void testFirstMilestoneSaveFires() {
  MilestoneState s = baseState();
  check(shouldMilestoneSave(s),
        "milestone reached + quiescent + new entries + first save -> saves");
}

void testSavePoisonedNeverSaves() {
  MilestoneState s = baseState();
  s.savePoisoned = true;
  check(!shouldMilestoneSave(s), "R-BACK-3.11: savePoisoned short-circuits to never-save");
}

void testSecondSaveBlockedWithoutLargeBatch() {
  MilestoneState s = baseState();
  s.savesPerformed = 1;
  s.entriesAddedAtLastSave = 10;
  s.entriesAddedThisSession = 10 + (kDefaultReArmBatchEntries - 1);
  check(!shouldMilestoneSave(s),
        "second save is blocked when fewer than the re-arm batch size of "
        "new entries arrived since the first save");
}

void testSecondSaveArmedByLargeBatch() {
  MilestoneState s = baseState();
  s.savesPerformed = 1;
  s.entriesAddedAtLastSave = 10;
  s.entriesAddedThisSession = 10 + kDefaultReArmBatchEntries;
  check(shouldMilestoneSave(s),
        "second save fires once at least the re-arm batch size of new "
        "entries arrived since the first save");
}

void testThirdSaveNeverFires() {
  MilestoneState s = baseState();
  s.savesPerformed = 2;
  s.entriesAddedAtLastSave = 10;
  s.entriesAddedThisSession = 10 + kDefaultReArmBatchEntries * 10;
  check(!shouldMilestoneSave(s),
        "bounded to at most two saves per process — a third never fires "
        "regardless of how much new content arrives");
}

void testCustomThresholdsHonored() {
  MilestoneState s{};
  s.presentCount = 50;
  s.lastNewEntryPresent = 40;
  s.entriesAddedThisSession = 5;
  s.entriesAddedAtLastSave = 0;
  s.savesPerformed = 0;
  s.savePoisoned = false;
  check(shouldMilestoneSave(s, /*presentMilestone=*/50,
                            /*quiescencePresents=*/10,
                            /*reArmBatchEntries=*/1),
        "custom (smaller) thresholds are honored, not just the defaults");
  check(!shouldMilestoneSave(s, /*presentMilestone=*/51,
                             /*quiescencePresents=*/10,
                             /*reArmBatchEntries=*/1),
        "custom presentMilestone above presentCount blocks the save");
}

void testCompactionTriggerAndCommitPolicy() {
  check(!shouldEnableSessionCompaction(CompactionTriggerInput{
            .populatedDeltaSlots = kMaxDeltaArchiveSlots - 1u,
            .totalDeltaBytes = 1024u,
            .baseBytes = 4096u,
            .explicitRequest = false,
        }),
        "small deltas below max rolling slots and under base size must not trigger compaction");
  check(shouldEnableSessionCompaction(CompactionTriggerInput{
            .populatedDeltaSlots = kMaxDeltaArchiveSlots,
            .totalDeltaBytes = 512u,
            .baseBytes = 4096u,
            .explicitRequest = false,
        }),
        "max populated rolling delta slots must trigger session compaction");
  check(!shouldEnableSessionCompaction(CompactionTriggerInput{
            .populatedDeltaSlots = (kMaxDeltaArchiveSlots / 2u) - 1u,
            .totalDeltaBytes = 4096u,
            .baseBytes = 4096u,
            .explicitRequest = false,
        }),
        "delta bytes >= base bytes below half delta slots must defer compaction");
  check(shouldEnableSessionCompaction(CompactionTriggerInput{
            .populatedDeltaSlots = kMaxDeltaArchiveSlots / 2u,
            .totalDeltaBytes = 4096u,
            .baseBytes = 4096u,
            .explicitRequest = false,
        }),
        "delta bytes >= base bytes at half delta slots must trigger session compaction");
  check(dxmt9::pipeline::generated::compactionMinCapturedForCommit(
            kDefaultCompactionMinCaptured, 100u, 500u, 0u, 0u,
            kDefaultCompactionMinRetentionPercent) == 250u,
        "compaction min captured scales to 50% of peak PSO count");
  check(dxmt9::pipeline::generated::compactionMinCapturedForCommit(
            kDefaultCompactionMinCaptured, 2u, 2u, 0u, 0u, kDefaultCompactionMinRetentionPercent) ==
            kDefaultCompactionMinCaptured,
        "compaction min captured never drops below base threshold");
  check(dxmt9::pipeline::generated::compactionMinCapturedForCommit(
            kDefaultCompactionMinCaptured, 0u, 0u, 356000u, 896000u,
            kDefaultCompactionMinRetentionPercent) == 13u,
        "compaction min captured falls back to byte estimate for legacy v1 sidecars");
  check(shouldEnableSessionCompaction(CompactionTriggerInput{
            .populatedDeltaSlots = 0u,
            .totalDeltaBytes = 0u,
            .baseBytes = 0u,
            .explicitRequest = true,
        }),
        "explicit compaction request must trigger session compaction");

  // Short-session non-truncation guard.
  check(!shouldCommitCompactedBase(CompactionCommitInput{
            .compactionSessionActive = true,
            .capturedPipelines = kDefaultCompactionMinCaptured - 1u,
            .minCapturedForCommit = kDefaultCompactionMinCaptured,
        }),
        "short compacting session below coverage threshold must not replace base");
  check(!shouldCommitCompactedBase(CompactionCommitInput{
            .compactionSessionActive = false,
            .capturedPipelines = 100u,
            .minCapturedForCommit = kDefaultCompactionMinCaptured,
        }),
        "non-compacting session must not replace base");
  check(shouldCommitCompactedBase(CompactionCommitInput{
            .compactionSessionActive = true,
            .capturedPipelines = kDefaultCompactionMinCaptured,
            .minCapturedForCommit = kDefaultCompactionMinCaptured,
        }),
        "compacting session meeting coverage threshold commits compacted base");
  check(!shouldPromoteCompactedBaseBytes(CompactionPromoteBytesInput{
            .candidateBytes = 0u,
            .existingBaseBytes = 0u,
            .maxExistingDeltaBytes = 0u,
            .minRetentionPercent = kDefaultCompactionMinRetentionPercent,
        }),
        "zero-byte replacement base must never be promoted");
  check(shouldPromoteCompactedBaseBytes(CompactionPromoteBytesInput{
            .candidateBytes = 205808u,
            .existingBaseBytes = 0u,
            .maxExistingDeltaBytes = 0u,
            .minRetentionPercent = kDefaultCompactionMinRetentionPercent,
        }),
        "fresh archive with no existing base/delta allows non-zero write");
  check(!shouldPromoteCompactedBaseBytes(CompactionPromoteBytesInput{
            .candidateBytes = 205808u,
            .existingBaseBytes = 2460000u,
            .maxExistingDeltaBytes = 0u,
            .minRetentionPercent = kDefaultCompactionMinRetentionPercent,
        }),
        "menu-only replacement must not truncate populated base archive");
  check(!shouldPromoteCompactedBaseBytes(CompactionPromoteBytesInput{
            .candidateBytes = 205808u,
            .existingBaseBytes = 205808u,
            .maxExistingDeltaBytes = 2097152u,
            .minRetentionPercent = kDefaultCompactionMinRetentionPercent,
        }),
        "menu-only replacement must not discard much larger delta archive");
  check(!shouldPromoteCompactedBaseBytes(CompactionPromoteBytesInput{
            .candidateBytes = 1229999u,
            .existingBaseBytes = 2460000u,
            .maxExistingDeltaBytes = 0u,
            .minRetentionPercent = kDefaultCompactionMinRetentionPercent,
        }),
        "replacement one byte below 50% retention floor must be rejected");
  check(shouldPromoteCompactedBaseBytes(CompactionPromoteBytesInput{
            .candidateBytes = 1230000u,
            .existingBaseBytes = 2460000u,
            .maxExistingDeltaBytes = 0u,
            .minRetentionPercent = kDefaultCompactionMinRetentionPercent,
        }),
        "replacement meeting 50% retention floor must be promoted");
  check(totalArchiveSetBytes("") == 0u, "empty path has zero total archive bytes");
}

void testPerAppArchivePathScoping() {
  check(sanitizeAppToken("") == "", "empty exe produces empty token");
  check(sanitizeAppToken("xrEngine.exe") == "xrengine", "strip .exe and lowercase");
  check(sanitizeAppToken("C:\\Program Files\\CAPCOM\\StreetFighterIV_Benchmark.EXE") ==
            "streetfighteriv_benchmark",
        "strip windows path prefix and uppercase .EXE");
  check(sanitizeAppToken("3DMark 06 (v1.2).exe") == "3dmark_06_v1_2",
        "sanitize spaces, dots, and punctuation");
  check(sanitizeAppToken("xrEngine.exe", 1589248ull) == "xrengine-1589248",
        "append executable byte size when provided");
  check(sanitizeAppToken("game.exe", 1048576ull) != sanitizeAppToken("game.exe", 2097152ull),
        "distinct executable sizes isolate games sharing a generic exe name");
  check(sanitizeAppToken("", 1589248ull).empty(),
        "empty exe produces empty token even with non-zero size");
  check(sanitizeAppToken("...").empty(), "punctuation-only exe produces empty token");

  const std::string globalPath = composeArchivePath("/tmp/cache", "apple_m1", 21u);
  check(globalPath == "/tmp/cache/dxmt9-shaders-v21.apple_m1.metallib-archive",
        "empty appToken preserves legacy global filename");
  const std::string appPath = composeArchivePath("/tmp/cache", "apple_m1", 21u, "xrengine-1589248");
  check(appPath == "/tmp/cache/dxmt9-shaders-v21.apple_m1.xrengine-1589248.metallib-archive",
        "non-empty appToken scopes archive per executable and size");
  check(composeArchivePath("", "apple_m1", kArchiveAbiVersion, "xrengine").empty(),
        "empty cacheRoot still disables archive");
}

void testRunRejectsAbiMismatchAndTruncatedWithoutLoading() {
  char dirTemplate[] = "/tmp/dxmt9-w2-archive-XXXXXX";
  char* tmpDir = ::mkdtemp(dirTemplate);
  check(tmpDir != nullptr, "mkdtemp failed");
  const std::string archPath = std::string(tmpDir) + "/test.metallib-archive";
  const std::string abiPath = archPath + ".abi";
  const auto cleanup = [&]() {
    ::unlink(archPath.c_str());
    ::unlink((archPath + ".lock").c_str());
    ::unlink((archPath + ".outdated").c_str());
    ::unlink((archPath + ".corrupt").c_str());
    ::unlink(abiPath.c_str());
    ::unlink((abiPath + ".outdated").c_str());
    ::rmdir(tmpDir);
  };

  try {
    // (a) Mismatched .abi stamp returns empty and renames both files to .outdated.
    if (FILE* fp = std::fopen(archPath.c_str(), "wb")) {
      std::array<std::uint8_t, 128> dummy{};
      std::fwrite(dummy.data(), 1u, dummy.size(), fp);
      std::fclose(fp);
    }
    if (FILE* fp = std::fopen(abiPath.c_str(), "w")) {
      std::fprintf(fp, "%u", static_cast<unsigned>(kArchiveAbiVersion + 99u));
      std::fclose(fp);
    }
    auto mismatched = dxmt9::archive_prewarm::run(dxmt9::metal_base::MtlDeviceRef{}, archPath,
                                                  dxmt9::archive_prewarm::Mode::Full);
    check(!mismatched, "run() must return empty handle on .abi mismatch");
    check(::access((archPath + ".outdated").c_str(), F_OK) == 0,
          "mismatched archive must be renamed to .outdated");
    check(::access((abiPath + ".outdated").c_str(), F_OK) == 0,
          "mismatched .abi stamp must be renamed to .outdated");

    // (b) Truncated (< kMinArchiveBytes) archive returns empty and renames to .corrupt.
    if (FILE* fp = std::fopen(archPath.c_str(), "wb")) {
      std::array<std::uint8_t, 16> truncated{};
      std::fwrite(truncated.data(), 1u, truncated.size(), fp);
      std::fclose(fp);
    }
    auto corrupt = dxmt9::archive_prewarm::run(dxmt9::metal_base::MtlDeviceRef{}, archPath,
                                               dxmt9::archive_prewarm::Mode::Full);
    check(!corrupt, "run() must return empty handle on truncated archive");
    check(::access((archPath + ".corrupt").c_str(), F_OK) == 0,
          "truncated archive must be renamed to .corrupt");
  } catch (...) {
    cleanup();
    throw;
  }
  cleanup();
}

void testValidateArchiveIntegrityRejectsStaleMetaAndAcceptsHeaderOnly() {
  // C37: stale mismatched `.meta` sidecar must fail validation, while a valid
  // Metal 4 archive header without `.meta` (e.g. crash after unlinking old
  // `.meta` and renaming the new archive) must pass integrity validation.
  const std::string base =
      "/tmp/dxmt9-c37-spec-" + std::to_string(static_cast<unsigned long long>(::getpid()));
  const std::string archPath = base + ".mtla";
  const std::string metaPath = archPath + ".meta";
  auto cleanup = [&]() {
    (void)::unlink(archPath.c_str());
    (void)::unlink(metaPath.c_str());
  };
  cleanup();
  try {
    std::array<std::uint8_t, 128> validHeader{};
    validHeader[0] = 0xcbu;
    validHeader[1] = 0xfeu;
    validHeader[2] = 0xbau;
    validHeader[3] = 0xbeu;
    if (FILE* fp = std::fopen(archPath.c_str(), "wb")) {
      std::fwrite(validHeader.data(), 1u, validHeader.size(), fp);
      std::fclose(fp);
    }
    check(dxmt9::metal_async::validateArchiveFileIntegrity(archPath),
          "C37: valid header without stale .meta must pass integrity validation");
    if (FILE* fp = std::fopen(metaPath.c_str(), "w")) {
      std::fprintf(fp, "v1 128 deadbeefdeadbeef\n");
      std::fclose(fp);
    }
    check(!dxmt9::metal_async::validateArchiveFileIntegrity(archPath),
          "C37: valid header paired with stale mismatched .meta must fail validation");
    (void)::unlink(metaPath.c_str());
    check(dxmt9::metal_async::validateArchiveFileIntegrity(archPath),
          "C37: unlinking stale .meta restores valid archive acceptance");
  } catch (...) {
    cleanup();
    throw;
  }
  cleanup();
}

void testLockFileStabilityAndDeltaQuarantine() {
  const std::string base =
      "/tmp/dxmt9-w06-spec-" + std::to_string(static_cast<unsigned long long>(::getpid()));
  const std::string archPath = base + ".metallib-archive";
  const std::string lockPath = archPath + ".lock";
  const std::string metaPath = archPath + ".meta";
  const std::string abiPath = archPath + ".abi";
  auto cleanup = [&]() {
    (void)::unlink(archPath.c_str());
    (void)::unlink((archPath + ".outdated").c_str());
    (void)::unlink(lockPath.c_str());
    (void)::unlink(metaPath.c_str());
    (void)::unlink((metaPath + ".outdated").c_str());
    (void)::unlink(abiPath.c_str());
    (void)::unlink((abiPath + ".outdated").c_str());
    for (std::uint32_t i = 0u; i < kMaxDeltaArchiveSlots; ++i) {
      const std::string dp = archPath + ".delta." + std::to_string(i);
      const std::string dm = dp + ".meta";
      (void)::unlink(dp.c_str());
      (void)::unlink((dp + ".outdated").c_str());
      (void)::unlink(dm.c_str());
      (void)::unlink((dm + ".outdated").c_str());
    }
  };
  cleanup();
  try {
    auto writeBytes = [](const std::string& p, const char* data, std::size_t n) {
      FILE* fp = std::fopen(p.c_str(), "wb");
      check(fp != nullptr, "failed to create test file: " + p);
      std::fwrite(data, 1u, n, fp);
      std::fclose(fp);
    };
    std::array<std::uint8_t, 128> validHeader{};
    validHeader[0] = 0xcbu;
    validHeader[1] = 0xfeu;
    validHeader[2] = 0xbau;
    validHeader[3] = 0xbeu;
    writeBytes(archPath, reinterpret_cast<const char*>(validHeader.data()), validHeader.size());
    writeBytes(metaPath, "m", 1u);
    writeBytes(abiPath, "999999", 6u);  // mismatched ABI triggers RenameOutdated
    for (std::uint32_t i = 0u; i < kMaxDeltaArchiveSlots; ++i) {
      const std::string dp = archPath + ".delta." + std::to_string(i);
      writeBytes(dp, "d", 1u);
      writeBytes(dp + ".meta", "dm", 2u);
    }

    // Trigger run() so it creates <path>.lock and quarantines outdated base + all delta slots.
    const auto res = dxmt9::archive_prewarm::run(dxmt9::metal_base::MtlDeviceRef{}, archPath,
                                                 dxmt9::archive_prewarm::Mode::Full);
    (void)res;
    struct stat lockBefore{};
    check(::stat(lockPath.c_str(), &lockBefore) == 0,
          "W0.6 run() must create immutable <path>.lock");
    struct stat st{};
    check(::stat(archPath.c_str(), &st) != 0 && ::stat((archPath + ".outdated").c_str(), &st) == 0,
          "W0.6 outdated base archive must be quarantined");
    check(::stat(abiPath.c_str(), &st) != 0 && ::stat((abiPath + ".outdated").c_str(), &st) == 0,
          "W0.6 outdated .abi must be quarantined");
    for (std::uint32_t i = 0u; i < kMaxDeltaArchiveSlots; ++i) {
      const std::string dp = archPath + ".delta." + std::to_string(i);
      const std::string dm = dp + ".meta";
      check(::stat(dp.c_str(), &st) != 0 && ::stat((dp + ".outdated").c_str(), &st) == 0,
            "W0.6 delta slot must be quarantined with base archive");
      check(::stat(dm.c_str(), &st) != 0 && ::stat((dm + ".outdated").c_str(), &st) == 0,
            "W0.6 delta meta must be quarantined with base archive");
    }

    // Recreate base archive, clear cache, and confirm .lock inode stays identical and survives.
    writeBytes(archPath, reinterpret_cast<const char*>(validHeader.data()), validHeader.size());
    (void)dxmt9::archive_prewarm::clearShaderArchiveCache(archPath);
    struct stat lockAfter{};
    check(::stat(lockPath.c_str(), &lockAfter) == 0,
          "W0.6 clearShaderArchiveCache must not unlink <path>.lock");
    check(lockAfter.st_ino == lockBefore.st_ino,
          "W0.6 <path>.lock inode must stay unchanged across quarantine and clear");
  } catch (...) {
    cleanup();
    throw;
  }
  cleanup();
}

void testArchiveCoordinatorDeviceIsolationAndLeanPolicies() {
  using dxmt9::metal_base::MtlDeviceRef;
  using dxmt9::pipeline::ArchiveCoordinator;
  using dxmt9::pipeline::generated::ArchiveRemediationAction;
  using dxmt9::pipeline::generated::classifyArchiveRemediation;

  auto& coord = ArchiveCoordinator::instance();
  coord.resetForTesting();
  MtlDeviceRef devA{0x1001ull};
  MtlDeviceRef devB{0x2002ull};
  coord.beginAsyncLoad(devA);
  check(coord.anyLoadInFlight() && coord.loadInFlightForDevice(devA) &&
            !coord.loadInFlightForDevice(devB),
        "ArchiveCoordinator scopes async load state per device");
  coord.noteEntryCompiled(devA);
  coord.noteEntryCompiled(devA);
  coord.noteEntryCompiled(devB);
  check(coord.entriesCompiledForDevice(devA) == 2u && coord.entriesCompiledForDevice(devB) == 1u &&
            coord.entriesCompiledTotal() == 3u,
        "ArchiveCoordinator isolates compiled counts per device");
  coord.finishAsyncLoadWithoutAttach(devA);
  check(!coord.anyLoadInFlight() && !coord.loadInFlightForDevice(devA),
        "ArchiveCoordinator clears in-flight state when async load finishes");

  coord.clearSessionDeltaChoice("/tmp/devA.mtla");
  coord.clearSessionDeltaChoice("/tmp/devB.mtla");
  const auto slotA0 = coord.pickFreshSessionDeltaSlot("/tmp/devA.mtla", 4u);
  coord.markSessionDeltaSlotWritten("/tmp/devA.mtla", slotA0.first);
  const auto slotB0 = coord.pickFreshSessionDeltaSlot("/tmp/devB.mtla", 4u);
  check(slotA0.first == 0u && slotB0.first == 0u &&
            coord.writtenDeltaSlotMask("/tmp/devA.mtla") == 1u &&
            coord.writtenDeltaSlotMask("/tmp/devB.mtla") == 0u,
        "ArchiveCoordinator isolates written delta slot masks per archive path");
  coord.resetForTesting();

  check(classifyArchiveRemediation(false, false, false, false, false, 0u) ==
            ArchiveRemediationAction::None,
        "missing archive requires no remediation");
  check(classifyArchiveRemediation(true, true, true, true, false, 0u) ==
            ArchiveRemediationAction::RenameCorrupt,
        "truncated archive maps to RenameCorrupt");
  check(classifyArchiveRemediation(true, false, true, false, false, 0u) ==
            ArchiveRemediationAction::RenameOutdated,
        "mismatched ABI stamp maps to RenameOutdated");
  check(classifyArchiveRemediation(true, false, false, false, false, 1u) ==
            ArchiveRemediationAction::RenameCorrupt,
        "failureKind=1 maps to RenameCorrupt");
  check(classifyArchiveRemediation(true, false, false, false, false, 2u) ==
            ArchiveRemediationAction::RenameOutdated,
        "failureKind=2 maps to RenameOutdated");
  check(classifyArchiveRemediation(true, false, false, false, true, 0u) ==
            ArchiveRemediationAction::WriteAbiStamp,
        "valid archive missing ABI stamp maps to WriteAbiStamp");
  check(classifyArchiveRemediation(true, false, true, true, true, 0u) ==
            ArchiveRemediationAction::None,
        "valid archive with matching ABI stamp requires no remediation");
}

void testExclusiveArchiveLockRaii() {
  const std::string archPath = "/tmp/dxmt9-w2-lock-raii-" +
                               std::to_string(static_cast<unsigned long long>(::getpid())) +
                               ".metallib-archive";
  const std::string lockPath = archPath + ".lock";
  (void)::unlink(lockPath.c_str());
  {
    dxmt9::archive_prewarm::ExclusiveArchiveLock guard(archPath);
    check(guard.locked(), "ExclusiveArchiveLock acquires immutable .lock sidecar");
    const int peerFd = ::open(lockPath.c_str(), O_RDWR | O_CREAT, 0600);
    check(peerFd >= 0, "peer opens existing .lock sidecar");
    const int rc = ::flock(peerFd, LOCK_EX | LOCK_NB);
    check(rc != 0, "peer non-blocking LOCK_EX fails while ExclusiveArchiveLock is held");
    ::close(peerFd);
  }
  const int afterFd = ::open(lockPath.c_str(), O_RDWR | O_CREAT, 0600);
  check(afterFd >= 0, "peer opens .lock sidecar after RAII release");
  const int rcAfter = ::flock(afterFd, LOCK_EX | LOCK_NB);
  check(rcAfter == 0, "peer LOCK_EX succeeds after ExclusiveArchiveLock destructor releases");
  (void)::flock(afterFd, LOCK_UN);
  ::close(afterFd);
  (void)::unlink(lockPath.c_str());
}

}  // namespace

int main() {
  try {
    testParseNullIsNullopt();
    testParseEmptyIsNullopt();
    testParseZeroIsNullopt();
    testParseGarbageIsNullopt();
    testParseValidNumber();
    testParseLeadingDigitsStopAtFirstNonDigit();

    testDemoteWhenOverGuard();
    testNoDemoteWhenUnderGuard();
    testNoDemoteWhenExactlyAtGuard();
    testNoDemoteWhenMissingFile();

    testNoSaveBeforeMilestonePresents();
    testNoSaveWhileStillActivelyCompiling();
    testNoSaveWhenNoNewEntriesEver();
    testFirstMilestoneSaveFires();
    testSavePoisonedNeverSaves();
    testSecondSaveBlockedWithoutLargeBatch();
    testSecondSaveArmedByLargeBatch();
    testThirdSaveNeverFires();
    testCustomThresholdsHonored();
    testCompactionTriggerAndCommitPolicy();
    testPerAppArchivePathScoping();
    testRunRejectsAbiMismatchAndTruncatedWithoutLoading();
    testValidateArchiveIntegrityRejectsStaleMetaAndAcceptsHeaderOnly();
    testLockFileStabilityAndDeltaQuarantine();
    testArchiveCoordinatorDeviceIsolationAndLeanPolicies();
    testExclusiveArchiveLockRaii();
  } catch (const TestFailure& e) {
    std::cerr << "FAIL: " << e.what() << "\n";
    return 1;
  } catch (const std::exception& e) {
    std::cerr << "FAIL (unexpected): " << e.what() << "\n";
    return 2;
  }
  std::cout << "ok\n";
  return 0;
}
