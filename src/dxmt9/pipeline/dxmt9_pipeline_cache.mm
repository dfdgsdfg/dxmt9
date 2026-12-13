#include "dxmt9_pipeline_cache.hpp"
#include "dxmt9/assert.hpp"
#include "dxmt9_archive_prewarm.hpp"
#include "dxmt9_async_pso_prefetch.hpp"
#include "dxmt9_shader_archive.hpp"
#include "dxmt9_shader_backend_adt.hpp"
#include "../perf/dxmt9_debug_trace.hpp"
#include "../shader/dxmt9_draw_shader.hpp"
#include "../shader/dxmt9_draw_state.hpp"
#include "../shader/dxmt9_ffp_shaders.hpp"
#include "../metal_base/dxmt9_format_convert.hpp"
#include "dxmt9_metal_async_compile.hpp"
#include "../metal_base/dxmt9_metal_direct.hpp"
#include "../metal_base/dxmt9_metal_labels.hpp"
#include "../perf/dxmt9_perf_counters.hpp"
#include "../perf/dxmt9_pso_cache_diagnostics.hpp"
#include "../resources/dxmt9_resource_pool.hpp"
#include "../shader/dxmt9_shader_air_emitter.hpp"
#include "../shader/dxmt9_shader_decoder.hpp"
#include "../shader/dxmt9_shader_runtime_abi.hpp"
#include "../shader/dxmt9_shader_sources.hpp"
#include "../shader/dxmt9_shader_ssa_ir.hpp"
#include "../shader/dxmt9_shader_translator.hpp"
#include "../shader/dxmt9_vs_const_banks.hpp"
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

namespace {
constexpr u64 kFnvOffset = 1469598103934665603ull;
constexpr u64 kFnvPrime = 1099511628211ull;
constexpr u64 kFillPipelineKeyTag = 0x66696c6c5f70736full;  // "fill_pso"

inline u64 mix(u64 hash, u64 value) {
  hash ^= value;
  hash *= kFnvPrime;
  return hash;
}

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
      .x8ShapeHash = key.x8AlphaOneTextureMask | (static_cast<u64>(key.halfSampleSafeMask) << 32u),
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

bool envFlag(const char* name) noexcept {
  const char* env = std::getenv(name);
  return env && env[0] != '\0' && std::strcmp(env, "0") != 0;
}

bool synchronousPsoCompileEnabled() noexcept {
  static const bool enabled = envFlag("DXMT9_SYNC_PSO_COMPILE") || envFlag("MTL_CAPTURE_ENABLED") ||
                              envFlag("METAL_CAPTURE_ENABLED");
  return enabled;
}

bool pipelineBuildTraceEnabled() noexcept {
  static const bool enabled = envFlag("DXMT9_TRACE_PIPELINE_BUILD") || envFlag("DXMT_TRACE_QUEUE");
  return enabled;
}

void traceDrawPipelineBuild(const char* stage, const ShaderVariantKey& key, u64 sourceHash) {
  if (!pipelineBuildTraceEnabled()) {
    return;
  }
  util::logf(util::LogLevel::Info, "dxmt9-pipeline-cache",
             "draw-pso %s variant=0x%llx source=0x%llx "
             "fetch4=0x%x "
             "sampled_depth=0x%x fragmentless=%u sample=%u "
             "color0=%u depth=%u stencil=%u vsout=0x%x alpha_to_coverage=%u",
             stage ? stage : "unknown", static_cast<unsigned long long>(key.hash),
             static_cast<unsigned long long>(sourceHash), static_cast<unsigned>(key.fetch4SamplerMask),
             static_cast<unsigned>(key.sampledDepthTextureMask),
             key.fragmentlessDepthOnly ? 1u : 0u,
             static_cast<unsigned>(std::max(1u, key.sampleCount)),
             static_cast<unsigned>(key.colorFormats[0]), static_cast<unsigned>(key.depthFormat),
             static_cast<unsigned>(key.stencilFormat), static_cast<unsigned>(key.vsOutLayoutKey),
             key.alphaToCoverage ? 1u : 0u);
}

bool probeDisableAlphaBlendEnabled() {
  static const bool enabled = envFlag("DXMT9_PROBE_DISABLE_ALPHA_BLEND");
  return enabled;
}

std::shared_future<WMT::Reference<WMT::RenderPipelineState>> makeReadyPipelineFuture(
    WMT::Reference<WMT::RenderPipelineState> value = {}) {
  std::promise<WMT::Reference<WMT::RenderPipelineState>> promise;
  promise.set_value(std::move(value));
  return promise.get_future().share();
}

using PipelineCompileQueue = PriorityCompileQueue<WMT::Reference<WMT::RenderPipelineState>>;

std::atomic<bool> pipelineCompileQueueDestroyed{false};

struct PipelineCompileQueueGuard {
  PipelineCompileQueue queue{};
  ~PipelineCompileQueueGuard() {
    pipelineCompileQueueDestroyed.store(true, std::memory_order_release);
  }
};

PipelineCompileQueue& pipelineCompileQueue() {
  static PipelineCompileQueueGuard guard;
  return guard.queue;
}

WMT::Reference<WMT::Archive> resolveArchiveForWorker(
    WMT::Device device, WMT::Reference<WMT::Archive> snapshot,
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

WMT::Reference<WMT::RenderPipelineState> compileRenderPipelineWithArchiveLookup(
    WMT::Device device, const metal_async::Metal4RenderStageFunctions& stages,
    WMTRenderPipelineInfo& info, WMT::Archive archive, bool& outArchiveHit,
    const shaders::VertexDescriptorSpec* vertexDescriptor = nullptr) {
  return metal_async::compileRenderPipelineSync(device, stages, info, archive, outArchiveHit,
                                                vertexDescriptor);
}

void fillDrawRenderPipelineInfo(WMTRenderPipelineInfo& info, const ShaderVariantKey& sourceKey,
                                obj_handle_t vertexFunction,
                                obj_handle_t fragmentFunction) noexcept {
  info.max_tessellation_factor = 1;
  info.vertex_function = vertexFunction;
  info.fragment_function = fragmentFunction;
  info.raster_sample_count = std::max(1u, sourceKey.sampleCount);
  info.alpha_to_coverage_enabled = sourceKey.alphaToCoverage;
  info.depth_pixel_format = static_cast<WMTPixelFormat>(sourceKey.depthFormat);
  info.stencil_pixel_format = static_cast<WMTPixelFormat>(sourceKey.stencilFormat);
  info.rasterization_enabled = true;
  for (std::size_t i = 0; i < core::kMaxRenderTargets; ++i) {
    auto& ca = info.colors[i];
    ca.pixel_format = static_cast<WMTPixelFormat>(sourceKey.colorFormats[i]);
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
      ca.pixel_format = static_cast<WMTPixelFormat>(fmt);
      ca.blending_enabled = false;
      ca.write_mask = 0u;
    }
  }
}

template <typename Fn>
std::shared_future<WMT::Reference<WMT::RenderPipelineState>> submitPipelineBuild(Fn&& fn) {
  if (synchronousPsoCompileEnabled()) {
    std::promise<WMT::Reference<WMT::RenderPipelineState>> promise;
    try {
      promise.set_value(std::forward<Fn>(fn)());
    } catch (...) {
      promise.set_exception(std::current_exception());
    }
    return promise.get_future().share();
  }
  return pipelineCompileQueue().submit(std::forward<Fn>(fn));
}

std::shared_future<WMT::Reference<WMT::Library>> getOrSubmitSourceLibraryLocked(
    Cache& cache, WMT::Reference<WMT::Device> device, u64 sourceHash, const std::string& source) {
  if (auto it = cache.sourceLibraries.find(sourceHash); it != cache.sourceLibraries.end()) {
    perf::recordPsoCacheSourceLibraryLookup(/*hit=*/true,
                                            /*insertion=*/false);
    return it->second.future;
  }

  std::shared_future<WMT::Reference<WMT::Library>> future;
  if (!synchronousPsoCompileEnabled() && metal_async::useDirectAsyncMetalCompile()) {
    auto promise = std::make_shared<std::promise<WMT::Reference<WMT::Library>>>();
    future = promise->get_future().share();
    metal_async::compileLibraryAsync(
        device, source, [promise = std::move(promise)](WMT::Reference<WMT::Library> lib) mutable {
          promise->set_value(std::move(lib));
        });
  } else {
    std::promise<WMT::Reference<WMT::Library>> promise;
    promise.set_value(shaders::makeLibrary(device, source));
    future = promise.get_future().share();
  }
  cache.sourceLibraries.emplace(sourceHash, SourceLibraryEntry{future});
  perf::recordPsoCacheSourceLibraryLookup(/*hit=*/false,
                                          /*insertion=*/true);
  perf::recordSourceLibraryEntryCount(cache.sourceLibraries.size());
  return future;
}

WMT::Reference<WMT::Library> getOrLoadAirLibrary(Cache& cache, WMT::Reference<WMT::Device>& device,
                                                 u64 airHash,
                                                 const std::vector<std::uint8_t>& metallibBytes) {
  constexpr u64 kAirLibraryCacheTag = 0x4149524241434b31ull;
  const u64 cacheKey = airHash ^ kAirLibraryCacheTag;
  {
    std::lock_guard lock(cache.mutex);
    if (auto it = cache.sourceLibraries.find(cacheKey); it != cache.sourceLibraries.end()) {
      perf::recordPsoCacheSourceLibraryLookup(/*hit=*/true, /*insertion=*/false);
      return it->second.future.get();
    }
  }
  // Perform Metal library deserialization outside cache.mutex so concurrent
  // PSO lookups and prefetches never stall on library loading.
  auto lib = shaders::makeLibraryFromData(device, metallibBytes);
  if (!lib) {
    // Fail-closed: never cache a failed/null AIR library so caller falls back to MSL cleanly.
    return {};
  }
  std::lock_guard lock(cache.mutex);
  if (auto it = cache.sourceLibraries.find(cacheKey); it != cache.sourceLibraries.end()) {
    perf::recordPsoCacheSourceLibraryLookup(/*hit=*/true, /*insertion=*/false);
    return it->second.future.get();
  }
  std::promise<WMT::Reference<WMT::Library>> promise;
  promise.set_value(lib);
  std::shared_future<WMT::Reference<WMT::Library>> future = promise.get_future().share();
  cache.sourceLibraries.emplace(cacheKey, SourceLibraryEntry{future});
  perf::recordPsoCacheSourceLibraryLookup(/*hit=*/false, /*insertion=*/true);
  perf::recordSourceLibraryEntryCount(cache.sourceLibraries.size());
  return lib;
}

std::shared_future<WMT::Reference<WMT::Library>> makeReadyLibraryFuture(
    WMT::Reference<WMT::Library> lib) {
  std::promise<WMT::Reference<WMT::Library>> promise;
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
             static_cast<unsigned long long>(sourceHash), static_cast<unsigned>(key.colorFormats[0]),
             static_cast<unsigned>(key.depthFormat), static_cast<unsigned>(key.stencilFormat));
}

}  // namespace

u64 makeShaderSourceDebugEnvKey(bool trimUnusedVaryings, bool forceFullscreenVertex,
                                bool flipTranslatedVertexY, bool forceFragmentShaderColor,
                                bool disableAlphaTest, bool disableFog, bool forceTextureWhite,
                                u32 forceTextureWhiteSamplerMask, bool forceSampledDepthWhite,
                                std::string_view fragmentMode, bool forcePixelVFlip,
                                bool debugFfpUv, bool debugFfpTexture, bool debugFfpAlpha,
                                bool probeFragmentlessKeepVSOut, bool airShaderBackend,
                                bool shaderFp16) noexcept {
  u64 hash = kFnvOffset;
  hash = mix(hash, kShaderDebugEnvSchemaVersion);
  hash = mix(hash, static_cast<u64>(trimUnusedVaryings));
  hash = mix(hash, static_cast<u64>(forceFullscreenVertex));
  hash = mix(hash, static_cast<u64>(flipTranslatedVertexY));
  hash = mix(hash, static_cast<u64>(forceFragmentShaderColor));
  hash = mix(hash, static_cast<u64>(disableAlphaTest));
  hash = mix(hash, static_cast<u64>(disableFog));
  hash = mix(hash, static_cast<u64>(forceTextureWhite));
  hash = mix(hash, static_cast<u64>(forceTextureWhiteSamplerMask));
  hash = mix(hash, static_cast<u64>(forceSampledDepthWhite));
  hash = mix(hash, core::hashString(fragmentMode));
  hash = mix(hash, static_cast<u64>(forcePixelVFlip));
  hash = mix(hash, static_cast<u64>(debugFfpUv));
  hash = mix(hash, static_cast<u64>(debugFfpTexture));
  hash = mix(hash, static_cast<u64>(debugFfpAlpha));
  if (probeFragmentlessKeepVSOut) {
    hash = mix(hash, 0x2849ee34d4c1c0e7ull);
  }
  if (airShaderBackend) {
    hash = mix(hash, 0x4149524241434b31ull);
  }
  if (shaderFp16) {
    hash = mix(hash, 0x4650313653484144ull);
  }
  return hash;
}

u64 currentShaderSourceDebugEnvKey(std::optional<bool> forceTextureWhiteOverride) noexcept {
  struct CachedKeys {
    u64 keyDefault;
    u64 keyForceWhiteFalse;
    u64 keyForceWhiteTrue;
  };
  static const CachedKeys kCached = []() noexcept {
    const char* fragmentMode = std::getenv("DXMT_DEBUG_FRAGMENT_MODE");
    const std::string_view fragmentModeView =
        fragmentMode ? std::string_view(fragmentMode) : std::string_view{};
    const bool trimUnusedVaryings = shaders::vsoutTrimEnabled();
    const bool forceFullscreenVertex = envFlag("DXMT_DEBUG_FORCE_FULLSCREEN_VERTEX");
    const bool flipVertexY = envFlag("DXMT_DEBUG_FLIP_VERTEX_Y");
    const bool forceFragmentColor = envFlag("DXMT_DEBUG_FORCE_FRAGMENT_COLOR");
    const bool disableAlphaTest = envFlag("DXMT_DISABLE_ALPHA_TEST");
    const bool disableFog = envFlag("DXMT_DISABLE_FOG");
    const bool forceTextureWhiteEnv = envFlag("DXMT_FORCE_TEXTURE_WHITE");
    const u32 forceTextureWhiteMask = debug::forceTextureWhiteSamplerMask();
    const bool forceSampledDepthWhite = envFlag("DXMT_FORCE_SAMPLED_DEPTH_WHITE");
    const bool forcePixelVFlip = envFlag("DXMT_DEBUG_FORCE_PIXEL_V_FLIP");
    const bool debugFfpUv = envFlag("DXMT_DEBUG_FFP_UV");
    const bool debugFfpTexture = envFlag("DXMT_DEBUG_FFP_TEXTURE");
    const bool debugFfpAlpha = envFlag("DXMT_DEBUG_FFP_ALPHA");
    const bool probeFragmentlessKeepVSOut = debug::probeFragmentlessDepthOnlyKeepVSOut();
    const bool airShaderBackend = shaders::useAirShaderBackend();
    const bool shaderFp16 = envFlag("DXMT9_SHADER_FP16");
    auto compute = [&](bool forceTextureWhite) noexcept {
      return makeShaderSourceDebugEnvKey(
          trimUnusedVaryings, forceFullscreenVertex, flipVertexY, forceFragmentColor,
          disableAlphaTest, disableFog, forceTextureWhite, forceTextureWhiteMask,
          forceSampledDepthWhite, fragmentModeView, forcePixelVFlip, debugFfpUv, debugFfpTexture,
          debugFfpAlpha, probeFragmentlessKeepVSOut, airShaderBackend, shaderFp16);
    };
    const u64 keyFalse = compute(false);
    const u64 keyTrue = compute(true);
    return CachedKeys{
        .keyDefault = forceTextureWhiteEnv ? keyTrue : keyFalse,
        .keyForceWhiteFalse = keyFalse,
        .keyForceWhiteTrue = keyTrue,
    };
  }();
  if (!forceTextureWhiteOverride.has_value()) {
    return kCached.keyDefault;
  }
  return *forceTextureWhiteOverride ? kCached.keyForceWhiteTrue : kCached.keyForceWhiteFalse;
}

u64 currentShaderSourceDebugEnvKey() noexcept {
  return currentShaderSourceDebugEnvKey(std::nullopt);
}

bool shaderSourceDebugEnvIsDefault() noexcept {
  // Both MSL and Direct AIR are production shader backends separated by
  // ShaderVariantKey::airBackend in the MTL4Archive; enabling
  // DXMT9_SHADER_AIR_BACKEND=1 must not poison archive persistence.
  const bool airSelected = shaders::useAirShaderBackend();
  const u64 defaultForBackend = makeShaderSourceDebugEnvKey(
      /*trimUnusedVaryings=*/true,
      /*forceFullscreenVertex=*/false, /*flipTranslatedVertexY=*/false,
      /*forceFragmentShaderColor=*/false, /*disableAlphaTest=*/false,
      /*disableFog=*/false, /*forceTextureWhite=*/false,
      /*forceTextureWhiteSamplerMask=*/0u,
      /*forceSampledDepthWhite=*/false,
      /*fragmentMode=*/std::string_view{}, /*forcePixelVFlip=*/false,
      /*debugFfpUv=*/false, /*debugFfpTexture=*/false,
      /*debugFfpAlpha=*/false, /*probeFragmentlessKeepVSOut=*/false,
      /*airShaderBackend=*/airSelected);
  return currentShaderSourceDebugEnvKey() == defaultForBackend;
}

ShaderVariantKey makeShaderVariantProbeKey(ShaderVariantKey key) noexcept {
  key.vertexSourceHash = 0;
  key.fragmentSourceHash = 0;
  return key;
}

std::optional<detail::DrawShaderSources> detail::makeContainedDrawShaderSources(
    const drawshader::ShaderSourceContext& shaderSource, u64 variantHash) {
  auto shaderHash = [](const core::ShaderRef& shader) {
    if (shader.hash != 0) return shader.hash;
    const auto* bc = shader.bytecode();
    return bc ? bc->hash : 0ull;
  };
  auto logError = [&](const std::string& message) {
    util::logf(util::LogLevel::Error, "dxmt9-pipeline-cache",
               "draw shader source generation failed: %s variant=0x%llx vs=0x%llx ps=0x%llx",
               message.c_str(), static_cast<unsigned long long>(variantHash),
               static_cast<unsigned long long>(shaderHash(shaderSource.vertexShader)),
               static_cast<unsigned long long>(shaderHash(shaderSource.pixelShader)));
  };

  auto vertex = drawshader::makeDrawShaderSource(shaderSource, true);
  if (!vertex) {
    logError(vertex.error());
    return std::nullopt;
  }
  const u64 vertexHash = shaders::makeHash(*vertex);
  if (shaderSource.fragmentlessDepthOnly) {
    return detail::DrawShaderSources{
        .vertex = std::move(*vertex),
        .fragment = {},
        .vertexHash = vertexHash,
        .fragmentHash = 0,
    };
  }
  auto fragment = drawshader::makeDrawShaderSource(shaderSource, false);
  if (!fragment) {
    logError(fragment.error());
    return std::nullopt;
  }
  const u64 fragmentHash = shaders::makeHash(*fragment);
  return detail::DrawShaderSources{
      .vertex = std::move(*vertex),
      .fragment = std::move(*fragment),
      .vertexHash = vertexHash,
      .fragmentHash = fragmentHash,
  };
}

namespace {

u64 hashFfpPixelBackendIdentity(const core::FfpPixelKey& key) noexcept {
  u64 hash = kFnvOffset;
  for (const auto& stage : key.stages) {
    hash = mix(hash, stage.colorOp);
    hash = mix(hash, stage.colorArg1);
    hash = mix(hash, stage.colorArg2);
    hash = mix(hash, stage.colorArg0);
    hash = mix(hash, stage.alphaOp);
    hash = mix(hash, stage.alphaArg1);
    hash = mix(hash, stage.alphaArg2);
    hash = mix(hash, stage.alphaArg0);
    hash = mix(hash, stage.resultArg);
    hash = mix(hash, stage.texType);
    hash = mix(hash, stage.texCoordIndex);
  }
  hash = mix(hash, static_cast<u64>(key.fogMode));
  hash = mix(hash, 0u);
  hash = mix(hash, 0u);
  hash = mix(hash, static_cast<u64>(key.pointSpriteEnable));
  return hash;
}

}  // namespace

u64 detail::makeBackendShaderIdentityHash(const core::ShaderRef& shader) noexcept {
  return std::visit(
      util::Overloaded{
          [&](const core::ShaderRef::FfpPixelPayload& p) -> u64 {
            return hashFfpPixelBackendIdentity(p.key);
          },
          [&](const core::ShaderRef::Empty&) -> u64 { return shader.hash; },
          [&](const core::ShaderRef::BytecodePayload&) -> u64 { return shader.hash; },
          [&](const core::ShaderRef::FfpVertexPayload&) -> u64 { return shader.hash; },
      },
      shader.payload);
}

template <typename StateOr>
std::array<BlendAttachmentKey, core::kMaxRenderTargets> makeBlendAttachmentKeysImpl(
    StateOr&& stateOr, bool forceVisibleDraw, bool disableAlphaBlend) {
  std::array<BlendAttachmentKey, core::kMaxRenderTargets> blendAttachments{};
  const bool blendEnabled = !forceVisibleDraw &&
                            !(probeDisableAlphaBlendEnabled() || disableAlphaBlend) &&
                            stateOr(core::RS_ALPHABLEND_ENABLE, 0u) != 0;
  const bool separateAlphaBlend = stateOr(core::RS_SEPARATE_ALPHA_BLEND_ENABLE, 0u) != 0;
  const u32 rgbBlendOperation = stateOr(core::RS_BLEND_OP, static_cast<u32>(core::BlendOp::Add));
  const u32 alphaBlendOperation =
      separateAlphaBlend ? stateOr(core::RS_BLEND_OP_ALPHA, rgbBlendOperation) : rgbBlendOperation;
  u32 sourceRGBBlendFactor = stateOr(core::RS_SRC_BLEND, static_cast<u32>(core::BlendFactor::One));
  u32 destinationRGBBlendFactor =
      stateOr(core::RS_DEST_BLEND, static_cast<u32>(core::BlendFactor::Zero));
  auto fixLegacyBothSrcAlpha = [](u32& src, u32& dst) {
    if (src == static_cast<u32>(core::BlendFactor::BothSrcAlpha)) {
      src = static_cast<u32>(core::BlendFactor::SrcAlpha);
      dst = static_cast<u32>(core::BlendFactor::InvSrcAlpha);
    } else if (src == static_cast<u32>(core::BlendFactor::BothInvSrcAlpha)) {
      src = static_cast<u32>(core::BlendFactor::InvSrcAlpha);
      dst = static_cast<u32>(core::BlendFactor::SrcAlpha);
    }
  };
  fixLegacyBothSrcAlpha(sourceRGBBlendFactor, destinationRGBBlendFactor);
  u32 sourceAlphaBlendFactor = sourceRGBBlendFactor;
  u32 destinationAlphaBlendFactor = destinationRGBBlendFactor;
  if (separateAlphaBlend) {
    sourceAlphaBlendFactor = stateOr(core::RS_SRC_BLEND_ALPHA, sourceAlphaBlendFactor);
    destinationAlphaBlendFactor = stateOr(core::RS_DEST_BLEND_ALPHA, destinationAlphaBlendFactor);
    fixLegacyBothSrcAlpha(sourceAlphaBlendFactor, destinationAlphaBlendFactor);
  }
  constexpr std::array<u32, core::kMaxRenderTargets> kColorWriteSlots = {
      core::RS_COLOR_WRITE_ENABLE,
      core::RS_COLOR_WRITE_ENABLE1,
      core::RS_COLOR_WRITE_ENABLE2,
      core::RS_COLOR_WRITE_ENABLE3,
  };

  for (std::size_t i = 0; i < core::kMaxRenderTargets; ++i) {
    auto& blend = blendAttachments[i];
    blend.blendingEnabled = blendEnabled;
    blend.rgbBlendOperation = rgbBlendOperation;
    blend.alphaBlendOperation = alphaBlendOperation;
    blend.sourceRGBBlendFactor = sourceRGBBlendFactor;
    blend.destinationRGBBlendFactor = destinationRGBBlendFactor;
    blend.sourceAlphaBlendFactor = sourceAlphaBlendFactor;
    blend.destinationAlphaBlendFactor = destinationAlphaBlendFactor;
    blend.colorWriteMask = forceVisibleDraw ? 0xfu : stateOr(kColorWriteSlots[i], 0xfu);
  }
  return blendAttachments;
}

std::array<BlendAttachmentKey, core::kMaxRenderTargets> detail::makeBlendAttachmentKeys(
    core::FlatDrawStateView state, bool forceVisibleDraw, bool disableAlphaBlend) {
  const auto& rs = state.hot->renderStates;
  return makeBlendAttachmentKeysImpl(
      [&](u32 key, u32 fallback) { return core::flatStateOr(rs, key, fallback); }, forceVisibleDraw,
      disableAlphaBlend);
}

std::array<BlendAttachmentKey, core::kMaxRenderTargets> detail::makeBlendAttachmentKeysFromRaw(
    std::span<const u32> renderStates, bool forceVisibleDraw, bool disableAlphaBlend) {
  return makeBlendAttachmentKeysImpl(
      [&](u32 key, u32 fallback) {
        return key < renderStates.size() ? renderStates[key] : fallback;
      },
      forceVisibleDraw, disableAlphaBlend);
}

BlendAttachmentKey detail::canonicalizeBlendAttachmentKey(BlendAttachmentKey key) noexcept {
  if (key.pixelFormat == 0u) {
    return BlendAttachmentKey{};
  }
  if (!key.blendingEnabled) {
    key.rgbBlendOperation = static_cast<u32>(core::BlendOp::Add);
    key.alphaBlendOperation = static_cast<u32>(core::BlendOp::Add);
    key.sourceRGBBlendFactor = static_cast<u32>(core::BlendFactor::One);
    key.destinationRGBBlendFactor = static_cast<u32>(core::BlendFactor::Zero);
    key.sourceAlphaBlendFactor = static_cast<u32>(core::BlendFactor::One);
    key.destinationAlphaBlendFactor = static_cast<u32>(core::BlendFactor::Zero);
  }
  return key;
}

ShaderVariantKey detail::makeFillPipelineKey(u32 pixelFormat, u32 sampleCount) noexcept {
  ShaderVariantKey key{};
  key.hash = kFnvOffset;
  key.hash = mix(key.hash, kFillPipelineKeyTag);
  key.hash = mix(key.hash, pixelFormat);
  key.hash = mix(key.hash, std::max(1u, sampleCount));
  key.colorFormats[0] = pixelFormat;
  key.blend[0].pixelFormat = pixelFormat;
  key.sampleCount = std::max(1u, sampleCount);
  return key;
}

ShaderVariantKey detail::makeDepthStencilClearPipelineKey(u32 depthFormat, u32 stencilFormat,
                                                          u32 sampleCount, bool writeDepth,
                                                          bool writeStencil) noexcept {
  constexpr u64 kDepthStencilClearPipelineKeyTag = 0x6473636c725f7073ull;
  ShaderVariantKey key{};
  key.hash = kFnvOffset;
  key.hash = mix(key.hash, kDepthStencilClearPipelineKeyTag);
  key.hash = mix(key.hash, depthFormat);
  key.hash = mix(key.hash, stencilFormat);
  key.hash = mix(key.hash, std::max(1u, sampleCount));
  key.hash = mix(key.hash, static_cast<u64>(writeDepth));
  key.hash = mix(key.hash, static_cast<u64>(writeStencil));
  key.sampleCount = std::max(1u, sampleCount);
  key.depthFormat = depthFormat;
  key.stencilFormat = stencilFormat;
  // Like the color-fill key, the write mask and attachment formats already
  // identify the generated source. Keep this noexcept value transform
  // allocation-free; materialize MSL only on the cache-miss path.
  return key;
}

ShaderVariantKey detail::makeStretchPipelineKey(const core::StretchRectDesc& stretch,
                                                u32 pixelFormat) noexcept {
  ShaderVariantKey key{};
  key.hash = stretch.linear ? 1u : 0u;
  key.textured = true;
  key.linear = stretch.linear;
  key.sampleCount = std::max(1u, stretch.destinationSampleCount);
  key.colorFormats[0] = pixelFormat;
  key.blend[0].pixelFormat = pixelFormat;
  return key;
}

std::size_t BlendAttachmentKeyHash::operator()(const BlendAttachmentKey& key) const noexcept {
  u64 hash = kFnvOffset;
  hash = mix(hash, static_cast<u64>(key.blendingEnabled));
  hash = mix(hash, key.rgbBlendOperation);
  hash = mix(hash, key.alphaBlendOperation);
  hash = mix(hash, key.sourceRGBBlendFactor);
  hash = mix(hash, key.destinationRGBBlendFactor);
  hash = mix(hash, key.sourceAlphaBlendFactor);
  hash = mix(hash, key.destinationAlphaBlendFactor);
  hash = mix(hash, key.colorWriteMask);
  hash = mix(hash, key.pixelFormat);
  return static_cast<std::size_t>(hash);
}

std::size_t StencilFaceKeyHash::operator()(const StencilFaceKey& key) const noexcept {
  u64 hash = kFnvOffset;
  hash = mix(hash, static_cast<u64>(key.enabled));
  hash = mix(hash, key.compareFunction);
  hash = mix(hash, key.failureOperation);
  hash = mix(hash, key.depthFailureOperation);
  hash = mix(hash, key.passOperation);
  hash = mix(hash, key.readMask);
  hash = mix(hash, key.writeMask);
  return static_cast<std::size_t>(hash);
}

std::size_t ShaderVariantKeyHash::operator()(const ShaderVariantKey& key) const noexcept {
  const bool measure = perf::enabled() && perf::psoCacheDiagnosticsEnabled();
  const auto started =
      measure ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
  u64 hash = key.hash;
  hash = mix(hash, key.vertexSourceHash);
  hash = mix(hash, key.fragmentSourceHash);
  hash = mix(hash, key.emitterVersion);
  hash = mix(hash, key.sourceLayoutVersion);
  hash = mix(hash, key.debugEnvSchemaVersion);
  hash = mix(hash, key.debugEnvKey);
  hash = mix(hash, static_cast<u64>(key.textured));
  hash = mix(hash, key.textureMask);
  hash = mix(hash, static_cast<u64>(key.linear));
  hash = mix(hash, static_cast<u64>(key.clipPlanes));
  // Depth-as-texture stages use depth2d<float> declarations and scalar
  // sample widening; keep them in a distinct PSO cache lane.
  hash = mix(hash, key.sampledDepthTextureMask);
  hash = mix(hash, static_cast<u64>(key.shadowCompareMask));
  // fogActive and alphaTestActive gate compile-time fragment tails (2x each):
  // opaque draws omit discard_fragment() to keep AGX Early-Z / HSR active,
  // while alpha-tested draws share one runtime fsVolatile.alphaTest switch
  // across all 8 compare funcs.
  hash = mix(hash, static_cast<u64>(key.fogActive));
  hash = mix(hash, static_cast<u64>(key.alphaTestActive));
  hash = mix(hash, static_cast<u64>(key.fogConfig));
  hash = mix(hash, static_cast<u64>(key.alphaTestFunc));
  hash = mix(hash, static_cast<u64>(key.alphaToCoverage));
  hash = mix(hash, static_cast<u64>(key.multisampleMaskActive));
  hash = mix(hash, static_cast<u64>(key.vsDirectBankedFloat));
  hash = mix(hash, static_cast<u64>(key.psDirectBankedFloat));
  // gap_d3d9 B.3: the LOD-bias gate bit participates in the key hash so the
  // bias-on (slot-4 + bias()) and bias-off (plain sample) variants of the same
  // shader hit distinct cache slots.
  hash = mix(hash, static_cast<u64>(key.samplerLodBias));
  hash = mix(hash, static_cast<u64>(key.airBackend));
  // ATI FETCH4 changes the fragment sampling operation and must therefore be
  // part of the PSO identity even when the underlying shader bytecode is the
  // same. GET1/ordinary numeric LOD-bias states leave this mask clear.
  hash = mix(hash, key.fetch4SamplerMask);
  // Diagnostic depth-only backend-shape probe: fragmentless and ordinary
  // draw PSOs must never alias even when their shader/input state matches.
  hash = mix(hash, static_cast<u64>(key.fragmentlessDepthOnly));
  for (std::size_t r = 0; r < key.fusedTileInputSamplers.size(); ++r) {
    hash = mix(hash, static_cast<u64>(key.fusedTileInputSamplers[r]));
    hash = mix(hash, static_cast<u64>(key.fusedTileLogicalSlots[r]));
    hash = mix(hash, static_cast<u64>(key.fusedTilePixelFormats[r]));
  }
  hash = mix(hash, static_cast<u64>(key.usesColorAttachmentMapping));
  hash = mix(hash, key.vsOutLayoutKey);
  hash = mix(hash, key.x8AlphaOneTextureMask);
  hash = mix(hash, static_cast<u64>(key.halfSampleSafeMask));
  hash = mix(hash, static_cast<u64>(key.useStageInVertexFetch));
  hash = mix(hash, key.vertexDescriptorHash);
  hash = mix(hash, key.sampleCount);
  for (auto type : key.textureTypes) {
    hash = mix(hash, type);
  }
  for (auto fmt : key.colorFormats) {
    hash = mix(hash, fmt);
  }
  for (const auto& b : key.blend) {
    hash = mix(hash, static_cast<u64>(b.blendingEnabled));
    hash = mix(hash, b.rgbBlendOperation);
    hash = mix(hash, b.alphaBlendOperation);
    hash = mix(hash, b.sourceRGBBlendFactor);
    hash = mix(hash, b.destinationRGBBlendFactor);
    hash = mix(hash, b.sourceAlphaBlendFactor);
    hash = mix(hash, b.destinationAlphaBlendFactor);
    hash = mix(hash, b.colorWriteMask);
    hash = mix(hash, b.pixelFormat);
  }
  hash = mix(hash, key.depthFormat);
  hash = mix(hash, key.stencilFormat);
  if (measure) {
    perf::countShaderVariantKeyHashCpuTime(
        static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                       std::chrono::steady_clock::now() - started)
                                       .count()));
  }
  return static_cast<std::size_t>(hash);
}

std::size_t DepthStencilKeyHash::operator()(const DepthStencilKey& key) const noexcept {
  u64 hash = kFnvOffset;
  hash = mix(hash, static_cast<u64>(key.depthEnable));
  hash = mix(hash, static_cast<u64>(key.depthWrite));
  hash = mix(hash, key.depthFunc);
  StencilFaceKeyHash faceHash{};
  hash = mix(hash, static_cast<u64>(faceHash(key.front)));
  hash = mix(hash, static_cast<u64>(faceHash(key.back)));
  return static_cast<std::size_t>(hash);
}

std::size_t SamplerKeyHash::operator()(const SamplerKey& key) const noexcept {
  u64 hash = kFnvOffset;
  hash = mix(hash, key.states.hash);
  hash = mix(hash, key.states.count);
  hash = mix(hash, static_cast<u64>(key.states.overflow));
  const auto count = std::min<std::size_t>(key.states.count, key.states.entries.size());
  for (std::size_t i = 0; i < count; ++i) {
    hash = mix(hash, key.states.entries[i].state);
    hash = mix(hash, key.states.entries[i].value);
  }
  hash = mix(hash, key.lodMinClampBits);
  hash = mix(hash, static_cast<u64>(key.supportArgumentBuffers));
  hash = mix(hash, static_cast<u64>(key.depthCompare));
  return static_cast<std::size_t>(hash);
}

WMT::Reference<WMT::DepthStencilState> Cache::depthStencilStateFor(WMT::Device& device,
                                                                   const DepthStencilKey& key) {
  std::lock_guard lock(mutex);
  if (auto it = depth.find(key); it != depth.end()) {
    return it->second;
  }
  WMTDepthStencilInfo info{};
  info.depth_compare_function =
      static_cast<WMTCompareFunction>(convert::toCompareFunction(key.depthFunc));
  info.depth_write_enabled = key.depthEnable && key.depthWrite;
  auto applyFace = [](WMTStencilInfo& stencilInfo, const StencilFaceKey& face) {
    stencilInfo.enabled = face.enabled;
    stencilInfo.stencil_compare_function =
        static_cast<WMTCompareFunction>(convert::toCompareFunction(face.compareFunction));
    stencilInfo.stencil_fail_op =
        static_cast<WMTStencilOperation>(convert::toStencilOperation(face.failureOperation));
    stencilInfo.depth_fail_op =
        static_cast<WMTStencilOperation>(convert::toStencilOperation(face.depthFailureOperation));
    stencilInfo.depth_stencil_pass_op =
        static_cast<WMTStencilOperation>(convert::toStencilOperation(face.passOperation));
    stencilInfo.read_mask = static_cast<uint8_t>(face.readMask);
    stencilInfo.write_mask = static_cast<uint8_t>(face.writeMask);
  };
  if (key.front.enabled || key.back.enabled) {
    applyFace(info.front_stencil, key.front);
    applyFace(info.back_stencil, key.back.enabled ? key.back : key.front);
  }
  auto state = metal_direct::newDepthStencilStateDirect(device, info);
  auto [it, inserted] = depth.emplace(key, state);
  (void)inserted;
  return it->second;
}

namespace {

u32 samplerStateOr(const core::FlatStateSet<core::kMaxSamplerStates>& states, u32 state,
                   u32 fallback) {
  return core::flatStateOr(states, state, fallback);
}

WMTSamplerAddressMode resolveSamplerAddressMode(u32 value) {
  switch (value) {
    case 1u:
      return WMTSamplerAddressModeRepeat;
    case 2u:
      return WMTSamplerAddressModeMirrorRepeat;
    case 5u:
      return WMTSamplerAddressModeMirrorClampToEdge;
    case 4u:
      return WMTSamplerAddressModeClampToBorderColor;
    case 3u:
    default:
      return WMTSamplerAddressModeClampToEdge;
  }
}

WMTSamplerBorderColor resolveSamplerBorderColor(u32 value) {
  switch (value) {
    case 0x00000000u:
      return WMTSamplerBorderColorTransparentBlack;
    case 0xff000000u:
      return WMTSamplerBorderColorOpaqueBlack;
    case 0xffffffffu:
      return WMTSamplerBorderColorOpaqueWhite;
    default:
      return (value >> 24) == 0u ? WMTSamplerBorderColorTransparentBlack
                                 : WMTSamplerBorderColorOpaqueBlack;
  }
}

WMTSamplerMinMagFilter resolveSamplerMinMagFilter(u32 value) {
  // D3DTEXF_POINT is 1, LINEAR is 2, and ANISOTROPIC is 3. Metal controls
  // anisotropy separately through max_anisotroy, but still requires the
  // min/mag filter to be linear. Treat every supported value above POINT as
  // linear so D3DTEXF_ANISOTROPIC does not silently degrade to nearest.
  return value > 1u ? WMTSamplerMinMagFilterLinear : WMTSamplerMinMagFilterNearest;
}

WMTSamplerInfo makeSamplerInfo(const core::FlatStateSet<core::kMaxSamplerStates>& states,
                               float lodMinClamp) {
  const auto minFilter = samplerStateOr(states, core::SAMP_MIN_FILTER, 0u);
  const auto magFilter = samplerStateOr(states, core::SAMP_MAG_FILTER, 0u);
  const auto mipFilter = samplerStateOr(states, core::SAMP_MIP_FILTER, 0u);
  const auto addressU = samplerStateOr(states, core::SAMP_ADDRESS_U, 1u);
  const auto addressV = samplerStateOr(states, core::SAMP_ADDRESS_V, 1u);
  const auto addressW = samplerStateOr(states, core::SAMP_ADDRESS_W, 1u);
  const auto borderColor = samplerStateOr(states, core::SAMP_BORDER_COLOR, 0u);
  const auto maxAnisotropy = samplerStateOr(states, core::SAMP_MAX_ANISOTROPY, 0u);
  const auto maxMipLevel = samplerStateOr(states, core::SAMP_MAX_MIP_LEVEL, 0u);
  WMTSamplerInfo info{};
  info.min_filter = resolveSamplerMinMagFilter(minFilter);
  info.mag_filter = resolveSamplerMinMagFilter(magFilter);
  switch (mipFilter) {
    case 2u:
      info.mip_filter = WMTSamplerMipFilterLinear;
      break;
    case 1u:
      info.mip_filter = WMTSamplerMipFilterNearest;
      break;
    default:
      info.mip_filter = WMTSamplerMipFilterNotMipmapped;
      break;
  }
  info.s_address_mode = resolveSamplerAddressMode(addressU);
  info.t_address_mode = resolveSamplerAddressMode(addressV);
  info.r_address_mode = resolveSamplerAddressMode(addressW);
  if (info.s_address_mode == WMTSamplerAddressModeClampToBorderColor ||
      info.t_address_mode == WMTSamplerAddressModeClampToBorderColor ||
      info.r_address_mode == WMTSamplerAddressModeClampToBorderColor) {
    info.border_color = resolveSamplerBorderColor(borderColor);
  }
  // See FlatStateSet sibling above: combine D3DSAMP_MAXMIPLEVEL with SetLOD
  // (encoded in `lodMinClamp`) as max — Wine d3d9 visual.c maxmip_test.
  // Base-level selection follows wined3d/stateblock.c (`mip_base_level`), which
  // the Wine visual.c maxmip_test pins: under MIPFILTER=NONE the base level is
  // SetLOD ALONE -- "with mipmapping disabled, the max mip level is ignored,
  // only level 0 is used" (visual.c:4795) -- and only with a real mip filter is
  // it max(MAXMIPLEVEL, SetLOD). Folding MAXMIPLEVEL in unconditionally makes
  // NONE + MAXMIPLEVEL=N sample level N where D3D9 samples level 0.
  const bool mipFilterNone = info.mip_filter == WMTSamplerMipFilterNotMipmapped;
  info.lod_min_clamp =
      mipFilterNone ? lodMinClamp : std::max(lodMinClamp, static_cast<float>(maxMipLevel));
  info.lod_max_clamp = 1e9f;
  // The other half of the same knob problem: MIPFILTER=NONE means "do not filter
  // BETWEEN mips", SetLOD means "the most-detailed level is N", and
  // MTLSamplerMipFilterNotMipmapped expresses only the first -- Metal ignores
  // lodMinClamp there and always samples level 0. Pin to the single requested
  // level instead; nearest selection with min == max cannot filter between mips,
  // so both semantics hold. See specs/d3d9/gap.md 2026-08-02.
  if (mipFilterNone && info.lod_min_clamp > 0.0f) {
    info.mip_filter = WMTSamplerMipFilterNearest;
    info.lod_max_clamp = info.lod_min_clamp;
  }
  info.max_anisotroy = maxAnisotropy;
  info.normalized_coords = true;
  // R-BACK-12.22..12.26 (resource-array sub-mode): samplers that ride the
  // slot-30 argbuf need supportArgumentBuffers=YES for a valid gpuResourceID
  // (else .sample() page-faults). Gated on the opt-in lane; default
  // direct-bind path is byte-identical.
  info.support_argument_buffers = false;
  return info;
}

}  // namespace

WMT::Reference<WMT::SamplerState> Cache::samplerStateFor(
    WMT::Reference<WMT::Device> device, const core::FlatStateSet<core::kMaxSamplerStates>& states,
    float lodMinClamp, bool supportArgumentBuffers, bool depthCompare) {
  SamplerKey key{
      .states = states,
      .lodMinClampBits = std::bit_cast<u32>(lodMinClamp),
      .supportArgumentBuffers = supportArgumentBuffers,
      .depthCompare = depthCompare,
  };
  std::lock_guard lock(mutex);
  if (auto it = sampler.find(key); it != sampler.end()) {
    return it->second;
  }
  auto info = makeSamplerInfo(states, lodMinClamp);
  info.support_argument_buffers = supportArgumentBuffers;
  if (depthCompare) {
    info.compare_function = WMTCompareFunctionLessEqual;
    info.max_anisotroy = 1;
  }
  DXMT_ASSERT(device && "samplerStateFor called with stale/null Metal device handle");
  auto state = metal_direct::newSamplerStateDirect(device, info);
  sampler.emplace(std::move(key), state);
  return state;
}

std::shared_future<WMT::Reference<WMT::RenderPipelineState>> Cache::getOrBuildFillPipeline(
    WMT::Reference<WMT::Device> device, u32 pixelFormat,
    WMT::Reference<WMT::Archive>* archive, const std::string* archivePath, u32 sampleCount) {
  (void)archivePath;
  const ShaderVariantKey key = detail::makeFillPipelineKey(pixelFormat, sampleCount);
  std::lock_guard lock(mutex);
  if (auto it = fill.find(key); it != fill.end()) {
    perf::countPipelineCacheHit(perf::PipelineKind::Fill);
    return it->second.future;
  }
  perf::countPipelineCacheMiss(perf::PipelineKind::Fill);
  const u32 sampleCountVal = key.sampleCount;
  const u64 fillHash = shaders::makeHash("fill");
  const auto vsSrc = shaders::makeGenericVertexSource(fillHash);
  const auto fsSrc = shaders::makeFillFragmentSource(fillHash);
  auto vsLibFut = getOrSubmitSourceLibraryLocked(*this, device, shaders::makeHash(vsSrc), vsSrc);
  auto fsLibFut = getOrSubmitSourceLibraryLocked(*this, device, shaders::makeHash(fsSrc), fsSrc);
  WMT::Reference<WMT::Archive> archiveSnapshot =
      (archive && *archive) ? *archive : WMT::Reference<WMT::Archive>{};
  const bool allowPrewarmArchive = archive != nullptr;
  auto shared = submitPipelineBuild([device, pixelFormat, sampleCountVal, archiveSnapshot,
                                     allowPrewarmArchive, vsLibFut, fsLibFut]() mutable {
    auto vsLib = vsLibFut.get();
    auto fsLib = fsLibFut.get();
    if (!vsLib || !fsLib) {
      return WMT::Reference<WMT::RenderPipelineState>{};
    }
    WMTRenderPipelineInfo info{};
    info.max_tessellation_factor = 1;
    info.colors[0].pixel_format = static_cast<WMTPixelFormat>(pixelFormat);
    info.colors[0].write_mask = WMTColorWriteMaskAll;
    info.rasterization_enabled = true;
    info.raster_sample_count = sampleCountVal;
    auto resolvedArchive = resolveArchiveForWorker(WMT::Device{device.handle},
                                                   std::move(archiveSnapshot), allowPrewarmArchive);
    WMT::Archive archiveRef =
        resolvedArchive ? WMT::Archive{resolvedArchive.handle} : WMT::Archive{};
    metal_async::Metal4RenderStageFunctions stages{};
    stages.vertexLibrary = std::move(vsLib);
    stages.fragmentLibrary = std::move(fsLib);
    perf::countPipelineBuild(perf::PipelineKind::Fill);
    bool archiveHit = false;
    auto pso = compileRenderPipelineWithArchiveLookup(device, stages, info, archiveRef, archiveHit);
    if (pso && !archiveHit) {
      archive_prewarm::noteArchiveEntryCompiled();
    }
    if (pso) {
      @autoreleasepool {
        metal_direct::setPipelineLabelDirect(
            pso,
            [NSString stringWithFormat:@"pso_fill_fmt%u_msaa%u", static_cast<unsigned>(pixelFormat),
                                       static_cast<unsigned>(sampleCountVal)]);
      }
    }
    return pso;
  });
  fill.emplace(key, Entry{shared});
  return shared;
}

std::shared_future<WMT::Reference<WMT::RenderPipelineState>>
Cache::getOrBuildDepthStencilClearPipeline(WMT::Reference<WMT::Device> device, u32 depthFormat,
                                           u32 stencilFormat, u32 sampleCount, bool writeDepth,
                                           bool writeStencil,
                                           WMT::Reference<WMT::Archive>* archive,
                                           const std::string* archivePath) {
  (void)archivePath;
  const ShaderVariantKey key =
      detail::makeDepthStencilClearPipelineKey(0u, 0u, sampleCount, writeDepth, writeStencil);
  std::lock_guard lock(mutex);
  if (auto it = fill.find(key); it != fill.end()) {
    perf::countPipelineCacheHit(perf::PipelineKind::Fill);
    return it->second.future;
  }
  perf::countPipelineCacheMiss(perf::PipelineKind::Fill);
  const u32 sampleCountVal = key.sampleCount;
  const auto vsSrc = shaders::makeGenericVertexSource(shaders::makeHash("depth_clear"));
  const auto fsSrc = shaders::makeDepthStencilClearFragmentSource(writeDepth, key.hash);
  auto vsLibFut = getOrSubmitSourceLibraryLocked(*this, device, shaders::makeHash(vsSrc), vsSrc);
  auto fsLibFut = getOrSubmitSourceLibraryLocked(*this, device, shaders::makeHash(fsSrc), fsSrc);
  WMT::Reference<WMT::Archive> archiveSnapshot =
      (archive && *archive) ? *archive : WMT::Reference<WMT::Archive>{};
  const bool allowPrewarmArchive = archive != nullptr;
  auto shared = submitPipelineBuild([device, depthFormat, stencilFormat, sampleCountVal, vsLibFut,
                                     fsLibFut, archiveSnapshot, allowPrewarmArchive]() mutable {
    auto vsLib = vsLibFut.get();
    auto fsLib = fsLibFut.get();
    if (!vsLib || !fsLib) {
      return WMT::Reference<WMT::RenderPipelineState>{};
    }
    WMTRenderPipelineInfo info{};
    info.max_tessellation_factor = 1;
    info.raster_sample_count = sampleCountVal;
    info.rasterization_enabled = true;
    auto resolvedArchive = resolveArchiveForWorker(WMT::Device{device.handle},
                                                   std::move(archiveSnapshot), allowPrewarmArchive);
    WMT::Archive archiveRef =
        resolvedArchive ? WMT::Archive{resolvedArchive.handle} : WMT::Archive{};
    metal_async::Metal4RenderStageFunctions stages{};
    stages.vertexLibrary = std::move(vsLib);
    stages.fragmentLibrary = std::move(fsLib);
    perf::countPipelineBuild(perf::PipelineKind::Fill);
    bool archiveHit = false;
    auto pso = compileRenderPipelineWithArchiveLookup(device, stages, info, archiveRef, archiveHit);
    if (pso && !archiveHit) {
      archive_prewarm::noteArchiveEntryCompiled();
    }
    if (pso) {
      @autoreleasepool {
        metal_direct::setPipelineLabelDirect(
            pso, [NSString stringWithFormat:@"pso_depth_stencil_clear_d%u_s%u_msaa%u",
                                            static_cast<unsigned>(depthFormat),
                                            static_cast<unsigned>(stencilFormat),
                                            static_cast<unsigned>(sampleCountVal)]);
      }
    }
    return pso;
  });
  fill.emplace(key, Entry{shared});
  return shared;
}

std::shared_future<WMT::Reference<WMT::RenderPipelineState>> Cache::getOrBuildStretchPipeline(
    WMT::Reference<WMT::Device> device, const core::StretchRectDesc& stretch, u32 pixelFormat,
    WMT::Reference<WMT::Archive>* archive, const std::string* archivePath) {
  (void)archivePath;
  const ShaderVariantKey key = detail::makeStretchPipelineKey(stretch, pixelFormat);
  std::lock_guard lock(mutex);
  if (auto it = this->stretch.find(key); it != this->stretch.end()) {
    perf::countPipelineCacheHit(perf::PipelineKind::Stretch);
    return it->second.future;
  }
  perf::countPipelineCacheMiss(perf::PipelineKind::Stretch);
  const u32 sampleCountVal = key.sampleCount;
  const u64 stretchHash = shaders::makeHash("stretch");
  const auto vsSrc = shaders::makeTexturedVertexSource(stretchHash);
  const auto fsSrc = shaders::makeTexturedFragmentSource(stretchHash);
  auto vsLibFut = getOrSubmitSourceLibraryLocked(*this, device, shaders::makeHash(vsSrc), vsSrc);
  auto fsLibFut = getOrSubmitSourceLibraryLocked(*this, device, shaders::makeHash(fsSrc), fsSrc);
  WMT::Reference<WMT::Archive> archiveSnapshot =
      (archive && *archive) ? *archive : WMT::Reference<WMT::Archive>{};
  const bool allowPrewarmArchive = archive != nullptr;
  auto shared = submitPipelineBuild([device, sampleCountVal, pixelFormat, archiveSnapshot,
                                     allowPrewarmArchive, vsLibFut, fsLibFut]() mutable {
    auto vsLib = vsLibFut.get();
    auto fsLib = fsLibFut.get();
    if (!vsLib || !fsLib) return WMT::Reference<WMT::RenderPipelineState>{};
    WMTRenderPipelineInfo info{};
    info.max_tessellation_factor = 1;
    info.raster_sample_count = sampleCountVal;
    info.colors[0].pixel_format = static_cast<WMTPixelFormat>(pixelFormat);
    info.colors[0].write_mask = WMTColorWriteMaskAll;
    info.rasterization_enabled = true;
    auto resolvedArchive = resolveArchiveForWorker(WMT::Device{device.handle},
                                                   std::move(archiveSnapshot), allowPrewarmArchive);
    WMT::Archive archiveRef =
        resolvedArchive ? WMT::Archive{resolvedArchive.handle} : WMT::Archive{};
    metal_async::Metal4RenderStageFunctions stages{};
    stages.vertexLibrary = std::move(vsLib);
    stages.fragmentLibrary = std::move(fsLib);
    perf::countPipelineBuild(perf::PipelineKind::Stretch);
    bool archiveHit = false;
    auto pso = compileRenderPipelineWithArchiveLookup(device, stages, info, archiveRef, archiveHit);
    if (pso && !archiveHit) {
      archive_prewarm::noteArchiveEntryCompiled();
    }
    if (pso) {
      @autoreleasepool {
        metal_direct::setPipelineLabelDirect(
            pso, [NSString stringWithFormat:@"pso_stretch_fmt%u_msaa%u",
                                            static_cast<unsigned>(pixelFormat),
                                            static_cast<unsigned>(sampleCountVal)]);
      }
    }
    return pso;
  });
  this->stretch.emplace(key, Entry{shared});
  return shared;
}

struct StageIrCacheKey {
  u64 bytecodeHash = 0;
  u64 vertexDeclHash = 0;
  u32 clipPlaneMask = 0;
  bool isVertex = false;
  bool tex0Bound = false;
  bool msaaSampleMask = false;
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
    m(k.vertexDeclHash);
    m(k.clipPlaneMask);
    m((k.isVertex ? 1ull : 0ull) | (k.tex0Bound ? 2ull : 0ull) |
      (k.msaaSampleMask ? 4ull : 0ull));
    return static_cast<std::size_t>(h);
  }
};

struct CachedStageIrEntry {
  d3d9bc::SpirvModule decoded{};
  ir::IrModule optimizedIr{};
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
  WMT::Reference<WMT::Library> library{};
};

struct StageShaderCacheImpl {
  static constexpr std::size_t kMaxIrEntries = 1024u;
  static constexpr std::size_t kMaxAirEntries = 2048u;
  std::mutex mutex{};
  std::unordered_map<StageIrCacheKey, std::shared_ptr<const CachedStageIrEntry>,
                     StageIrCacheKeyHash>
      irCache{};
  std::unordered_map<StageAirCacheKey, CachedStageAirEntry, StageAirCacheKeyHash> airCache{};
  std::atomic<u64> irHits{0};
  std::atomic<u64> irMisses{0};
  std::atomic<u64> airHits{0};
  std::atomic<u64> airMisses{0};
};

namespace {

u64 hashShaderBytecodeIdentity(const core::ShaderRef& ref) noexcept {
  const auto* bc = ref.bytecode();
  if (!bc) return 0u;
  if (bc->hash != 0u) return bc->hash;
  u64 h = 14695981039346656037ull;
  for (std::uint8_t b : bc->bytes) {
    h ^= static_cast<u64>(b);
    h *= 1099511628211ull;
  }
  return h ? h : 1u;
}

u64 hashVertexDeclForStageCache(const core::VertexDeclSnapshot& decl) noexcept {
  u64 h = 14695981039346656037ull;
  auto m = [&](u64 v) {
    h ^= v;
    h *= 1099511628211ull;
  };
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
  if (isVertex) {
    k.vertexDeclHash = hashVertexDeclForStageCache(ctx.vertexDecl);
    k.clipPlaneMask = ctx.clipPlaneMask;
  } else {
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
  for (std::uint8_t w : l.texcoordWidth) m(w);
  m((l.color ? 1ull : 0ull) | (l.secondaryColor ? 2ull : 0ull) | (l.fogFactor ? 4ull : 0ull) |
    (l.pointSize ? 8ull : 0ull));
  return h;
}

StageAirCacheKey makeStageAirCacheKey(bool isVertex, const core::ShaderRef& shader,
                                      const ShaderVariantKey& key,
                                      const drawshader::ShaderSourceContext& ctx) noexcept {
  StageAirCacheKey k{};
  k.bytecodeHash = hashShaderBytecodeIdentity(shader);
  k.debugEnvKey = key.debugEnvKey;
  k.vsOutLayoutHash = hashVsOutLayoutFull(ctx.vsOutLayout);
  k.isVertex = isVertex;
  u64 h = 14695981039346656037ull;
  auto m = [&](u64 v) {
    h ^= v;
    h *= 1099511628211ull;
  };
  if (isVertex) {
    m(hashVertexDeclForStageCache(ctx.vertexDecl));
    m(ctx.useStageInVertexFetch ? 1ull : 0ull);
    m(key.vertexDescriptorHash);
    m(ctx.clipPlaneMask);
    m(ctx.isPointPrimitive ? 1ull : 0ull);
    m(ctx.fragmentlessDepthOnly ? 1ull : 0ull);
    m(ctx.vsDirectBankedFloat ? 1ull : 0ull);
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
    m(ctx.halfColorOutputMask);
    m(ctx.halfSampleSafeMask);
    m(ctx.fetch4SamplerMask);
    m(ctx.x8AlphaOneTextureMask);
    m(ctx.sampledDepthTextureMask);
    m(ctx.shadowCompareMask);
    m((ctx.alphaTestActive ? 1ull : 0ull) | (ctx.fogActive ? 2ull : 0ull) |
      (ctx.stripAlphaTestForDebug ? 4ull : 0ull) | (ctx.stripFogForDebug ? 8ull : 0ull) |
      (ctx.samplerLodBias ? 16ull : 0ull) | (ctx.psDirectBankedFloat ? 32ull : 0ull) |
      ((ctx.sampleCount > 1u && ctx.multisampleMaskActive) ? 64ull : 0ull) |
      (ctx.forceTextureWhiteForDebug ? 128ull : 0ull) |
      (ctx.forceSampledDepthWhiteForDebug ? 256ull : 0ull));
    m(ctx.forceTextureWhiteSamplerMaskForDebug);
    for (std::size_t i = 0u; i < ctx.fusedTileInputSamplers.size(); ++i) {
      m((static_cast<u64>(ctx.fusedTileInputSamplers[i]) << 8u) |
        static_cast<u64>(ctx.fusedTileLogicalSlots[i]));
    }
  }
  k.stageSpecificHash = h;
  return k;
}

}  // namespace

Cache::Cache() : stageCache_(std::make_shared<StageShaderCacheImpl>()) {}
Cache::~Cache() { shutdown(); }

StageShaderCacheStats Cache::stageCacheStatsForTest() const noexcept {
  StageShaderCacheStats s{};
  if (stageCache_) {
    s.irHits = stageCache_->irHits.load(std::memory_order_relaxed);
    s.irMisses = stageCache_->irMisses.load(std::memory_order_relaxed);
    s.airHits = stageCache_->airHits.load(std::memory_order_relaxed);
    s.airMisses = stageCache_->airMisses.load(std::memory_order_relaxed);
  }
  return s;
}

void Cache::shutdown() noexcept {
  alive_->store(false, std::memory_order_release);
  if (!pipelineCompileQueueDestroyed.load(std::memory_order_acquire)) {
    pipelineCompileQueue().cancelPendingPrefetch();
  }
  std::unique_lock lock(prefetchWaitMutex_);
  prefetchWaitCv_.wait(lock,
                       [this] { return activePrefetches_ == 0u && activeAsyncBuilds_ == 0u; });
  if (stageCache_) {
    std::lock_guard stageLock(stageCache_->mutex);
    stageCache_->airCache.clear();
    stageCache_->irCache.clear();
  }
}

WMT::Reference<WMT::RenderPipelineState> Cache::findCachedDrawPipeline(
    const ShaderVariantKey& key) {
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

bool Cache::prefetchDrawPipeline(WMT::Reference<WMT::Device> device, const ShaderVariantKey& key,
                                 drawshader::ShaderSourceContext shaderSource,
                                 WMT::Reference<WMT::Archive>* archive) {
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
  WMT::Reference<WMT::Archive> archiveCopy =
      archive ? *archive : WMT::Reference<WMT::Archive>{};
  const bool allowPrewarmArchive = archive != nullptr;
  {
    std::lock_guard lock(prefetchWaitMutex_);
    ++activePrefetches_;
  }
  struct PrefetchScopeGuard {
    Cache* cache = nullptr;
    ~PrefetchScopeGuard() {
      if (!cache) return;
      {
        std::lock_guard lock(cache->prefetchWaitMutex_);
        if (cache->activePrefetches_ > 0u) {
          --cache->activePrefetches_;
        }
      }
      cache->prefetchWaitCv_.notify_all();
    }
  };
  auto guard = std::make_shared<PrefetchScopeGuard>(PrefetchScopeGuard{this});
  auto alive = alive_;
  return pipelineCompileQueue().trySubmitPrefetch(
      [this, alive = std::move(alive), guard = std::move(guard), device = std::move(device), key,
       shaderSource = std::move(shaderSource), archiveCopy = std::move(archiveCopy),
       allowPrewarmArchive]() mutable {
        (void)guard;
        if (!alive->load(std::memory_order_acquire)) {
          return;
        }
        auto resolvedArchive = resolveArchiveForWorker(WMT::Device{device.handle},
                                                       std::move(archiveCopy), allowPrewarmArchive);
        (void)getOrBuildDrawPipeline(std::move(device), key, std::move(shaderSource),
                                     allowPrewarmArchive ? &resolvedArchive : nullptr, nullptr);
      });
}

std::shared_future<WMT::Reference<WMT::RenderPipelineState>> Cache::getOrBuildDrawPipeline(
    WMT::Reference<WMT::Device> device, const ShaderVariantKey& key,
    drawshader::ShaderSourceContext shaderSource, WMT::Reference<WMT::Archive>* archive,
    const std::string* archivePath) {
  (void)archivePath;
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
      switch (static_cast<WMTPixelFormat>(fmt)) {
        case WMTPixelFormatBGRA8Unorm:
        case WMTPixelFormatBGRA8Unorm_sRGB:
        case WMTPixelFormatRGBA8Unorm:
        case WMTPixelFormatRGBA8Unorm_sRGB:
        case WMTPixelFormatB5G6R5Unorm:
        case WMTPixelFormatA1BGR5Unorm:
        case WMTPixelFormatABGR4Unorm:
        case WMTPixelFormatBGR5A1Unorm:
        case WMTPixelFormatR8Unorm:
        case WMTPixelFormatR8Unorm_sRGB:
        case WMTPixelFormatRG8Unorm:
        case WMTPixelFormatRG8Unorm_sRGB:
        case WMTPixelFormatR16Float:
        case WMTPixelFormatRG16Float:
        case WMTPixelFormatRGBA16Float:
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

  auto getOrBuildStageIr =
      [&](bool isVertex, const core::ShaderRef& shader) -> std::shared_ptr<const CachedStageIrEntry> {
    if (!shader.isBytecode()) return {};
    const StageIrCacheKey irKey = makeStageIrCacheKey(isVertex, shader, shaderSource);
    if (stageCache_) {
      std::lock_guard stageLock(stageCache_->mutex);
      if (auto it = stageCache_->irCache.find(irKey); it != stageCache_->irCache.end()) {
        stageCache_->irHits.fetch_add(1u, std::memory_order_relaxed);
        return it->second;
      }
    }
    if (stageCache_) {
      stageCache_->irMisses.fetch_add(1u, std::memory_order_relaxed);
    }
    auto dec = translator::detail_::translateD3DBytecodeToSpirv(shader, isVertex, shaderSource);
    auto irMod = ir::lowerD3dbcToSsaIr(dec);
    if (!ir::verifyIr(irMod)) {
      return {};
    }
    ir::optimizeSsaIr(irMod);
    auto entry = std::make_shared<CachedStageIrEntry>();
    entry->decoded = std::move(dec);
    entry->optimizedIr = std::move(irMod);
    if (stageCache_) {
      std::lock_guard stageLock(stageCache_->mutex);
      if (stageCache_->irCache.size() >= StageShaderCacheImpl::kMaxIrEntries) {
        stageCache_->irCache.clear();
      }
      stageCache_->irCache.emplace(irKey, entry);
    }
    return entry;
  };

  std::shared_ptr<const CachedStageIrEntry> cachedVsIrEntry;
  std::shared_ptr<const CachedStageIrEntry> cachedFsIrEntry;

  auto getOrBuildStageAir = [&](bool isVertex, const core::ShaderRef& shader,
                                std::shared_ptr<const CachedStageIrEntry>& outIrEntry)
      -> std::optional<CachedStageAirEntry> {
    if (!shader.isBytecode()) return std::nullopt;
    const StageAirCacheKey airKey = makeStageAirCacheKey(isVertex, shader, key, shaderSource);
    if (stageCache_) {
      std::lock_guard stageLock(stageCache_->mutex);
      if (auto it = stageCache_->airCache.find(airKey); it != stageCache_->airCache.end()) {
        stageCache_->airHits.fetch_add(1u, std::memory_order_relaxed);
        return it->second;
      }
    }
    if (stageCache_) {
      stageCache_->airMisses.fetch_add(1u, std::memory_order_relaxed);
    }
    outIrEntry = getOrBuildStageIr(isVertex, shader);
    if (!outIrEntry) return std::nullopt;
    auto irCopy = outIrEntry->optimizedIr;
    auto airShaderSource = shaderSource;
    airShaderSource.useFunctionConstants = false;
    ir::lowerRuntimeAbi(irCopy, &outIrEntry->decoded, airShaderSource);
    auto stageAir = air::emitSsaIrToMetallib(irCopy, {.abiMode = air::AirAbiMode::RuntimeDirect});
    if (!stageAir) return std::nullopt;
    auto lib = getOrLoadAirLibrary(*this, device, stageAir->hash, stageAir->metallibBytes);
    if (!lib) return std::nullopt;
    CachedStageAirEntry result{
        .airHash = stageAir->hash,
        .metallibBytes = stageAir->metallibBytes.size(),
        .library = std::move(lib),
    };
    if (stageCache_) {
      std::lock_guard stageLock(stageCache_->mutex);
      if (stageCache_->airCache.size() >= StageShaderCacheImpl::kMaxAirEntries) {
        stageCache_->airCache.clear();
      }
      stageCache_->airCache.emplace(airKey, result);
    }
    return result;
  };

  auto buildMslArtifact = [&]() -> std::optional<CompiledDrawShaderArtifact> {
    // MSL backend (primary or fallback reusing cached optimized SSA IR).
    const bool dumpDirSet = std::getenv("DXMT_DUMP_SHADER_DIR") != nullptr;
    if (!dumpDirSet && shaderSource.vertexShader.isBytecode() &&
        (shaderSource.fragmentlessDepthOnly || shaderSource.pixelShader.isBytecode())) {
      if (!cachedVsIrEntry) {
        cachedVsIrEntry = getOrBuildStageIr(true, shaderSource.vertexShader);
      }
      if (!shaderSource.fragmentlessDepthOnly && !cachedFsIrEntry) {
        cachedFsIrEntry = getOrBuildStageIr(false, shaderSource.pixelShader);
      }
      if (cachedVsIrEntry && !cachedVsIrEntry->decoded.instructions.empty() &&
          (shaderSource.fragmentlessDepthOnly ||
           (cachedFsIrEntry && !cachedFsIrEntry->decoded.instructions.empty()))) {
        if (auto vertex = translator::emitTranslatedMslFromOptimizedIr(
                ir::IrModule{cachedVsIrEntry->optimizedIr}, cachedVsIrEntry->decoded,
                /*vertex=*/true, shaderSource)) {
          const u64 vertexHash = shaders::makeHash(*vertex);
          if (shaderSource.fragmentlessDepthOnly) {
            return CompiledDrawShaderArtifact{MslShaderPair{
                .vertexSource = std::move(*vertex),
                .fragmentSource = {},
                .vertexHash = vertexHash,
                .fragmentHash = 0u,
                .fragmentlessDepthOnly = true,
            }};
          }
          if (auto fragment = translator::emitTranslatedMslFromOptimizedIr(
                  ir::IrModule{cachedFsIrEntry->optimizedIr}, cachedFsIrEntry->decoded,
                  /*vertex=*/false, shaderSource)) {
            const u64 fragmentHash = shaders::makeHash(*fragment);
            return CompiledDrawShaderArtifact{MslShaderPair{
                .vertexSource = std::move(*vertex),
                .fragmentSource = std::move(*fragment),
                .vertexHash = vertexHash,
                .fragmentHash = fragmentHash,
                .fragmentlessDepthOnly = false,
            }};
          }
        }
      }
    }
    auto fallbackSources = detail::makeContainedDrawShaderSources(shaderSource, key.hash);
    if (!fallbackSources) {
      return std::nullopt;
    }
    return CompiledDrawShaderArtifact{MslShaderPair{
        .vertexSource = std::move(fallbackSources->vertex),
        .fragmentSource = std::move(fallbackSources->fragment),
        .vertexHash = fallbackSources->vertexHash,
        .fragmentHash = fallbackSources->fragmentHash,
        .fragmentlessDepthOnly = shaderSource.fragmentlessDepthOnly,
    }};
  };

  ShaderVariantKey sourceKey = key;
  sourceKey.airBackend = false;
  const ShaderBackendKind preferredBackend =
      shaders::useAirShaderBackend() ? ShaderBackendKind::DirectAir : ShaderBackendKind::Msl;

  std::optional<CompiledDrawShaderArtifact> artifact;
  WMT::Reference<WMT::Library> preloadedAirVsLib{};
  WMT::Reference<WMT::Library> preloadedAirFsLib{};
  if (preferredBackend == ShaderBackendKind::DirectAir &&
      shaderSource.vertexShader.isBytecode() &&
      (key.fragmentlessDepthOnly || shaderSource.pixelShader.isBytecode())) {
    auto vsAir = getOrBuildStageAir(true, shaderSource.vertexShader, cachedVsIrEntry);
    if (vsAir) {
      if (key.fragmentlessDepthOnly) {
        preloadedAirVsLib = std::move(vsAir->library);
        sourceKey.airBackend = true;
        sourceKey.vertexSourceHash = vsAir->airHash;
        sourceKey.fragmentSourceHash = 0u;
        if (diagnose) {
          perf::recordPsoCacheSourceGeneration(/*success=*/true, vsAir->metallibBytes);
        }
      } else {
        auto fsAir = getOrBuildStageAir(false, shaderSource.pixelShader, cachedFsIrEntry);
        if (fsAir) {
          preloadedAirVsLib = std::move(vsAir->library);
          preloadedAirFsLib = std::move(fsAir->library);
          sourceKey.airBackend = true;
          sourceKey.vertexSourceHash = vsAir->airHash;
          sourceKey.fragmentSourceHash = fsAir->airHash;
          if (diagnose) {
            perf::recordPsoCacheSourceGeneration(/*success=*/true,
                                                 vsAir->metallibBytes + fsAir->metallibBytes);
          }
        }
      }
    }
  }
  if (!sourceKey.airBackend) {
    artifact = buildMslArtifact();
  }

  if (!sourceKey.airBackend) {
    const auto* mslPair = artifact ? std::get_if<MslShaderPair>(&*artifact) : nullptr;
    if (diagnose) {
      perf::recordPsoCacheSourceGeneration(/*success=*/mslPair != nullptr,
                                           mslPair ? mslPair->totalBytes() : 0u);
    }
    if (!mslPair) {
      perf::countPipelineBuildFailDraw();
      return makeReadyPipelineFuture();
    }
    sourceKey.vertexSourceHash = mslPair->vertexHash;
    sourceKey.fragmentSourceHash = mslPair->fragmentHash;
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
    std::shared_future<WMT::Reference<WMT::Library>> vertexLibrary;
    std::shared_future<WMT::Reference<WMT::Library>> fragmentLibrary;
    if (sourceKey.airBackend) {
      vertexLibrary = makeReadyLibraryFuture(std::move(preloadedAirVsLib));
      if (!sourceKey.fragmentlessDepthOnly) {
        fragmentLibrary = makeReadyLibraryFuture(std::move(preloadedAirFsLib));
      }
    } else {
      const auto& mslPair = std::get<MslShaderPair>(*artifact);
      vertexLibrary =
          getOrSubmitSourceLibraryLocked(*this, device, mslPair.vertexHash, mslPair.vertexSource);
      if (!sourceKey.fragmentlessDepthOnly) {
        fragmentLibrary = getOrSubmitSourceLibraryLocked(*this, device, mslPair.fragmentHash,
                                                         mslPair.fragmentSource);
      }
    }
    perf::countPipelineCacheMiss(perf::PipelineKind::Draw);
    const bool useAsyncDirect =
        !synchronousPsoCompileEnabled() && metal_async::useDirectAsyncMetalCompile();
    WMT::Reference<WMT::Archive> archiveSnapshot =
        (archive && *archive) ? *archive : WMT::Reference<WMT::Archive>{};
    const bool allowPrewarmArchive = archive != nullptr;
    std::shared_future<WMT::Reference<WMT::RenderPipelineState>> shared;
    const std::optional<shaders::VertexDescriptorSpec> vdOpt =
        (shaderSource.useStageInVertexFetch && shaderSource.vertexDescriptor.attributeCount > 0u)
            ? std::optional<shaders::VertexDescriptorSpec>{shaderSource.vertexDescriptor}
            : std::nullopt;
    auto makeDrawStages = [](const ShaderVariantKey& sk, WMT::Reference<WMT::Library> vsLib,
                             WMT::Reference<WMT::Library> fsLib) {
      metal_async::Metal4RenderStageFunctions stages{};
      stages.vertexLibrary = std::move(vsLib);
      stages.colorAttachmentMappingInherited = sk.usesColorAttachmentMapping;
      if (!sk.fragmentlessDepthOnly) {
        stages.fragmentLibrary = std::move(fsLib);
        if (!sk.airBackend) {
          stages.fragmentConstants.active = true;
          stages.fragmentConstants.alphaTestFunc =
              sk.alphaTestFunc != 0u ? static_cast<std::uint32_t>(sk.alphaTestFunc)
                                     : (sk.alphaTestActive ? 8u : 0u);
          stages.fragmentConstants.fogConfig = sk.fogConfig != 0u
                                                   ? static_cast<std::uint32_t>(sk.fogConfig)
                                                   : (sk.fogActive ? 5u : 0u);
        }
      }
      return stages;
    };
    auto buildDrawPso = [device, sourceKey, vertexLibrary, fragmentLibrary, archiveSnapshot,
                         allowPrewarmArchive, vdOpt, makeDrawStages]() mutable
        -> WMT::Reference<WMT::RenderPipelineState> {
      auto vsLib = vertexLibrary.get();
      WMT::Reference<WMT::Library> fsLib{};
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
          WMT::Device{device.handle}, std::move(archiveSnapshot), allowPrewarmArchive);
      WMTRenderPipelineInfo info{};
      fillDrawRenderPipelineInfo(info, sourceKey, NULL_OBJECT_HANDLE, NULL_OBJECT_HANDLE);
      auto stages = makeDrawStages(sourceKey, std::move(vsLib), std::move(fsLib));
      perf::countPipelineBuild(perf::PipelineKind::Draw);
      traceDrawPipelineBuild("before-render-pso", sourceKey,
                             sourceKey.vertexSourceHash ^ (sourceKey.fragmentSourceHash << 1u));
      WMT::Archive archiveRef =
          resolvedArchive ? WMT::Archive{resolvedArchive.handle} : WMT::Archive{};
      bool archiveHit = false;
      auto pso = compileRenderPipelineWithArchiveLookup(device, stages, info, archiveRef,
                                                        archiveHit, vdOpt ? &*vdOpt : nullptr);
      if (!archiveHit) {
        perf::countColdCompileAfterWarm();
        if (pso) {
          archive_prewarm::noteArchiveEntryCompiled();
        }
      }
      traceDrawPipelineBuild(pso ? "after-render-pso-ok" : "after-render-pso-fail", sourceKey,
                             sourceKey.vertexSourceHash ^ (sourceKey.fragmentSourceHash << 1u));
      if (!pso) {
        countPipelineBuildFailure(PipelineBuildFailureStage::Pso);
        logPipelineBuildFailureOnce(
            "render-pso", sourceKey,
            sourceKey.vertexSourceHash ^ (sourceKey.fragmentSourceHash << 1u));
      } else {
        @autoreleasepool {
          metal_direct::setPipelineLabelDirect(
              pso, [NSString stringWithFormat:@"pso_draw_h0x%llx_vso0x%03x_msaa%u_color0fmt%u",
                                              static_cast<unsigned long long>(sourceKey.hash),
                                              static_cast<unsigned>(sourceKey.vsOutLayoutKey),
                                              static_cast<unsigned>(
                                                  std::max(1u, sourceKey.sampleCount)),
                                              static_cast<unsigned>(sourceKey.colorFormats[0])]);
        }
      }
      return pso;
    };
    if (useAsyncDirect) {
      {
        std::lock_guard asyncLock(prefetchWaitMutex_);
        ++activeAsyncBuilds_;
      }
      struct AsyncBuildSlot {
        Cache* owner = nullptr;
        ~AsyncBuildSlot() {
          if (!owner) return;
          std::lock_guard asyncLock(owner->prefetchWaitMutex_);
          if (owner->activeAsyncBuilds_ > 0u) --owner->activeAsyncBuilds_;
          if (owner->activeAsyncBuilds_ == 0u) owner->prefetchWaitCv_.notify_all();
        }
      };
      auto asyncSlot = std::make_shared<AsyncBuildSlot>(AsyncBuildSlot{this});
      auto promise = std::make_shared<std::promise<WMT::Reference<WMT::RenderPipelineState>>>();
      shared = promise->get_future().share();
      pipelineCompileQueue().submitDetached(
          [buildDrawPso = std::move(buildDrawPso), asyncSlot = std::move(asyncSlot),
           promise = std::move(promise)]() mutable {
            promise->set_value(buildDrawPso());
          });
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

std::shared_future<WMT::Reference<WMT::RenderPipelineState>> buildPresentPipeline(
    WMT::Reference<WMT::Device> device, bool opaqueAlpha,
    WMT::Reference<WMT::Archive>* archive, const std::string* archivePath) {
  (void)archivePath;
  WMT::Reference<WMT::Archive> archiveSnapshot =
      (archive && *archive) ? *archive : WMT::Reference<WMT::Archive>{};
  const bool archiveEnabled = archive != nullptr;
  return submitPipelineBuild(
      [device, opaqueAlpha, archiveSnapshot = std::move(archiveSnapshot), archiveEnabled]() mutable {
    auto vsLib = shaders::makeLibrary(
        device, shaders::makeTexturedVertexSource(shaders::makeHash("present")));
    auto fsLib = shaders::makeLibrary(
        device, shaders::makeTexturedFragmentSource(
                    shaders::makeHash(opaqueAlpha ? "present-opaque" : "present"), opaqueAlpha));
    if (!vsLib || !fsLib) return WMT::Reference<WMT::RenderPipelineState>{};
    WMTRenderPipelineInfo info{};
    info.max_tessellation_factor = 1;
    info.raster_sample_count = 1;
    info.colors[0].pixel_format = WMTPixelFormatBGRA8Unorm;
    info.colors[0].write_mask = WMTColorWriteMaskAll;
    info.rasterization_enabled = true;
    auto resolvedArchive = resolveArchiveForWorker(
        WMT::Device{device.handle}, std::move(archiveSnapshot), archiveEnabled);
    WMT::Archive archiveRef =
        resolvedArchive ? WMT::Archive{resolvedArchive.handle} : WMT::Archive{};
    metal_async::Metal4RenderStageFunctions stages{};
    stages.vertexLibrary = std::move(vsLib);
    stages.fragmentLibrary = std::move(fsLib);
    perf::countPipelineBuild(perf::PipelineKind::Present);
    bool archiveHit = false;
    auto pso = compileRenderPipelineWithArchiveLookup(device, stages, info, archiveRef, archiveHit);
    if (pso && !archiveHit) {
      archive_prewarm::noteArchiveEntryCompiled();
    }
    if (pso) {
      @autoreleasepool {
        metal_direct::setPipelineLabelDirect(
            pso, [NSString stringWithFormat:@"pso_present_%s", opaqueAlpha ? "opaque" : "alpha"]);
      }
    }
    return pso;
  });
}

std::shared_future<WMT::Reference<WMT::RenderPipelineState>> buildGammaApplyPresentPipeline(
    WMT::Reference<WMT::Device> device, bool opaqueAlpha,
    WMT::Reference<WMT::Archive>* archive, const std::string* archivePath) {
  (void)archivePath;
  WMT::Reference<WMT::Archive> archiveSnapshot =
      (archive && *archive) ? *archive : WMT::Reference<WMT::Archive>{};
  const bool archiveEnabled = archive != nullptr;
  return submitPipelineBuild(
      [device, opaqueAlpha, archiveSnapshot = std::move(archiveSnapshot), archiveEnabled]() mutable {
    auto vsLib = shaders::makeLibrary(
        device, shaders::makeTexturedVertexSource(shaders::makeHash("present-gamma")));
    auto fsLib = shaders::makeLibrary(
        device, shaders::makeGammaApplyFragmentSource(
                    shaders::makeHash(opaqueAlpha ? "present-gamma-opaque" : "present-gamma"),
                    opaqueAlpha));
    if (!vsLib || !fsLib) return WMT::Reference<WMT::RenderPipelineState>{};
    WMTRenderPipelineInfo info{};
    info.max_tessellation_factor = 1;
    info.raster_sample_count = 1;
    info.colors[0].pixel_format = WMTPixelFormatBGRA8Unorm;
    info.colors[0].write_mask = WMTColorWriteMaskAll;
    info.rasterization_enabled = true;
    auto resolvedArchive = resolveArchiveForWorker(
        WMT::Device{device.handle}, std::move(archiveSnapshot), archiveEnabled);
    WMT::Archive archiveRef =
        resolvedArchive ? WMT::Archive{resolvedArchive.handle} : WMT::Archive{};
    metal_async::Metal4RenderStageFunctions stages{};
    stages.vertexLibrary = std::move(vsLib);
    stages.fragmentLibrary = std::move(fsLib);
    perf::countPipelineBuild(perf::PipelineKind::Present);
    bool archiveHit = false;
    auto pso = compileRenderPipelineWithArchiveLookup(device, stages, info, archiveRef, archiveHit);
    if (pso && !archiveHit) {
      archive_prewarm::noteArchiveEntryCompiled();
    }
    if (pso) {
      @autoreleasepool {
        metal_direct::setPipelineLabelDirect(
            pso,
            [NSString stringWithFormat:@"pso_present_gamma_%s", opaqueAlpha ? "opaque" : "alpha"]);
      }
    }
    return pso;
  });
}

ShaderVariantKey makeShaderVariantKey(core::FlatDrawStateView state,
                                      std::span<const u32> colorFormats,
                                      std::span<const BlendAttachmentKey> blendAttachments,
                                      u32 depthFormat, u32 stencilFormat,
                                      std::optional<bool> forceTextureWhiteOverride) {
  const auto& hot = *state.hot;
  const auto& shader = state.shaderContext();
  const auto& vertexDecl = shader.vertexDecl;
  const auto& vertexShader = shader.vertexShader;
  const auto& pixelShader = shader.pixelShader;
  ShaderVariantKey key{};
  key.emitterVersion = kShaderEmitterVersion;
  key.sourceLayoutVersion = kShaderSourceLayoutVersion;
  key.debugEnvSchemaVersion = kShaderDebugEnvSchemaVersion;
  key.debugEnvKey = currentShaderSourceDebugEnvKey(forceTextureWhiteOverride);
  const auto layout = vertexShader.isFfpVertex()
                          ? ffp::decodeFixedFunctionVertexLayout(vertexDecl)
                          : std::optional<ffp::FixedFunctionVertexLayout>{};
  const u64 layoutHash = layout ? layout->hash : ffp::hashVertexDeclaration(vertexDecl);
  const u64 pixelBackendIdentity = detail::makeBackendShaderIdentityHash(pixelShader);
  if (perf::psoCacheDiagnosticsEnabled()) {
    constexpr u64 kDiagnosticFnvOffset = 1469598103934665603ull;
    constexpr u64 kDiagnosticFnvPrime = 1099511628211ull;
    const auto mixDiagnosticAxis = [](u64 hash, u64 value) noexcept {
      hash ^= value;
      return hash * kDiagnosticFnvPrime;
    };
    u64 vertexElementLayoutHash =
        mixDiagnosticAxis(kDiagnosticFnvOffset, vertexDecl.elements.size());
    for (const auto& element : vertexDecl.elements) {
      vertexElementLayoutHash = mixDiagnosticAxis(vertexElementLayoutHash, element.stream);
      vertexElementLayoutHash = mixDiagnosticAxis(vertexElementLayoutHash, element.offset);
      vertexElementLayoutHash = mixDiagnosticAxis(vertexElementLayoutHash, element.type);
      vertexElementLayoutHash = mixDiagnosticAxis(vertexElementLayoutHash, element.method);
      vertexElementLayoutHash = mixDiagnosticAxis(vertexElementLayoutHash, element.usage);
      vertexElementLayoutHash = mixDiagnosticAxis(vertexElementLayoutHash, element.usageIndex);
    }
    u64 extraStreamOffsetsHash = kDiagnosticFnvOffset;
    u64 extraStreamStridesHash = kDiagnosticFnvOffset;
    for (std::size_t stream = 1; stream < vertexDecl.streams.size(); ++stream) {
      extraStreamOffsetsHash =
          mixDiagnosticAxis(extraStreamOffsetsHash, vertexDecl.streams[stream].offset);
      extraStreamStridesHash =
          mixDiagnosticAxis(extraStreamStridesHash, vertexDecl.streams[stream].stride);
    }
    diagnostics::observePsoBackendIdentityAxes(diagnostics::PsoBackendIdentityAxes{
        .vertexShaderIdentityHash = vertexShader.hash,
        .pixelShaderIdentityHash = pixelBackendIdentity,
        .clipPlaneMask = hot.clipPlaneMask,
        .vertexLayoutHash = layoutHash,
        .vertexElementLayoutHash = vertexElementLayoutHash,
        .stream0Offset = vertexDecl.streams[0].offset,
        .extraStreamOffsetsHash = extraStreamOffsetsHash,
        .stream0Stride = vertexDecl.streams[0].stride,
        .extraStreamStridesHash = extraStreamStridesHash,
        .fvf = vertexDecl.fvf,
        .depthFormat = depthFormat,
        .stencilFormat = stencilFormat,
    });
  }
  key.hash = vertexShader.hash ^ (pixelBackendIdentity << 1) ^ hot.clipPlaneMask ^ depthFormat ^
             (stencilFormat << 1) ^ (layoutHash << 1) ^ vertexDecl.fvf;
  key.textureMask = drawshader::activeFragmentTextureMaskForShader(pixelShader, hot.textureMask);
  key.textured = key.textureMask != 0;
  // Sampler filtering is a sampler-state property, not a draw PSO property.
  // The stretch path has its own key and retains its linear bit; general draw
  // PSOs must not fan out for min/mag filter changes.
  key.linear = false;
  key.clipPlanes = hot.clipPlaneMask != 0;
  // Compile-time fragment fog and alpha-test tail gates. Read the same
  // single-source predicates as makeShaderSourceContext and state uploads
  // (dxmt9_draw_state), so emitted MSL, PSO keys, and uploaded constants
  // stay in lockstep. Alpha-test compare-func toggles reuse the alpha-active PSO.
  key.fogActive = state::fragmentFogCouldApply(hot.renderStates);
  key.alphaTestFunc = state::resolveFragmentAlphaTestMode(hot.renderStates);
  key.alphaTestActive = key.alphaTestFunc != 0u;
  key.fogConfig = state::resolveFragmentFogConfig(hot.renderStates);
  // R-FORMAT-13: alpha-to-coverage is driven by the cross-vendor render-state
  // hack on D3DRS_ADAPTIVETESS_Y. Writing the ATOC FOURCC (or the ATI A2M1
  // alias) enables it; 0, the A2M0 alias, or any other value leaves it
  // disabled and reverts the render state to its ordinary meaning. The bit is
  // mixed into ShaderVariantKeyHash, so enabled vs disabled draws hit distinct
  // PSO cache slots, and the backend stamps Metal alphaToCoverageEnabled from
  // it (the getOrBuildDrawPipeline build site sets info.alpha_to_coverage_enabled).
  const u32 adaptiveTessY = core::flatStateOr(hot.renderStates, core::RS_ADAPTIVETESS_Y, 0u);
  key.alphaToCoverage = adaptiveTessY == core::kFourCcAtoc || adaptiveTessY == core::kFourCcA2M1;
  // gap_d3d9 B.3: PSO-variant gate for D3DSAMP_MIPMAPLODBIAS. Set from the
  // single predicate so bias-on and bias-off draws hash to distinct PSOs and
  // the slot-4 SamplerLodBias param + bias() sampling are emitted only when a
  // sampler actually carries a non-zero LOD bias. The same predicate gates the
  // encoder's slot-4 bind, keeping declaration and binding in lockstep.
  key.samplerLodBias = state::anySamplerLodBiasNonzero(state);
  key.sampleCount = std::max(1u, hot.colorAttachments[0].sampleCount);
  {
    const u32 msMask = core::flatStateOr(hot.renderStates, core::RS_MULTISAMPLE_MASK, 0xffffffffu);
    const u32 allBits = key.sampleCount >= 32u ? 0xffffffffu : ((1u << key.sampleCount) - 1u);
    key.multisampleMaskActive = key.sampleCount > 1u && ((msMask & allBits) != allBits);
  }
  for (std::size_t i = 0; i < core::kMaxTextureStages; ++i) {
    key.textureTypes[i] = core::flatStateOr(hot.textureStageStates[i], core::TSS_TEXTURE_TYPE,
                                            static_cast<u32>(core::TextureType::TwoD));
  }
  for (std::size_t i = 0; i < core::kMaxRenderTargets; ++i) {
    key.colorFormats[i] = i < colorFormats.size() ? colorFormats[i] : 0u;
    if (i < blendAttachments.size()) {
      // Keep backend descriptor identity canonical at the final key boundary,
      // so callers that assemble a key directly cannot accidentally re-open
      // inactive blend or unattached-RT fanout.
      key.blend[i] = detail::canonicalizeBlendAttachmentKey(blendAttachments[i]);
    }
  }
  key.depthFormat = depthFormat;
  key.stencilFormat = stencilFormat;
  key.airBackend = shaders::useAirShaderBackend();
  return key;
}

ShaderVariantKey makeDirectShaderVariantKey(const DirectShaderVariantKeyInput& input) {
  const auto stateOr = [&](u32 key, u32 fallback) noexcept -> u32 {
    return key < input.renderStates.size() ? input.renderStates[key] : fallback;
  };
  ShaderVariantKey key{};
  key.emitterVersion = kShaderEmitterVersion;
  key.sourceLayoutVersion = kShaderSourceLayoutVersion;
  key.debugEnvSchemaVersion = kShaderDebugEnvSchemaVersion;
  key.debugEnvKey = currentShaderSourceDebugEnvKey(input.forceTextureWhiteOverride);
  const u64 pixelBackendIdentity =
      detail::makeBackendShaderIdentityHash(input.pixelShader);
  key.hash = input.vertexShader.hash ^ (pixelBackendIdentity << 1) ^ input.clipPlaneMask ^
             input.depthFormat ^ (input.stencilFormat << 1) ^ (input.declLayoutHash << 1) ^
             input.fvf;
  const u32 maskedNonNullTex = input.nonNullTextureMask & input.psUsedSamplerMask;
  key.textureMask =
      drawshader::activeFragmentTextureMaskForShader(input.pixelShader, maskedNonNullTex);
  key.textured = key.textureMask != 0;
  key.linear = false;
  key.clipPlanes = input.clipPlaneMask != 0;
  key.fogActive = state::fragmentFogCouldApply(input.renderStates);
  key.alphaTestFunc = state::resolveFragmentAlphaTestMode(input.renderStates);
  key.alphaTestActive = key.alphaTestFunc != 0u;
  key.fogConfig = state::resolveFragmentFogConfig(input.renderStates);
  const u32 adaptiveTessY = stateOr(core::RS_ADAPTIVETESS_Y, 0u);
  key.alphaToCoverage = adaptiveTessY == core::kFourCcAtoc || adaptiveTessY == core::kFourCcA2M1;
  bool lodBiasNonzero = false;
  {
    const auto probePs = debug::probeForceSamplerMipNonePixelShaderHash();
    const auto probeStage = debug::probeForceSamplerMipNoneStage();
    const auto probeBias = debug::probeForceSamplerLodBias();
    if (probePs.has_value() && probeStage.has_value() && probeBias.has_value() &&
        *probeStage < core::kMaxTextureStages && *probeBias != 0 &&
        input.pixelShader.hash == *probePs) {
      lodBiasNonzero = true;
    } else if (input.samplerStates) {
      for (u32 stage = 0; stage < core::kMaxTextureStages; ++stage) {
        if ((input.psUsedSamplerMask & (1u << stage)) == 0u) {
          continue;
        }
        const u32 rawBias = (*input.samplerStates)[stage][core::SAMP_MIPMAP_LOD_BIAS];
        if (rawBias == core::kFourCcGet4 || rawBias == core::kFourCcGet1) {
          continue;
        }
        if (std::bit_cast<float>(rawBias) != 0.0f) {
          lodBiasNonzero = true;
          break;
        }
      }
    }
  }
  key.samplerLodBias = lodBiasNonzero;
  key.airBackend = shaders::useAirShaderBackend();
  key.useStageInVertexFetch = input.useStageInVertexFetch;
  key.vertexDescriptorHash = input.vertexDescriptorHash;
  key.sampleCount = std::max(1u, input.sampleCount);
  {
    const u32 msMask = stateOr(core::RS_MULTISAMPLE_MASK, 0xffffffffu);
    const u32 allBits = key.sampleCount >= 32u ? 0xffffffffu : ((1u << key.sampleCount) - 1u);
    key.multisampleMaskActive = key.sampleCount > 1u && ((msMask & allBits) != allBits);
  }
  for (std::size_t i = 0; i < core::kMaxTextureStages; ++i) {
    if (input.psUsesTextureTypes && input.boundTexShapes &&
        (input.psUsedSamplerMask & (1u << i)) != 0u) {
      const std::uint8_t shape = (*input.boundTexShapes)[i];
      key.textureTypes[i] =
          (shape & 1u) != 0u ? static_cast<u32>(static_cast<core::TextureType>((shape >> 1) & 0x7u))
                             : static_cast<u32>(core::TextureType::TwoD);
    } else {
      key.textureTypes[i] = static_cast<u32>(core::TextureType::TwoD);
    }
  }
  auto blendAttachments = detail::makeBlendAttachmentKeysFromRaw(input.renderStates);
  for (std::size_t i = 0; i < core::kMaxRenderTargets; ++i) {
    const u32 fmt = i < input.colorFormats.size() ? input.colorFormats[i] : 0u;
    key.colorFormats[i] = fmt;
    blendAttachments[i].pixelFormat = fmt;
    key.blend[i] = detail::canonicalizeBlendAttachmentKey(blendAttachments[i]);
  }
  key.depthFormat = input.depthFormat;
  key.stencilFormat = input.stencilFormat;
  return key;
}

namespace {

bool probeDisableDepthWriteIsScoped() {
  return debug::probeDisableDepthWriteRow().enabled ||
         debug::probeDisableDepthWriteRows().enabled ||
         debug::probeDisableDepthWriteClassFilter() != debug::IndexedTriangleClassFilter::Any ||
         debug::probeDisableDepthWriteClassFilters().count != 0;
}

bool probeDepthFuncAlwaysIsScoped() {
  return debug::probeDepthFuncAlwaysRow().enabled || debug::probeDepthFuncAlwaysRows().enabled ||
         debug::probeDepthFuncAlwaysClassFilter() != debug::IndexedTriangleClassFilter::Any ||
         debug::probeDepthFuncAlwaysClassFilters().count != 0;
}

}  // namespace

DepthStencilKey makeDepthStencilKey(core::FlatDrawStateView state) {
  const auto& rs = state.hot->renderStates;
  DepthStencilKey key;
  if (debug::forceVisibleDraw()) {
    return key;
  }
  key.depthEnable = core::flatStateOr(rs, core::RS_Z_ENABLE, 0u) != 0;
  const bool globalDisableDepthWrite =
      debug::probeDisableDepthWrite() && !probeDisableDepthWriteIsScoped();
  const bool globalDepthFuncAlways =
      debug::probeDepthFuncAlways() && !probeDepthFuncAlwaysIsScoped();
  key.depthWrite = key.depthEnable && !globalDisableDepthWrite &&
                   core::flatStateOr(rs, core::RS_Z_WRITE_ENABLE, 0u) != 0;
  key.depthFunc =
      key.depthEnable && !globalDepthFuncAlways
          ? core::flatStateOr(rs, core::RS_Z_FUNC, static_cast<u32>(core::CompareFunc::Always))
          : static_cast<u32>(core::CompareFunc::Always);
  key.front.enabled = core::flatStateOr(rs, core::RS_STENCIL_ENABLE, 0u) != 0;
  key.front.compareFunction =
      core::flatStateOr(rs, core::RS_STENCIL_FUNC, static_cast<u32>(core::CompareFunc::Always));
  key.front.failureOperation =
      core::flatStateOr(rs, core::RS_STENCIL_FAIL, static_cast<u32>(core::StencilOp::Keep));
  key.front.depthFailureOperation =
      core::flatStateOr(rs, core::RS_STENCIL_ZFAIL, static_cast<u32>(core::StencilOp::Keep));
  key.front.passOperation =
      core::flatStateOr(rs, core::RS_STENCIL_PASS, static_cast<u32>(core::StencilOp::Keep));
  key.front.readMask = core::flatStateOr(rs, core::RS_STENCIL_MASK, 0xffu);
  key.front.writeMask = core::flatStateOr(rs, core::RS_STENCIL_WRITEMASK, 0xffu);
  const bool twoSided = core::flatStateOr(rs, core::RS_TWO_SIDED_STENCIL_MODE, 0u) != 0;
  if (twoSided) {
    key.back.compareFunction =
        core::flatStateOr(rs, core::RS_STENCIL_CCW_FUNC, key.front.compareFunction);
    key.back.failureOperation =
        core::flatStateOr(rs, core::RS_STENCIL_CCW_FAIL, key.front.failureOperation);
    key.back.depthFailureOperation =
        core::flatStateOr(rs, core::RS_STENCIL_CCW_ZFAIL, key.front.depthFailureOperation);
    key.back.passOperation = core::flatStateOr(rs, core::RS_STENCIL_CCW_PASS, key.front.passOperation);
  } else {
    key.back.compareFunction = key.front.compareFunction;
    key.back.failureOperation = key.front.failureOperation;
    key.back.depthFailureOperation = key.front.depthFailureOperation;
    key.back.passOperation = key.front.passOperation;
  }
  key.back.readMask = key.front.readMask;
  key.back.writeMask = key.front.writeMask;
  key.back.enabled = key.front.enabled;
  return key;
}

}  // namespace dxmt9::pipeline
