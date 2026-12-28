// @formal-binding: domain=shader lean=Dxmt9Semantics.D3dbcSemantics
#include "provider/wire/device_c_common.hpp"

#include "config/config.hpp"
#include "wire/generated/d3d9_shader_validate_tables.generated.hpp"

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

namespace dxmt9::d3d9::devicec {

namespace {

const char* dxmt9ShaderDumpDir() {
  static const std::string path = dxmt9::util::getenvString("DXMT9_DUMP_SHADER_BYTECODE_DIR");
  return path.empty() ? nullptr : path.c_str();
}

constexpr uint32_t kD3DSIO_PHASE = 0xfffdu;

}  // namespace

void maybeDumpShaderBytecode(const char* label, const uint32_t* bytecode, size_t wordCount,
                             uint64_t hash) {
  const char* dir = dxmt9ShaderDumpDir();
  if (!dir || !label || !bytecode || wordCount == 0) {
    return;
  }
  std::error_code ec;
  std::filesystem::create_directories(dir, ec);
  if (ec) {
    return;
  }
  const auto base = std::filesystem::path(dir) / (std::string(label) + "-" + std::to_string(hash));
  const auto binPath = base.string() + ".bin";
  const auto txtPath = base.string() + ".txt";
  if (!std::filesystem::exists(binPath, ec)) {
    std::ofstream bin(binPath, std::ios::binary);
    if (bin) {
      bin.write(reinterpret_cast<const char*>(bytecode),
                static_cast<std::streamsize>(wordCount * sizeof(uint32_t)));
    }
  }
  if (!std::filesystem::exists(txtPath, ec)) {
    std::ofstream txt(txtPath);
    if (txt) {
      txt << "words=" << wordCount << "\n";
      for (size_t i = 0; i < wordCount; ++i) {
        char buf[32];
        std::snprintf(buf, sizeof(buf), "%08x", bytecode[i]);
        txt << i << ": 0x" << buf << "\n";
      }
    }
  }
}

bool computeShaderBytecodeWordCount(const uint32_t* bytecode, size_t* outWords) {
  constexpr size_t kMaxShaderDwords = 1u << 16;
  if (!bytecode || !outWords) {
    return false;
  }
  const uint32_t version = bytecode[0];
  const uint32_t major = (version >> 8) & 0xffu;
  const uint32_t minor = version & 0xffu;
  const bool isVertex = (version >> 16) == generated::kD3dbcHeaderVS;
  size_t words = 1;
  while (words < kMaxShaderDwords) {
    const uint32_t token = bytecode[words++];
    const uint32_t opcode = token & 0xffffu;
    if (opcode == generated::kD3dbcTokenEnd) {
      *outWords = words;
      return true;
    }
    if (opcode == generated::kD3dbcTokenCommentOpcode) {
      const size_t commentWords = static_cast<size_t>((token >> 16) & 0x7fffu);
      if (commentWords > kMaxShaderDwords - words) {
        return false;
      }
      words += commentWords;
      continue;
    }
    if (opcode == kD3DSIO_PHASE) {
      continue;
    }
    const uint32_t encodedInstLen = (token >> 24) & 0x0fu;
    const size_t operandCount = static_cast<size_t>(
        generated::d3dbcResolveStreamSkipWords(opcode, isVertex, major, minor, encodedInstLen));
    if (operandCount > kMaxShaderDwords - words) {
      return false;
    }
    words += operandCount;
  }
  return false;
}

}  // namespace dxmt9::d3d9::devicec
