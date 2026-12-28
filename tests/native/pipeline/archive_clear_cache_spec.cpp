#include "pipeline/archive/dxmt9_archive_prewarm.hpp"

#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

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

void writeDummy(const std::filesystem::path& p, const std::string& data) {
  std::ofstream out(p, std::ios::binary);
  out << data;
}

void testSelectiveDeletion() {
  TempDir dir("dxmt9_clear_cache_selective");
  const auto base = dir.path / "dxmt9-shaders-v21.apple_m1.metallib-archive";
  const auto delta = dir.path / "dxmt9-shaders-v21.apple_m1.metallib-archive.delta.0";
  const auto abi = dir.path / "dxmt9-shaders-v21.apple_m1.metallib-archive.abi";
  const auto unrelated = dir.path / "unrelated-user-file.txt";

  writeDummy(base, "archive-bytes");
  writeDummy(delta, "delta-bytes");
  writeDummy(abi, "21");
  writeDummy(unrelated, "keep-me");

  const auto res = dxmt9::archive_prewarm::clearShaderArchiveCache(base.string());
  check(res.attempted && !res.contended, "uncontended clear must succeed");
  check(res.filesRemoved == 3u, "must remove base + delta + abi files");
  check(res.bytesFreed == 13u + 11u + 2u, "freed bytes must match sum");
  check(!std::filesystem::exists(base) && !std::filesystem::exists(delta) &&
            !std::filesystem::exists(abi),
        "dxmt9 archive files must be deleted");
  check(std::filesystem::exists(unrelated), "unrelated files in cache dir must remain untouched");
}

void testContendedLockFallback() {
  TempDir dir("dxmt9_clear_cache_contended");
  const auto base = dir.path / "dxmt9-shaders-v21.apple_m1.metallib-archive";
  const auto lockFile = dir.path / "dxmt9-shaders-v21.apple_m1.metallib-archive.lock";
  writeDummy(base, "in-use-archive");
  writeDummy(lockFile, "");

  const int fd = ::open(lockFile.c_str(), O_RDONLY | O_CLOEXEC);
  check(fd >= 0, "failed to open test archive lock sidecar for lock simulation");
  check(::flock(fd, LOCK_SH | LOCK_NB) == 0, "failed to acquire shared lock");

  const auto res = dxmt9::archive_prewarm::clearShaderArchiveCache(base.string());
  ::flock(fd, LOCK_UN);
  ::close(fd);

  check(res.attempted && res.contended, "contended flock must be detected");
  check(res.filesRemoved == 0u, "contended clear must not unlink files");
  check(std::filesystem::exists(base), "locked archive must remain intact");
}

}  // namespace

int main() {
  try {
    testSelectiveDeletion();
    testContendedLockFallback();
  } catch (const std::exception& ex) {
    std::cerr << "FAIL: " << ex.what() << '\n';
    return 1;
  }
  return 0;
}
