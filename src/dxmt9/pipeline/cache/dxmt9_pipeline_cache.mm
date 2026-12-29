#include "pipeline/cache/dxmt9_pipeline_cache.hpp"
#include "metal_base/generated/dxmt9_pipeline_policy_tables.generated.hpp"
#include "pipeline/cache/dxmt9_pipeline_cache_internal.hpp"
#include "dxmt9/assert.hpp"
#include "pipeline/archive/dxmt9_archive_prewarm.hpp"
#include "pipeline/policy/dxmt9_async_pso_prefetch.hpp"
#include "pipeline/policy/dxmt9_lru_cache.hpp"
#include "pipeline/archive/dxmt9_shader_archive.hpp"
#include "pipeline/policy/dxmt9_shader_backend_adt.hpp"
#include "perf/dxmt9_debug_trace.hpp"
#include "perf/dxmt9_flight_recorder.hpp"
#include "shader/service/dxmt9_draw_shader.hpp"
#include "shader/abi/dxmt9_draw_state.hpp"
#include "shader/abi/dxmt9_shader_air_cache_axes.hpp"
#include "shader/msl/dxmt9_ffp_shaders.hpp"
#include "metal_base/dxmt9_format_convert.hpp"
#include "pipeline/archive/dxmt9_metal_async_compile.hpp"
#include "metal_base/dxmt9_metal_direct.hpp"
#include "metal_base/dxmt9_metal_labels.hpp"
#include "perf/dxmt9_perf_counters.hpp"
#include "perf/dxmt9_pso_cache_diagnostics.hpp"
#include "resources/pool/dxmt9_resource_pool.hpp"
#include "shader/ir/dxmt9_ffp_ir_lower.hpp"
#include "shader/air/dxmt9_shader_air_emitter.hpp"
#include "shader/air/dxmt9_shader_air_validator_client.hpp"
#include "shader/ir/dxmt9_shader_d3dbc_trace.hpp"
#include "shader/ir/dxmt9_shader_d3dbc_validator_client.hpp"
#include "shader/d3dbc/dxmt9_shader_decoder.hpp"
#include "shader/runtime_abi/dxmt9_shader_msl_trace.hpp"
#include "shader/runtime_abi/dxmt9_shader_msl_validator_client.hpp"
#include "shader/runtime_abi/dxmt9_shader_pp_narrow.hpp"
#include "shader/runtime_abi/dxmt9_shader_runtime_abi.hpp"
#include "shader/generated/dxmt9_shader_semantics_tables.generated.hpp"
#include "shader/msl/dxmt9_shader_sources.hpp"
#include "shader/ir/dxmt9_shader_ssa_ir.hpp"
#include "shader/service/dxmt9_shader_translator.hpp"
#include "shader/abi/dxmt9_vs_const_banks.hpp"
#include "config/config.hpp"
#include "config/generated/dxmt9_config_policy_tables.generated.hpp"
#include "config/runtime_config.hpp"
#include "log/log.hpp"
#include "util_overloaded.hpp"

#include <algorithm>
#include <atomic>
#include <bit>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <condition_variable>
#include <deque>
#include <exception>
#include <future>
#include <mutex>
#include <optional>
#include <string_view>
#include <thread>
#include <type_traits>
#include <unordered_set>
#include <utility>
#include <vector>

namespace dxmt9::pipeline {

using detail::kFnvOffset;
using detail::mix;

namespace {

diagnostics::PsoCacheKeyAxes makePsoCacheKeyAxes(const ShaderVariantKey& key) noexcept {
  auto hashValues = [](auto&& values) {
    u64 hash = kFnvOffset;
    for (const auto& value : values) {
      hash = mix(hash, static_cast<u64>(value));
    }
    return hash;
  };

  u64 sourceTupleHash = kFnvOffset;
  sourceTupleHash = mix(sourceTupleHash, key.vertexSourceHash);
  sourceTupleHash = mix(sourceTupleHash, key.fragmentSourceHash);

  u64 blendShapeHash = kFnvOffset;
  for (const auto& blend : key.blend) {
    blendShapeHash = mix(blendShapeHash, static_cast<u64>(BlendAttachmentKeyHash{}(blend)));
  }

  u64 depthStencilShapeHash = kFnvOffset;
  depthStencilShapeHash = mix(depthStencilShapeHash, key.depthFormat);
  depthStencilShapeHash = mix(depthStencilShapeHash, key.stencilFormat);

  u64 modeBits = kFnvOffset;
  modeBits = mix(modeBits, key.emitterVersion);
  modeBits = mix(modeBits, key.sourceLayoutVersion);
  modeBits = mix(modeBits, key.debugEnvSchemaVersion);
  modeBits = mix(modeBits, key.debugEnvKey);
  modeBits = mix(modeBits, static_cast<u64>(key.textured));
  modeBits = mix(modeBits, static_cast<u64>(key.linear));
  modeBits = mix(modeBits, static_cast<u64>(key.clipPlanes));
  modeBits = mix(modeBits, static_cast<u64>(key.fogActive));
  modeBits = mix(modeBits, static_cast<u64>(key.alphaTestActive));
  modeBits = mix(modeBits, static_cast<u64>(key.fogConfig));
  modeBits = mix(modeBits, static_cast<u64>(key.alphaTestFunc));
  modeBits = mix(modeBits, static_cast<u64>(key.alphaToCoverage));
  modeBits = mix(modeBits, static_cast<u64>(key.vsDirectBankedFloat));
  modeBits = mix(modeBits, static_cast<u64>(key.psDirectBankedFloat));
  modeBits = mix(modeBits, static_cast<u64>(key.samplerLodBias));
  modeBits = mix(modeBits, static_cast<u64>(key.flatShading));
  modeBits = mix(modeBits, static_cast<u64>(key.ditherTargetPacked));
  modeBits = mix(modeBits, static_cast<u64>(key.meshEmulationMode));
  modeBits = mix(modeBits, static_cast<u64>(key.airBackend));
  modeBits = mix(modeBits, static_cast<u64>(key.fragmentlessDepthOnly));

  return diagnostics::PsoCacheKeyAxes{
      .sourceTupleHash = sourceTupleHash,
      .backendIdentityHash = key.hash,
      .vertexSourceHash = key.vertexSourceHash,
      .fragmentSourceHash = key.fragmentSourceHash,
      .vsoutShapeHash = key.vsOutLayoutKey,
      .textureMask = key.textureMask,
      .textureTypesHash = hashValues(key.textureTypes),
      .sampledDepthShapeHash =
          key.sampledDepthTextureMask | (static_cast<u64>(key.shadowCompareMask) << 32u),
      .fetch4ShapeHash = key.fetch4SamplerMask,
      .x8ShapeHash = key.x8AlphaOneTextureMask ^ std::rotl(key.floatRtOneFillPacked, 16) ^
                     (static_cast<u64>(key.halfSampleSafeMask) << 32u),
      .sampleCount = key.sampleCount,
      .colorFormatShapeHash = hashValues(key.colorFormats),
      .blendShapeHash = blendShapeHash,
      .depthStencilShapeHash = depthStencilShapeHash,
      .modeBits = modeBits,
  };
}

void observeFinalPsoInsertion(const ShaderVariantKey& key) noexcept {
  if (!perf::psoCacheDiagnosticsEnabled()) {
    return;
  }
  const auto axes = makePsoCacheKeyAxes(key);
  perf::recordPsoCacheFinalInsertion();
  diagnostics::observePsoCacheKeyAxes(axes);
  diagnostics::observePsoCacheFinalFanout(axes.sourceTupleHash);
}

bool pipelineBuildTraceEnabled() noexcept {
  static const bool enabled = util::getenvFlag("DXMT9_TRACE_QUEUE");
  return enabled;
}

void traceDrawPipelineBuild(const char* stage, const ShaderVariantKey& key, u64 sourceHash) {
  if (!pipelineBuildTraceEnabled()) {
    return;
  }
  util::logf(util::LogLevel::Info, "dxmt9-pipeline-cache",
             "draw-pso %s variant=0x%llx source=0x%llx air=%u tile0=%u:%u "
             "fetch4=0x%x "
             "sampled_depth=0x%x fragmentless=%u sample=%u "
             "color0=%u depth=%u stencil=%u vsout=0x%llx alpha_to_coverage=%u",
             stage ? stage : "unknown", static_cast<unsigned long long>(key.hash),
             static_cast<unsigned long long>(sourceHash),
             pipeline::generated::archiveBackendNamespace(key.airBackend),
             static_cast<unsigned>(key.fusedTileInputSamplers[0]),
             static_cast<unsigned>(key.fusedTileLogicalSlots[0]),
             static_cast<unsigned>(key.fetch4SamplerMask),
             static_cast<unsigned>(key.sampledDepthTextureMask),
             key.fragmentlessDepthOnly ? 1u : 0u,
             static_cast<unsigned>(std::max(1u, key.sampleCount)),
             static_cast<unsigned>(key.colorFormats[0]), static_cast<unsigned>(key.depthFormat),
             static_cast<unsigned>(key.stencilFormat),
             static_cast<unsigned long long>(key.vsOutLayoutKey), key.alphaToCoverage ? 1u : 0u);
}

std::shared_future<metal_base::MtlRenderPipelineHandle> makeReadyPipelineFuture(
    metal_base::MtlRenderPipelineHandle value = {}) {
  std::promise<metal_base::MtlRenderPipelineHandle> promise;
  promise.set_value(std::move(value));
  return promise.get_future().share();
}

using PipelineCompileQueue = PriorityCompileQueue<metal_base::MtlRenderPipelineHandle>;

std::atomic<bool> pipelineCompileQueueDestroyed{false};

struct PipelineCompileQueueGuard {
  PipelineCompileQueue queue{};
  ~PipelineCompileQueueGuard() {
    pipelineCompileQueueDestroyed.store(true, std::memory_order_release);
  }
};

void fillDrawRenderPipelineInfo(metal_base::RenderPipelineDesc& info,
                                const ShaderVariantKey& sourceKey, obj_handle_t vertexFunction,
                                obj_handle_t fragmentFunction) noexcept {
  info.vertex_function = vertexFunction;
  info.fragment_function = fragmentFunction;
  info.raster_sample_count = std::max(1u, sourceKey.sampleCount);
  info.alpha_to_coverage_enabled = sourceKey.alphaToCoverage;
  info.depth_pixel_format = static_cast<metal_base::PixelFormat>(sourceKey.depthFormat);
  info.stencil_pixel_format = static_cast<metal_base::PixelFormat>(sourceKey.stencilFormat);
  info.rasterization_enabled = true;
  for (std::size_t i = 0; i < core::kMaxRenderTargets; ++i) {
    auto& ca = info.colors[i];
    ca.pixel_format = static_cast<metal_base::PixelFormat>(sourceKey.colorFormats[i]);
    ca.blending_enabled = sourceKey.blend[i].blendingEnabled;
    ca.rgb_blend_operation = convert::toBlendOperation(sourceKey.blend[i].rgbBlendOperation);
    ca.alpha_blend_operation = convert::toBlendOperation(sourceKey.blend[i].alphaBlendOperation);
    ca.src_rgb_blend_factor = convert::toBlendFactor(sourceKey.blend[i].sourceRGBBlendFactor);
    ca.dst_rgb_blend_factor = convert::toBlendFactor(sourceKey.blend[i].destinationRGBBlendFactor);
    ca.src_alpha_blend_factor =
        convert::toBlendFactor(sourceKey.blend[i].sourceAlphaBlendFactor, true);
    ca.dst_alpha_blend_factor =
        convert::toBlendFactor(sourceKey.blend[i].destinationAlphaBlendFactor, true);
    ca.write_mask = convert::toColorWriteMask(sourceKey.blend[i].colorWriteMask);
  }
  for (std::size_t r = 0; r < sourceKey.fusedTileLogicalSlots.size(); ++r) {
    const std::uint8_t slot = sourceKey.fusedTileLogicalSlots[r];
    const u32 fmt = sourceKey.fusedTilePixelFormats[r];
    if (slot < 8u && fmt != 0u) {
      auto& ca = info.colors[slot];
      ca.pixel_format = static_cast<metal_base::PixelFormat>(fmt);
      ca.blending_enabled = false;
      ca.write_mask = 0u;
    }
  }
}

metal_base::MtlLibraryHandle getOrLoadAirLibrary(StageShaderCacheImpl* stageCache,
                                                 metal_base::MtlDeviceHandle& device, u64 airHash,
                                                 const std::vector<std::uint8_t>& metallibBytes);

std::shared_future<metal_base::MtlLibraryHandle> makeReadyLibraryFuture(
    metal_base::MtlLibraryHandle lib) {
  std::promise<metal_base::MtlLibraryHandle> promise;
  promise.set_value(std::move(lib));
  return promise.get_future().share();
}

enum class PipelineBuildFailureStage : std::uint8_t {
  Library,
  Function,
  Pso,
};

void countPipelineBuildFailure(PipelineBuildFailureStage stage) {
  perf::countPipelineBuildFailDraw();
  switch (stage) {
    case PipelineBuildFailureStage::Library:
      perf::countPipelineBuildFailLibrary();
      break;
    case PipelineBuildFailureStage::Function:
      perf::countPipelineBuildFailFunction();
      break;
    case PipelineBuildFailureStage::Pso:
      perf::countPipelineBuildFailPso();
      break;
  }
}

void logPipelineBuildFailureOnce(const char* stage, const ShaderVariantKey& key, u64 sourceHash) {
  static std::mutex mutex;
  static std::unordered_set<u64> logged;
  const u64 stageHash = core::hashString(stage ? std::string_view(stage) : std::string_view{});
  const u64 logKey = key.hash ^ (sourceHash << 1u) ^ (stageHash << 2u);
  bool shouldLog = false;
  {
    std::lock_guard lock(mutex);
    shouldLog = logged.size() < 64u && logged.insert(logKey).second;
  }
  if (!shouldLog) {
    return;
  }
  util::logf(util::LogLevel::Error, "dxmt9-pipeline-cache",
             "draw pipeline build failed: stage=%s variant=0x%llx source=0x%llx "
             "color0fmt=%u depthfmt=%u stencilfmt=%u",
             stage ? stage : "unknown", static_cast<unsigned long long>(key.hash),
             static_cast<unsigned long long>(sourceHash),
             static_cast<unsigned>(key.colorFormats[0]), static_cast<unsigned>(key.depthFormat),
             static_cast<unsigned>(key.stencilFormat));
}

void logAirPsoFallbackOnce(const ShaderVariantKey& airKey, const ShaderVariantKey& mslKey) {
  static std::mutex mutex;
  static std::unordered_set<u64> logged;
  const u64 logKey = airKey.hash ^ (mslKey.hash << 1u);
  bool shouldLog = false;
  {
    std::lock_guard lock(mutex);
    shouldLog = logged.size() < 64u && logged.insert(logKey).second;
  }
  if (!shouldLog) {
    return;
  }
  util::logf(util::LogLevel::Warn, "dxmt9-pipeline-cache",
             "air render PSO failed; recovered via MSL fallback: "
             "air_variant=0x%llx msl_variant=0x%llx color0fmt=%u depthfmt=%u stencilfmt=%u",
             static_cast<unsigned long long>(airKey.hash),
             static_cast<unsigned long long>(mslKey.hash),
             static_cast<unsigned>(mslKey.colorFormats[0]),
             static_cast<unsigned>(mslKey.depthFormat),
             static_cast<unsigned>(mslKey.stencilFormat));
}

}  // namespace

namespace detail {

bool synchronousPsoCompileEnabled() noexcept {
  static const bool enabled =
      util::getenvFlag("MTL_CAPTURE_ENABLED") || util::getenvFlag("METAL_CAPTURE_ENABLED");
  return enabled;
}

PipelineCompileQueue& pipelineCompileQueue() {
  static PipelineCompileQueueGuard guard;
  return guard.queue;
}

metal_base::MtlArchiveHandle resolveArchiveForWorker(metal_base::MtlDeviceRef device,
                                                     metal_base::MtlArchiveHandle snapshot,
                                                     bool allowPrewarmArchive) noexcept {
  if (snapshot) {
    return snapshot;
  }
  if (!allowPrewarmArchive) {
    return {};
  }
  if (archive_prewarm::archiveLoadInFlight()) {
    archive_prewarm::waitForInFlightLoad(2000u);
  }
  return archive_prewarm::loadedArchiveForDevice(device);
}

metal_base::MtlRenderPipelineHandle compileRenderPipelineWithArchiveLookup(
    metal_base::MtlDeviceRef device, const metal_async::Metal4RenderStageFunctions& stages,
    metal_base::RenderPipelineDesc& info, metal_base::MtlArchiveRef archive, bool& outArchiveHit,
    const shaders::VertexDescriptorSpec* vertexDescriptor) {
  return metal_async::compileRenderPipelineSync(device, stages, info, archive, outArchiveHit,
                                                vertexDescriptor);
}

std::shared_future<metal_base::MtlLibraryHandle> getOrSubmitSourceLibraryLocked(
    Cache& cache, metal_base::MtlDeviceHandle device, u64 sourceHash, const std::string& source)
    DXMT9_REQUIRES(cache.mutex) {
  const u64 stamp = ++cache.sourceLibraryClock_;
  if (auto it = cache.sourceLibraries.find(sourceHash); it != cache.sourceLibraries.end()) {
    it->second.lastUsedTick = stamp;
    perf::recordPsoCacheSourceLibraryLookup(/*hit=*/true,
                                            /*insertion=*/false);
    return it->second.future;
  }

  // Bound MSL fallback sourceLibraries map via LRU eviction so long sessions
  // never grow MTLLibrary retention unboundedly.
  if (cache.sourceLibraries.size() >= Cache::kMaxSourceLibraries) {
    auto victim = cache.sourceLibraries.end();
    u64 oldestTick = std::numeric_limits<u64>::max();
    for (auto it = cache.sourceLibraries.begin(); it != cache.sourceLibraries.end(); ++it) {
      if (it->second.lastUsedTick < oldestTick) {
        oldestTick = it->second.lastUsedTick;
        victim = it;
      }
    }
    if (victim != cache.sourceLibraries.end()) {
      cache.sourceLibraries.erase(victim);
    }
  }

  std::shared_future<metal_base::MtlLibraryHandle> future;
  if (!synchronousPsoCompileEnabled() && metal_async::useDirectAsyncMetalCompile()) {
    auto promise = std::make_shared<std::promise<metal_base::MtlLibraryHandle>>();
    future = promise->get_future().share();
    metal_async::compileLibraryAsync(
        device, source, [promise = std::move(promise)](metal_base::MtlLibraryHandle lib) mutable {
          promise->set_value(std::move(lib));
        });
  } else {
    std::promise<metal_base::MtlLibraryHandle> promise;
    promise.set_value(shaders::makeLibrary(device, source));
    future = promise.get_future().share();
  }
  cache.sourceLibraries.emplace(sourceHash, SourceLibraryEntry{future, stamp});
  perf::recordPsoCacheSourceLibraryLookup(/*hit=*/false,
                                          /*insertion=*/true);
  perf::recordSourceLibraryEntryCount(cache.sourceLibraries.size());
  return future;
}

}  // namespace detail

using detail::compileRenderPipelineWithArchiveLookup;
using detail::getOrSubmitSourceLibraryLocked;
using detail::pipelineCompileQueue;
using detail::resolveArchiveForWorker;
using detail::submitPipelineBuild;
using detail::synchronousPsoCompileEnabled;

struct StageIrCacheKey {
  u64 bytecodeHash = 0;
  bool isVertex = false;
  bool tex0Bound = false;
  bool msaaSampleMask = false;
  bool strictFloatEmulation = false;
  friend bool operator==(const StageIrCacheKey&, const StageIrCacheKey&) = default;
};

struct StageIrCacheKeyHash {
  std::size_t operator()(const StageIrCacheKey& k) const noexcept {
    u64 h = 14695981039346656037ull;
    auto m = [&](u64 v) {
      h ^= v;
      h *= 1099511628211ull;
    };
    m(k.bytecodeHash);
    m((k.isVertex ? 1ull : 0ull) | (k.tex0Bound ? 2ull : 0ull) | (k.msaaSampleMask ? 4ull : 0ull) |
      (k.strictFloatEmulation ? 8ull : 0ull));
    return static_cast<std::size_t>(h);
  }
};

struct CachedStageIrEntry {
  d3d9bc::ShaderIR decoded{};
  ir::IrModule optimizedIr{};
  ir::SamplerUsageMasks samplerUsage{};
};

struct StageAirCacheKey {
  u64 bytecodeHash = 0;
  u64 debugEnvKey = 0;
  u64 vsOutLayoutHash = 0;
  u64 stageSpecificHash = 0;
  bool isVertex = false;
  friend bool operator==(const StageAirCacheKey&, const StageAirCacheKey&) = default;
};

struct StageAirCacheKeyHash {
  std::size_t operator()(const StageAirCacheKey& k) const noexcept {
    u64 h = 14695981039346656037ull;
    auto m = [&](u64 v) {
      h ^= v;
      h *= 1099511628211ull;
    };
    m(k.bytecodeHash);
    m(k.debugEnvKey);
    m(k.vsOutLayoutHash);
    m(k.stageSpecificHash);
    m(k.isVertex ? 1ull : 0ull);
    return static_cast<std::size_t>(h);
  }
};

struct CachedStageAirEntry {
  u64 airHash = 0;
  std::size_t metallibBytes = 0;
  metal_base::MtlLibraryHandle library{};
};

struct StageShaderCacheImpl {
  static constexpr std::size_t kMaxIrEntries = 1024u;
  static constexpr std::size_t kMaxAirEntries = 2048u;
  static constexpr std::size_t kMaxAirBytes = 64u * 1024u * 1024u;
  std::mutex mutex{};
  LruMap<StageIrCacheKey, std::shared_ptr<const CachedStageIrEntry>, StageIrCacheKeyHash> irCache{
      kMaxIrEntries};
  LruMap<StageAirCacheKey, CachedStageAirEntry, StageAirCacheKeyHash> airCache{kMaxAirEntries,
                                                                               kMaxAirBytes};
  // Content-hash deduplication for loaded AIR MTLLibraries, bounded by the same
  // LRU budget so AIR handles are never double-retained in unbounded
  // Cache::sourceLibraries.
  LruMap<u64, metal_base::MtlLibraryHandle> airLibrariesByHash{kMaxAirEntries, kMaxAirBytes};
  // Deduplicates MSL fallback MTLLibrary compiles across PSO variants sharing a
  // failing AIR shader pair without taking Cache::mutex inside buildDrawPso.
  LruMap<u64, metal_base::MtlLibraryHandle> mslFallbackLibrariesByHash{kMaxAirEntries};
  std::atomic<u64> irHits{0};
  std::atomic<u64> irMisses{0};
  std::atomic<u64> airHits{0};
  std::atomic<u64> airMisses{0};
  std::atomic<u64> airPsoMslFallbackAttempts{0};
  std::atomic<u64> airPsoMslFallbackSuccesses{0};
  std::atomic<u64> mslFallbackLibraryHits{0};
  std::atomic<u64> mslFallbackLibraryMisses{0};
  std::atomic<bool> hasTestAirLibraryOverride{false};
  metal_base::MtlLibraryHandle testAirVertexLibraryOverride{};
  metal_base::MtlLibraryHandle testAirFragmentLibraryOverride{};
};

namespace {

metal_base::MtlLibraryHandle getOrLoadAirLibrary(StageShaderCacheImpl* stageCache,
                                                 metal_base::MtlDeviceHandle& device, u64 airHash,
                                                 const std::vector<std::uint8_t>& metallibBytes) {
  if (stageCache) {
    std::lock_guard lock(stageCache->mutex);
    if (auto* hit = stageCache->airLibrariesByHash.find(airHash); hit != nullptr && *hit) {
      perf::recordPsoCacheSourceLibraryLookup(/*hit=*/true, /*insertion=*/false);
      return *hit;
    }
  }
  // Deserialize MTLLibrary outside any cache mutex so concurrent PSO lookups
  // and prefetches never stall on library loading.
  auto lib = shaders::makeLibraryFromData(device, metallibBytes);
  if (!lib) {
    return {};
  }
  std::vector<metal_base::MtlLibraryHandle> evicted;
  if (stageCache) {
    std::lock_guard lock(stageCache->mutex);
    if (auto* hit = stageCache->airLibrariesByHash.find(airHash); hit != nullptr && *hit) {
      perf::recordPsoCacheSourceLibraryLookup(/*hit=*/true, /*insertion=*/false);
      return *hit;
    }
    stageCache->airLibrariesByHash.insertOrAssign(airHash, lib, metallibBytes.size(), &evicted);
    perf::recordPsoCacheSourceLibraryLookup(/*hit=*/false, /*insertion=*/true);
    perf::recordSourceLibraryEntryCount(stageCache->airLibrariesByHash.size());
  }
  // `evicted` drops outside stageCache->mutex.
  return lib;
}

metal_base::MtlLibraryHandle getOrCompileMslFallbackLibrary(StageShaderCacheImpl* stageCache,
                                                            const std::atomic<bool>* alive,
                                                            metal_base::MtlDeviceHandle& device,
                                                            u64 sourceHash,
                                                            const std::string& source) {
  if (stageCache) {
    std::lock_guard lock(stageCache->mutex);
    if (auto* hit = stageCache->mslFallbackLibrariesByHash.find(sourceHash);
        hit != nullptr && *hit) {
      stageCache->mslFallbackLibraryHits.fetch_add(1u, std::memory_order_relaxed);
      return *hit;
    }
  }
  auto lib = shaders::makeLibrary(device, source);
  if (!lib) {
    return {};
  }
  std::vector<metal_base::MtlLibraryHandle> evicted;
  if (stageCache) {
    stageCache->mslFallbackLibraryMisses.fetch_add(1u, std::memory_order_relaxed);
    if (!alive || alive->load(std::memory_order_acquire)) {
      std::lock_guard lock(stageCache->mutex);
      if (auto* hit = stageCache->mslFallbackLibrariesByHash.find(sourceHash);
          hit != nullptr && *hit) {
        return *hit;
      }
      stageCache->mslFallbackLibrariesByHash.insertOrAssign(sourceHash, lib, 0u, &evicted);
    }
  }
  // `evicted` drops outside stageCache->mutex.
  return lib;
}

u64 hashShaderBytecodeIdentity(const core::ShaderRef& ref) noexcept {
  u64 h = 14695981039346656037ull;
  auto m = [&](u64 v) {
    h ^= v;
    h *= 1099511628211ull;
  };
  m(static_cast<u64>(ref.kind()) + 1ull);
  if (const auto* bc = ref.bytecode()) {
    if (bc->hash != 0u) {
      m(bc->hash);
      return h ? h : 1u;
    }
    for (std::uint8_t b : bc->bytes) {
      m(static_cast<u64>(b));
    }
    return h ? h : 1u;
  }
  if (const auto* vk = ref.vertexKey()) {
    m(vk->hash != 0u ? vk->hash : ref.hash);
    m(static_cast<u64>(vk->lightingEnabled) | (static_cast<u64>(vk->specularEnabled) << 1u) |
      (static_cast<u64>(vk->localViewer) << 2u) | (static_cast<u64>(vk->normalizeNormals) << 3u) |
      (static_cast<u64>(vk->indexedVertexBlend) << 4u) |
      (static_cast<u64>(vk->pointScaleEnable) << 5u) | (static_cast<u64>(vk->vertexBlend) << 8u) |
      (static_cast<u64>(vk->clipPlaneMask) << 16u));
    for (u32 i = 0u; i < core::kMaxLights; ++i) {
      m(static_cast<u64>(vk->lightEnabled[i]) | (static_cast<u64>(vk->lightType[i]) << 8u));
    }
    for (u32 cm : vk->colorMaterialMode)
      m(cm);
    for (u32 tf : vk->texTransformFlags)
      m(tf);
    for (u32 tg : vk->texCoordGen)
      m(tg);
    return h ? h : 1u;
  }
  if (const auto* pk = ref.pixelKey()) {
    m(pk->hash != 0u ? pk->hash : ref.hash);
    m(static_cast<u64>(pk->fogMode) | (static_cast<u64>(pk->pointSpriteEnable) << 8u) |
      (static_cast<u64>(pk->specularEnabled) << 9u) | (static_cast<u64>(pk->flatShading) << 10u));
    for (const auto& st : pk->stages) {
      m(st.colorOp);
      m(st.colorArg1);
      m(st.colorArg2);
      m(st.colorArg0);
      m(st.alphaOp);
      m(st.alphaArg1);
      m(st.alphaArg2);
      m(st.alphaArg0);
      m(st.resultArg);
      m(st.texType);
      m(st.texCoordIndex);
      m(st.texTransformFlags);
    }
    return h ? h : 1u;
  }
  return 0u;
}

u64 hashVertexDeclForStageCache(const core::VertexDeclSnapshot& decl,
                                bool includeStreamStrides) noexcept {
  u64 h = 14695981039346656037ull;
  auto m = [&](u64 v) {
    h ^= v;
    h *= 1099511628211ull;
  };
  m(decl.fvf);
  if (includeStreamStrides) {
    // RawBufferPull bakes streams[1..15].stride directly into emitted AIR/MSL;
    // include every stream stride so different multi-stream strides never
    // alias in the stage IR/AIR cache.
    for (unsigned s = 0u; s < core::kMaxStreams; ++s) {
      m(decl.streams[s].stride);
    }
  }
  m(decl.elements.size());
  for (const auto& el : decl.elements) {
    m((static_cast<u64>(el.stream) << 48u) | (static_cast<u64>(el.offset) << 32u) |
      (static_cast<u64>(el.type) << 16u) | (static_cast<u64>(el.method) << 12u) |
      (static_cast<u64>(el.usage) << 8u) | static_cast<u64>(el.usageIndex));
  }
  return h;
}

StageIrCacheKey makeStageIrCacheKey(bool isVertex, const core::ShaderRef& shader,
                                    const drawshader::ShaderSourceContext& ctx) noexcept {
  StageIrCacheKey k{};
  k.bytecodeHash = hashShaderBytecodeIdentity(shader);
  k.isVertex = isVertex;
  k.strictFloatEmulation = util::generated::usesStrictFloatEmulation(
      static_cast<util::generated::FloatEmulationMode>(util::runtimeConfig().floatEmulation));
  if (!isVertex) {
    k.tex0Bound = !ctx.textures.empty() && ctx.textures[0];
    k.msaaSampleMask = (ctx.sampleCount > 1u && ctx.multisampleMaskActive);
  }
  return k;
}

u64 hashVsOutLayoutFull(const shaders::VSOutLayout& l) noexcept {
  u64 h = 14695981039346656037ull;
  auto m = [&](u64 v) {
    h ^= v;
    h *= 1099511628211ull;
  };
  m(l.texcoordMask);
  for (std::uint8_t w : l.texcoordWidth)
    m(w);
  m((l.color ? 1ull : 0ull) | (l.secondaryColor ? 2ull : 0ull) | (l.fogFactor ? 4ull : 0ull) |
    (l.pointSize ? 8ull : 0ull));
  m(l.extraVaryingCount);
  for (std::size_t i = 0u; i < l.extraVaryingCount && i < shaders::kMaxVsOutExtraVaryings; ++i) {
    m((static_cast<u64>(l.extraVaryings[i].usage) << 8u) |
      static_cast<u64>(l.extraVaryings[i].usageIndex));
  }
  return h;
}

StageAirCacheKey makeStageAirCacheKey(
    bool isVertex, const core::ShaderRef& shader, const ShaderVariantKey& key,
    const drawshader::ShaderSourceContext& ctx, ir::SamplerUsageMasks samplerUsage = {},
    bool pixelShaderModel1 = false, bool projectPixelSamplerAxes = false,
    bool pixelFogAllowed = true, bool fcFogEligible = false) noexcept {
  StageAirCacheKey k{};
  k.bytecodeHash = hashShaderBytecodeIdentity(shader);
  k.debugEnvKey =
      key.debugEnvKey ^
      (util::generated::usesStrictFloatEmulation(
           static_cast<util::generated::FloatEmulationMode>(util::runtimeConfig().floatEmulation))
           ? (1ull << 63)
           : 0ull);
  k.vsOutLayoutHash = hashVsOutLayoutFull(ctx.vsOutLayout);
  k.isVertex = isVertex;
  u64 h = 14695981039346656037ull;
  auto m = [&](u64 v) {
    h ^= v;
    h *= 1099511628211ull;
  };
  if (isVertex) {
    m(hashVertexDeclForStageCache(ctx.vertexDecl, !ctx.useStageInVertexFetch));
    m(ctx.useStageInVertexFetch ? 1ull : 0ull);
    m(key.vertexDescriptorHash);
    m(ctx.clipPlaneMask);
    m(ctx.isPointPrimitive ? 1ull : 0ull);
    m(ctx.fragmentlessDepthOnly ? 1ull : 0ull);
    m(ctx.vsDirectBankedFloat ? 1ull : 0ull);
    m(ctx.floatRtOneFillPacked >> 32u);
    m(ctx.x8AlphaOneTextureMask >> 16u);
  } else {
    if (projectPixelSamplerAxes) {
      const ir::AirSamplerCacheAxes samplerAxes = ir::makeAirSamplerCacheAxes(
          ctx, samplerUsage.sampled, samplerUsage.declared, pixelShaderModel1);
      m(samplerAxes.sampledSamplers);
      m(samplerAxes.declaredSamplers);
      m(samplerAxes.boundTextureMask);
      m(samplerAxes.unboundTextureFallback ? 1ull : 0ull);
      for (std::uint8_t textureType : samplerAxes.legacyTextureTypes)
        m(textureType);
      m(samplerAxes.halfSampleSafeMask);
      m(samplerAxes.fetch4SamplerMask);
      m(samplerAxes.x8AlphaOneTextureMask);
      m(samplerAxes.floatRtOneFillPacked);
      m(samplerAxes.sampledDepthTextureMask);
      m(samplerAxes.shadowCompareMask);
      m(samplerAxes.ps1ProjectedDivisorPacked);
    } else {
      u32 texMask = 0u;
      for (std::size_t s = 0u; s < ctx.textures.size() && s < 16u; ++s) {
        if (ctx.textures[s]) texMask |= (1u << s);
      }
      m(texMask);
      m(ctx.unboundTextureFallback ? 1ull : 0ull);
      for (std::size_t s = 0u; s < ctx.textureTypes.size() && s < 16u; ++s) {
        m(static_cast<u64>(ctx.textureTypes[s]));
      }
      m(shaders::generated::normalizeHalfSampleSafeMask(
          ctx.halfSampleSafeMask, ctx.sampledDepthTextureMask, ctx.shadowCompareMask,
          ctx.fetch4SamplerMask, 0xffffu));
      m(ctx.fetch4SamplerMask);
      m(ctx.x8AlphaOneTextureMask & 0xffffu);
      m(ctx.floatRtOneFillPacked & 0xffffffffull);
      m(shaders::generated::normalizeSampledDepthMask(ctx.sampledDepthTextureMask,
                                                      ctx.shadowCompareMask, 0xffffu));
      m(ctx.shadowCompareMask);
      m(pixelShaderModel1 ? ctx.ps1ProjectedDivisorPacked : 0u);
    }
    m(ctx.halfColorOutputMask);
    const bool specializeFc = ctx.useFunctionConstants;
    m(shaders::generated::encodePixelAirFlagBits(
        specializeFc, fcFogEligible, ctx.alphaTestActive, pixelFogAllowed && ctx.fogActive,
        ctx.stripAlphaTestForDebug, ctx.stripFogForDebug, ctx.samplerLodBias,
        ctx.psDirectBankedFloat, ctx.sampleCount > 1u && ctx.multisampleMaskActive,
        ctx.forceTextureWhiteForDebug, ctx.forceSampledDepthWhiteForDebug, ctx.pointSpriteEnable,
        ctx.flatShading));
    m(static_cast<u64>(ctx.ditherTargetPacked));
    m(static_cast<u64>(ctx.meshEmulationMode));
    for (std::size_t i = 0u; i < ctx.fusedTileInputSamplers.size(); ++i) {
      m((static_cast<u64>(ctx.fusedTileInputSamplers[i]) << 8u) |
        static_cast<u64>(ctx.fusedTileLogicalSlots[i]));
    }
  }
  m(ctx.enablePartialPrecisionFp16 ? 1ull : 0ull);
  k.stageSpecificHash = h;
  return k;
}

std::shared_ptr<const CachedStageIrEntry> getOrBuildStageIr(
    StageShaderCacheImpl* stageCache, bool isVertex, const core::ShaderRef& shader,
    const drawshader::ShaderSourceContext& shaderSource, bool countCacheHit = true,
    bool* outWasCached = nullptr) {
  if (!shader.isBytecode()) return {};
  if (isVertex) {
    for (const auto& el : shaderSource.vertexDecl.elements) {
      if (el.method != 0u || el.usage > 13u) {
        return {};
      }
    }
  }
  const StageIrCacheKey irKey = makeStageIrCacheKey(isVertex, shader, shaderSource);
  if (stageCache) {
    std::lock_guard stageLock(stageCache->mutex);
    if (auto* hit = stageCache->irCache.find(irKey); hit != nullptr) {
      if (countCacheHit) stageCache->irHits.fetch_add(1u, std::memory_order_relaxed);
      if (outWasCached) *outWasCached = true;
      return *hit;
    }
  }
  if (outWasCached) *outWasCached = false;
  if (stageCache) {
    stageCache->irMisses.fetch_add(1u, std::memory_order_relaxed);
  }
  auto dec = translator::detail_::translateD3DBytecodeToShaderIR(shader, isVertex, shaderSource);
  const bool strictFloat = util::generated::usesStrictFloatEmulation(
      static_cast<util::generated::FloatEmulationMode>(util::runtimeConfig().floatEmulation));
  const auto d3dbcCertifyMode = d3dbc::runtimeD3dbcCertifyMode();
  ir::IrModule irMod;
  if (d3dbcCertifyMode == d3dbc::RuntimeD3dbcCertifyMode::Off) {
    irMod = ir::lowerD3dbcToSsaIr(dec, strictFloat);
  } else {
    std::vector<u32> rawWords;
    if (const auto* bc = shader.bytecode()) {
      const size_t nWords = bc->bytes.size() / sizeof(u32);
      rawWords.resize(nWords);
      if (nWords > 0u) {
        std::memcpy(rawWords.data(), bc->bytes.data(), nWords * sizeof(u32));
      }
    }
    ir::LowerTranslationTrace lowerTrace;
    irMod = ir::lowerD3dbcToSsaIrWithTrace(rawWords, dec, lowerTrace, strictFloat);
    const auto verdict = d3dbc::certifyRuntimeLowerTrace(lowerTrace.lowerTraceV1Text);
    if (!verdict.valid) {
      util::logf(util::LogLevel::Error, "dxmt9-pipeline-cache",
                 "d3dbc-certify REJECT isVertex=%u hash=0x%016llx reason=%s", isVertex ? 1u : 0u,
                 static_cast<unsigned long long>(irMod.hash), verdict.reason.c_str());
      if (d3dbcCertifyMode == d3dbc::RuntimeD3dbcCertifyMode::Strict) {
        std::abort();
      }
    }
  }
  if (!ir::verifyIr(irMod)) {
    return {};
  }
  const auto mslCertifyMode = msl::runtimeMslCertifyMode();
  const ir::IrOptOptions optOpts{.fastMath = !strictFloat};
  if (mslCertifyMode == msl::RuntimeMslCertifyMode::Off) {
    ir::optimizeSsaIr(irMod, optOpts);
  } else {
    ir::OptTranslationTrace optTrace;
    ir::optimizeSsaIrWithTrace(irMod, optTrace, optOpts, !strictFloat);
    const auto verdict = msl::certifyRuntimeOptTrace(optTrace.optTraceV1Text);
    if (!verdict.valid) {
      util::logf(util::LogLevel::Error, "dxmt9-pipeline-cache",
                 "opt-certify REJECT isVertex=%u hash=0x%016llx reason=%s", isVertex ? 1u : 0u,
                 static_cast<unsigned long long>(irMod.hash), verdict.reason.c_str());
      if (mslCertifyMode == msl::RuntimeMslCertifyMode::Strict) {
        std::abort();
      }
    }
  }
  auto entry = std::make_shared<CachedStageIrEntry>();
  entry->decoded = std::move(dec);
  entry->optimizedIr = std::move(irMod);
  entry->samplerUsage = ir::collectSamplerUsageMasks(entry->optimizedIr);
  if (stageCache) {
    std::vector<std::shared_ptr<const CachedStageIrEntry>> evictedIr;
    {
      std::lock_guard stageLock(stageCache->mutex);
      stageCache->irCache.insertOrAssign(irKey, entry, 0u, &evictedIr);
    }
  }
  return entry;
}

std::optional<MslShaderPair> buildMslShaderPair(
    StageShaderCacheImpl* stageCache, const drawshader::ShaderSourceContext& shaderSource,
    u64 variantHash, std::shared_ptr<const CachedStageIrEntry>& cachedVsIrEntry,
    std::shared_ptr<const CachedStageIrEntry>& cachedFsIrEntry) {
  // MSL backend (primary or fallback reusing cached optimized SSA IR).
  const bool dumpDirSet = util::getenvOptionalString("DXMT9_DUMP_SHADER_DIR").has_value();
  if (!dumpDirSet && shaderSource.vertexShader.isBytecode() &&
      (shaderSource.fragmentlessDepthOnly || shaderSource.pixelShader.isBytecode())) {
    if (!cachedVsIrEntry) {
      cachedVsIrEntry = getOrBuildStageIr(stageCache, true, shaderSource.vertexShader,
                                          shaderSource);
    }
    if (!shaderSource.fragmentlessDepthOnly && !cachedFsIrEntry) {
      cachedFsIrEntry = getOrBuildStageIr(stageCache, false, shaderSource.pixelShader,
                                          shaderSource);
    }
    if (cachedVsIrEntry && !cachedVsIrEntry->decoded.instructions.empty() &&
        (shaderSource.fragmentlessDepthOnly ||
         (cachedFsIrEntry && !cachedFsIrEntry->decoded.instructions.empty()))) {
      if (auto vertex = translator::emitTranslatedMslFromOptimizedIr(
              ir::IrModule{cachedVsIrEntry->optimizedIr}, cachedVsIrEntry->decoded,
              /*vertex=*/true, shaderSource)) {
        const u64 vertexHash = shaders::makeHash(*vertex);
        if (shaderSource.fragmentlessDepthOnly) {
          return MslShaderPair{
              .vertexSource = std::move(*vertex),
              .fragmentSource = {},
              .vertexHash = vertexHash,
              .fragmentHash = 0u,
              .fragmentlessDepthOnly = true,
          };
        }
        if (auto fragment = translator::emitTranslatedMslFromOptimizedIr(
                ir::IrModule{cachedFsIrEntry->optimizedIr}, cachedFsIrEntry->decoded,
                /*vertex=*/false, shaderSource)) {
          const u64 fragmentHash = shaders::makeHash(*fragment);
          return MslShaderPair{
              .vertexSource = std::move(*vertex),
              .fragmentSource = std::move(*fragment),
              .vertexHash = vertexHash,
              .fragmentHash = fragmentHash,
              .fragmentlessDepthOnly = false,
          };
        }
      }
    }
  }
  auto fallbackSources = detail::makeContainedDrawShaderSources(shaderSource, variantHash);
  if (!fallbackSources) {
    return std::nullopt;
  }
  return MslShaderPair{
      .vertexSource = std::move(fallbackSources->vertex),
      .fragmentSource = std::move(fallbackSources->fragment),
      .vertexHash = fallbackSources->vertexHash,
      .fragmentHash = fallbackSources->fragmentHash,
      .fragmentlessDepthOnly = shaderSource.fragmentlessDepthOnly,
  };
}

struct AirPsoMslFallbackContext {
  drawshader::ShaderSourceContext shaderSource;
  std::shared_ptr<const CachedStageIrEntry> cachedVsIrEntry;
  std::shared_ptr<const CachedStageIrEntry> cachedFsIrEntry;
  std::shared_ptr<StageShaderCacheImpl> stageCache;
  std::shared_ptr<std::atomic<bool>> alive;
};

}  // namespace

Cache::Cache() : stageCache_(std::make_shared<StageShaderCacheImpl>()) {}
Cache::~Cache() {
  shutdown();
}

StageShaderCacheStats Cache::stageCacheStatsForTest() const noexcept {
  StageShaderCacheStats s{};
  if (stageCache_) {
    s.irHits = stageCache_->irHits.load(std::memory_order_relaxed);
    s.irMisses = stageCache_->irMisses.load(std::memory_order_relaxed);
    s.airHits = stageCache_->airHits.load(std::memory_order_relaxed);
    s.airMisses = stageCache_->airMisses.load(std::memory_order_relaxed);
    s.airPsoMslFallbackAttempts =
        stageCache_->airPsoMslFallbackAttempts.load(std::memory_order_relaxed);
    s.airPsoMslFallbackSuccesses =
        stageCache_->airPsoMslFallbackSuccesses.load(std::memory_order_relaxed);
    s.mslFallbackLibraryHits = stageCache_->mslFallbackLibraryHits.load(std::memory_order_relaxed);
    s.mslFallbackLibraryMisses =
        stageCache_->mslFallbackLibraryMisses.load(std::memory_order_relaxed);
    std::lock_guard stageLock(stageCache_->mutex);
    s.irEvictions = stageCache_->irCache.evictions();
    s.airEvictions = stageCache_->airCache.evictions();
    s.irSize = stageCache_->irCache.size();
    s.airSize = stageCache_->airCache.size();
  }
  return s;
}

void Cache::setStageCacheCapacityForTest(std::size_t maxIrEntries,
                                         std::size_t maxAirEntries) noexcept {
  if (!stageCache_) return;
  std::vector<std::shared_ptr<const CachedStageIrEntry>> evictedIr;
  std::vector<CachedStageAirEntry> evictedAir;
  std::vector<metal_base::MtlLibraryHandle> evictedLibs;
  std::vector<metal_base::MtlLibraryHandle> evictedMslLibs;
  {
    std::lock_guard stageLock(stageCache_->mutex);
    stageCache_->irCache.setCapacity(maxIrEntries, 0u, &evictedIr);
    stageCache_->airCache.setCapacity(maxAirEntries, StageShaderCacheImpl::kMaxAirBytes,
                                      &evictedAir);
    stageCache_->airLibrariesByHash.setCapacity(maxAirEntries, StageShaderCacheImpl::kMaxAirBytes,
                                                &evictedLibs);
    stageCache_->mslFallbackLibrariesByHash.setCapacity(maxAirEntries, 0u, &evictedMslLibs);
  }
}

void Cache::setAirPsoStageLibraryOverrideForTest(
    metal_base::MtlLibraryHandle vertexLibraryOverride,
    metal_base::MtlLibraryHandle fragmentLibraryOverride) noexcept {
  if (!stageCache_) return;
  metal_base::MtlLibraryHandle oldVertex{};
  metal_base::MtlLibraryHandle oldFragment{};
  {
    std::lock_guard stageLock(stageCache_->mutex);
    oldVertex = std::move(stageCache_->testAirVertexLibraryOverride);
    oldFragment = std::move(stageCache_->testAirFragmentLibraryOverride);
    const bool hasOverride =
        static_cast<bool>(vertexLibraryOverride) || static_cast<bool>(fragmentLibraryOverride);
    stageCache_->testAirVertexLibraryOverride = std::move(vertexLibraryOverride);
    stageCache_->testAirFragmentLibraryOverride = std::move(fragmentLibraryOverride);
    stageCache_->hasTestAirLibraryOverride.store(hasOverride, std::memory_order_release);
  }
}

void Cache::shutdown() noexcept {
  alive_->store(false, std::memory_order_release);
  if (!pipelineCompileQueueDestroyed.load(std::memory_order_acquire)) {
    pipelineCompileQueue().cancelPendingPrefetch();
  }
  ScopedUniqueLock lock(prefetchWaitMutex_);
  prefetchWaitCv_.wait(lock.native(), [this]() DXMT9_REQUIRES(prefetchWaitMutex_) {
    return activePrefetches_ == 0u && activeAsyncBuilds_ == 0u;
  });
  if (stageCache_) {
    std::vector<std::shared_ptr<const CachedStageIrEntry>> evictedIr;
    std::vector<CachedStageAirEntry> evictedAir;
    std::vector<metal_base::MtlLibraryHandle> evictedLibs;
    std::vector<metal_base::MtlLibraryHandle> evictedMslLibs;
    metal_base::MtlLibraryHandle oldTestVertex{};
    metal_base::MtlLibraryHandle oldTestFragment{};
    {
      std::lock_guard stageLock(stageCache_->mutex);
      stageCache_->airCache.clear(&evictedAir);
      stageCache_->airLibrariesByHash.clear(&evictedLibs);
      stageCache_->mslFallbackLibrariesByHash.clear(&evictedMslLibs);
      stageCache_->irCache.clear(&evictedIr);
      oldTestVertex = std::move(stageCache_->testAirVertexLibraryOverride);
      oldTestFragment = std::move(stageCache_->testAirFragmentLibraryOverride);
      stageCache_->hasTestAirLibraryOverride.store(false, std::memory_order_release);
    }
  }
}

metal_base::MtlRenderPipelineHandle Cache::findCachedDrawPipeline(const ShaderVariantKey& key) {
  const auto probeKey = makeShaderVariantProbeKey(key);
  std::lock_guard lock(mutex);
  const auto probe = drawProbe.find(probeKey);
  if (probe == drawProbe.end()) return {};
  const auto it = draw.find(probe->second);
  if (it == draw.end() || !it->second.future.valid() ||
      it->second.future.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
    return {};
  if (perf::psoCacheDiagnosticsEnabled())
    perf::recordPsoCacheProbeLookup(perf::PsoCacheLookupDisposition::Hit);
  perf::countPipelineCacheHit(perf::PipelineKind::Draw);
  return it->second.future.get();
}

bool Cache::prefetchDrawPipeline(metal_base::MtlDeviceHandle device, const ShaderVariantKey& key,
                                 drawshader::ShaderSourceContext shaderSource,
                                 metal_base::MtlArchiveHandle* archive) {
  if (synchronousPsoCompileEnabled() || !device || !alive_->load(std::memory_order_acquire)) {
    return false;
  }
  const ShaderVariantKey probeKey = makeShaderVariantProbeKey(key);
  {
    std::lock_guard lock(mutex);
    if (drawProbe.find(probeKey) != drawProbe.end()) {
      return false;
    }
  }
  metal_base::MtlArchiveHandle archiveCopy = archive ? *archive : metal_base::MtlArchiveHandle{};
  const bool allowPrewarmArchive = archive != nullptr;
  struct PrefetchScopeGuard {
    PrefetchScopeGuard() = default;
    PrefetchScopeGuard(const PrefetchScopeGuard&) = delete;
    Cache* cache = nullptr;
    ~PrefetchScopeGuard() {
      if (!cache) return;
      std::lock_guard lock(cache->prefetchWaitMutex_);
      --cache->activePrefetches_;
      // Shutdown may destroy the condition variable as soon as it observes zero.
      cache->prefetchWaitCv_.notify_all();
    }
  };
  auto guard = std::make_shared<PrefetchScopeGuard>();
  {
    std::lock_guard lock(prefetchWaitMutex_);
    if (!alive_->load(std::memory_order_acquire)) return false;
    ++activePrefetches_;
    guard->cache = this;
  }
  auto alive = alive_;
  return pipelineCompileQueue().trySubmitPrefetch(
      [this, alive = std::move(alive), guard = std::move(guard), device = std::move(device), key,
       shaderSource = std::move(shaderSource), archiveCopy = std::move(archiveCopy),
       allowPrewarmArchive]() mutable {
        (void)guard;
        if (!alive->load(std::memory_order_acquire)) {
          return;
        }
        auto resolvedArchive = resolveArchiveForWorker(metal_base::MtlDeviceRef{device.handle},
                                                       std::move(archiveCopy), allowPrewarmArchive);
        (void)getOrBuildDrawPipeline(std::move(device), key, std::move(shaderSource),
                                     allowPrewarmArchive ? &resolvedArchive : nullptr);
      });
}

std::shared_future<metal_base::MtlRenderPipelineHandle> Cache::getOrBuildDrawPipeline(
    metal_base::MtlDeviceHandle device, const ShaderVariantKey& key,
    drawshader::ShaderSourceContext shaderSource, metal_base::MtlArchiveHandle* archive) {
  const bool diagnose = perf::psoCacheDiagnosticsEnabled();
  const ShaderVariantKey probeKey = makeShaderVariantProbeKey(key);
  {
    std::lock_guard lock(mutex);
    if (auto probe = this->drawProbe.find(probeKey); probe != this->drawProbe.end()) {
      if (auto it = this->draw.find(probe->second); it != this->draw.end()) {
        if (diagnose) {
          perf::recordPsoCacheProbeLookup(perf::PsoCacheLookupDisposition::Hit);
        }
        perf::countPipelineCacheHit(perf::PipelineKind::Draw);
        return it->second.future;
      }
      if (diagnose) {
        perf::recordPsoCacheProbeLookup(perf::PsoCacheLookupDisposition::Stale);
      }
    } else if (diagnose) {
      perf::recordPsoCacheProbeLookup(perf::PsoCacheLookupDisposition::Miss);
    }
  }

  shaderSource.useFunctionConstants = true;
  {
    auto isHalfSafeColorFormat = [](u32 fmt) noexcept -> bool {
      switch (static_cast<metal_base::PixelFormat>(fmt)) {
        case metal_base::PixelFormat::BGRA8Unorm:
        case metal_base::PixelFormat::BGRA8Unorm_sRGB:
        case metal_base::PixelFormat::RGBA8Unorm:
        case metal_base::PixelFormat::RGBA8Unorm_sRGB:
        case metal_base::PixelFormat::B5G6R5Unorm:
        case metal_base::PixelFormat::A1BGR5Unorm:
        case metal_base::PixelFormat::ABGR4Unorm:
        case metal_base::PixelFormat::BGR5A1Unorm:
        case metal_base::PixelFormat::R8Unorm:
        case metal_base::PixelFormat::R8Unorm_sRGB:
        case metal_base::PixelFormat::RG8Unorm:
        case metal_base::PixelFormat::RG8Unorm_sRGB:
        case metal_base::PixelFormat::R16Float:
        case metal_base::PixelFormat::RG16Float:
        case metal_base::PixelFormat::RGBA16Float:
          return true;
        default:
          return false;
      }
    };
    std::uint8_t halfMask = 0u;
    for (std::size_t i = 0u; i < key.colorFormats.size(); ++i) {
      if (isHalfSafeColorFormat(key.colorFormats[i])) {
        halfMask |= static_cast<std::uint8_t>(1u << i);
      }
    }
    shaderSource.halfColorOutputMask = halfMask;
  }

  std::shared_ptr<const CachedStageIrEntry> cachedVsIrEntry;
  std::shared_ptr<const CachedStageIrEntry> cachedFsIrEntry;

  auto getOrBuildStageAir = [&](bool isVertex, const core::ShaderRef& shader,
                                std::shared_ptr<const CachedStageIrEntry>& outIrEntry)
      -> std::optional<CachedStageAirEntry> {
    const bool isBytecode = shader.isBytecode();
    const bool isFfp = isVertex ? shader.isFfpVertex() : shader.isFfpPixel();
    if (!isBytecode && !isFfp) return std::nullopt;
    ir::SamplerUsageMasks samplerUsage{};
    bool pixelShaderModel1 = false;
    bool pixelFogAllowed = true;
    bool pixelIrWasCached = false;
    if (!isVertex && isBytecode) {
      // Fetch the immutable IR entry once to derive the cache projection. This
      // preparatory hit counts as an IR hit only if the AIR cache then misses
      // and the IR is needed for emission, preserving cache-stat semantics.
      outIrEntry = getOrBuildStageIr(stageCache_.get(), false, shader, shaderSource,
                                     /*countCacheHit=*/false, &pixelIrWasCached);
      if (!outIrEntry) return std::nullopt;
      samplerUsage = outIrEntry->samplerUsage;
      pixelShaderModel1 = outIrEntry->decoded.major == 1u;
      pixelFogAllowed = outIrEntry->decoded.major < 3u;
    }
    const bool fcFogEligible =
        !isVertex && shader.isFfpPixel() && shaderSource.useFunctionConstants &&
        (shader.pixelKey()->fogMode != core::FogMode::None || shaderSource.fogActive) &&
        shaders::vsoutEmitFogFactor(shaderSource.vsOutLayout);
    const StageAirCacheKey airKey =
        makeStageAirCacheKey(isVertex, shader, key, shaderSource, samplerUsage, pixelShaderModel1,
                             !isVertex && isBytecode, pixelFogAllowed, fcFogEligible);
    if (stageCache_) {
      std::lock_guard stageLock(stageCache_->mutex);
      if (auto* hit = stageCache_->airCache.find(airKey); hit != nullptr) {
        stageCache_->airHits.fetch_add(1u, std::memory_order_relaxed);
        return *hit;
      }
    }
    if (stageCache_) {
      stageCache_->airMisses.fetch_add(1u, std::memory_order_relaxed);
      if (pixelIrWasCached) {
        stageCache_->irHits.fetch_add(1u, std::memory_order_relaxed);
      }
    }
    const bool strictFloat = util::generated::usesStrictFloatEmulation(
        static_cast<util::generated::FloatEmulationMode>(util::runtimeConfig().floatEmulation));
    ir::IrModule irMod{};
    if (isBytecode) {
      if (!outIrEntry) {
        outIrEntry = getOrBuildStageIr(stageCache_.get(), isVertex, shader, shaderSource);
      }
      if (!outIrEntry) return std::nullopt;
      irMod = outIrEntry->optimizedIr;
      const auto mslCertifyMode = msl::runtimeMslCertifyMode();
      if (mslCertifyMode == msl::RuntimeMslCertifyMode::Off) {
        ir::lowerRuntimeAbi(irMod, &outIrEntry->decoded, shaderSource, !strictFloat);
        ir::narrowPartialPrecisionFp16(irMod, shaderSource.enablePartialPrecisionFp16,
                                       !strictFloat);
      } else {
        ir::AbiTranslationTrace abiTrace;
        ir::lowerRuntimeAbiWithTrace(irMod, &outIrEntry->decoded, shaderSource, abiTrace,
                                     !strictFloat);
        const auto verdict = msl::certifyRuntimeAbiTrace(abiTrace.abiTraceV1Text);
        if (!verdict.valid) {
          util::logf(util::LogLevel::Error, "dxmt9-pipeline-cache",
                     "abi-certify REJECT isVertex=%u hash=0x%016llx reason=%s", isVertex ? 1u : 0u,
                     static_cast<unsigned long long>(irMod.hash), verdict.reason.c_str());
          if (mslCertifyMode == msl::RuntimeMslCertifyMode::Strict) {
            std::abort();
          }
        }
        ir::PpTranslationTrace ppTrace;
        ir::narrowPartialPrecisionFp16(irMod, shaderSource.enablePartialPrecisionFp16, !strictFloat,
                                       &ppTrace);
        const auto ppVerdict = msl::certifyRuntimePpTrace(ppTrace.ppTraceV1Text);
        if (!ppVerdict.valid) {
          util::logf(util::LogLevel::Error, "dxmt9-pipeline-cache",
                     "pp-certify REJECT isVertex=%u hash=0x%016llx reason=%s", isVertex ? 1u : 0u,
                     static_cast<unsigned long long>(irMod.hash), ppVerdict.reason.c_str());
          if (mslCertifyMode == msl::RuntimeMslCertifyMode::Strict) {
            std::abort();
          }
        }
      }
    } else if (isVertex) {
      auto lowered = ir::lowerFfpVertexToSsaIr(*shader.vertexKey(), shaderSource);
      if (!lowered) {
        if (pipelineBuildTraceEnabled()) {
          util::logf(util::LogLevel::Info, "dxmt9-pipeline-cache",
                     "air-fallback ffp-vs err=nullopt");
        }
        return std::nullopt;
      }
      if (auto vr = ir::verifyIr(*lowered); !vr) {
        if (pipelineBuildTraceEnabled()) {
          util::logf(util::LogLevel::Info, "dxmt9-pipeline-cache", "air-fallback ffp-vs err=%s",
                     vr.error().message.c_str());
        }
        return std::nullopt;
      }
      ir::optimizeSsaIr(*lowered, ir::IrOptOptions{.fastMath = !strictFloat});
      irMod = std::move(*lowered);
    } else {
      auto lowered = ir::lowerFfpPixelToSsaIr(*shader.pixelKey(), shaderSource);
      if (!lowered) {
        if (pipelineBuildTraceEnabled()) {
          util::logf(util::LogLevel::Info, "dxmt9-pipeline-cache",
                     "air-fallback ffp-fs err=nullopt");
        }
        return std::nullopt;
      }
      if (auto vr = ir::verifyIr(*lowered); !vr) {
        if (pipelineBuildTraceEnabled()) {
          util::logf(util::LogLevel::Info, "dxmt9-pipeline-cache", "air-fallback ffp-fs err=%s",
                     vr.error().message.c_str());
        }
        return std::nullopt;
      }
      ir::optimizeSsaIr(*lowered, ir::IrOptOptions{.fastMath = !strictFloat});
      irMod = std::move(*lowered);
    }
    const air::AirEmitOptions airOpts{.fastMath = !strictFloat,
                                      .abiMode = air::AirAbiMode::RuntimeDirect};
    const air::RuntimeAirCertifyMode certifyMode = air::runtimeAirCertifyMode();
    air::AirEmitResult stageAir;
    if (certifyMode == air::RuntimeAirCertifyMode::Off) {
      stageAir = air::emitSsaIrToMetallib(irMod, airOpts);
    } else {
      auto withTrace = air::emitSsaIrToMetallibWithTrace(irMod, airOpts);
      if (!withTrace) {
        stageAir = std::unexpected(withTrace.error());
      } else {
        const auto verdict = air::certifyRuntimeAirTrace(withTrace->trace.traceV1Text);
        if (!verdict.valid) {
          util::logf(util::LogLevel::Error, "dxmt9-pipeline-cache",
                     "air-certify REJECT isVertex=%u bytecode=%u hash=0x%016llx reason=%s",
                     isVertex ? 1u : 0u, isBytecode ? 1u : 0u,
                     static_cast<unsigned long long>(withTrace->emit.hash), verdict.reason.c_str());
          if (certifyMode == air::RuntimeAirCertifyMode::Strict) {
            std::abort();
          }
          return std::nullopt;
        }
        stageAir = std::move(withTrace->emit);
      }
    }
    if (!stageAir) {
      if (pipelineBuildTraceEnabled()) {
        util::logf(util::LogLevel::Info, "dxmt9-pipeline-cache",
                   "air-fallback emit isVertex=%u err=%s", isVertex ? 1u : 0u,
                   stageAir.error().c_str());
      }
      return std::nullopt;
    }
    auto lib =
        getOrLoadAirLibrary(stageCache_.get(), device, stageAir->hash, stageAir->metallibBytes);
    if (!lib) {
      if (pipelineBuildTraceEnabled()) {
        util::logf(util::LogLevel::Info, "dxmt9-pipeline-cache",
                   "air-fallback loadLib isVertex=%u bytes=%zu", isVertex ? 1u : 0u,
                   stageAir->metallibBytes.size());
      }
      return std::nullopt;
    }
    CachedStageAirEntry result{
        .airHash = stageAir->hash,
        .metallibBytes = stageAir->metallibBytes.size(),
        .library = std::move(lib),
    };
    if (stageCache_) {
      std::vector<CachedStageAirEntry> evictedAir;
      {
        std::lock_guard stageLock(stageCache_->mutex);
        stageCache_->airCache.insertOrAssign(airKey, result, result.metallibBytes, &evictedAir);
      }
    }
    return result;
  };

  auto buildMslArtifact = [&]() -> std::optional<CompiledDrawShaderArtifact> {
    auto pair =
        buildMslShaderPair(stageCache_.get(), shaderSource, key.hash, cachedVsIrEntry, cachedFsIrEntry);
    if (!pair) {
      return std::nullopt;
    }
    return CompiledDrawShaderArtifact{std::move(*pair)};
  };

  auto buildAirArtifact = [&]() -> std::optional<CompiledDrawShaderArtifact> {
    const bool vsSupported =
        shaderSource.vertexShader.isBytecode() || shaderSource.vertexShader.isFfpVertex();
    const bool fsSupported = key.fragmentlessDepthOnly || shaderSource.pixelShader.isBytecode() ||
                             shaderSource.pixelShader.isFfpPixel();
    if (!vsSupported || !fsSupported) {
      return std::nullopt;
    }
    auto vsAir = getOrBuildStageAir(true, shaderSource.vertexShader, cachedVsIrEntry);
    if (!vsAir) return std::nullopt;
    AirShaderPair pair{};
    pair.vertex = AirStageArtifact{
        .metallibBytes = {},
        .preloadedLibrary = std::move(vsAir->library),
        .hash = vsAir->airHash,
        .byteSize = vsAir->metallibBytes,
    };
    pair.fragmentlessDepthOnly = key.fragmentlessDepthOnly;
    if (!key.fragmentlessDepthOnly) {
      auto fsAir = getOrBuildStageAir(false, shaderSource.pixelShader, cachedFsIrEntry);
      if (!fsAir) return std::nullopt;
      pair.fragment = AirStageArtifact{
          .metallibBytes = {},
          .preloadedLibrary = std::move(fsAir->library),
          .hash = fsAir->airHash,
          .byteSize = fsAir->metallibBytes,
      };
    }
    return CompiledDrawShaderArtifact{std::move(pair)};
  };

  ShaderVariantKey sourceKey = key;
  const bool dumpShaderDirSet = util::getenvOptionalString("DXMT9_DUMP_SHADER_DIR").has_value();
  const ShaderBackendKind preferredBackend =
      shaders::useAirShaderBackend() ? ShaderBackendKind::DirectAir : ShaderBackendKind::Msl;

  std::optional<CompiledDrawShaderArtifact> artifact;
  if (preferredBackend == ShaderBackendKind::DirectAir && key.meshEmulationMode == 0u) {
    artifact = buildAirArtifact();
    // Honor DXMT9_DUMP_SHADER_DIR even when Direct AIR is active by emitting
    // the diagnostic MSL dump side-effect without switching away from AIR.
    if (artifact && dumpShaderDirSet) {
      (void)detail::makeContainedDrawShaderSources(shaderSource, key.hash);
    }
  }
  if (!artifact) {
    artifact = buildMslArtifact();
  }
  if (diagnose) {
    const std::size_t artifactBytes =
        artifact
            ? std::visit([](const auto& pair) noexcept { return pair.totalBytes(); }, *artifact)
            : 0u;
    perf::recordPsoCacheSourceGeneration(/*success=*/artifact.has_value(), artifactBytes);
  }
  if (!artifact) {
    perf::countPipelineBuildFailDraw();
    return makeReadyPipelineFuture();
  }
  sourceKey.airBackend = (artifactBackendKind(*artifact) == ShaderBackendKind::DirectAir);
  std::visit(util::Overloaded{
                 [&](const MslShaderPair& mslPair) noexcept {
                   sourceKey.vertexSourceHash = mslPair.vertexHash;
                   sourceKey.fragmentSourceHash = mslPair.fragmentHash;
                 },
                 [&](const AirShaderPair& airPair) noexcept {
                   sourceKey.vertexSourceHash = airPair.vertex.hash;
                   sourceKey.fragmentSourceHash = airPair.fragment.hash;
                 },
             },
             *artifact);
  finalizeShaderVariantKeyHash(sourceKey);
  // Pre-materialize any raw-byte AIR stage strictly outside `cache.mutex`.
  if (auto* airPair = std::get_if<AirShaderPair>(&*artifact)) {
    if (!airPair->vertex.preloadedLibrary && !airPair->vertex.metallibBytes.empty()) {
      airPair->vertex.preloadedLibrary = getOrLoadAirLibrary(
          stageCache_.get(), device, airPair->vertex.hash, airPair->vertex.metallibBytes);
    }
    if (!airPair->fragmentlessDepthOnly && !airPair->fragment.preloadedLibrary &&
        !airPair->fragment.metallibBytes.empty()) {
      airPair->fragment.preloadedLibrary = getOrLoadAirLibrary(
          stageCache_.get(), device, airPair->fragment.hash, airPair->fragment.metallibBytes);
    }
    if (stageCache_ && stageCache_->hasTestAirLibraryOverride.load(std::memory_order_acquire)) {
      std::lock_guard stageLock(stageCache_->mutex);
      if (stageCache_->testAirVertexLibraryOverride) {
        airPair->vertex.preloadedLibrary = stageCache_->testAirVertexLibraryOverride;
      }
      if (!airPair->fragmentlessDepthOnly && stageCache_->testAirFragmentLibraryOverride) {
        airPair->fragment.preloadedLibrary = stageCache_->testAirFragmentLibraryOverride;
      }
    }
  }
  {
    std::lock_guard lock(mutex);
    if (auto it = this->draw.find(sourceKey); it != this->draw.end()) {
      if (diagnose) {
        perf::recordPsoCacheFinalLookup(perf::PsoCacheLookupDisposition::Hit,
                                        /*hitAfterSource=*/true);
      }
      this->drawProbe[probeKey] = sourceKey;
      perf::countPipelineCacheHit(perf::PipelineKind::Draw);
      return it->second.future;
    }
    if (diagnose) {
      perf::recordPsoCacheFinalLookup(perf::PsoCacheLookupDisposition::Miss,
                                      /*hitAfterSource=*/false);
    }
    std::shared_future<metal_base::MtlLibraryHandle> vertexLibrary;
    std::shared_future<metal_base::MtlLibraryHandle> fragmentLibrary;
    std::visit(util::Overloaded{
                   [&](AirShaderPair& airPair) {
                     vertexLibrary =
                         makeReadyLibraryFuture(std::move(airPair.vertex.preloadedLibrary));
                     if (!sourceKey.fragmentlessDepthOnly) {
                       fragmentLibrary =
                           makeReadyLibraryFuture(std::move(airPair.fragment.preloadedLibrary));
                     }
                   },
                   [&](const MslShaderPair& mslPair) DXMT9_REQUIRES(mutex) {
                     vertexLibrary = getOrSubmitSourceLibraryLocked(
                         *this, device, mslPair.vertexHash, mslPair.vertexSource);
                     if (!sourceKey.fragmentlessDepthOnly) {
                       fragmentLibrary = getOrSubmitSourceLibraryLocked(
                           *this, device, mslPair.fragmentHash, mslPair.fragmentSource);
                     }
                   },
               },
               *artifact);
    perf::countPipelineCacheMiss(perf::PipelineKind::Draw);
    const bool useAsyncDirect =
        !synchronousPsoCompileEnabled() && metal_async::useDirectAsyncMetalCompile();
    metal_base::MtlArchiveHandle archiveSnapshot =
        (archive && *archive) ? *archive : metal_base::MtlArchiveHandle{};
    const bool allowPrewarmArchive = archive != nullptr;
    std::shared_future<metal_base::MtlRenderPipelineHandle> shared;
    const std::optional<shaders::VertexDescriptorSpec> vdOpt =
        (shaderSource.useStageInVertexFetch && shaderSource.vertexDescriptor.attributeCount > 0u)
            ? std::optional<shaders::VertexDescriptorSpec>{shaderSource.vertexDescriptor}
            : std::nullopt;
    // Own fallback inputs on the AIR path without capturing Cache* or taking
    // Cache::mutex inside buildDrawPso (deadlocks under synchronousPsoCompileEnabled).
    std::shared_ptr<AirPsoMslFallbackContext> airFallbackCtx;
    if (sourceKey.airBackend) {
      airFallbackCtx = std::make_shared<AirPsoMslFallbackContext>(AirPsoMslFallbackContext{
          .shaderSource = std::move(shaderSource),
          .cachedVsIrEntry = std::move(cachedVsIrEntry),
          .cachedFsIrEntry = std::move(cachedFsIrEntry),
          .stageCache = stageCache_,
          .alive = alive_,
      });
    }
    auto makeDrawStages = [](const ShaderVariantKey& sk, metal_base::MtlLibraryHandle vsLib,
                             metal_base::MtlLibraryHandle fsLib) {
      metal_async::Metal4RenderStageFunctions stages{};
      stages.vertexLibrary = std::move(vsLib);
      stages.isMeshPipeline = (sk.meshEmulationMode != 0u);
      if (stages.isMeshPipeline) {
        stages.vertexName = "dxmt9_mesh";
      }
      stages.colorAttachmentMappingInherited = sk.usesColorAttachmentMapping;
      if (!sk.fragmentlessDepthOnly) {
        stages.fragmentLibrary = std::move(fsLib);
        stages.fragmentConstants.active = true;
        stages.fragmentConstants.alphaTestFunc = sk.alphaTestFunc != 0u
                                                     ? static_cast<std::uint32_t>(sk.alphaTestFunc)
                                                     : (sk.alphaTestActive ? 8u : 0u);
        stages.fragmentConstants.fogConfig = sk.fogConfig != 0u
                                                 ? static_cast<std::uint32_t>(sk.fogConfig)
                                                 : (sk.fogActive ? 5u : 0u);
      }
      return stages;
    };
    auto buildDrawPso = [device, sourceKey, vertexLibrary, fragmentLibrary, archiveSnapshot,
                         allowPrewarmArchive, vdOpt, makeDrawStages,
                         airFallback =
                             std::move(airFallbackCtx)]() mutable -> metal_base::MtlRenderPipelineHandle {
      auto vsLib = vertexLibrary.get();
      metal_base::MtlLibraryHandle fsLib{};
      if (!sourceKey.fragmentlessDepthOnly) {
        fsLib = fragmentLibrary.get();
      }
      if (!vsLib || (!sourceKey.fragmentlessDepthOnly && !fsLib)) {
        countPipelineBuildFailure(PipelineBuildFailureStage::Library);
        logPipelineBuildFailureOnce(
            !vsLib ? "vertex-library" : "fragment-library", sourceKey,
            !vsLib ? sourceKey.vertexSourceHash : sourceKey.fragmentSourceHash);
        return {};
      }
      auto resolvedArchive = resolveArchiveForWorker(
          metal_base::MtlDeviceRef{device.handle}, std::move(archiveSnapshot), allowPrewarmArchive);
      metal_base::RenderPipelineDesc info{};
      fillDrawRenderPipelineInfo(info, sourceKey, kNullObjHandle, kNullObjHandle);
      auto stages = makeDrawStages(sourceKey, std::move(vsLib), std::move(fsLib));
      perf::countPipelineBuild(perf::PipelineKind::Draw);
      traceDrawPipelineBuild("before-render-pso", sourceKey,
                             sourceKey.vertexSourceHash ^ (sourceKey.fragmentSourceHash << 1u));
      metal_base::MtlArchiveRef archiveRef = resolvedArchive
                                                 ? metal_base::MtlArchiveRef{resolvedArchive.handle}
                                                 : metal_base::MtlArchiveRef{};
      const bool wasCompacting =
          archiveRef && metal_async::isMetal4ArchiveCompactionActive(archiveRef);
      bool archiveHit = false;
      auto pso = compileRenderPipelineWithArchiveLookup(device, stages, info, archiveRef,
                                                        archiveHit, vdOpt ? &*vdOpt : nullptr);
      ShaderVariantKey effectiveKey = sourceKey;
      bool usedMslPsoFallback = false;
      PipelineBuildFailureStage failureStage = PipelineBuildFailureStage::Pso;
      const char* failureStageName = "render-pso";
      u64 failureSourceHash = sourceKey.vertexSourceHash ^ (sourceKey.fragmentSourceHash << 1u);
      if (!pso && sourceKey.airBackend && airFallback) {
        perf::countPipelineAirPsoMslFallback();
        if (airFallback->stageCache) {
          airFallback->stageCache->airPsoMslFallbackAttempts.fetch_add(1u,
                                                                       std::memory_order_relaxed);
        }
        traceDrawPipelineBuild("after-air-pso-fail-retry-msl", sourceKey, failureSourceHash);
        auto mslPair = buildMslShaderPair(airFallback->stageCache.get(), airFallback->shaderSource,
                                          sourceKey.hash, airFallback->cachedVsIrEntry,
                                          airFallback->cachedFsIrEntry);
        if (mslPair) {
          ShaderVariantKey mslKey = sourceKey;
          mslKey.airBackend = false;
          mslKey.vertexSourceHash = mslPair->vertexHash;
          mslKey.fragmentSourceHash = mslPair->fragmentHash;
          finalizeShaderVariantKeyHash(mslKey);
          auto mslVsLib = getOrCompileMslFallbackLibrary(
              airFallback->stageCache.get(), airFallback->alive.get(), device, mslPair->vertexHash,
              mslPair->vertexSource);
          metal_base::MtlLibraryHandle mslFsLib{};
          if (!mslKey.fragmentlessDepthOnly) {
            mslFsLib = getOrCompileMslFallbackLibrary(
                airFallback->stageCache.get(), airFallback->alive.get(), device,
                mslPair->fragmentHash, mslPair->fragmentSource);
          }
          if (!mslVsLib || (!mslKey.fragmentlessDepthOnly && !mslFsLib)) {
            failureStage = PipelineBuildFailureStage::Library;
            failureStageName =
                !mslVsLib ? "air-fallback-vertex-library" : "air-fallback-fragment-library";
            effectiveKey = mslKey;
            failureSourceHash = !mslVsLib ? mslKey.vertexSourceHash : mslKey.fragmentSourceHash;
          } else {
            metal_base::RenderPipelineDesc mslInfo{};
            fillDrawRenderPipelineInfo(mslInfo, mslKey, kNullObjHandle, kNullObjHandle);
            auto mslStages = makeDrawStages(mslKey, std::move(mslVsLib), std::move(mslFsLib));
            perf::countPipelineBuild(perf::PipelineKind::Draw);
            const u64 mslSourceHash = mslKey.vertexSourceHash ^ (mslKey.fragmentSourceHash << 1u);
            traceDrawPipelineBuild("before-air-fallback-msl-pso", mslKey, mslSourceHash);
            archiveHit = false;
            pso = compileRenderPipelineWithArchiveLookup(device, mslStages, mslInfo, archiveRef,
                                                       archiveHit, vdOpt ? &*vdOpt : nullptr);
            traceDrawPipelineBuild(
                pso ? "after-air-fallback-msl-pso-ok" : "after-air-fallback-msl-pso-fail", mslKey,
                mslSourceHash);
            effectiveKey = mslKey;
            if (pso) {
              perf::countPipelineAirPsoMslFallbackRecovered();
              if (airFallback->stageCache) {
                airFallback->stageCache->airPsoMslFallbackSuccesses.fetch_add(
                    1u, std::memory_order_relaxed);
              }
              logAirPsoFallbackOnce(sourceKey, mslKey);
              flight::record(flight::EventKind::AirPsoFallback, sourceKey.hash, mslKey.hash, 1u);
              usedMslPsoFallback = true;
            } else {
              failureStage = PipelineBuildFailureStage::Pso;
              failureStageName = "air-fallback-render-pso";
              failureSourceHash = mslSourceHash;
            }
          }
        }
      }
      if (!archiveHit) {
        // Compaction sessions deliberately route lookups through MTL4Compiler +
        // lookupArchives so the serializer re-captures the live set; do not
        // misreport those archive-backed re-captures as cold warm-cache misses.
        if (!wasCompacting) {
          perf::countColdCompileAfterWarm();
        }
        if (pso) {
          archive_prewarm::noteArchiveEntryCompiled();
        }
      }
      traceDrawPipelineBuild(pso ? "after-render-pso-ok" : "after-render-pso-fail", effectiveKey,
                             effectiveKey.vertexSourceHash ^ (effectiveKey.fragmentSourceHash << 1u));
      if (!pso) {
        countPipelineBuildFailure(failureStage);
        logPipelineBuildFailureOnce(failureStageName, effectiveKey, failureSourceHash);
        flight::record(flight::EventKind::PsoBuildFail, effectiveKey.hash,
                       static_cast<std::uint64_t>(failureStage), effectiveKey.airBackend ? 1u : 0u,
                       1);
      } else {
        @autoreleasepool {
          metal_direct::setPipelineLabelDirect(
              pso,
              [NSString stringWithFormat:@"pso_draw_h0x%llx_vso0x%03llx_msaa%u_color0fmt%u%s",
                                         static_cast<unsigned long long>(effectiveKey.hash),
                                         static_cast<unsigned long long>(effectiveKey.vsOutLayoutKey),
                                         static_cast<unsigned>(std::max(1u, effectiveKey.sampleCount)),
                                         static_cast<unsigned>(effectiveKey.colorFormats[0]),
                                         usedMslPsoFallback ? "_mslfb" : ""]);
        }
      }
      return pso;
    };
    if (useAsyncDirect) {
      struct AsyncBuildSlot {
        explicit AsyncBuildSlot(Cache* cache) : owner(cache) {
          std::lock_guard asyncLock(owner->prefetchWaitMutex_);
          ++owner->activeAsyncBuilds_;
        }
        AsyncBuildSlot(const AsyncBuildSlot&) = delete;
        Cache* owner;
        ~AsyncBuildSlot() {
          std::lock_guard asyncLock(owner->prefetchWaitMutex_);
          if (--owner->activeAsyncBuilds_ == 0u) owner->prefetchWaitCv_.notify_all();
        }
      };
      auto asyncSlot = std::make_shared<AsyncBuildSlot>(this);
      auto promise = std::make_shared<std::promise<metal_base::MtlRenderPipelineHandle>>();
      shared = promise->get_future().share();
      pipelineCompileQueue().submitDetached(
          [buildDrawPso = std::move(buildDrawPso), asyncSlot = std::move(asyncSlot),
           promise = std::move(promise)]() mutable { promise->set_value(buildDrawPso()); });
    } else {
      shared = submitPipelineBuild(std::move(buildDrawPso));
    }
    auto [it, inserted] = this->draw.emplace(sourceKey, Entry{shared});
    if (inserted) {
      observeFinalPsoInsertion(sourceKey);
    }
    this->drawProbe[probeKey] = sourceKey;
    return shared;
  }
}

}  // namespace dxmt9::pipeline
