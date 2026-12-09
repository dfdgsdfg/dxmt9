#include "dxmt9_pipeline_cache.hpp"
#include "dxmt9/assert.hpp"
#include "dxmt9_archive_prewarm.hpp"
#include "dxmt9_async_pso_prefetch.hpp"
#include "dxmt9_debug_trace.hpp"
#include "dxmt9_draw_shader.hpp"
#include "dxmt9_draw_state.hpp"
#include "dxmt9_ffp_shaders.hpp"
#include "dxmt9_format_convert.hpp"
#include "dxmt9_metal_async_compile.hpp"
#include "dxmt9_metal_direct.hpp"
#include "dxmt9_metal_labels.hpp"
#include "../winemetal/unix/winemetal_sampling_lineage.hpp"
#include "dxmt9_perf_counters.hpp"
#include "dxmt9_pso_cache_diagnostics.hpp"
#include "dxmt9_resource_pool.hpp"
#include "dxmt9_shader_sources.hpp"
#include "util/log/log.hpp"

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

namespace dxmt9::encoders {
WMTSamplerInfo makeSamplerInfo(const core::FlatStateSet<core::kMaxSamplerStates>& states,
                               float lodMinClamp);
}

namespace dxmt9::pipeline {

namespace {
constexpr u64 kFnvOffset = 1469598103934665603ull;
constexpr u64 kFnvPrime = 1099511628211ull;
constexpr u64 kFillPipelineKeyTag = 0x66696c6c5f70736full; // "fill_pso"

inline u64 mix(u64 hash, u64 value) {
  hash ^= value;
  hash *= kFnvPrime;
  return hash;
}

diagnostics::PsoCacheKeyAxes makePsoCacheKeyAxes(
    const ShaderVariantKey& key) noexcept {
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
  sourceTupleHash = mix(sourceTupleHash, key.tileSourceHash);

  u64 blendShapeHash = kFnvOffset;
  for (const auto& blend : key.blend) {
    blendShapeHash = mix(
        blendShapeHash,
        static_cast<u64>(BlendAttachmentKeyHash{}(blend)));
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
  modeBits = mix(modeBits, static_cast<u64>(key.alphaToCoverage));
  modeBits = mix(modeBits, static_cast<u64>(key.tileFfpMode));
  modeBits = mix(modeBits, static_cast<u64>(key.tileFfpBaseColor));
  modeBits = mix(modeBits, static_cast<u64>(key.argbufHybridMode));
  modeBits = mix(modeBits, static_cast<u64>(key.argbufDirectCbufMode));
  modeBits = mix(modeBits, static_cast<u64>(key.argbufResourceArray));
  modeBits = mix(modeBits, static_cast<u64>(key.samplerLodBias));
  modeBits = mix(modeBits, static_cast<u64>(key.fragmentlessDepthOnly));

  return diagnostics::PsoCacheKeyAxes{
      .sourceTupleHash = sourceTupleHash,
      .backendIdentityHash = key.hash,
      .vertexSourceHash = key.vertexSourceHash,
      .fragmentSourceHash = key.fragmentSourceHash,
      .tileSourceHash = key.tileSourceHash,
      .vsoutShapeHash = key.vsOutLayoutKey,
      .textureMask = key.textureMask,
      .textureTypesHash = hashValues(key.textureTypes),
      .sampledDepthShapeHash = key.sampledDepthTextureMask,
      .fetch4ShapeHash = key.fetch4SamplerMask,
      .x8ShapeHash = key.x8AlphaOneTextureMask,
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

// Mirror of backend_metal.mm's file-local debugForceVisibleDraw. Keeps this
// translation unit self-contained so Cache doesn't depend on backend state.
bool debugForceVisibleDraw() {
  const char* env = std::getenv("DXMT9_DEBUG_FORCE_VISIBLE_DRAW");
  return env && env[0] != '\0' && std::strcmp(env, "0") != 0;
}

bool envFlag(const char* name) noexcept {
  const char* env = std::getenv(name);
  return env && env[0] != '\0' && std::strcmp(env, "0") != 0;
}

bool synchronousPsoCompileEnabled() noexcept {
  static const bool enabled =
      envFlag("DXMT9_SYNC_PSO_COMPILE") ||
      envFlag("MTL_CAPTURE_ENABLED") ||
      envFlag("METAL_CAPTURE_ENABLED");
  return enabled;
}

bool pipelineBuildTraceEnabled() noexcept {
  static const bool enabled =
      envFlag("DXMT9_TRACE_PIPELINE_BUILD") ||
      envFlag("DXMT_TRACE_QUEUE");
  return enabled;
}

bool argbufDirectCbufEnvEnabled() noexcept {
  static const bool enabled =
      resolveArgbufDirectCbufEnabled(std::getenv("DXMT9_ARGBUF_DIRECT_CBUF"));
  return enabled;
}

void traceDrawPipelineBuild(const char* stage,
                            const ShaderVariantKey& key,
                            u64 sourceHash) {
  if (!pipelineBuildTraceEnabled()) {
    return;
  }
  util::logf(util::LogLevel::Info, "dxmt9-pipeline-cache",
             "draw-pso %s variant=0x%llx source=0x%llx tile=%u tile_base=%u "
             "argbuf=%u argbuf_direct_cbuf=%u resource_array=%u fetch4=0x%x "
             "sampled_depth=0x%x fragmentless=%u sample=%u "
             "color0=%u depth=%u stencil=%u vsout=0x%x alpha_to_coverage=%u",
             stage ? stage : "unknown",
             static_cast<unsigned long long>(key.hash),
             static_cast<unsigned long long>(sourceHash),
             key.tileFfpMode ? 1u : 0u,
             key.tileFfpBaseColor ? 1u : 0u,
             key.argbufHybridMode ? 1u : 0u,
             key.argbufDirectCbufMode ? 1u : 0u,
             key.argbufResourceArray ? 1u : 0u,
             static_cast<unsigned>(key.fetch4SamplerMask),
             static_cast<unsigned>(key.sampledDepthTextureMask),
             key.fragmentlessDepthOnly ? 1u : 0u,
             static_cast<unsigned>(std::max(1u, key.sampleCount)),
             static_cast<unsigned>(key.colorFormats[0]),
             static_cast<unsigned>(key.depthFormat),
             static_cast<unsigned>(key.stencilFormat),
             static_cast<unsigned>(key.vsOutLayoutKey),
             key.alphaToCoverage ? 1u : 0u);
}

class ScopedPerfCounter {
 public:
  explicit ScopedPerfCounter(void (*record)(std::uint64_t))
      : record_(perf::enabled() ? record : nullptr) {
    if (record_) {
      started_ = std::chrono::steady_clock::now();
    }
  }

  ~ScopedPerfCounter() {
    if (!record_) {
      return;
    }
    const auto elapsed = std::chrono::steady_clock::now() - started_;
    record_(static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed).count()));
  }

  ScopedPerfCounter(const ScopedPerfCounter&) = delete;
  ScopedPerfCounter& operator=(const ScopedPerfCounter&) = delete;

 private:
  void (*record_)(std::uint64_t) = nullptr;
  std::chrono::steady_clock::time_point started_{};
};

bool x8ShaderAlphaFillEnabled() {
  static const bool enabled = envFlag("DXMT9_X8_SHADER_ALPHA_FILL");
  return enabled;
}

bool probeDisableAlphaBlendEnabled() {
  static const bool enabled = envFlag("DXMT9_PROBE_DISABLE_ALPHA_BLEND");
  return enabled;
}

bool isX8Format(core::Format format) noexcept {
  return format == core::Format::X8R8G8B8 ||
         format == core::Format::X8B8G8R8;
}

u32 x8AlphaOneTextureMask(resources::Pool& pool,
                          const core::FlatDrawStateRecord& hot,
                          u32 activeFragmentTextureMask) {
  if (!x8ShaderAlphaFillEnabled()) {
    return 0;
  }
  u32 mask = 0;
  for (u32 stage = 0; stage < core::kMaxFragmentSamplers; ++stage) {
    if ((activeFragmentTextureMask & (1u << stage)) == 0u) {
      continue;
    }
    const auto textureHandle = hot.textures[stage];
    if (!textureHandle) {
      continue;
    }
    const auto* texture = pool.findTexture(textureHandle.value);
    if (texture && isX8Format(texture->desc.format)) {
      mask |= 1u << stage;
    }
  }
  return mask;
}

bool fetch4CompatibleFormat(core::Format format) noexcept {
  switch (format) {
    case core::Format::INTZ:
    case core::Format::DF16:
    case core::Format::DF24:
    case core::Format::R16F:
    case core::Format::R32F:
    case core::Format::A8:
    case core::Format::L8:
    case core::Format::L16:
      return true;
    default:
      return false;
  }
}

void stampX8AlphaOneTextureMask(ShaderVariantKey& key,
                                drawshader::ShaderSourceContext& shaderSource,
                                u32 mask) noexcept {
  key.x8AlphaOneTextureMask = mask;
  shaderSource.x8AlphaOneTextureMask = mask;
  if (mask != 0u) {
    key.hash = mix(mix(key.hash, 0x78385f616c706861ull), mask);
  }
}

// R-BACK-13.* tile-FFP ↔ portable equality escape hatch. Mirrors the
// DXMT9_DISABLE_ARGBUF_HYBRID one-shot-static pattern: read once at first
// use (process-init semantics — env changes after dxmt9 load do not take
// effect, like the other DXMT9 knobs).
//   off   — never take the tile path; always route the genuine portable lane.
//           THIS IS THE DEFAULT (value unset / empty / unrecognized) as an
//           invariant-preserving fallback while the candidate lacks fragment
//           coverage and pre-draw destination-colour preservation.
//   auto  — accepted provider spelling, but currently fails closed to the
//           portable lane. A tile dispatch visits the whole attachment, while
//           D3D9 fog/alpha-test apply only to covered fragments; the current
//           two-stage path therefore cannot preserve partial-draw coverage.
//   force — take the tile path whenever the genuine eligibility gates still
//           pass (FFP shape, precision, A2C). NEVER forces an ineligible
//           draw (non-FFP, textured, vertex-blended, precision-unsafe, A2C),
//           which would mis-emit; those keep falling back to portable. This is
//           diagnostic-only and is not a correctness-preserving provider.
enum class TileFfpModeOverride : std::uint8_t { Auto, Off, Force };

TileFfpModeOverride tileFfpModeOverride() noexcept {
  static const TileFfpModeOverride mode = [] {
    const char* env = std::getenv("DXMT9_TILE_FFP");
    if (env) {
      if (std::strcmp(env, "auto") == 0) return TileFfpModeOverride::Auto;
      if (std::strcmp(env, "force") == 0) return TileFfpModeOverride::Force;
      // "off" and any unrecognized value fall through to the default.
    }
    return TileFfpModeOverride::Off;
  }();
  return mode;
}

std::shared_future<WMT::Reference<WMT::RenderPipelineState>>
makeReadyPipelineFuture(WMT::Reference<WMT::RenderPipelineState> value = {}) {
  std::promise<WMT::Reference<WMT::RenderPipelineState>> promise;
  promise.set_value(std::move(value));
  return promise.get_future().share();
}

const char* lookupRole(HandleLookupContext context) noexcept {
  return context.role ? context.role : "unknown";
}

void logStaleDrawHandle(core::PsoHandle handle,
                        HandleLookupContext context,
                        const char* reason,
                        std::size_t snapshotSize,
                        const PsoSlot* slot = nullptr) {
  static std::atomic<std::uint64_t> logged{0};
  if (!handle.valid() || logged.fetch_add(1, std::memory_order_relaxed) >= 32u) {
    return;
  }
  const u32 actualGeneration = slot ? slot->generation : 0u;
  const u64 keyHash = slot && slot->occupied ? slot->key.hash : 0u;
  util::logf(util::LogLevel::Warn, "dxmt9-pipeline-cache",
             "stale draw PSO handle role=%s reason=%s chunk=%llu command=%u "
             "slot=%u generation=%u actual_generation=%u snapshot_size=%zu key_hash=0x%llx",
             lookupRole(context), reason,
             static_cast<unsigned long long>(context.chunkSeqId),
             static_cast<unsigned>(context.commandIndex),
             static_cast<unsigned>(handle.slot),
             static_cast<unsigned>(handle.generation),
             static_cast<unsigned>(actualGeneration),
             snapshotSize,
             static_cast<unsigned long long>(keyHash));
}

void logStaleDepthHandle(core::DepthStencilHandle handle,
                         HandleLookupContext context,
                         const char* reason,
                         std::size_t snapshotSize,
                         const DepthStencilSlot* slot = nullptr) {
  static std::atomic<std::uint64_t> logged{0};
  if (!handle.valid() || logged.fetch_add(1, std::memory_order_relaxed) >= 32u) {
    return;
  }
  const u32 actualGeneration = slot ? slot->generation : 0u;
  const u64 keyHash = slot && slot->occupied
      ? static_cast<u64>(DepthStencilKeyHash{}(slot->key))
      : 0u;
  util::logf(util::LogLevel::Warn, "dxmt9-pipeline-cache",
             "stale depth/stencil handle role=%s reason=%s chunk=%llu command=%u "
             "slot=%u generation=%u actual_generation=%u snapshot_size=%zu key_hash=0x%llx",
             lookupRole(context), reason,
             static_cast<unsigned long long>(context.chunkSeqId),
             static_cast<unsigned>(context.commandIndex),
             static_cast<unsigned>(handle.slot),
             static_cast<unsigned>(handle.generation),
             static_cast<unsigned>(actualGeneration),
             snapshotSize,
             static_cast<unsigned long long>(keyHash));
}

core::PsoHandle internDrawHandleLocked(Cache& cache,
                                       const ShaderVariantKey& key,
                                       const Entry& entry) {
  if (auto it = cache.drawHandles.find(key); it != cache.drawHandles.end()) {
    return it->second;
  }
  if (cache.drawSlotTable.size() >= core::PsoHandle::kInvalidSlot) {
    perf::countDrawPsoSlotExhausted();
    util::logf(util::LogLevel::Error, "dxmt9-pipeline-cache",
               "draw PSO handle table exhausted slots=%llu variant=0x%llx",
               static_cast<unsigned long long>(cache.drawSlotTable.size()),
               static_cast<unsigned long long>(key.hash));
    return {};
  }
  const bool diagnose = perf::psoCacheDiagnosticsEnabled();
  const auto oldSize = cache.drawSlotTable.size();
  const bool segmentAllocated =
      oldSize % decltype(cache.drawSlotTable)::kSegmentSize == 0u;
  const auto started = diagnose ? std::chrono::steady_clock::now()
                                : std::chrono::steady_clock::time_point{};
  auto slot = cache.drawSlotTable.append(PsoSlot{
      .generation = static_cast<std::uint16_t>(1u),
      .key = key,
      .entry = entry,
      .occupied = true,
  });
  if (!slot) {
    perf::countDrawPsoSlotExhausted();
    util::logf(util::LogLevel::Error, "dxmt9-pipeline-cache",
               "draw PSO handle table exhausted while publishing variant=0x%llx",
               static_cast<unsigned long long>(key.hash));
    return {};
  }
  if (diagnose) {
    const auto elapsed = static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now() - started).count());
    perf::recordPsoCacheSlotPublication(
        elapsed,
        segmentAllocated,
        segmentAllocated
            ? decltype(cache.drawSlotTable)::segmentStorageBytes()
            : 0u);
  }
  const core::PsoHandle handle{
      .slot = *slot,
      .generation = static_cast<std::uint16_t>(1u),
  };
  perf::recordDrawPsoSlotCount(cache.drawSlotTable.size());
  if (key.argbufHybridMode) {
    perf::countDrawPsoVariantArgbufStage2();
  }
  if (key.tileFfpMode) {
    perf::countDrawPsoVariantTileFfp();
  }
  cache.drawHandles.emplace(key, handle);
  return handle;
}

core::DepthStencilHandle internDepthStencilHandleLocked(
    Cache& cache,
    const DepthStencilKey& key,
    WMT::Reference<WMT::DepthStencilState> state) {
  if (auto it = cache.depthHandles.find(key); it != cache.depthHandles.end()) {
    return it->second;
  }
  if (cache.depthSlots.size() >= core::DepthStencilHandle::kInvalidSlot) {
    return {};
  }
  const core::DepthStencilHandle handle{
      .slot = static_cast<std::uint16_t>(cache.depthSlots.size()),
      .generation = static_cast<std::uint16_t>(1u),
  };
  cache.depthSlots.push_back(DepthStencilSlot{
      .generation = handle.generation,
      .key = key,
      .state = state,
      .occupied = true,
  });
  cache.depthHandles.emplace(key, handle);
  std::atomic_store_explicit(
      &cache.depthSlotSnapshot,
      std::shared_ptr<const std::vector<DepthStencilSlot>>(
          std::make_shared<std::vector<DepthStencilSlot>>(cache.depthSlots)),
      std::memory_order_release);
  return handle;
}

using PipelineCompileQueue = PriorityCompileQueue<WMT::Reference<WMT::RenderPipelineState>>;
using LibraryCompileQueue = PriorityCompileQueue<WMT::Reference<WMT::Library>>;

LibraryCompileQueue& libraryCompileQueue() {
  static LibraryCompileQueue queue;
  return queue;
}

PipelineCompileQueue& pipelineCompileQueue() {
  (void)libraryCompileQueue();
  static PipelineCompileQueue queue;
  return queue;
}

WMT::Reference<WMT::RenderPipelineState> compileRenderPipelineWithArchiveLookup(
    WMT::Device device,
    WMTRenderPipelineInfo& info,
    WMT::BinaryArchive archive,
    bool& outArchiveHit) {
  return metal_async::compileRenderPipelineSync(device, info, archive, outArchiveHit);
}

void fillDrawRenderPipelineInfo(WMTRenderPipelineInfo& info,
                                const ShaderVariantKey& sourceKey,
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
    ca.alpha_blend_operation =
        convert::toBlendOperation(sourceKey.blend[i].alphaBlendOperation);
    ca.src_rgb_blend_factor =
        convert::toBlendFactor(sourceKey.blend[i].sourceRGBBlendFactor);
    ca.dst_rgb_blend_factor =
        convert::toBlendFactor(sourceKey.blend[i].destinationRGBBlendFactor);
    ca.src_alpha_blend_factor =
        convert::toBlendFactor(sourceKey.blend[i].sourceAlphaBlendFactor, true);
    ca.dst_alpha_blend_factor =
        convert::toBlendFactor(sourceKey.blend[i].destinationAlphaBlendFactor, true);
    ca.write_mask = convert::toColorWriteMask(sourceKey.blend[i].colorWriteMask);
  }
}

template <typename Fn>
std::shared_future<WMT::Reference<WMT::RenderPipelineState>>
submitPipelineBuild(Fn&& fn, bool noteArchiveEntryOnSubmit = false) {
  if (synchronousPsoCompileEnabled()) {
    std::promise<WMT::Reference<WMT::RenderPipelineState>> promise;
    try {
      promise.set_value(std::forward<Fn>(fn)());
    } catch (...) {
      promise.set_exception(std::current_exception());
    }
    return promise.get_future().share();
  }
  if (noteArchiveEntryOnSubmit) {
    archive_prewarm::noteArchiveEntryCompiled();
  }
  if (archive_prewarm::archiveLoadInFlight()) {
    if constexpr (std::is_copy_constructible_v<std::decay_t<Fn>>) {
      auto replay = fn;
      archive_prewarm::queueArchiveBackfill(
          [replay]() mutable { replay(); });
    }
  }
  return pipelineCompileQueue().submit(std::forward<Fn>(fn));
}

template <typename Fn>
std::shared_future<WMT::Reference<WMT::Library>>
submitLibraryBuild(Fn&& fn) {
  if (synchronousPsoCompileEnabled()) {
    std::promise<WMT::Reference<WMT::Library>> promise;
    try {
      promise.set_value(std::forward<Fn>(fn)());
    } catch (...) {
      promise.set_exception(std::current_exception());
    }
    return promise.get_future().share();
  }
  return libraryCompileQueue().submit(std::forward<Fn>(fn));
}

std::shared_future<WMT::Reference<WMT::Library>>
getOrSubmitSourceLibraryLocked(Cache& cache,
                               WMT::Reference<WMT::Device> device,
                               u64 sourceHash,
                               const std::string& source) {
  if (auto it = cache.sourceLibraries.find(sourceHash);
      it != cache.sourceLibraries.end()) {
    perf::recordPsoCacheSourceLibraryLookup(/*hit=*/true,
                                            /*insertion=*/false);
    return it->second.future;
  }

  std::shared_future<WMT::Reference<WMT::Library>> future;
  if (!synchronousPsoCompileEnabled() && metal_async::useDirectAsyncMetalCompile()) {
    auto promise = std::make_shared<std::promise<WMT::Reference<WMT::Library>>>();
    future = promise->get_future().share();
    metal_async::compileLibraryAsync(
        device, source,
        [promise = std::move(promise)](WMT::Reference<WMT::Library> lib) mutable {
          promise->set_value(std::move(lib));
        });
  } else {
    future = submitLibraryBuild(
        [device, source]() mutable {
          return shaders::makeLibrary(device, source);
        });
  }
  cache.sourceLibraries.emplace(sourceHash, SourceLibraryEntry{future});
  perf::recordPsoCacheSourceLibraryLookup(/*hit=*/false,
                                          /*insertion=*/true);
  perf::recordSourceLibraryEntryCount(cache.sourceLibraries.size());
  return future;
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

void logPipelineBuildFailureOnce(const char* stage,
                                 const ShaderVariantKey& key,
                                 u64 sourceHash) {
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
             "draw pipeline build failed: stage=%s variant=0x%llx source=0x%llx tile=%u tile_base=%u argbuf=%u argbuf_direct_cbuf=%u resource_array=%u color0fmt=%u depthfmt=%u stencilfmt=%u",
             stage ? stage : "unknown",
             static_cast<unsigned long long>(key.hash),
             static_cast<unsigned long long>(sourceHash),
             key.tileFfpMode ? 1u : 0u,
             key.tileFfpBaseColor ? 1u : 0u,
             key.argbufHybridMode ? 1u : 0u,
             key.argbufDirectCbufMode ? 1u : 0u,
             key.argbufResourceArray ? 1u : 0u,
             static_cast<unsigned>(key.colorFormats[0]),
             static_cast<unsigned>(key.depthFormat),
             static_cast<unsigned>(key.stencilFormat));
}

}  // namespace

u32 fetch4SamplerMaskForDraw(const resources::Pool& pool,
                             core::FlatDrawStateView state,
                             u32 activeFragmentTextureMask) noexcept {
  if (!state.hot) {
    return 0;
  }
  u32 mask = 0;
  for (u32 stage = 0; stage < core::kMaxFragmentSamplers; ++stage) {
    const u32 bit = 1u << stage;
    if ((activeFragmentTextureMask & bit) == 0u || !state.hot->textures[stage]) {
      continue;
    }
    const u32 rawSelector = core::flatStateOr(
        state.hot->samplerStates[stage], core::SAMP_MIPMAP_LOD_BIAS, 0u);
    const u32 magFilter = core::flatStateOr(
        state.hot->samplerStates[stage], core::SAMP_MAG_FILTER, 0u);
    if (rawSelector != core::kFourCcGet4 || magFilter != 1u) {
      continue;
    }
    const auto* texture = pool.findTexture(state.hot->textures[stage].value);
    if (!texture || !fetch4CompatibleFormat(texture->desc.format) ||
        (texture->desc.type != core::TextureType::TwoD &&
         texture->desc.type != core::TextureType::Array2D)) {
      continue;
    }
    mask |= bit;
  }
  return mask;
}

u32 sampledDepthTextureMaskForDraw(const resources::Pool& pool,
                                   core::FlatDrawStateView state,
                                   u32 activeFragmentTextureMask) noexcept {
  return sampledDepthTextureMaskForDraw(
      pool, state, activeFragmentTextureMask,
      fetch4SamplerMaskForDraw(pool, state, activeFragmentTextureMask));
}

u32 sampledDepthTextureMaskForDraw(const resources::Pool& pool,
                                   core::FlatDrawStateView state,
                                   u32 activeFragmentTextureMask,
                                   u32 fetch4Mask) noexcept {
  if (!state.hot) {
    return 0;
  }
  // A depth2d sample returns one float rather than a float4.  Keep the
  // conversion confined to actual shader-used fragment stages and to the
  // ordinary 2D resource shape; arrays/cubes/volumes retain the existing
  // conservative direct path until their coordinate/type contract is proven.
  u32 mask = 0;
  for (u32 stage = 0; stage < core::kMaxFragmentSamplers; ++stage) {
    const u32 bit = 1u << stage;
    if ((activeFragmentTextureMask & bit) == 0u || (fetch4Mask & bit) != 0u ||
        !state.hot->textures[stage]) {
      continue;
    }
    const auto* texture = pool.findTexture(state.hot->textures[stage].value);
    if (!texture || texture->desc.type != core::TextureType::TwoD) {
      continue;
    }
    switch (texture->desc.format) {
      case core::Format::DF16:
      case core::Format::DF24:
      case core::Format::INTZ:
        mask |= bit;
        break;
      default:
        break;
    }
  }
  return mask;
}

bool resourceArrayTextureBindingEligibleForDraw(
    const resources::Pool& pool,
    core::FlatDrawStateView state,
    u32 activeFragmentTextureMask) noexcept {
  if (!state.hot) {
    return false;
  }
  for (u32 stage = 0; stage < core::kMaxFragmentSamplers; ++stage) {
    const u32 bit = 1u << stage;
    if ((activeFragmentTextureMask & bit) == 0u ||
        !state.hot->textures[stage]) {
      continue;
    }
    const auto* texture = pool.findTexture(state.hot->textures[stage].value);
    if (!texture || texture->desc.type != core::TextureType::TwoD) {
      return false;
    }
    switch (texture->desc.format) {
      case core::Format::DF16:
      case core::Format::DF24:
      case core::Format::INTZ:
        // The argument-buffer member is texture2d<float>, not depth2d. This
        // rejection also covers FETCH4 depth stages, which deliberately stay
        // on the existing direct gather compatibility lane.
        return false;
      default:
        break;
    }
  }
  return true;
}

u64 makeShaderSourceDebugEnvKey(bool trimUnusedVaryings,
                                bool forceFullscreenVertex,
                                bool flipTranslatedVertexY,
                                bool forceFragmentShaderColor,
                                bool disableAlphaTest,
                                bool disableFog,
                                bool forceTextureWhite,
                                u32 forceTextureWhiteSamplerMask,
                                bool forceSampledDepthWhite,
                                std::string_view fragmentMode,
                                bool forcePixelVFlip,
                                bool debugFfpUv,
                                bool debugFfpTexture,
                                bool debugFfpAlpha,
                                bool probeHalfVSOut,
                                bool probeFragmentlessKeepVSOut) noexcept {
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
  if (probeHalfVSOut) {
    hash = mix(hash, 0xe14f9d92a8c61d37ull);
  }
  if (probeFragmentlessKeepVSOut) {
    hash = mix(hash, 0x2849ee34d4c1c0e7ull);
  }
  return hash;
}

u64 currentShaderSourceDebugEnvKey(
    std::optional<bool> forceTextureWhiteOverride) noexcept {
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
    const bool probeHalfVSOut = envFlag("DXMT9_PROBE_HALF_VSOUT");
    const bool probeFragmentlessKeepVSOut = debug::probeFragmentlessDepthOnlyKeepVSOut();
    auto compute = [&](bool forceTextureWhite) noexcept {
      return makeShaderSourceDebugEnvKey(
          trimUnusedVaryings, forceFullscreenVertex, flipVertexY,
          forceFragmentColor, disableAlphaTest, disableFog,
          forceTextureWhite, forceTextureWhiteMask, forceSampledDepthWhite,
          fragmentModeView, forcePixelVFlip, debugFfpUv, debugFfpTexture,
          debugFfpAlpha, probeHalfVSOut, probeFragmentlessKeepVSOut);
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
  static const u64 kDefaultKey = makeShaderSourceDebugEnvKey(
      /*trimUnusedVaryings=*/true,
      /*forceFullscreenVertex=*/false, /*flipTranslatedVertexY=*/false,
      /*forceFragmentShaderColor=*/false, /*disableAlphaTest=*/false,
      /*disableFog=*/false, /*forceTextureWhite=*/false,
      /*forceTextureWhiteSamplerMask=*/0u,
      /*forceSampledDepthWhite=*/false,
      /*fragmentMode=*/std::string_view{}, /*forcePixelVFlip=*/false,
      /*debugFfpUv=*/false, /*debugFfpTexture=*/false,
      /*debugFfpAlpha=*/false, /*probeHalfVSOut=*/false,
      /*probeFragmentlessKeepVSOut=*/false);
  return currentShaderSourceDebugEnvKey() == kDefaultKey;
}

ShaderVariantKey makeShaderVariantProbeKey(ShaderVariantKey key) noexcept {
  key.vertexSourceHash = 0;
  key.fragmentSourceHash = 0;
  key.tileSourceHash = 0;
  return key;
}

bool fragmentlessDepthOnlyShaderSafe(const drawshader::ShaderSourceContext& shaderSource) {
  // Alpha-test-active draws emit the runtime FsVolatile discard tail and would
  // trip the discard scan on every shader; the probe path has already
  // rejected alpha-test-enabled draw state before reaching this scan, so
  // strip any tail discard from the scanned source; any remaining discard is a
  // genuine shader side effect (e.g. TEXKILL).
  try {
    auto scanSource = shaderSource;
    scanSource.stripAlphaTestForDebug = true;
    auto fragment = drawshader::makeDrawShaderSource(scanSource, false);
    return fragment.find("discard_fragment()") == std::string::npos &&
           fragment.find("[[depth") == std::string::npos;
  } catch (const std::exception& ex) {
    util::logf(util::LogLevel::Warn, "dxmt9-pipeline-cache",
               "fragmentless depth-only probe rejected: fragment safety scan failed: %s",
               ex.what());
  } catch (...) {
    util::logf(util::LogLevel::Warn, "dxmt9-pipeline-cache",
               "fragmentless depth-only probe rejected: fragment safety scan failed");
  }
  return false;
}

std::optional<detail::DrawShaderSources>
detail::makeContainedDrawShaderSources(const drawshader::ShaderSourceContext& shaderSource,
                                       u64 variantHash) {
  auto shaderHash = [](const core::ShaderRef& shader) {
    return shader.hash != 0 ? shader.hash : shader.bytecode.hash;
  };

  try {
    auto vertex = drawshader::makeDrawShaderSource(shaderSource, true);
    const u64 vertexHash = shaders::makeHash(vertex);
    if (shaderSource.fragmentlessDepthOnly) {
      return detail::DrawShaderSources{
          .vertex = std::move(vertex),
          .fragment = {},
          .vertexHash = vertexHash,
          .fragmentHash = 0,
      };
    }
    auto fragment = drawshader::makeDrawShaderSource(shaderSource, false);
    const u64 fragmentHash = shaders::makeHash(fragment);
    return detail::DrawShaderSources{
        .vertex = std::move(vertex),
        .fragment = std::move(fragment),
        .vertexHash = vertexHash,
        .fragmentHash = fragmentHash,
    };
  } catch (const std::exception& ex) {
    util::logf(util::LogLevel::Error, "dxmt9-pipeline-cache",
               "draw shader source generation failed: %s variant=0x%llx vs=0x%llx ps=0x%llx",
               ex.what(),
               static_cast<unsigned long long>(variantHash),
               static_cast<unsigned long long>(shaderHash(shaderSource.vertexShader)),
               static_cast<unsigned long long>(shaderHash(shaderSource.pixelShader)));
  } catch (...) {
    util::logf(util::LogLevel::Error, "dxmt9-pipeline-cache",
               "draw shader source generation failed: unknown exception variant=0x%llx vs=0x%llx ps=0x%llx",
               static_cast<unsigned long long>(variantHash),
               static_cast<unsigned long long>(shaderHash(shaderSource.vertexShader)),
               static_cast<unsigned long long>(shaderHash(shaderSource.pixelShader)));
  }

  return std::nullopt;
}

namespace {

u64 hashFfpPixelBackendIdentity(const core::FfpPixelKey& key,
                                bool includeAlphaTest) noexcept {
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
  hash = mix(hash, includeAlphaTest ? static_cast<u64>(key.alphaTestEnable) : 0u);
  hash = mix(hash, includeAlphaTest ? key.alphaTestFunc : 0u);
  hash = mix(hash, static_cast<u64>(key.pointSpriteEnable));
  return hash;
}

}  // namespace

u64 detail::makeBackendShaderIdentityHash(const core::ShaderRef& shader,
                                          bool tileFfpMode) noexcept {
  if (shader.kind != core::ShaderRef::Kind::FixedFunctionPixel ||
      !shader.pixelKey.has_value()) {
    return shader.hash;
  }
  // Portable FFP emits one alpha-test-capable source and reads the predicate
  // from per-draw state (H228). Tile FFP still consumes the key fields. The
  // helper is pure so both the production resolver and native truth table use
  // exactly the same identity rule.
  return hashFfpPixelBackendIdentity(*shader.pixelKey, tileFfpMode);
}

template <typename StateOr>
std::array<BlendAttachmentKey, core::kMaxRenderTargets>
makeBlendAttachmentKeysImpl(StateOr&& stateOr,
                            bool forceVisibleDraw,
                            bool disableAlphaBlend) {
  std::array<BlendAttachmentKey, core::kMaxRenderTargets> blendAttachments{};
  const bool blendEnabled =
      !forceVisibleDraw &&
      !(probeDisableAlphaBlendEnabled() || disableAlphaBlend) &&
      stateOr(core::RS_ALPHABLEND_ENABLE, 0u) != 0;
  const bool separateAlphaBlend =
      stateOr(core::RS_SEPARATE_ALPHA_BLEND_ENABLE, 0u) != 0;
  const u32 rgbBlendOperation =
      stateOr(core::RS_BLEND_OP, static_cast<u32>(core::BlendOp::Add));
  const u32 alphaBlendOperation =
      separateAlphaBlend ? stateOr(core::RS_BLEND_OP_ALPHA, rgbBlendOperation)
                         : rgbBlendOperation;
  u32 sourceRGBBlendFactor =
      stateOr(core::RS_SRC_BLEND, static_cast<u32>(core::BlendFactor::One));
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
    sourceAlphaBlendFactor =
        stateOr(core::RS_SRC_BLEND_ALPHA, sourceAlphaBlendFactor);
    destinationAlphaBlendFactor =
        stateOr(core::RS_DEST_BLEND_ALPHA, destinationAlphaBlendFactor);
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
    blend.colorWriteMask =
        forceVisibleDraw ? 0xfu : stateOr(kColorWriteSlots[i], 0xfu);
  }
  return blendAttachments;
}

std::array<BlendAttachmentKey, core::kMaxRenderTargets>
detail::makeBlendAttachmentKeys(core::FlatDrawStateView state,
                                bool forceVisibleDraw,
                                bool disableAlphaBlend) {
  const auto& rs = state.hot->renderStates;
  return makeBlendAttachmentKeysImpl(
      [&](u32 key, u32 fallback) { return core::flatStateOr(rs, key, fallback); },
      forceVisibleDraw, disableAlphaBlend);
}

std::array<BlendAttachmentKey, core::kMaxRenderTargets>
detail::makeBlendAttachmentKeysFromRaw(std::span<const u32> renderStates,
                                       bool forceVisibleDraw,
                                       bool disableAlphaBlend) {
  return makeBlendAttachmentKeysImpl(
      [&](u32 key, u32 fallback) {
        return key < renderStates.size() ? renderStates[key] : fallback;
      },
      forceVisibleDraw, disableAlphaBlend);
}

BlendAttachmentKey detail::canonicalizeBlendAttachmentKey(
    BlendAttachmentKey key) noexcept {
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

ShaderVariantKey detail::makeFillPipelineKey(const core::ColorRGBA& color,
                                             u32 pixelFormat,
                                             u32 sampleCount) noexcept {
  ShaderVariantKey key{};
  key.hash = kFnvOffset;
  key.hash = mix(key.hash, kFillPipelineKeyTag);
  key.hash = mix(key.hash, static_cast<u64>(std::bit_cast<u32>(color.r)));
  key.hash = mix(key.hash, static_cast<u64>(std::bit_cast<u32>(color.g)));
  key.hash = mix(key.hash, static_cast<u64>(std::bit_cast<u32>(color.b)));
  key.hash = mix(key.hash, static_cast<u64>(std::bit_cast<u32>(color.a)));
  key.hash = mix(key.hash, pixelFormat);
  key.hash = mix(key.hash, std::max(1u, sampleCount));
  key.colorFormats[0] = pixelFormat;
  key.blend[0].pixelFormat = pixelFormat;
  key.sampleCount = std::max(1u, sampleCount);
  return key;
}

ShaderVariantKey detail::makeDepthStencilClearPipelineKey(
    float depth, u32 depthFormat, u32 stencilFormat, u32 sampleCount,
    bool writeDepth, bool writeStencil) noexcept {
  constexpr u64 kDepthStencilClearPipelineKeyTag = 0x6473636c725f7073ull;
  ShaderVariantKey key{};
  key.hash = kFnvOffset;
  key.hash = mix(key.hash, kDepthStencilClearPipelineKeyTag);
  key.hash = mix(key.hash, static_cast<u64>(std::bit_cast<u32>(depth)));
  key.hash = mix(key.hash, depthFormat);
  key.hash = mix(key.hash, stencilFormat);
  key.hash = mix(key.hash, std::max(1u, sampleCount));
  key.hash = mix(key.hash, static_cast<u64>(writeDepth));
  key.hash = mix(key.hash, static_cast<u64>(writeStencil));
  key.sampleCount = std::max(1u, sampleCount);
  key.depthFormat = depthFormat;
  key.stencilFormat = stencilFormat;
  // Like the color-fill key, the exact embedded value and shader variant
  // already identify the generated source. Keep this noexcept value transform
  // allocation-free; materialize MSL only on the cache-miss path.
  return key;
}

ShaderVariantKey detail::makeStretchPipelineKey(
    const core::StretchRectDesc& stretch, u32 pixelFormat) noexcept {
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
  const auto started = measure ? std::chrono::steady_clock::now()
                               : std::chrono::steady_clock::time_point{};
  u64 hash = key.hash;
  hash = mix(hash, key.vertexSourceHash);
  hash = mix(hash, key.fragmentSourceHash);
  hash = mix(hash, key.tileSourceHash);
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
  // fogActive and alphaTestActive gate compile-time fragment tails (2x each):
  // opaque draws omit discard_fragment() to keep AGX Early-Z / HSR active,
  // while alpha-tested draws share one runtime fsVolatile.alphaTest switch
  // across all 8 compare funcs.
  hash = mix(hash, static_cast<u64>(key.fogActive));
  hash = mix(hash, static_cast<u64>(key.alphaTestActive));
  hash = mix(hash, static_cast<u64>(key.alphaToCoverage));
  // R-BACK-13.3: tile_ffp_mode participates in the PSO key hash so the
  // fragment-stage and tile-stage variants of the same FFPKeyPS hit
  // distinct cache entries.
  hash = mix(hash, static_cast<u64>(key.tileFfpMode));
  // R-BACK-13.1: the tile-FFP base-colour sub-key participates in the hash so
  // the base-colour render PSO (fog/alpha-test/A2C stripped) never collides
  // with the portable fragment PSO of the same FFPKeyPS.
  hash = mix(hash, static_cast<u64>(key.tileFfpBaseColor));
  // R-BACK-12.22 / 12.23: argbuf-hybrid mode participates in the key
  // hash so Stage 1 and Stage 2 PSOs of the same shader live in
  // distinct cache slots.
  hash = mix(hash, static_cast<u64>(key.argbufHybridMode));
  hash = mix(hash, static_cast<u64>(key.argbufDirectCbufMode));
  // R-BACK-12.22..12.26 (resource-array sub-mode): the texture/sampler
  // resource-array sub-bit participates in the key hash so a Stage 2
  // constants-only PSO and a Stage 2 resource-array PSO of the same
  // shader live in distinct cache slots — keeps the default lane
  // byte-identical.
  hash = mix(hash, static_cast<u64>(key.argbufResourceArray));
  // gap_d3d9 B.3: the LOD-bias gate bit participates in the key hash so the
  // bias-on (slot-4 + bias()) and bias-off (plain sample) variants of the same
  // shader hit distinct cache slots.
  hash = mix(hash, static_cast<u64>(key.samplerLodBias));
  // ATI FETCH4 changes the fragment sampling operation and must therefore be
  // part of the PSO identity even when the underlying shader bytecode is the
  // same. GET1/ordinary numeric LOD-bias states leave this mask clear.
  hash = mix(hash, key.fetch4SamplerMask);
  // Diagnostic depth-only backend-shape probe: fragmentless and ordinary
  // draw PSOs must never alias even when their shader/input state matches.
  hash = mix(hash, static_cast<u64>(key.fragmentlessDepthOnly));
  hash = mix(hash, key.vsOutLayoutKey);
  hash = mix(hash, key.x8AlphaOneTextureMask);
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
    perf::countShaderVariantKeyHashCpuTime(static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now() - started).count()));
  }
  return static_cast<std::size_t>(hash);
}

void logFragmentlessDepthOnlyProbeDecision(const ShaderVariantKey& key,
                                           bool alphaTestEnabled,
                                           bool accepted,
                                           const char* reason) {
  static std::mutex mutex;
  static std::unordered_set<u64> logged;
  const auto keyHash = static_cast<u64>(ShaderVariantKeyHash{}(key));
  const u64 logKey = (keyHash << 1u) ^ (accepted ? 1u : 0u);
  {
    std::lock_guard lock(mutex);
    if (!logged.insert(logKey).second) {
      return;
    }
  }
  util::logf(util::LogLevel::Warn,
             "dxmt9-pipeline-cache",
             "fragmentless depth-only probe %s: key=0x%llx reason=%s vsout=0x%x alpha_test=%u alpha_to_coverage=%u tile_ffp=%u",
             accepted ? "accepted" : "rejected",
             static_cast<unsigned long long>(keyHash),
             reason ? reason : "unknown",
             key.vsOutLayoutKey,
             alphaTestEnabled ? 1u : 0u,
             key.alphaToCoverage ? 1u : 0u,
             key.tileFfpMode ? 1u : 0u);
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
  return static_cast<std::size_t>(hash);
}

WMT::Reference<WMT::DepthStencilState> Cache::depthStencilStateFor(WMT::Device& device,
                                                                     const DepthStencilKey& key) {
  return depthStencilStateHandleFor(device, key).state;
}

DepthStencilLookup Cache::depthStencilStateHandleFor(WMT::Device& device,
                                                     const DepthStencilKey& key) {
  std::lock_guard lock(mutex);
  if (auto it = depth.find(key); it != depth.end()) {
    return DepthStencilLookup{
        .state = it->second,
        .handle = internDepthStencilHandleLocked(*this, key, it->second),
    };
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
  auto state = dxmt9::diagnostics::metalSamplingLineageEnabled()
      ? device.newDepthStencilState(info)
      : metal_direct::newDepthStencilStateDirect(device, info);
  auto [it, inserted] = depth.emplace(key, state);
  (void)inserted;
  return DepthStencilLookup{
      .state = it->second,
      .handle = internDepthStencilHandleLocked(*this, key, it->second),
  };
}

WMT::Reference<WMT::DepthStencilState>
Cache::depthStencilStateForHandle(core::DepthStencilHandle handle,
                                  HandleLookupContext context) {
  auto snapshot = std::atomic_load_explicit(&depthSlotSnapshot,
                                            std::memory_order_acquire);
  if (!handle.valid()) {
    return {};
  }
  if (!snapshot) {
    logStaleDepthHandle(handle, context, "no-snapshot", 0u);
    return {};
  }
  if (handle.slot >= snapshot->size()) {
    logStaleDepthHandle(handle, context, "slot-out-of-range", snapshot->size());
    return {};
  }
  const auto& slot = (*snapshot)[handle.slot];
  if (!slot.occupied || slot.generation != handle.generation) {
    logStaleDepthHandle(handle, context,
                        slot.occupied ? "generation-mismatch" : "empty-slot",
                        snapshot->size(), &slot);
    return {};
  }
  return slot.state;
}

WMT::Reference<WMT::SamplerState>
Cache::samplerStateFor(WMT::Reference<WMT::Device> device,
                       const core::FlatStateSet<core::kMaxSamplerStates>& states,
                       float lodMinClamp,
                       bool supportArgumentBuffers) {
  SamplerKey key{
      .states = states,
      .lodMinClampBits = std::bit_cast<u32>(lodMinClamp),
      .supportArgumentBuffers = supportArgumentBuffers,
  };
  std::lock_guard lock(mutex);
  if (auto it = sampler.find(key); it != sampler.end()) {
    return it->second;
  }
  auto info = dxmt9::encoders::makeSamplerInfo(states, lodMinClamp);
  info.support_argument_buffers = supportArgumentBuffers;
  DXMT_ASSERT(device && "samplerStateFor called with stale/null Metal device handle");
  auto state = dxmt9::diagnostics::metalSamplingLineageEnabled()
      ? device.newSamplerState(info)
      : metal_direct::newSamplerStateDirect(device, info);
  sampler.emplace(std::move(key), state);
  return state;
}

std::shared_future<WMT::Reference<WMT::RenderPipelineState>>
Cache::getOrBuildFillPipeline(WMT::Reference<WMT::Device> device,
                                const core::ColorRGBA& color,
                                u32 pixelFormat,
                                WMT::Reference<WMT::BinaryArchive>* archive,
                                const std::string* archivePath,
                                u32 sampleCount) {
  (void)archivePath;
  const ShaderVariantKey key = detail::makeFillPipelineKey(color, pixelFormat, sampleCount);
  std::lock_guard lock(mutex);
  if (auto it = fill.find(key); it != fill.end()) {
    perf::countPipelineCacheHit(perf::PipelineKind::Fill);
    return it->second.future;
  }
  perf::countPipelineCacheMiss(perf::PipelineKind::Fill);
  const u32 sampleCountVal = key.sampleCount;
  auto shared = submitPipelineBuild([device, color, pixelFormat, sampleCountVal, archive]() mutable {
    auto vsLib = shaders::makeLibrary(device, shaders::makeGenericVertexSource(shaders::makeHash("fill")));
    auto fsLib = shaders::makeLibrary(device, shaders::makeGenericFragmentSource(color, shaders::makeHash("fill")));
    if (!vsLib || !fsLib) {
      return WMT::Reference<WMT::RenderPipelineState>{};
    }
    auto vs = metal_direct::newFunctionDirect(vsLib, "dxmt9_vs");
    auto fs = metal_direct::newFunctionDirect(fsLib, "dxmt9_fs");
    WMTRenderPipelineInfo info{};
    info.max_tessellation_factor = 1;
    info.vertex_function = vs.handle;
    info.fragment_function = fs.handle;
    info.colors[0].pixel_format = static_cast<WMTPixelFormat>(pixelFormat);
    info.colors[0].write_mask = WMTColorWriteMaskAll;
    info.rasterization_enabled = true;
    info.raster_sample_count = sampleCountVal;
    WMT::BinaryArchive archiveRef =
        (archive && *archive) ? WMT::BinaryArchive{(*archive).handle} : WMT::BinaryArchive{};
    perf::countPipelineBuild(perf::PipelineKind::Fill);
    bool archiveHit = false;
    auto pso = compileRenderPipelineWithArchiveLookup(device, info, archiveRef, archiveHit);
    if (pso && !archiveHit) {
      archive_prewarm::noteArchiveEntryCompiled();
    }
    if (pso) {
      const unsigned colorPacked =
          (static_cast<unsigned>(std::clamp(color.r, 0.0f, 1.0f) * 255) << 24) |
          (static_cast<unsigned>(std::clamp(color.g, 0.0f, 1.0f) * 255) << 16) |
          (static_cast<unsigned>(std::clamp(color.b, 0.0f, 1.0f) * 255) <<  8) |
          (static_cast<unsigned>(std::clamp(color.a, 0.0f, 1.0f) * 255));
      @autoreleasepool {
        metal_direct::setPipelineLabelDirect(
            pso, [NSString stringWithFormat:@"pso_fill_fmt%u_rgba0x%08x",
                                            static_cast<unsigned>(pixelFormat),
                                            colorPacked]);
      }
    }
    return pso;
  });
  fill.emplace(key, Entry{shared});
  return shared;
}

std::shared_future<WMT::Reference<WMT::RenderPipelineState>>
Cache::getOrBuildDepthStencilClearPipeline(
    WMT::Reference<WMT::Device> device, float depth, u32 depthFormat,
    u32 stencilFormat, u32 sampleCount, bool writeDepth, bool writeStencil,
    WMT::Reference<WMT::BinaryArchive>* archive, const std::string* archivePath) {
  (void)archivePath;
  const ShaderVariantKey key = detail::makeDepthStencilClearPipelineKey(
      depth, depthFormat, stencilFormat, sampleCount, writeDepth, writeStencil);
  std::lock_guard lock(mutex);
  if (auto it = fill.find(key); it != fill.end()) {
    perf::countPipelineCacheHit(perf::PipelineKind::Fill);
    return it->second.future;
  }
  perf::countPipelineCacheMiss(perf::PipelineKind::Fill);
  const u32 sampleCountVal = key.sampleCount;
  const auto source = shaders::makeDepthStencilClearFragmentSource(
      depth, writeDepth, key.hash);
  auto shared = submitPipelineBuild(
      [device, depthFormat, stencilFormat, sampleCountVal, source, archive]() mutable {
        auto vsLib = shaders::makeLibrary(
            device, shaders::makeGenericVertexSource(shaders::makeHash("depth_clear")));
        auto fsLib = shaders::makeLibrary(device, source);
        if (!vsLib || !fsLib) {
          return WMT::Reference<WMT::RenderPipelineState>{};
        }
        auto vs = metal_direct::newFunctionDirect(vsLib, "dxmt9_vs");
        auto fs = metal_direct::newFunctionDirect(fsLib, "dxmt9_fs");
        WMTRenderPipelineInfo info{};
        info.max_tessellation_factor = 1;
        info.vertex_function = vs.handle;
        info.fragment_function = fs.handle;
        info.raster_sample_count = sampleCountVal;
        info.depth_pixel_format = static_cast<WMTPixelFormat>(depthFormat);
        info.stencil_pixel_format = static_cast<WMTPixelFormat>(stencilFormat);
        info.rasterization_enabled = true;
        WMT::BinaryArchive archiveRef =
            (archive && *archive) ? WMT::BinaryArchive{(*archive).handle} : WMT::BinaryArchive{};
        perf::countPipelineBuild(perf::PipelineKind::Fill);
        bool archiveHit = false;
        auto pso = compileRenderPipelineWithArchiveLookup(device, info, archiveRef, archiveHit);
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

std::shared_future<WMT::Reference<WMT::RenderPipelineState>>
Cache::getOrBuildStretchPipeline(WMT::Reference<WMT::Device> device,
                                   const core::StretchRectDesc& stretch,
                                   u32 pixelFormat,
                                   WMT::Reference<WMT::BinaryArchive>* archive,
                                   const std::string* archivePath) {
  (void)archivePath;
  const ShaderVariantKey key = detail::makeStretchPipelineKey(stretch, pixelFormat);
  std::lock_guard lock(mutex);
  if (auto it = this->stretch.find(key); it != this->stretch.end()) {
    perf::countPipelineCacheHit(perf::PipelineKind::Stretch);
    return it->second.future;
  }
  perf::countPipelineCacheMiss(perf::PipelineKind::Stretch);
  const u32 sampleCountVal = key.sampleCount;
  auto shared = submitPipelineBuild([device, sampleCountVal, pixelFormat, archive]() mutable {
    auto vsLib = shaders::makeLibrary(device, shaders::makeTexturedVertexSource(shaders::makeHash("stretch")));
    auto fsLib = shaders::makeLibrary(device, shaders::makeTexturedFragmentSource(shaders::makeHash("stretch")));
    if (!vsLib || !fsLib) return WMT::Reference<WMT::RenderPipelineState>{};
    auto vs = metal_direct::newFunctionDirect(vsLib, "dxmt9_vs");
    auto fs = metal_direct::newFunctionDirect(fsLib, "dxmt9_fs");
    WMTRenderPipelineInfo info{};
    info.max_tessellation_factor = 1;
    info.vertex_function = vs.handle;
    info.fragment_function = fs.handle;
    info.raster_sample_count = sampleCountVal;
    info.colors[0].pixel_format = static_cast<WMTPixelFormat>(pixelFormat);
    info.colors[0].write_mask = WMTColorWriteMaskAll;
    info.rasterization_enabled = true;
    WMT::BinaryArchive archiveRef =
        (archive && *archive) ? WMT::BinaryArchive{(*archive).handle} : WMT::BinaryArchive{};
    perf::countPipelineBuild(perf::PipelineKind::Stretch);
    bool archiveHit = false;
    auto pso = compileRenderPipelineWithArchiveLookup(device, info, archiveRef, archiveHit);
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

std::shared_future<WMT::Reference<WMT::RenderPipelineState>>
Cache::getOrBuildDrawPipeline(WMT::Reference<WMT::Device> device,
                                const ShaderVariantKey& key,
                                drawshader::ShaderSourceContext shaderSource,
                                WMT::Reference<WMT::BinaryArchive>* archive,
                                const std::string* archivePath) {
  return getOrBuildDrawPipelineHandle(device, key, std::move(shaderSource),
                                      archive, archivePath).future;
}

void Cache::shutdown() noexcept {
  alive_->store(false, std::memory_order_release);
  pipelineCompileQueue().cancelPendingPrefetch();
  std::unique_lock lock(prefetchWaitMutex_);
  prefetchWaitCv_.wait(lock, [this] { return activePrefetches_ == 0u; });
}

WMT::Reference<WMT::RenderPipelineState>
Cache::findCachedDrawPipeline(const ShaderVariantKey& key) {
  const auto probeKey = makeShaderVariantProbeKey(key);
  std::lock_guard lock(mutex);
  const auto probe = drawProbe.find(probeKey);
  if (probe == drawProbe.end()) return {};
  const auto it = draw.find(probe->second);
  if (it == draw.end() || !it->second.future.valid() ||
      it->second.future.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return {};
  if (perf::psoCacheDiagnosticsEnabled())
    perf::recordPsoCacheProbeLookup(perf::PsoCacheLookupDisposition::Hit);
  perf::countPipelineCacheHit(perf::PipelineKind::Draw);
  return it->second.future.get();
}

bool Cache::prefetchDrawPipeline(WMT::Reference<WMT::Device> device,
                                 const ShaderVariantKey& key,
                                 drawshader::ShaderSourceContext shaderSource,
                                 WMT::Reference<WMT::BinaryArchive>* archive) {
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
  WMT::Reference<WMT::BinaryArchive> archiveCopy =
      archive ? *archive : WMT::Reference<WMT::BinaryArchive>{};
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
      [this, alive = std::move(alive), guard = std::move(guard),
       device = std::move(device), key,
       shaderSource = std::move(shaderSource),
       archiveCopy = std::move(archiveCopy)]() mutable {
        (void)guard;
        if (!alive->load(std::memory_order_acquire)) {
          return;
        }
        (void)getOrBuildDrawPipelineHandle(
            std::move(device), key, std::move(shaderSource),
            archiveCopy ? &archiveCopy : nullptr, nullptr);
      });
}

DrawPipelineLookup
Cache::getOrBuildDrawPipelineHandle(WMT::Reference<WMT::Device> device,
                                    const ShaderVariantKey& key,
                                    drawshader::ShaderSourceContext shaderSource,
                                    WMT::Reference<WMT::BinaryArchive>* archive,
                                    const std::string* archivePath) {
  (void)archivePath;
  const bool diagnose = perf::psoCacheDiagnosticsEnabled();
  const ShaderVariantKey probeKey = makeShaderVariantProbeKey(key);
  {
    std::lock_guard lock(mutex);
    if (auto probe = this->drawProbe.find(probeKey); probe != this->drawProbe.end()) {
      if (auto it = this->draw.find(probe->second); it != this->draw.end()) {
        if (diagnose) {
          perf::recordPsoCacheProbeLookup(
              perf::PsoCacheLookupDisposition::Hit);
        }
        perf::countPipelineCacheHit(perf::PipelineKind::Draw);
        return DrawPipelineLookup{
            .future = it->second.future,
            .handle = internDrawHandleLocked(*this, probe->second, it->second),
        };
      }
      if (diagnose) {
        perf::recordPsoCacheProbeLookup(
            perf::PsoCacheLookupDisposition::Stale);
      }
    } else if (diagnose) {
      perf::recordPsoCacheProbeLookup(
          perf::PsoCacheLookupDisposition::Miss);
    }
  }

  ShaderVariantKey sourceKey = key;
  // R-BACK-13.3 / 13.6: when the variant key carries tile_ffp_mode = true
  // the cache builds an MTLTileRenderPipelineState via
  // makeFfpTilePixelSource() instead of the standard fragment PSO. The
  // resulting Reference<RenderPipelineState> is opaque to callers; the
  // encoder switches between setRenderPipelineState() and
  // setTileRenderPipelineState() based on the same bit on the key.
  if (key.tileFfpMode) {
    core::FfpPixelKey psKey{};
    if (shaderSource.pixelShader.kind == core::ShaderRef::Kind::FixedFunctionPixel &&
        shaderSource.pixelShader.pixelKey.has_value()) {
      psKey = *shaderSource.pixelShader.pixelKey;
    }
    std::string tileSource;
    try {
      tileSource = ffp::makeFfpTilePixelSource(psKey, shaderSource, key.colorFormats[0]);
      if (diagnose) {
        perf::recordPsoCacheSourceGeneration(/*success=*/true,
                                             tileSource.size());
      }
    } catch (const std::exception& ex) {
      if (diagnose) {
        perf::recordPsoCacheSourceGeneration(/*success=*/false, 0u);
      }
      util::logf(util::LogLevel::Error, "dxmt9-pipeline-cache",
                 "tile shader source generation failed: %s variant=0x%llx",
                 ex.what(),
                 static_cast<unsigned long long>(key.hash));
      perf::countPipelineBuildFailDraw();
      return DrawPipelineLookup{.future = makeReadyPipelineFuture(), .handle = {}};
    } catch (...) {
      if (diagnose) {
        perf::recordPsoCacheSourceGeneration(/*success=*/false, 0u);
      }
      util::logf(util::LogLevel::Error, "dxmt9-pipeline-cache",
                 "tile shader source generation failed: unknown exception variant=0x%llx",
                 static_cast<unsigned long long>(key.hash));
      perf::countPipelineBuildFailDraw();
      return DrawPipelineLookup{.future = makeReadyPipelineFuture(), .handle = {}};
    }
    sourceKey.tileSourceHash = shaders::makeHash(tileSource);

    std::lock_guard lock(mutex);
    if (auto it = this->draw.find(sourceKey); it != this->draw.end()) {
      if (diagnose) {
        perf::recordPsoCacheFinalLookup(
            perf::PsoCacheLookupDisposition::Hit,
            /*hitAfterSource=*/true);
      }
      this->drawProbe[probeKey] = sourceKey;
      perf::countPipelineCacheHit(perf::PipelineKind::Draw);
      return DrawPipelineLookup{
          .future = it->second.future,
          .handle = internDrawHandleLocked(*this, sourceKey, it->second),
      };
    }
    if (diagnose) {
      perf::recordPsoCacheFinalLookup(
          perf::PsoCacheLookupDisposition::Miss,
          /*hitAfterSource=*/false);
    }
    auto tileLibrary =
        getOrSubmitSourceLibraryLocked(*this, device, sourceKey.tileSourceHash, tileSource);
    perf::countPipelineCacheMiss(perf::PipelineKind::Draw);
    auto shared = submitPipelineBuild(
        [device, sourceKey, tileLibrary, archive]() mutable {
          auto tileLib = tileLibrary.get();
          if (!tileLib) {
            countPipelineBuildFailure(PipelineBuildFailureStage::Library);
            logPipelineBuildFailureOnce("tile-library", sourceKey, sourceKey.tileSourceHash);
            return WMT::Reference<WMT::RenderPipelineState>{};
          }
          auto tileFn = metal_direct::newFunctionDirect(tileLib, "ffp_tile");
          if (!tileFn) {
            countPipelineBuildFailure(PipelineBuildFailureStage::Function);
            logPipelineBuildFailureOnce("tile-function", sourceKey, sourceKey.tileSourceHash);
            return WMT::Reference<WMT::RenderPipelineState>{};
          }
          WMTTileRenderPipelineDescriptor desc{};
          desc.tile_function = tileFn.handle;
          desc.raster_sample_count = std::max(1u, sourceKey.sampleCount);
          desc.threadgroup_size_matches_tile_size = 1u;
          desc.max_total_threads_per_threadgroup = 0u;
          std::uint32_t attachmentCount = 0;
          for (std::size_t i = 0; i < core::kMaxRenderTargets && i < 8; ++i) {
            desc.color_attachment_pixel_formats[i] =
                static_cast<WMTPixelFormat>(sourceKey.colorFormats[i]);
            if (sourceKey.colorFormats[i] != 0u) {
              attachmentCount = static_cast<std::uint32_t>(i + 1u);
            }
          }
          for (std::size_t i = core::kMaxRenderTargets; i < 8; ++i) {
            desc.color_attachment_pixel_formats[i] = WMTPixelFormatInvalid;
          }
          desc.color_attachment_count = attachmentCount;
          perf::countPipelineBuild(perf::PipelineKind::Draw);
          perf::countColdCompileAfterWarm();
          traceDrawPipelineBuild("before-tile-pso",
                                 sourceKey,
                                 sourceKey.tileSourceHash);
          auto pso = metal_direct::newTileRenderPipelineStateDirect(device, desc);
          traceDrawPipelineBuild(pso ? "after-tile-pso-ok" : "after-tile-pso-fail",
                                 sourceKey,
                                 sourceKey.tileSourceHash);
          if (!pso) {
            countPipelineBuildFailure(PipelineBuildFailureStage::Pso);
            logPipelineBuildFailureOnce("tile-pso", sourceKey, sourceKey.tileSourceHash);
          }
          if (pso) {
            @autoreleasepool {
              metal_direct::setPipelineLabelDirect(
                  pso, [NSString stringWithFormat:@"pso_tile_ffp_h0x%llx_color0fmt%u",
                                                  static_cast<unsigned long long>(sourceKey.hash),
                                                  static_cast<unsigned>(sourceKey.colorFormats[0])]);
            }
          }
          (void)archive;
          return pso;
        });
    auto [it, inserted] = this->draw.emplace(sourceKey, Entry{shared});
    if (inserted) {
      observeFinalPsoInsertion(sourceKey);
    }
    this->drawProbe[probeKey] = sourceKey;
    return DrawPipelineLookup{
        .future = shared,
        .handle = internDrawHandleLocked(*this, sourceKey, it->second),
    };
  }
  auto sources = detail::makeContainedDrawShaderSources(shaderSource, key.hash);
  if (diagnose) {
    perf::recordPsoCacheSourceGeneration(
        /*success=*/sources.has_value(),
        sources ? sources->vertex.size() + sources->fragment.size() : 0u);
  }
  if (!sources) {
    perf::countPipelineBuildFailDraw();
    return DrawPipelineLookup{.future = makeReadyPipelineFuture(), .handle = {}};
  }
  sourceKey.vertexSourceHash = sources->vertexHash;
  sourceKey.fragmentSourceHash = sources->fragmentHash;
  {
    std::lock_guard lock(mutex);
    if (auto it = this->draw.find(sourceKey); it != this->draw.end()) {
      if (diagnose) {
        perf::recordPsoCacheFinalLookup(
            perf::PsoCacheLookupDisposition::Hit,
            /*hitAfterSource=*/true);
      }
      this->drawProbe[probeKey] = sourceKey;
      perf::countPipelineCacheHit(perf::PipelineKind::Draw);
      return DrawPipelineLookup{
          .future = it->second.future,
          .handle = internDrawHandleLocked(*this, sourceKey, it->second),
      };
    }
    if (diagnose) {
      perf::recordPsoCacheFinalLookup(
          perf::PsoCacheLookupDisposition::Miss,
          /*hitAfterSource=*/false);
    }
    auto vertexLibrary =
        getOrSubmitSourceLibraryLocked(*this, device, sources->vertexHash, sources->vertex);
    std::shared_future<WMT::Reference<WMT::Library>> fragmentLibrary;
    if (!sourceKey.fragmentlessDepthOnly) {
      fragmentLibrary =
          getOrSubmitSourceLibraryLocked(*this, device, sources->fragmentHash, sources->fragment);
    }
    perf::countPipelineCacheMiss(perf::PipelineKind::Draw);
    const bool useAsyncDirect =
        !synchronousPsoCompileEnabled() && metal_async::useDirectAsyncMetalCompile();
    WMT::Reference<WMT::BinaryArchive> archiveSnapshot =
        (archive && *archive) ? *archive : WMT::Reference<WMT::BinaryArchive>{};
    std::shared_future<WMT::Reference<WMT::RenderPipelineState>> shared;
    if (useAsyncDirect) {
      if (archive && !archiveSnapshot && archive_prewarm::archiveLoadInFlight()) {
        archive_prewarm::queueArchiveBackfill(
            [device, sourceKey, vertexLibrary, fragmentLibrary, archive]() mutable {
              if (!archive || !*archive) return;
              auto vsLib = vertexLibrary.get();
              WMT::Reference<WMT::Library> fsLib{};
              if (!sourceKey.fragmentlessDepthOnly) fsLib = fragmentLibrary.get();
              if (!vsLib || (!sourceKey.fragmentlessDepthOnly && !fsLib)) return;
              auto vs = metal_direct::newFunctionDirect(vsLib, "dxmt9_vs");
              WMT::Reference<WMT::Function> fs{};
              if (!sourceKey.fragmentlessDepthOnly) fs = metal_direct::newFunctionDirect(fsLib, "dxmt9_fs");
              if (!vs || (!sourceKey.fragmentlessDepthOnly && !fs)) return;
              WMTRenderPipelineInfo info{};
              fillDrawRenderPipelineInfo(
                  info, sourceKey, vs.handle,
                  sourceKey.fragmentlessDepthOnly ? NULL_OBJECT_HANDLE : fs.handle);
              bool archiveHit = false;
              auto pso = compileRenderPipelineWithArchiveLookup(
                  device, info, WMT::BinaryArchive{(*archive).handle}, archiveHit);
              if (pso && !archiveHit) {
                archive_prewarm::noteArchiveEntryCompiled();
              }
            });
      }
      auto promise =
          std::make_shared<std::promise<WMT::Reference<WMT::RenderPipelineState>>>();
      shared = promise->get_future().share();
      pipelineCompileQueue().submitDetached(
          [device, sourceKey, vertexLibrary, fragmentLibrary, archiveSnapshot,
           promise = std::move(promise)]() mutable {
            auto vsLib = vertexLibrary.get();
            WMT::Reference<WMT::Library> fsLib{};
            if (!sourceKey.fragmentlessDepthOnly) {
              fsLib = fragmentLibrary.get();
            }
            if (!vsLib || (!sourceKey.fragmentlessDepthOnly && !fsLib)) {
              countPipelineBuildFailure(PipelineBuildFailureStage::Library);
              logPipelineBuildFailureOnce(!vsLib ? "vertex-library" : "fragment-library",
                                          sourceKey,
                                          !vsLib ? sourceKey.vertexSourceHash
                                                 : sourceKey.fragmentSourceHash);
              promise->set_value({});
              return;
            }
            auto vs = metal_direct::newFunctionDirect(vsLib, "dxmt9_vs");
            WMT::Reference<WMT::Function> fs{};
            if (!sourceKey.fragmentlessDepthOnly) {
              fs = metal_direct::newFunctionDirect(fsLib, "dxmt9_fs");
            }
            if (!vs || (!sourceKey.fragmentlessDepthOnly && !fs)) {
              countPipelineBuildFailure(PipelineBuildFailureStage::Function);
              logPipelineBuildFailureOnce(!vs ? "vertex-function" : "fragment-function",
                                          sourceKey,
                                          !vs ? sourceKey.vertexSourceHash
                                              : sourceKey.fragmentSourceHash);
              promise->set_value({});
              return;
            }
            WMTRenderPipelineInfo info{};
            fillDrawRenderPipelineInfo(
                info, sourceKey, vs.handle,
                sourceKey.fragmentlessDepthOnly ? NULL_OBJECT_HANDLE : fs.handle);
            perf::countPipelineBuild(perf::PipelineKind::Draw);
            traceDrawPipelineBuild("before-render-pso",
                                   sourceKey,
                                   sourceKey.vertexSourceHash ^
                                       (sourceKey.fragmentSourceHash << 1u));
            metal_async::compileRenderPipelineAsync(
                device, std::move(vs), std::move(fs), info, archiveSnapshot,
                [sourceKey, promise = std::move(promise)](
                    WMT::Reference<WMT::RenderPipelineState> pso, bool archiveHit) mutable {
                  if (!archiveHit) {
                    perf::countColdCompileAfterWarm();
                    if (pso) {
                      archive_prewarm::noteArchiveEntryCompiled();
                    }
                  }
                  traceDrawPipelineBuild(
                      pso ? "after-render-pso-ok" : "after-render-pso-fail",
                      sourceKey,
                      sourceKey.vertexSourceHash ^
                          (sourceKey.fragmentSourceHash << 1u));
                  if (!pso) {
                    countPipelineBuildFailure(PipelineBuildFailureStage::Pso);
                    logPipelineBuildFailureOnce("render-pso", sourceKey,
                                                sourceKey.vertexSourceHash ^
                                                    (sourceKey.fragmentSourceHash << 1u));
                  } else {
                    @autoreleasepool {
                      metal_direct::setPipelineLabelDirect(
                          pso, [NSString stringWithFormat:
                                             @"pso_draw_h0x%llx_vso0x%03x_msaa%u_color0fmt%u",
                                             static_cast<unsigned long long>(sourceKey.hash),
                                             static_cast<unsigned>(sourceKey.vsOutLayoutKey),
                                             static_cast<unsigned>(std::max(1u, sourceKey.sampleCount)),
                                             static_cast<unsigned>(sourceKey.colorFormats[0])]);
                    }
                  }
                  promise->set_value(std::move(pso));
                });
          });
    } else {
      shared = submitPipelineBuild(
          [device, sourceKey, vertexLibrary, fragmentLibrary, archive]() mutable {
            auto vsLib = vertexLibrary.get();
            WMT::Reference<WMT::Library> fsLib{};
            if (!sourceKey.fragmentlessDepthOnly) {
              fsLib = fragmentLibrary.get();
            }
            if (!vsLib || (!sourceKey.fragmentlessDepthOnly && !fsLib)) {
              countPipelineBuildFailure(PipelineBuildFailureStage::Library);
              logPipelineBuildFailureOnce(!vsLib ? "vertex-library" : "fragment-library",
                                          sourceKey,
                                          !vsLib ? sourceKey.vertexSourceHash
                                                 : sourceKey.fragmentSourceHash);
              return WMT::Reference<WMT::RenderPipelineState>{};
            }
            auto vs = metal_direct::newFunctionDirect(vsLib, "dxmt9_vs");
            WMT::Reference<WMT::Function> fs{};
            if (!sourceKey.fragmentlessDepthOnly) {
              fs = metal_direct::newFunctionDirect(fsLib, "dxmt9_fs");
            }
            if (!vs || (!sourceKey.fragmentlessDepthOnly && !fs)) {
              countPipelineBuildFailure(PipelineBuildFailureStage::Function);
              logPipelineBuildFailureOnce(!vs ? "vertex-function" : "fragment-function",
                                          sourceKey,
                                          !vs ? sourceKey.vertexSourceHash
                                              : sourceKey.fragmentSourceHash);
              return WMT::Reference<WMT::RenderPipelineState>{};
            }
            WMTRenderPipelineInfo info{};
            fillDrawRenderPipelineInfo(
                info, sourceKey, vs.handle,
                sourceKey.fragmentlessDepthOnly ? NULL_OBJECT_HANDLE : fs.handle);
            perf::countPipelineBuild(perf::PipelineKind::Draw);
            traceDrawPipelineBuild("before-render-pso",
                                   sourceKey,
                                   sourceKey.vertexSourceHash ^
                                       (sourceKey.fragmentSourceHash << 1u));
            WMT::BinaryArchive archiveRef =
                (archive && *archive) ? WMT::BinaryArchive{(*archive).handle} : WMT::BinaryArchive{};
            bool archiveHit = false;
            auto pso = compileRenderPipelineWithArchiveLookup(
                device, info, archiveRef, archiveHit);
            if (!archiveHit) {
              perf::countColdCompileAfterWarm();
              if (pso) {
                archive_prewarm::noteArchiveEntryCompiled();
              }
            }
            traceDrawPipelineBuild(pso ? "after-render-pso-ok" : "after-render-pso-fail",
                                   sourceKey,
                                   sourceKey.vertexSourceHash ^
                                       (sourceKey.fragmentSourceHash << 1u));
            if (!pso) {
              countPipelineBuildFailure(PipelineBuildFailureStage::Pso);
              logPipelineBuildFailureOnce("render-pso", sourceKey,
                                          sourceKey.vertexSourceHash ^
                                              (sourceKey.fragmentSourceHash << 1u));
            }
            if (pso) {
              @autoreleasepool {
                metal_direct::setPipelineLabelDirect(
                    pso, [NSString stringWithFormat:
                                       @"pso_draw_h0x%llx_vso0x%03x_msaa%u_color0fmt%u",
                                       static_cast<unsigned long long>(sourceKey.hash),
                                       static_cast<unsigned>(sourceKey.vsOutLayoutKey),
                                       static_cast<unsigned>(std::max(1u, sourceKey.sampleCount)),
                                       static_cast<unsigned>(sourceKey.colorFormats[0])]);
              }
            }
            return pso;
          });
    }
    auto [it, inserted] = this->draw.emplace(sourceKey, Entry{shared});
    if (inserted) {
      observeFinalPsoInsertion(sourceKey);
    }
    this->drawProbe[probeKey] = sourceKey;
    return DrawPipelineLookup{
        .future = shared,
        .handle = internDrawHandleLocked(*this, sourceKey, it->second),
    };
  }
}

std::shared_future<WMT::Reference<WMT::RenderPipelineState>>
Cache::drawPipelineForHandle(core::PsoHandle handle,
                             HandleLookupContext context) {
  if (!handle.valid()) {
    return makeReadyPipelineFuture();
  }
  const std::size_t tableSize = drawSlotTable.size();
  if (handle.slot >= tableSize) {
    logStaleDrawHandle(handle, context, "slot-out-of-range", tableSize);
    return makeReadyPipelineFuture();
  }
  const PsoSlot* slot = drawSlotTable.lookup(handle.slot);
  if (!slot || !slot->occupied || slot->generation != handle.generation) {
    logStaleDrawHandle(handle, context,
                       slot ? (slot->occupied ? "generation-mismatch" : "empty-slot")
                            : "unpublished-slot",
                       tableSize, slot);
    return makeReadyPipelineFuture();
  }
  perf::countPipelineCacheHit(perf::PipelineKind::Draw);
  return slot->entry.future;
}

std::optional<ShaderVariantKey>
Cache::drawPipelineKeyForHandle(core::PsoHandle handle) const noexcept {
  if (!handle.valid()) {
    return std::nullopt;
  }
  const PsoSlot* slot = drawSlotTable.lookup(handle.slot);
  if (!slot || !slot->occupied || slot->generation != handle.generation) {
    return std::nullopt;
  }
  return slot->key;
}

std::shared_future<WMT::Reference<WMT::RenderPipelineState>>
buildPresentPipeline(WMT::Reference<WMT::Device> device, bool opaqueAlpha,
                     WMT::Reference<WMT::BinaryArchive>* archive,
                     const std::string* archivePath) {
  (void)archivePath;
  return submitPipelineBuild([device, opaqueAlpha, archive]() mutable {
    auto vsLib = shaders::makeLibrary(device, shaders::makeTexturedVertexSource(shaders::makeHash("present")));
    auto fsLib = shaders::makeLibrary(device, shaders::makeTexturedFragmentSource(
                                          shaders::makeHash(opaqueAlpha ? "present-opaque" : "present"),
                                          opaqueAlpha));
    if (!vsLib || !fsLib) return WMT::Reference<WMT::RenderPipelineState>{};
    auto vs = metal_direct::newFunctionDirect(vsLib, "dxmt9_vs");
    auto fs = metal_direct::newFunctionDirect(fsLib, "dxmt9_fs");
    WMTRenderPipelineInfo info{};
    info.max_tessellation_factor = 1;
    info.vertex_function = vs.handle;
    info.fragment_function = fs.handle;
    info.raster_sample_count = 1;
    info.colors[0].pixel_format = WMTPixelFormatBGRA8Unorm;
    info.colors[0].write_mask = WMTColorWriteMaskAll;
    info.rasterization_enabled = true;
    WMT::BinaryArchive archiveRef =
        (archive && *archive) ? WMT::BinaryArchive{(*archive).handle} : WMT::BinaryArchive{};
    perf::countPipelineBuild(perf::PipelineKind::Present);
    bool archiveHit = false;
    auto pso = compileRenderPipelineWithArchiveLookup(device, info, archiveRef, archiveHit);
    if (pso && !archiveHit) {
      archive_prewarm::noteArchiveEntryCompiled();
    }
    if (pso) {
      @autoreleasepool {
        metal_direct::setPipelineLabelDirect(
            pso, [NSString stringWithFormat:@"pso_present_%s",
                                            opaqueAlpha ? "opaque" : "alpha"]);
      }
    }
    return pso;
  });
}

std::shared_future<WMT::Reference<WMT::RenderPipelineState>>
buildGammaApplyPresentPipeline(WMT::Reference<WMT::Device> device, bool opaqueAlpha,
                               WMT::Reference<WMT::BinaryArchive>* archive,
                               const std::string* archivePath) {
  (void)archivePath;
  return submitPipelineBuild([device, opaqueAlpha, archive]() mutable {
    auto vsLib = shaders::makeLibrary(device, shaders::makeTexturedVertexSource(shaders::makeHash("present-gamma")));
    auto fsLib = shaders::makeLibrary(device, shaders::makeGammaApplyFragmentSource(
                                          shaders::makeHash(opaqueAlpha ? "present-gamma-opaque" : "present-gamma"),
                                          opaqueAlpha));
    if (!vsLib || !fsLib) return WMT::Reference<WMT::RenderPipelineState>{};
    auto vs = metal_direct::newFunctionDirect(vsLib, "dxmt9_vs");
    auto fs = metal_direct::newFunctionDirect(fsLib, "dxmt9_fs");
    WMTRenderPipelineInfo info{};
    info.max_tessellation_factor = 1;
    info.vertex_function = vs.handle;
    info.fragment_function = fs.handle;
    info.raster_sample_count = 1;
    info.colors[0].pixel_format = WMTPixelFormatBGRA8Unorm;
    info.colors[0].write_mask = WMTColorWriteMaskAll;
    info.rasterization_enabled = true;
    WMT::BinaryArchive archiveRef =
        (archive && *archive) ? WMT::BinaryArchive{(*archive).handle} : WMT::BinaryArchive{};
    perf::countPipelineBuild(perf::PipelineKind::Present);
    bool archiveHit = false;
    auto pso = compileRenderPipelineWithArchiveLookup(device, info, archiveRef, archiveHit);
    if (pso && !archiveHit) {
      archive_prewarm::noteArchiveEntryCompiled();
    }
    if (pso) {
      @autoreleasepool {
        metal_direct::setPipelineLabelDirect(
            pso, [NSString stringWithFormat:@"pso_present_gamma_%s",
                                            opaqueAlpha ? "opaque" : "alpha"]);
      }
    }
    return pso;
  });
}

std::shared_future<WMT::Reference<WMT::RenderPipelineState>>
Cache::getOrBuildDrawPipelineForState(WMT::Reference<WMT::Device> device,
                                      const core::BackendLimits& limits,
                                      resources::Pool& pool,
                                      core::FlatDrawStateView state,
                                      WMT::Reference<WMT::BinaryArchive>* archive,
                                      const std::string* archivePath,
                                      bool tileFfpMode,
                                      bool argbufHybridMode,
                                      bool argbufResourceArray,
                                      bool argbufDirectCbufMode,
                                      bool disableAlphaBlend,
                                      std::optional<bool> forceTextureWhiteOverride,
                                      bool fragmentlessDepthOnly) {
  return getOrBuildDrawPipelineHandleForState(
      device, limits, pool, state, archive, archivePath, tileFfpMode,
      argbufHybridMode, argbufResourceArray, argbufDirectCbufMode,
      disableAlphaBlend,
      forceTextureWhiteOverride, fragmentlessDepthOnly).future;
}

ResolvedDrawPipelineState
Cache::resolveDrawPipelineState(const core::BackendLimits& limits,
                                resources::Pool& pool,
                                core::FlatDrawStateView state,
                                bool tileFfpMode,
                                bool argbufHybridMode,
                                bool argbufResourceArray,
                                bool argbufDirectCbufMode,
                                bool disableAlphaBlend,
                                std::optional<bool> forceTextureWhiteOverride,
                                bool fragmentlessDepthOnly) {
  std::array<u32, core::kMaxRenderTargets> colorFormats{};
  std::array<BlendAttachmentKey, core::kMaxRenderTargets> blendAttachments{};
  u32 depthFormat = 0;
  u32 stencilFormat = 0;
  {
    ScopedPerfCounter scope(
        perf::countEncodeSlotPsoPrefetchDrawResolveFormatCpuTime);
    const bool srgbWrite =
        core::flatStateOr(state.hot->renderStates, core::RS_SRGB_WRITE_ENABLE, 0u) != 0;
    auto resolvePixelFormat = [&](core::Handle handle) -> u32 {
      if (!handle) {
        return 0;
      }
      if (auto* surface = pool.findSurface(handle.value); surface) {
        return static_cast<u32>(
            dxmt9::convert::toPixelFormat(surface->desc.format, limits, srgbWrite));
      }
      return 0;
    };

    blendAttachments =
        detail::makeBlendAttachmentKeys(state, debugForceVisibleDraw(), disableAlphaBlend);
    for (std::size_t i = 0; i < core::kMaxRenderTargets; ++i) {
      colorFormats[i] = resolvePixelFormat(state.hot->colorAttachments[i].handle);
      blendAttachments[i].pixelFormat = colorFormats[i];
      blendAttachments[i] =
          detail::canonicalizeBlendAttachmentKey(blendAttachments[i]);
    }
    if (state.hot->depthStencil.handle) {
      if (auto* surface = pool.findSurface(state.hot->depthStencil.handle.value);
          surface && surface->desc.depthStencil) {
        const auto pixelFormat =
            static_cast<u32>(dxmt9::convert::toPixelFormat(surface->desc.format, limits));
        depthFormat =
            dxmt9::convert::formatHasDepthAspect(surface->desc.format) ? pixelFormat : 0u;
        stencilFormat =
            dxmt9::convert::formatHasStencilAspect(surface->desc.format) ? pixelFormat : 0u;
      }
    }
  }
  bool forceTextureWhiteForDebug = false;
  ShaderVariantKey key{};
  {
    ScopedPerfCounter scope(
        perf::countEncodeSlotPsoPrefetchDrawResolveVariantKeyCpuTime);
    forceTextureWhiteForDebug =
        forceTextureWhiteOverride.value_or(envFlag("DXMT_FORCE_TEXTURE_WHITE"));
    key = makeShaderVariantKey(
        state, colorFormats, blendAttachments, depthFormat, stencilFormat,
        forceTextureWhiteOverride, tileFfpMode);
    key.fetch4SamplerMask = fetch4SamplerMaskForDraw(pool, state, key.textureMask);
    if (key.fetch4SamplerMask != 0u) {
      key.hash = mix(mix(key.hash, 0x666574636834ull), key.fetch4SamplerMask);
    }
    key.sampledDepthTextureMask =
        sampledDepthTextureMaskForDraw(pool, state, key.textureMask,
                                       key.fetch4SamplerMask);
    if (key.sampledDepthTextureMask != 0u) {
      key.hash = mix(mix(key.hash, 0x64657074685f6d61ull),
                     key.sampledDepthTextureMask);
    }
    // R-BACK-13.3: stamp the tile-FFP-mode bit onto the variant key so the
    // tile-stage and fragment-stage variants share an FFPKeyPS but land in
    // distinct cache entries.
    key.tileFfpMode = tileFfpMode;
    // R-BACK-12.22 / 12.23: stamp the argbuf-hybrid-mode bit so Stage 1
    // and Stage 2 variants of the same shader compile separate PSOs.
    key.argbufHybridMode = argbufHybridMode;
    // R-BACK-12.22..12.26 (resource-array sub-mode): stamp the sub-bit only
    // alongside argbufHybridMode so a stray true can never select the
    // resource-array prelude on a Stage 1 PSO.
    key.argbufResourceArray =
        argbufHybridMode && argbufResourceArray &&
        key.sampledDepthTextureMask == 0u &&
        resourceArrayTextureBindingEligibleForDraw(pool, state, key.textureMask);
    key.argbufDirectCbufMode =
        argbufHybridMode && !key.argbufResourceArray && argbufDirectCbufMode;
  }
  drawshader::ShaderSourceContext shaderSource{};
  {
    ScopedPerfCounter scope(
        perf::countEncodeSlotPsoPrefetchDrawResolveShaderContextCpuTime);
    shaderSource =
        drawshader::makeShaderSourceContext(state.shaderContext(), *state.hot);
    // R-BACK-12.22..12.26 MSL routing — propagate the variant key bit into
    // the source-emitter context so FFP and DXBC->MSL bodies read uniforms
    // through `ArgbufLayout` at slot 30 instead of slots 0/3.
    shaderSource.argbufHybridMode = argbufHybridMode;
    shaderSource.argbufDirectCbufMode = key.argbufDirectCbufMode;
    // R-BACK-12.22..12.26 (resource-array sub-mode): propagate the sub-bit so
    // the emitters route texture/sampler reads through the slot-30 argbuf
    // arrays + alias block. Mirrors the key bit exactly.
    shaderSource.argbufResourceArray = key.argbufResourceArray;
    // gap_d3d9 B.3: propagate the LOD-bias gate bit so the FFP and DXBC->MSL
    // emitters declare the slot-4 SamplerLodBias param + thread bias() only when
    // a sampler carries a non-zero LOD bias. makeShaderVariantKey already
    // computed key.samplerLodBias from the same predicate the encoder bind reads.
    shaderSource.samplerLodBias = key.samplerLodBias;
    shaderSource.fetch4SamplerMask = key.fetch4SamplerMask;
    shaderSource.sampledDepthTextureMask = key.sampledDepthTextureMask;
    shaderSource.stripAlphaTestForDebug = envFlag("DXMT_DISABLE_ALPHA_TEST");
    shaderSource.stripFogForDebug = envFlag("DXMT_DISABLE_FOG");
    shaderSource.forceTextureWhiteForDebug = forceTextureWhiteForDebug;
    shaderSource.forceTextureWhiteSamplerMaskForDebug =
        debug::forceTextureWhiteSamplerMask();
    shaderSource.forceSampledDepthWhiteForDebug =
        envFlag("DXMT_FORCE_SAMPLED_DEPTH_WHITE");
  }
  {
    ScopedPerfCounter scope(
        perf::countEncodeSlotPsoPrefetchDrawResolveX8AlphaCpuTime);
    stampX8AlphaOneTextureMask(
        key, shaderSource,
        x8AlphaOneTextureMask(pool, *state.hot, key.textureMask));
  }
  {
    ScopedPerfCounter scope(
        perf::countEncodeSlotPsoPrefetchDrawResolveVsoutLayoutCpuTime);
    shaderSource.vsOutLayout = drawshader::resolveVSOutLayoutForShaderPair(shaderSource);
    key.vsOutLayoutKey = shaders::vsoutLayoutKey(shaderSource.vsOutLayout);
  }
  if (fragmentlessDepthOnly) {
    ScopedPerfCounter scope(
        perf::countEncodeSlotPsoPrefetchDrawResolveFragmentlessCpuTime);
    // H228: alpha test left the variant key, so the reject predicate reads
    // the same single-source state predicate the key bit used to carry.
    const bool alphaTestEnabled =
        state::fragmentAlphaTestEnabled(state.hot->renderStates);
    const char* rejectReason = nullptr;
    if (tileFfpMode) {
      rejectReason = "tile-ffp-mode";
    } else if (alphaTestEnabled) {
      rejectReason = "alpha-test";
    } else if (key.alphaToCoverage) {
      rejectReason = "alpha-to-coverage";
    } else if (!fragmentlessDepthOnlyShaderSafe(shaderSource)) {
      rejectReason = "fragment-side-effect";
    }
    fragmentlessDepthOnly = rejectReason == nullptr;
    if (fragmentlessDepthOnly &&
        !debug::probeFragmentlessDepthOnlyKeepVSOut()) {
      shaderSource.vsOutLayout = shaders::positionOnlyVSOutLayout();
      key.vsOutLayoutKey = shaders::vsoutLayoutKey(shaderSource.vsOutLayout);
    }
    key.fragmentlessDepthOnly = fragmentlessDepthOnly;
    logFragmentlessDepthOnlyProbeDecision(
        key, alphaTestEnabled, fragmentlessDepthOnly,
        fragmentlessDepthOnly
            ? (debug::probeFragmentlessDepthOnlyKeepVSOut()
                   ? "accepted-keep-vsout"
                   : "accepted")
            : rejectReason);
  }
  key.fragmentlessDepthOnly = fragmentlessDepthOnly;
  shaderSource.fragmentlessDepthOnly = fragmentlessDepthOnly;
  return ResolvedDrawPipelineState{
      .key = key,
      .shaderSource = std::move(shaderSource),
  };
}

DrawPipelineLookup
Cache::getOrBuildDrawPipelineHandleForState(WMT::Reference<WMT::Device> device,
                                            const core::BackendLimits& limits,
                                            resources::Pool& pool,
                                            core::FlatDrawStateView state,
                                            WMT::Reference<WMT::BinaryArchive>* archive,
                                            const std::string* archivePath,
                                            bool tileFfpMode,
                                            bool argbufHybridMode,
                                            bool argbufResourceArray,
                                            bool argbufDirectCbufMode,
                                            bool disableAlphaBlend,
                                            std::optional<bool> forceTextureWhiteOverride,
                                            bool fragmentlessDepthOnly) {
  auto resolved = resolveDrawPipelineState(
      limits, pool, state, tileFfpMode, argbufHybridMode, argbufResourceArray,
      argbufDirectCbufMode, disableAlphaBlend, forceTextureWhiteOverride,
      fragmentlessDepthOnly);
  return getOrBuildDrawPipelineHandle(device, resolved.key,
                                      std::move(resolved.shaderSource), archive,
                                      archivePath);
}

std::shared_future<WMT::Reference<WMT::RenderPipelineState>>
Cache::getOrBuildTileFfpBaseColorPipelineForState(WMT::Reference<WMT::Device> device,
                                                  const core::BackendLimits& limits,
                                                  resources::Pool& pool,
                                                  core::FlatDrawStateView state,
                                                  WMT::Reference<WMT::BinaryArchive>* archive,
                                                  const std::string* archivePath,
                                                  std::optional<bool> forceTextureWhiteOverride) {
  return getOrBuildTileFfpBaseColorPipelineHandleForState(
      device, limits, pool, state, archive, archivePath,
      forceTextureWhiteOverride).future;
}

DrawPipelineLookup
Cache::getOrBuildTileFfpBaseColorPipelineHandleForState(
    WMT::Reference<WMT::Device> device,
    const core::BackendLimits& limits,
    resources::Pool& pool,
    core::FlatDrawStateView state,
    WMT::Reference<WMT::BinaryArchive>* archive,
    const std::string* archivePath,
    std::optional<bool> forceTextureWhiteOverride) {
  // R-BACK-13.1 — assemble the same render-pipeline key as the portable
  // fragment path, then re-stamp it for the base-colour tile-FFP sub-variant:
  //   * tileFfpBaseColor = true   -> distinct cache slot + source-strip gate
  //   * tileFfpMode       = false -> this is an ordinary fragment PSO, not the
  //                                  tile-descriptor build
  //   * alphaToCoverage   = false -> the base draw must write every covered
  //                                  fragment so the tile kernel can post-
  //                                  process it; A2C belongs to the tile pass
  // and turn on stripFogAlphaTestForTileBase in the emitter context so
  // makeFfpPixelSource drops the fog blend and the alpha-test discard.
  const bool srgbWrite =
      core::flatStateOr(state.hot->renderStates, core::RS_SRGB_WRITE_ENABLE, 0u) != 0;
  auto resolvePixelFormat = [&](core::Handle handle) -> u32 {
    if (!handle) {
      return 0;
    }
    if (auto* surface = pool.findSurface(handle.value); surface) {
      return static_cast<u32>(
          dxmt9::convert::toPixelFormat(surface->desc.format, limits, srgbWrite));
    }
    return 0;
  };

  std::array<u32, core::kMaxRenderTargets> colorFormats{};
  auto blendAttachments = detail::makeBlendAttachmentKeys(state, debugForceVisibleDraw());
  for (std::size_t i = 0; i < core::kMaxRenderTargets; ++i) {
    colorFormats[i] = resolvePixelFormat(state.hot->colorAttachments[i].handle);
    blendAttachments[i].pixelFormat = colorFormats[i];
    blendAttachments[i] =
        detail::canonicalizeBlendAttachmentKey(blendAttachments[i]);
  }
  u32 depthFormat = 0;
  u32 stencilFormat = 0;
  if (state.hot->depthStencil.handle) {
    if (auto* surface = pool.findSurface(state.hot->depthStencil.handle.value);
        surface && surface->desc.depthStencil) {
      const auto pixelFormat =
          static_cast<u32>(dxmt9::convert::toPixelFormat(surface->desc.format, limits));
      depthFormat = dxmt9::convert::formatHasDepthAspect(surface->desc.format) ? pixelFormat : 0u;
      stencilFormat =
          dxmt9::convert::formatHasStencilAspect(surface->desc.format) ? pixelFormat : 0u;
    }
  }
  const bool forceTextureWhiteForDebug =
      forceTextureWhiteOverride.value_or(envFlag("DXMT_FORCE_TEXTURE_WHITE"));
  auto key = makeShaderVariantKey(
      state, colorFormats, blendAttachments, depthFormat, stencilFormat,
      forceTextureWhiteOverride);
  key.fetch4SamplerMask = fetch4SamplerMaskForDraw(pool, state, key.textureMask);
  if (key.fetch4SamplerMask != 0u) {
    key.hash = mix(mix(key.hash, 0x666574636834ull), key.fetch4SamplerMask);
  }
  key.sampledDepthTextureMask =
      sampledDepthTextureMaskForDraw(pool, state, key.textureMask,
                                     key.fetch4SamplerMask);
  if (key.sampledDepthTextureMask != 0u) {
    key.hash = mix(mix(key.hash, 0x64657074685f6d61ull),
                   key.sampledDepthTextureMask);
  }
  // The resource-array ABI is homogeneous texture2d<float>; depth resources
  // must use the direct lane until a depth-array ABI is proven.
  key.argbufResourceArray = false;
  key.tileFfpMode = false;
  key.tileFfpBaseColor = true;
  // A2C is applied by the tile pass (or, where the tile kernel cannot, the
  // draw stays portable via selectTileFfpForPass). The base draw must not
  // alpha-to-coverage, so force the descriptor bit off for this sub-variant.
  key.alphaToCoverage = false;
  drawshader::ShaderSourceContext shaderSource =
      drawshader::makeShaderSourceContext(state.shaderContext(), *state.hot);
  shaderSource.samplerLodBias = key.samplerLodBias;
  shaderSource.fetch4SamplerMask = key.fetch4SamplerMask;
  shaderSource.sampledDepthTextureMask = key.sampledDepthTextureMask;
  shaderSource.stripAlphaTestForDebug = envFlag("DXMT_DISABLE_ALPHA_TEST");
  shaderSource.stripFogForDebug = envFlag("DXMT_DISABLE_FOG");
  shaderSource.forceTextureWhiteForDebug = forceTextureWhiteForDebug;
  shaderSource.forceTextureWhiteSamplerMaskForDebug =
      debug::forceTextureWhiteSamplerMask();
  shaderSource.forceSampledDepthWhiteForDebug =
      envFlag("DXMT_FORCE_SAMPLED_DEPTH_WHITE");
  stampX8AlphaOneTextureMask(
      key, shaderSource,
      x8AlphaOneTextureMask(pool, *state.hot, key.textureMask));
  // R-BACK-13.1: drop fog blend + alpha-test discard from the emitted FFP
  // fragment; the tile kernel re-applies them over the rasterized base colour.
  shaderSource.stripFogAlphaTestForTileBase = true;
  shaderSource.vsOutLayout = drawshader::resolveVSOutLayoutForShaderPair(shaderSource);
  key.vsOutLayoutKey = shaders::vsoutLayoutKey(shaderSource.vsOutLayout);
  return getOrBuildDrawPipelineHandle(device, key, std::move(shaderSource),
                                      archive, archivePath);
}

TileFfpSelection classifyTileFfpForPass(core::FlatDrawStateView state, bool supportsApple3) {
  // R-BACK-13.5: tile-FFP is unconditionally off on non-Apple3.
  if (!supportsApple3) {
    return TileFfpSelection{TileFfpDecision::Portable, TileFfpFallbackReason::GpuFamily};
  }
  // Tile path only applies when the pixel shader is the fixed-function
  // FFP. A programmable shader has no FFP key to translate; portable.
  if (!state.hasShaderContext()) {
    return TileFfpSelection{TileFfpDecision::Portable, TileFfpFallbackReason::NotFfp};
  }
  const auto& shader = state.shaderContext();
  if (shader.pixelShader.kind != core::ShaderRef::Kind::FixedFunctionPixel ||
      !shader.pixelShader.pixelKey.has_value()) {
    return TileFfpSelection{TileFfpDecision::Portable, TileFfpFallbackReason::NotFfp};
  }
  if (shader.vertexShader.kind == core::ShaderRef::Kind::FixedFunctionVertex &&
      shader.vertexShader.vertexKey.has_value() &&
      (shader.vertexShader.vertexKey->vertexBlend != 0 ||
       shader.vertexShader.vertexKey->indexedVertexBlend)) {
    return TileFfpSelection{
        TileFfpDecision::Portable,
        TileFfpFallbackReason::UnsupportedState,
    };
  }
  for (const auto& texture : state.hot->textures) {
    if (texture) {
      // The current tile-FFP kernel is a tile-memory alpha/fog transform,
      // not a replacement for a full fragment shader with interpolated
      // texcoords and texture sampling. Keep textured FFP draws on the
      // portable fragment path until tile/portable readback equality exists.
      return TileFfpSelection{
          TileFfpDecision::Portable,
          TileFfpFallbackReason::UnsupportedState,
      };
    }
  }
  const auto& key = *shader.pixelShader.pixelKey;
  const auto& rs = state.hot->renderStates;
  if (state.hot->colorAttachments[0].sampleCount > 1u &&
      core::flatStateOr(rs, core::RS_MULTISAMPLE_MASK, 0xffffffffu) !=
          0xffffffffu) {
    return TileFfpSelection{TileFfpDecision::Portable,
                            TileFfpFallbackReason::UnsupportedState};
  }
  // RS_ALPHA_REF holds a 0..255 D3D9 byte. Normalize so the precision
  // boundary check uses the same float space as the shader.
  const u32 alphaRefRaw = core::flatStateOr(rs, core::RS_ALPHA_REF, 0u);
  const float alphaRefNorm = static_cast<float>(alphaRefRaw & 0xffu) / 255.0f;
  // R-BACK-13.7: A2C with PS-emitted alpha-test cannot be replicated
  // tile-side. Pull the bit from the same render-state slot the
  // ShaderVariantKey uses so the selector stays consistent with the PSO
  // key.
  // R-FORMAT-13: A2C is driven by the D3DRS_ADAPTIVETESS_Y FOURCC hack. Read
  // the same render-state slot makeShaderVariantKey uses so the tile-FFP
  // selector stays consistent with the PSO key: the ATOC token and the ATI
  // A2M1 alias enable it; 0 / A2M0 / any other value leave it disabled.
  const u32 adaptiveTessY = core::flatStateOr(rs, core::RS_ADAPTIVETESS_Y, 0u);
  const bool a2c =
      adaptiveTessY == core::kFourCcAtoc || adaptiveTessY == core::kFourCcA2M1;
  auto eligibility = ffp::classifyTileFfpEligibility(key, alphaRefNorm, a2c);
  switch (eligibility) {
    case ffp::TileFfpEligibility::Eligible:
      // The genuinely-eligible draw takes the tile lane under both `auto`
      // and `force` (`mode` is intentionally not re-checked here — there is
      // no soft heuristic left to override at this point).
      return TileFfpSelection{TileFfpDecision::Tile, TileFfpFallbackReason::None};
    case ffp::TileFfpEligibility::IneligiblePrecision:
      // R-BACK-13.* `force` deliberately does NOT promote a precision-unsafe
      // draw (alpha-ref out of [0,1] / Exp|Exp2 fog) to the tile lane — the
      // tile kernel cannot reproduce it bit-identically, so forcing it would
      // mis-emit. Stay portable even under DXMT9_TILE_FFP=force.
      return TileFfpSelection{TileFfpDecision::Portable, TileFfpFallbackReason::Precision};
    case ffp::TileFfpEligibility::IneligibleUnsupportedState:
      // Likewise A2C-with-alpha-test cannot be replicated tile-side; not
      // forceable.
      return TileFfpSelection{TileFfpDecision::Portable, TileFfpFallbackReason::UnsupportedState};
  }
  // Unreachable: classifyTileFfpEligibility is total over the enum.
  return TileFfpSelection{TileFfpDecision::Portable, TileFfpFallbackReason::Precision};
}

TileFfpSelection selectTileFfpForPass(core::FlatDrawStateView state, bool supportsApple3) {
  // R-BACK-13.* DXMT9_TILE_FFP escape hatch (off|auto|force). Both
  // non-diagnostic spellings fail closed to portable until the tile path can
  // preserve draw coverage and the pre-draw attachment value. The current tile
  // kernel is an attachment-wide post-process: it fogs uncovered pixels and cannot undo the
  // base-colour write when alpha-test rejects a fragment. `force` remains the
  // diagnostic route used by focused GPU fixtures and deliberately does not
  // bypass the genuine capability/shape/precision gates below.
  const TileFfpModeOverride mode = tileFfpModeOverride();
  if (mode != TileFfpModeOverride::Force) {
    return TileFfpSelection{TileFfpDecision::Portable, TileFfpFallbackReason::None};
  }
  return classifyTileFfpForPass(state, supportsApple3);
}


bool resolveArgbufDirectCbufEnabled(const char* envValue) noexcept {
  if (!envValue) {
    return true;
  }
  return envValue[0] != '\0' && std::strcmp(envValue, "0") != 0;
}

bool argbufDirectCbufEnabled() noexcept {
  return argbufDirectCbufEnvEnabled();
}

ShaderVariantKey makeShaderVariantKey(core::FlatDrawStateView state,
                                       std::span<const u32> colorFormats,
                                       std::span<const BlendAttachmentKey> blendAttachments,
                                       u32 depthFormat,
                                       u32 stencilFormat,
                                       std::optional<bool> forceTextureWhiteOverride,
                                       bool tileFfpMode) {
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
  const auto layout =
      vertexShader.kind == core::ShaderRef::Kind::FixedFunctionVertex
          ? ffp::decodeFixedFunctionVertexLayout(vertexDecl)
          : std::optional<ffp::FixedFunctionVertexLayout>{};
  const u64 layoutHash = layout ? layout->hash : ffp::hashVertexDeclaration(vertexDecl);
  const u64 pixelBackendIdentity =
      detail::makeBackendShaderIdentityHash(pixelShader, tileFfpMode);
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
      vertexElementLayoutHash =
          mixDiagnosticAxis(vertexElementLayoutHash, element.stream);
      vertexElementLayoutHash =
          mixDiagnosticAxis(vertexElementLayoutHash, element.offset);
      vertexElementLayoutHash =
          mixDiagnosticAxis(vertexElementLayoutHash, element.type);
      vertexElementLayoutHash =
          mixDiagnosticAxis(vertexElementLayoutHash, element.method);
      vertexElementLayoutHash =
          mixDiagnosticAxis(vertexElementLayoutHash, element.usage);
      vertexElementLayoutHash =
          mixDiagnosticAxis(vertexElementLayoutHash, element.usageIndex);
    }
    u64 extraStreamOffsetsHash = kDiagnosticFnvOffset;
    u64 extraStreamStridesHash = kDiagnosticFnvOffset;
    for (std::size_t stream = 1; stream < vertexDecl.streams.size(); ++stream) {
      extraStreamOffsetsHash =
          mixDiagnosticAxis(extraStreamOffsetsHash,
                            vertexDecl.streams[stream].offset);
      extraStreamStridesHash =
          mixDiagnosticAxis(extraStreamStridesHash,
                            vertexDecl.streams[stream].stride);
    }
    diagnostics::observePsoBackendIdentityAxes(
        diagnostics::PsoBackendIdentityAxes{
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
  key.hash = vertexShader.hash ^
             (pixelBackendIdentity << 1) ^
             hot.clipPlaneMask ^ depthFormat ^
             (stencilFormat << 1) ^ (layoutHash << 1) ^ vertexDecl.fvf;
  key.textureMask =
      drawshader::activeFragmentTextureMaskForShader(pixelShader, hot.textureMask);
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
  key.alphaTestActive = state::fragmentAlphaTestEnabled(hot.renderStates);
  // R-FORMAT-13: alpha-to-coverage is driven by the cross-vendor render-state
  // hack on D3DRS_ADAPTIVETESS_Y. Writing the ATOC FOURCC (or the ATI A2M1
  // alias) enables it; 0, the A2M0 alias, or any other value leaves it
  // disabled and reverts the render state to its ordinary meaning. The bit is
  // mixed into ShaderVariantKeyHash, so enabled vs disabled draws hit distinct
  // PSO cache slots, and the backend stamps Metal alphaToCoverageEnabled from
  // it (the getOrBuildDrawPipeline build site sets info.alpha_to_coverage_enabled).
  const u32 adaptiveTessY = core::flatStateOr(hot.renderStates, core::RS_ADAPTIVETESS_Y, 0u);
  key.alphaToCoverage =
      adaptiveTessY == core::kFourCcAtoc || adaptiveTessY == core::kFourCcA2M1;
  // gap_d3d9 B.3: PSO-variant gate for D3DSAMP_MIPMAPLODBIAS. Set from the
  // single predicate so bias-on and bias-off draws hash to distinct PSOs and
  // the slot-4 SamplerLodBias param + bias() sampling are emitted only when a
  // sampler actually carries a non-zero LOD bias. The same predicate gates the
  // encoder's slot-4 bind, keeping declaration and binding in lockstep.
  key.samplerLodBias = state::anySamplerLodBiasNonzero(state);
  key.sampleCount = std::max(1u, hot.colorAttachments[0].sampleCount);
  for (std::size_t i = 0; i < core::kMaxTextureStages; ++i) {
    key.textureTypes[i] =
        core::flatStateOr(hot.textureStageStates[i], core::TSS_TEXTURE_TYPE,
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
      detail::makeBackendShaderIdentityHash(input.pixelShader, input.tileFfpMode);
  key.hash = input.vertexShader.hash ^
             (pixelBackendIdentity << 1) ^
             input.clipPlaneMask ^ input.depthFormat ^
             (input.stencilFormat << 1) ^ (input.declLayoutHash << 1) ^ input.fvf;
  key.textureMask =
      drawshader::activeFragmentTextureMaskForShader(input.pixelShader, input.nonNullTextureMask);
  key.textured = key.textureMask != 0;
  key.linear = false;
  key.clipPlanes = input.clipPlaneMask != 0;
  key.fogActive = state::fragmentFogCouldApply(input.renderStates);
  key.alphaTestActive = stateOr(core::RS_ALPHA_TEST_ENABLE, 0u) != 0u;
  const u32 adaptiveTessY = stateOr(core::RS_ADAPTIVETESS_Y, 0u);
  key.alphaToCoverage =
      adaptiveTessY == core::kFourCcAtoc || adaptiveTessY == core::kFourCcA2M1;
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
  key.sampleCount = std::max(1u, input.sampleCount);
  for (std::size_t i = 0; i < core::kMaxTextureStages; ++i) {
    if (input.boundTexShapes) {
      const std::uint8_t shape = (*input.boundTexShapes)[i];
      key.textureTypes[i] = (shape & 1u) != 0u
          ? static_cast<u32>(static_cast<core::TextureType>((shape >> 1) & 0x7u))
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

}  // namespace dxmt9::pipeline

namespace dxmt9::encoders {
using namespace core;
u32 samplerStateOr(const core::FlatStateSet<core::kMaxSamplerStates>& states,
                   u32 state,
                   u32 fallback) {
  return core::flatStateOr(states, state, fallback);
}
WMTSamplerAddressMode resolveSamplerAddressMode(u32 value) {
  switch (value) {
    case 1u: return WMTSamplerAddressModeRepeat;
    case 2u: return WMTSamplerAddressModeMirrorRepeat;
    case 5u: return WMTSamplerAddressModeMirrorClampToEdge;
    case 4u: return WMTSamplerAddressModeClampToBorderColor;
    case 3u:
    default: return WMTSamplerAddressModeClampToEdge;
  }
}
WMTSamplerBorderColor resolveSamplerBorderColor(u32 value) {
  switch (value) {
    case 0x00000000u: return WMTSamplerBorderColorTransparentBlack;
    case 0xff000000u: return WMTSamplerBorderColorOpaqueBlack;
    case 0xffffffffu: return WMTSamplerBorderColorOpaqueWhite;
    default: return (value >> 24) == 0u ? WMTSamplerBorderColorTransparentBlack : WMTSamplerBorderColorOpaqueBlack;
  }
}
WMTSamplerMinMagFilter resolveSamplerMinMagFilter(u32 value) {
  // D3DTEXF_POINT is 1, LINEAR is 2, and ANISOTROPIC is 3. Metal controls
  // anisotropy separately through max_anisotroy, but still requires the
  // min/mag filter to be linear. Treat every supported value above POINT as
  // linear so D3DTEXF_ANISOTROPIC does not silently degrade to nearest.
  return value > 1u ? WMTSamplerMinMagFilterLinear
                    : WMTSamplerMinMagFilterNearest;
}
WMTSamplerInfo makeSamplerInfo(const core::FlatStateSet<core::kMaxSamplerStates>& states,
                               float lodMinClamp) {
  const auto minFilter = samplerStateOr(states, SAMP_MIN_FILTER, 0u);
  const auto magFilter = samplerStateOr(states, SAMP_MAG_FILTER, 0u);
  const auto mipFilter = samplerStateOr(states, SAMP_MIP_FILTER, 0u);
  const auto addressU = samplerStateOr(states, SAMP_ADDRESS_U, 1u);
  const auto addressV = samplerStateOr(states, SAMP_ADDRESS_V, 1u);
  const auto addressW = samplerStateOr(states, SAMP_ADDRESS_W, 1u);
  const auto borderColor = samplerStateOr(states, SAMP_BORDER_COLOR, 0u);
  const auto maxAnisotropy = samplerStateOr(states, SAMP_MAX_ANISOTROPY, 0u);
  const auto maxMipLevel = samplerStateOr(states, SAMP_MAX_MIP_LEVEL, 0u);
  WMTSamplerInfo info{};
  info.min_filter = resolveSamplerMinMagFilter(minFilter);
  info.mag_filter = resolveSamplerMinMagFilter(magFilter);
  switch (mipFilter) {
    case 2u: info.mip_filter = WMTSamplerMipFilterLinear; break;
    case 1u: info.mip_filter = WMTSamplerMipFilterNearest; break;
    default: info.mip_filter = WMTSamplerMipFilterNotMipmapped; break;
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
  const bool mipFilterNone =
      info.mip_filter == WMTSamplerMipFilterNotMipmapped;
  info.lod_min_clamp = mipFilterNone
                           ? lodMinClamp
                           : std::max(lodMinClamp, static_cast<float>(maxMipLevel));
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
}  // namespace dxmt9::encoders
