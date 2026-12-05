#pragma once

#include <cstddef>
#include <filesystem>
#include <string>
#include <vector>

namespace dxmt9::bench {
struct Seed {
  std::string seed_id;
  std::string source;
  std::size_t record_count = 0, draw_count = 0;
  std::filesystem::path path;
  std::string sha256;
  std::string campaign_id;
  std::string workload_class;
  std::vector<std::byte> bytes;
};
// Empty selection loads all perf_corpus entries. Explicit selection must still
// be registered, perf-qualified, and digest-matched; it is not a hash bypass.
std::vector<Seed> loadSeeds(const std::filesystem::path& manifest,
                            const std::filesystem::path& selection = {});
}  // namespace dxmt9::bench
