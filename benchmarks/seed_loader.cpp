#include "seed_loader.hpp"

#include <CommonCrypto/CommonDigest.h>
#include <array>
#include <fstream>
#include <iomanip>
#include <map>
#include <regex>
#include <sstream>
#include <stdexcept>

namespace dxmt9::bench {
namespace {
std::string digest(const std::vector<std::byte>& bytes) {
  std::array<unsigned char, CC_SHA256_DIGEST_LENGTH> hash{};
  CC_SHA256(bytes.data(), static_cast<CC_LONG>(bytes.size()), hash.data());
  std::ostringstream out;
  for (auto c : hash)
    out << std::hex << std::setw(2) << std::setfill('0') << unsigned(c);
  return out.str();
}
}  // namespace

std::vector<Seed> loadSeeds(const std::filesystem::path& manifest,
                            const std::filesystem::path& selection) {
  std::ifstream input(manifest);
  if (!input) throw std::runtime_error("cannot open manifest: " + manifest.string());
  std::vector<Seed> result;
  std::map<std::string, std::string> fields;
  bool seed = false;
  bool matched = false;
  const auto base = std::filesystem::weakly_canonical(manifest).parent_path();
  auto finish = [&] {
    if (!seed || fields["perf_corpus"] != "true") return;
    const auto path = std::filesystem::weakly_canonical(base / fields["file"]);
    if (!selection.empty() && selection.string() != fields["seed_id"] &&
        path != std::filesystem::weakly_canonical(selection))
      return;
    if (fields["file"].empty() || fields["campaign_id"].empty() ||
        !std::regex_match(fields["sha256"], std::regex("[0-9a-f]{64}")))
      throw std::runtime_error("incomplete perf seed provenance");
    for (const auto& prior : result)
      if (prior.path == path || prior.seed_id == fields["seed_id"])
        throw std::runtime_error("duplicate perf seed");
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file || file.tellg() <= 0 || file.tellg() > 32 * 1024 * 1024)
      throw std::runtime_error("missing, empty or oversized seed: " + path.string());
    Seed entry;
    entry.seed_id = fields["seed_id"];
    entry.source = fields["source"];
    auto count = [&](const char* key) {
      const auto& text = fields[key];
      if (text.empty() || text.find_first_not_of("0123456789") != std::string::npos)
        throw std::runtime_error("invalid seed count");
      return std::stoull(text);
    };
    entry.record_count = count("record_count");
    entry.draw_count = count("draw_count");
    if (entry.seed_id.empty() || entry.source.empty() || !entry.record_count || !entry.draw_count)
      throw std::runtime_error("missing seed counts or identity");
    entry.path = path;
    entry.sha256 = fields["sha256"];
    entry.campaign_id = fields["campaign_id"];
    entry.workload_class = fields["workload_class"];
    if (entry.workload_class.empty()) throw std::runtime_error("missing workload class");
    entry.bytes.resize(static_cast<std::size_t>(file.tellg()));
    file.seekg(0);
    if (!file.read(reinterpret_cast<char*>(entry.bytes.data()), entry.bytes.size()))
      throw std::runtime_error("cannot read seed");
    if (digest(entry.bytes) != entry.sha256) throw std::runtime_error("seed SHA-256 mismatch");
    result.push_back(std::move(entry));
    matched = true;
  };
  // Normalized registry subset: tables, single-line basic/literal strings and
  // booleans. Unrelated target/campaign arrays and inline tables are ignored.
  const std::regex table(R"(^\s*\[.*\]\s*(#.*)?$)");
  const std::regex field(
      R"re(^\s*([A-Za-z_][A-Za-z_0-9]*)\s*=\s*("([^"\\]*)"|'([^']*)'|(true|false))\s*(#.*)?$)re");
  const std::regex seed_table(R"(^\s*\[\[seed\]\]\s*(#.*)?$)");
  std::string line;
  while (std::getline(input, line)) {
    if (std::regex_match(line, table)) {
      finish();
      fields.clear();
      seed = std::regex_match(line, seed_table);
    } else if (seed) {
      std::smatch match;
      if (std::regex_match(line, match, field)) {
        const auto key = match[1].str();
        const auto value = match[3].matched   ? match[3].str()
                           : match[4].matched ? match[4].str()
                                              : match[5].str();
        if (!fields.emplace(key, value).second) throw std::runtime_error("duplicate seed field");
      } else if (line.find("perf_corpus") != std::string::npos ||
                 line.find("sha256") != std::string::npos ||
                 line.find("campaign_id") != std::string::npos ||
                 line.find("file") != std::string::npos ||
                 line.find("seed_id") != std::string::npos ||
                 line.find("source") != std::string::npos ||
                 line.find("record_count") != std::string::npos ||
                 line.find("draw_count") != std::string::npos ||
                 line.find("workload_class") != std::string::npos) {
        throw std::runtime_error("unsupported seed provenance syntax");
      }
    }
  }
  finish();
  if (result.empty()) throw std::runtime_error("manifest has no selected perf seeds");
  if (!selection.empty() && !matched)
    throw std::runtime_error("seed is not registered with perf_corpus = true");
  return result;
}
}  // namespace dxmt9::bench
