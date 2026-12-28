#include "pipeline/archive/dxmt9_archive_prewarm.hpp"

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include <ctime>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>

namespace {

struct TestFailure : std::runtime_error {
  using std::runtime_error::runtime_error;
};

void check(bool cond, const char* msg) {
  if (!cond) {
    throw TestFailure(msg);
  }
}

struct TempDir {
  std::filesystem::path path;
  explicit TempDir(const char* name) {
    path = std::filesystem::temp_directory_path() /
           (std::string(name) + "_" + std::to_string(static_cast<long>(::getpid())));
    std::error_code ec;
    std::filesystem::remove_all(path, ec);
    std::filesystem::create_directories(path);
  }
  ~TempDir() {
    std::error_code ec;
    std::filesystem::remove_all(path, ec);
  }
};

void writeSized(const std::filesystem::path& p, std::size_t bytes, std::time_t mtimeSec) {
  std::ofstream out(p, std::ios::binary);
  std::string payload(bytes, 'x');
  out.write(payload.data(), static_cast<std::streamsize>(payload.size()));
  out.close();
  struct timespec times[2]{};
  times[0].tv_sec = mtimeSec;
  times[1].tv_sec = mtimeSec;
  check(::utimensat(AT_FDCWD, p.c_str(), times, 0) == 0, "utimensat failed");
}

void testParseMaxCacheTotalMb() {
  using dxmt9::archive_prewarm::parseMaxCacheTotalMb;
  check(!parseMaxCacheTotalMb(nullptr).has_value(), "nullptr must return nullopt");
  check(!parseMaxCacheTotalMb("").has_value(), "empty must return nullopt");
  check(!parseMaxCacheTotalMb("abc").has_value(), "alpha must return nullopt");
  check(!parseMaxCacheTotalMb("12mb").has_value(), "trailing garbage must return nullopt");
  check(!parseMaxCacheTotalMb("-5").has_value(), "negative must return nullopt");
  check(parseMaxCacheTotalMb("0").value_or(99u) == 0u, "zero must parse as unlimited (0)");
  check(parseMaxCacheTotalMb("2048").value_or(0u) == 2048u, "2048 must parse accurately");
}

void testUnderBudgetAndUnlimitedNoop() {
  TempDir dir("dxmt9_lru_noop");
  const auto a = dir.path / "dxmt9-shaders-v24.apple_m1.gamea-1.metallib-archive";
  writeSized(a, 100u, 1000);

  const auto r0 = dxmt9::archive_prewarm::pruneShaderArchiveCacheLru(dir.path.string(), 0u);
  check(r0.attempted && r0.setsRemoved == 0u && r0.filesRemoved == 0u,
        "maxTotalBytes=0 must disable pruning");
  check(r0.totalBytesBefore == 100u && r0.totalBytesAfter == 100u,
        "unlimited run must still report totals");
  check(std::filesystem::exists(a), "archive must remain when unlimited");

  const auto r1 = dxmt9::archive_prewarm::pruneShaderArchiveCacheLru(dir.path.string(), 100u);
  check(r1.setsRemoved == 0u && r1.filesRemoved == 0u && std::filesystem::exists(a),
        "exact-budget cache must not prune");
}

void testOverBudgetLruEviction() {
  TempDir dir("dxmt9_lru_evict");
  const auto aBase = dir.path / "dxmt9-shaders-v24.apple_m1.gamea-1.metallib-archive";
  const auto aDelta = dir.path / "dxmt9-shaders-v24.apple_m1.gamea-1.metallib-archive.delta.0";
  const auto aMeta = dir.path / "dxmt9-shaders-v24.apple_m1.gamea-1.metallib-archive.meta";
  const auto aAbi = dir.path / "dxmt9-shaders-v24.apple_m1.gamea-1.metallib-archive.abi";
  const auto aLock = dir.path / "dxmt9-shaders-v24.apple_m1.gamea-1.metallib-archive.lock";
  const auto bBase = dir.path / "dxmt9-shaders-v24.apple_m1.gameb-2.metallib-archive";
  const auto cBase = dir.path / "dxmt9-shaders-v24.apple_m1.gamec-3.metallib-archive";
  const auto unrelated = dir.path / "other-file.bin";

  writeSized(aBase, 60u, 1000);
  writeSized(aDelta, 30u, 1050);
  writeSized(aMeta, 8u, 1050);
  writeSized(aAbi, 2u, 1050);
  writeSized(aLock, 0u, 1050);
  writeSized(bBase, 100u, 2000);
  writeSized(cBase, 100u, 3000);
  writeSized(unrelated, 500u, 100);

  const auto res = dxmt9::archive_prewarm::pruneShaderArchiveCacheLru(dir.path.string(), 200u);
  check(res.attempted && res.setsRemoved == 1u && res.filesRemoved == 4u,
        "oldest multi-file set must be removed completely");
  check(res.totalBytesBefore == 300u && res.bytesFreed == 100u && res.totalBytesAfter == 200u,
        "byte accounting must exclude unrelated and lock files");
  check(!std::filesystem::exists(aBase) && !std::filesystem::exists(aDelta) &&
            !std::filesystem::exists(aMeta) && !std::filesystem::exists(aAbi),
        "all evicted set files must be removed");
  check(std::filesystem::exists(aLock), ".lock sidecar must never be unlinked");
  check(std::filesystem::exists(bBase) && std::filesystem::exists(cBase) &&
            std::filesystem::exists(unrelated),
        "newer sets and unrelated file must stay");
}

void testProtectedArchiveSkipped() {
  TempDir dir("dxmt9_lru_protected");
  const auto aBase = dir.path / "dxmt9-shaders-v24.apple_m1.active-1.metallib-archive";
  const auto bBase = dir.path / "dxmt9-shaders-v24.apple_m1.older-2.metallib-archive";
  const auto cBase = dir.path / "dxmt9-shaders-v24.apple_m1.newest-3.metallib-archive";

  writeSized(aBase, 100u, 1000);
  writeSized(bBase, 100u, 2000);
  writeSized(cBase, 100u, 3000);

  const auto res =
      dxmt9::archive_prewarm::pruneShaderArchiveCacheLru(dir.path.string(), 200u, aBase.string());
  check(res.setsRemoved == 1u && res.bytesFreed == 100u, "must evict one non-protected set");
  check(std::filesystem::exists(aBase), "protected archive must survive even when oldest");
  check(!std::filesystem::exists(bBase), "next-oldest non-protected archive must be evicted");
  check(std::filesystem::exists(cBase), "newest archive must survive");
}

void testQuarantinedEvictedFirst() {
  TempDir dir("dxmt9_lru_quarantined");
  const auto liveOld = dir.path / "dxmt9-shaders-v24.apple_m1.live-1.metallib-archive";
  const auto corruptNew = dir.path / "dxmt9-shaders-v24.apple_m1.bad-2.metallib-archive.corrupt";
  const auto outdatedNew = dir.path / "dxmt9-shaders-v24.apple_m1.old-3.metallib-archive.outdated";

  writeSized(liveOld, 100u, 1000);
  writeSized(corruptNew, 100u, 5000);
  writeSized(outdatedNew, 100u, 6000);

  const auto res = dxmt9::archive_prewarm::pruneShaderArchiveCacheLru(dir.path.string(), 100u);
  check(res.setsRemoved == 2u && res.filesRemoved == 2u && res.totalBytesAfter == 100u,
        "both quarantined sets must be evicted before live set");
  check(std::filesystem::exists(liveOld), "live archive must survive");
  check(!std::filesystem::exists(corruptNew) && !std::filesystem::exists(outdatedNew),
        "quarantined files must be removed");
}

void testContendedLockSkipped() {
  TempDir dir("dxmt9_lru_locked");
  const auto aBase = dir.path / "dxmt9-shaders-v24.apple_m1.locked-1.metallib-archive";
  const auto aLock = dir.path / "dxmt9-shaders-v24.apple_m1.locked-1.metallib-archive.lock";
  const auto bBase = dir.path / "dxmt9-shaders-v24.apple_m1.free-2.metallib-archive";
  const auto cBase = dir.path / "dxmt9-shaders-v24.apple_m1.newest-3.metallib-archive";

  writeSized(aBase, 100u, 1000);
  writeSized(aLock, 0u, 1000);
  writeSized(bBase, 100u, 2000);
  writeSized(cBase, 100u, 3000);

  const int fd = ::open(aLock.c_str(), O_RDONLY | O_CLOEXEC);
  check(fd >= 0, "failed to open lock sidecar");
  check(::flock(fd, LOCK_SH | LOCK_NB) == 0, "failed to acquire shared flock");

  const auto res = dxmt9::archive_prewarm::pruneShaderArchiveCacheLru(dir.path.string(), 200u);
  ::flock(fd, LOCK_UN);
  ::close(fd);

  check(res.setsSkippedLocked == 1u, "locked set must be skipped");
  check(res.setsRemoved == 1u && res.bytesFreed == 100u && res.totalBytesAfter == 200u,
        "next-oldest unlocked set must be evicted");
  check(std::filesystem::exists(aBase), "locked archive must remain");
  check(!std::filesystem::exists(bBase), "unlocked archive must be evicted");
  check(std::filesystem::exists(cBase), "newest archive must remain");
}

}  // namespace

int main() {
  try {
    testParseMaxCacheTotalMb();
    testUnderBudgetAndUnlimitedNoop();
    testOverBudgetLruEviction();
    testProtectedArchiveSkipped();
    testQuarantinedEvictedFirst();
    testContendedLockSkipped();
  } catch (const std::exception& ex) {
    std::cerr << "FAIL: " << ex.what() << '\n';
    return 1;
  }
  return 0;
}
