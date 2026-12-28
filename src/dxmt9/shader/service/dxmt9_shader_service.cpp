#include "shader/service/dxmt9_shader_service.hpp"

#include "util_hash.hpp"
#include "log/log.hpp"

#if defined(__APPLE__)
#include <execinfo.h>
#endif

#include <cstdlib>
#include <memory>
#include <mutex>
#include <unordered_map>

namespace dxmt9::core {

namespace {

using u64 = shader_service::u64;

struct ShaderBlob {
  std::string source;
  u64 irHash = 0;
  u64 sourceHash = 0;
};

std::mutex shaderBlobMutex;
std::unordered_map<u64, ShaderBlob> shaderBlobRegistry;
u64 nextShaderBlobHandle = 1;

u64 registerShaderBlob(std::string source, u64 irHash) {
  std::lock_guard lock(shaderBlobMutex);
  const u64 handle = nextShaderBlobHandle++;
  const u64 sourceHash = dxmt9::util::fnv1a64(source);
  shaderBlobRegistry.emplace(
      handle, ShaderBlob{.source = std::move(source), .irHash = irHash, .sourceHash = sourceHash});
  dxmt9::util::logf(dxmt9::util::LogLevel::Debug, "dxmt9-shader-service",
                    "compiled shader handle=%llu ir-hash=0x%llx source-hash=0x%llx",
                    static_cast<unsigned long long>(handle),
                    static_cast<unsigned long long>(irHash),
                    static_cast<unsigned long long>(sourceHash));
  return handle;
}

}  // namespace

namespace shader_service {

u64 compile(const WinemetalShaderCompileRequest& request) {
  try {
    return registerShaderBlob(dxmt9::core::makeShaderSourceFromRequest(request),
                              request.bytecodeHash);
  } catch (const std::exception& e) {
    dxmt9::util::logf(dxmt9::util::LogLevel::Error, "dxmt9-shader-service",
                      "compile failed: %s kind=%u bytecode=%p size=%llu hash=0x%llx variant=%p "
                      "sample=%u alpha=%u fog=%u",
                      e.what(), static_cast<unsigned>(request.kind), request.bytecode,
                      static_cast<unsigned long long>(request.bytecodeSize),
                      static_cast<unsigned long long>(request.bytecodeHash), request.variantKey,
                      static_cast<unsigned>(request.sampleCount),
                      static_cast<unsigned>(request.alphaTestEnable),
                      static_cast<unsigned>(request.fogMode));
#if defined(__APPLE__)
    void* frames[16];
    const int frameCount = backtrace(frames, 16);
    if (frameCount > 0) {
      std::unique_ptr<char*, decltype(&std::free)> symbols(backtrace_symbols(frames, frameCount),
                                                           &std::free);
      if (symbols) {
        for (int i = 0; i < frameCount; ++i) {
          dxmt9::util::logf(dxmt9::util::LogLevel::Error, "dxmt9-shader-service", "bt[%d]=%s", i,
                            symbols.get()[i]);
        }
      }
    }
#endif
    return 0;
  }
}

std::string source(u64 shaderHandle) {
  std::lock_guard lock(shaderBlobMutex);
  if (auto it = shaderBlobRegistry.find(shaderHandle); it != shaderBlobRegistry.end()) {
    return it->second.source;
  }
  return {};
}

u64 sourceSize(u64 shaderHandle) {
  std::lock_guard lock(shaderBlobMutex);
  if (auto it = shaderBlobRegistry.find(shaderHandle); it != shaderBlobRegistry.end()) {
    return static_cast<u64>(it->second.source.size());
  }
  return 0;
}

ShaderAttributionKeys attributionKeys(u64 shaderHandle) {
  std::lock_guard lock(shaderBlobMutex);
  if (auto it = shaderBlobRegistry.find(shaderHandle); it != shaderBlobRegistry.end()) {
    return ShaderAttributionKeys{.irHash = it->second.irHash, .sourceHash = it->second.sourceHash};
  }
  return {};
}

void destroy(u64 shaderHandle) {
  std::lock_guard lock(shaderBlobMutex);
  shaderBlobRegistry.erase(shaderHandle);
}

}  // namespace shader_service

}  // namespace dxmt9::core
