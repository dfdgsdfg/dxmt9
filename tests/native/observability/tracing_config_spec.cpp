#include "tracing/config.hpp"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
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

int main() {
  using dxmt9::tracing::parse_request;
  using dxmt9::tracing::ParsedConfig;

  const auto path = std::filesystem::temp_directory_path() /
                    ("dxmt9-trace-config-" + std::to_string(getpid()) + ".json");
  auto rejects = [&](const char* request) {
    {
      std::ofstream file(path, std::ios::binary | std::ios::trunc);
      file << request;
    }
    const auto parsed = parse_request(path.string());
    require(!parsed);
    require(!parsed.error().empty());
  };

  rejects(R"({"schema":"dxmt9.trace.request.v1","schema":"dxmt9.trace.request.v1"})");
  rejects(R"({"schema":)");
  rejects(
      R"({"schema":"dxmt9.trace.request.v1","config_sha256":"0000000000000000000000000000000000000000000000000000000000000000"})");
  std::filesystem::remove(path);
  std::cout << "Tracing config rejection cases passed\n";
}
