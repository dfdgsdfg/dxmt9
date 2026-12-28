#pragma once

// Internal helpers shared across dxmt9_pipeline_{cache,state_cache,key}.{cpp,mm}.

#include "pipeline/archive/dxmt9_archive_prewarm.hpp"
#include "pipeline/policy/dxmt9_async_pso_prefetch.hpp"
#include "pipeline/archive/dxmt9_metal_async_compile.hpp"
#include "pipeline/cache/dxmt9_pipeline_cache.hpp"

#include <future>
#include <string>
#include <utility>

namespace dxmt9::pipeline::detail {

inline constexpr u64 kFnvOffset = 1469598103934665603ull;
inline constexpr u64 kFnvPrime = 1099511628211ull;

inline u64 mix(u64 hash, u64 value) noexcept {
  hash ^= value;
  hash *= kFnvPrime;
  return hash;
}

using PipelineCompileQueue = PriorityCompileQueue<metal_base::MtlRenderPipelineHandle>;

bool synchronousPsoCompileEnabled() noexcept;
PipelineCompileQueue& pipelineCompileQueue();

metal_base::MtlArchiveHandle resolveArchiveForWorker(metal_base::MtlDeviceRef device,
                                                     metal_base::MtlArchiveHandle snapshot,
                                                     bool allowPrewarmArchive) noexcept;

metal_base::MtlRenderPipelineHandle compileRenderPipelineWithArchiveLookup(
    metal_base::MtlDeviceRef device, const metal_async::Metal4RenderStageFunctions& stages,
    metal_base::RenderPipelineDesc& info, metal_base::MtlArchiveRef archive, bool& outArchiveHit,
    const shaders::VertexDescriptorSpec* vertexDescriptor = nullptr);

template <typename Fn>
std::shared_future<metal_base::MtlRenderPipelineHandle> submitPipelineBuild(Fn&& fn) {
  if (synchronousPsoCompileEnabled()) {
    std::promise<metal_base::MtlRenderPipelineHandle> promise;
    try {
      promise.set_value(std::forward<Fn>(fn)());
    } catch (...) {
      promise.set_exception(std::current_exception());
    }
    return promise.get_future().share();
  }
  return pipelineCompileQueue().submit(std::forward<Fn>(fn));
}

std::shared_future<metal_base::MtlLibraryHandle> getOrSubmitSourceLibraryLocked(
    Cache& cache, metal_base::MtlDeviceHandle device, u64 sourceHash, const std::string& source);

}  // namespace dxmt9::pipeline::detail
