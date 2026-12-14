#include "tracing/artifact.hpp"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <unistd.h>

namespace {
[[maybe_unused]] inline void requireCheck(bool cond, const char* expr, int line) noexcept {
  if (!cond) {
    std::fprintf(stderr, "Assertion failed: %s (line %d)\n", expr, line);
    std::abort();
  }
}
}  // namespace
#define require(expr) requireCheck(static_cast<bool>(expr), #expr, __LINE__)

namespace {

[[maybe_unused]] std::string read_file(const std::filesystem::path& path) {
  std::ifstream input(path, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(input), {});
}

}  // namespace

int main() {
  using dxmt9::tracing::detail::AtomicArtifact;

  const auto root = std::filesystem::temp_directory_path() /
                    ("dxmt9-tracing-artifact-" + std::to_string(getpid()));
  std::filesystem::remove_all(root);
  std::filesystem::create_directories(root);

  const auto output = root / "trace.pftrace";
  {
    AtomicArtifact artifact(output.string());
    require(artifact.open());
    require(artifact.write("trace"));
    require(artifact.commit());
  }
  require(read_file(output) == "trace");

  {
    AtomicArtifact collision(output.string());
    require(collision.open());
    require(collision.write("replacement"));
    require(!collision.commit());
  }
  require(read_file(output) == "trace");

  const auto target = root / "target";
  const auto symlink = root / "symlink.pftrace";
  {
    std::ofstream sentinel(target, std::ios::binary);
    sentinel << "sentinel";
  }
  require(::symlink(target.c_str(), symlink.c_str()) == 0);
  {
    AtomicArtifact through_symlink(symlink.string());
    require(through_symlink.open());
    require(through_symlink.write("overwrite"));
    require(!through_symlink.commit());
  }
  require(read_file(target) == "sentinel");
  require(std::filesystem::is_symlink(symlink));

  {
    AtomicArtifact aborted((root / "aborted").string());
    require(aborted.open());
    require(aborted.write("discard"));
    aborted.abort();
    require(!aborted.commit());
  }
  require(!std::filesystem::exists(root / "aborted"));
  for ([[maybe_unused]] const auto& entry : std::filesystem::directory_iterator(root))
    require(entry.path().filename().string().find(".dxmt9-artifact-") != 0);

  std::filesystem::remove_all(root);
}
