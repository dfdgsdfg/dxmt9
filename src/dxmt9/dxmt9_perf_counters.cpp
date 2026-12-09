#include "dxmt9_perf_counters.hpp"
#include "observations/diagnostic_sink.hpp"
#include "dxmt9_cpu_supply_trace.hpp"
#include "dxmt9_wait_trace.hpp"

#include "dxmt9_perf_counters_internal.hpp"
#include "dxmt9_process_memory_observer.hpp"

#include "dxmt9/core.hpp"

#include <array>
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstdint>

#include <mach/mach.h>
#include <mach/mach_vm.h>

namespace dxmt9::perf {
namespace detail {

Counters& counters() {
  static Counters value;
  return value;
}

std::uint64_t load(const std::atomic<std::uint64_t>& value) {
  return value.load(std::memory_order_relaxed);
}

}  // namespace detail

using detail::Counters;
using detail::PercentileRing;
using detail::counters;
using detail::load;

namespace {

thread_local D3D9SnapshotUniformBuildContext
    gD3D9SnapshotUniformBuildContext =
        D3D9SnapshotUniformBuildContext::None;

bool inD3D9SnapshotUniformBuildBatchMissContext() noexcept {
  return gD3D9SnapshotUniformBuildContext ==
      D3D9SnapshotUniformBuildContext::BatchMiss;
}

bool enabledFlag() {
  static const bool value = [] {
    const char* env = std::getenv("DXMT_PERF_COUNTERS");
    return env && env[0] != '\0' && env[0] != '0';
  }();
  return value;
}

bool psoCacheDiagnosticsFlag() {
  static const bool value = [] {
    const char* env = std::getenv("DXMT9_PERF_PSO_CACHE_DIAGNOSTICS");
    return env && env[0] != '\0' && env[0] != '0';
  }();
  return value;
}

std::uint64_t periodicPresentInterval() {
  static const std::uint64_t value = [] {
    const char* env = std::getenv("DXMT_PERF_COUNTERS_PERIODIC_PRESENTS");
    if (!env || env[0] == '\0' || env[0] == '0') {
      return 0ull;
    }
    char* end = nullptr;
    const auto parsed = std::strtoull(env, &end, 10);
    return end != env ? parsed : 0ull;
  }();
  return value;
}

std::uint64_t processMemoryPresentInterval() {
  static const std::uint64_t value = [] {
    const char* env = std::getenv("DXMT9_PERF_PROCESS_MEMORY_PRESENTS");
    if (!env || env[0] == '\0' || env[0] == '0') {
      return 0ull;
    }
    for (const char* c = env; *c != '\0'; ++c) {
      if (*c < '0' || *c > '9') {
        return 0ull;
      }
    }
    errno = 0;
    char* end = nullptr;
    const auto parsed = std::strtoull(env, &end, 10);
    return end != env && *end == '\0' && errno != ERANGE ? parsed : 0ull;
  }();
  return value;
}

std::uint64_t triangleEstimate(std::uint32_t primitiveType, std::uint32_t primitiveCount) {
  switch (primitiveType) {
    case 0:  // PointList
    case 1:  // LineList
    case 2:  // LineStrip
      return 0;
    default:
      return primitiveCount;
  }
}

std::atomic<std::uint64_t>& pipelineHitCounter(Counters& c, PipelineKind kind) {
  switch (kind) {
    case PipelineKind::Draw:
      return c.pipelineHitDraw;
    case PipelineKind::Fill:
      return c.pipelineHitFill;
    case PipelineKind::Stretch:
      return c.pipelineHitStretch;
    case PipelineKind::Present:
      return c.pipelineHitDraw;
  }
  return c.pipelineHitDraw;
}

std::atomic<std::uint64_t>& pipelineMissCounter(Counters& c, PipelineKind kind) {
  switch (kind) {
    case PipelineKind::Draw:
      return c.pipelineMissDraw;
    case PipelineKind::Fill:
      return c.pipelineMissFill;
    case PipelineKind::Stretch:
      return c.pipelineMissStretch;
    case PipelineKind::Present:
      return c.pipelineMissDraw;
  }
  return c.pipelineMissDraw;
}

std::atomic<std::uint64_t>& pipelineBuildCounter(Counters& c, PipelineKind kind) {
  switch (kind) {
    case PipelineKind::Draw:
      return c.pipelineBuildDraw;
    case PipelineKind::Fill:
      return c.pipelineBuildFill;
    case PipelineKind::Stretch:
      return c.pipelineBuildStretch;
    case PipelineKind::Present:
      return c.pipelineBuildPresent;
  }
  return c.pipelineBuildDraw;
}
std::atomic<std::uint64_t>& splitReasonCounter(Counters& c, EncoderSplitReason reason) {
  switch (reason) {
    case EncoderSplitReason::Final:
      return c.renderSplitFinal;
    case EncoderSplitReason::RenderTargetChange:
      return c.renderSplitRenderTargetChange;
    case EncoderSplitReason::Hazard:
      return c.renderSplitHazard;
    case EncoderSplitReason::ClearBarrier:
      return c.renderSplitClearBarrier;
    case EncoderSplitReason::SurfaceCopy:
      return c.renderSplitSurfaceCopy;
    case EncoderSplitReason::StretchRect:
      return c.renderSplitStretchRect;
    case EncoderSplitReason::Readback:
      return c.renderSplitReadback;
    case EncoderSplitReason::ColorFill:
      return c.renderSplitColorFill;
    case EncoderSplitReason::Present:
      return c.renderSplitPresent;
    case EncoderSplitReason::PresentAcquire:
      return c.renderSplitPresentAcquire;
    case EncoderSplitReason::TileMidPassIneligible:
      return c.renderSplitTileMidPassIneligible;
    case EncoderSplitReason::OrderedControl:
      return c.renderSplitOrderedControl;
  }
  return c.renderSplitFinal;
}

void ensureRegistered() {
  static const bool registered = [] {
    if (enabledFlag()) {
      std::atexit(detail::report);
    }
    return true;
  }();
  (void)registered;
}

void add(std::atomic<std::uint64_t>& counter, std::uint64_t value = 1) {
  if (!enabled()) {
    return;
  }
  counter.fetch_add(value, std::memory_order_relaxed);
}

// Call only after one outer enabled() decision. Diagnostic batch recorders use
// this to avoid repeating the runtime gate and issuing zero-valued atomics.
void addEnabledNonZero(std::atomic<std::uint64_t>& counter,
                       std::uint64_t value) {
  if (value != 0) {
    counter.fetch_add(value, std::memory_order_relaxed);
  }
}

void addBatchMissUniformBuild(std::atomic<std::uint64_t>& counter,
                              std::uint64_t value = 1) {
  if (!inD3D9SnapshotUniformBuildBatchMissContext()) {
    return;
  }
  add(counter, value);
}

void updateMax(std::atomic<std::uint64_t>& counter, std::uint64_t value) {
  if (!enabled()) {
    return;
  }
  auto current = counter.load(std::memory_order_relaxed);
  while (current < value &&
         !counter.compare_exchange_weak(current, value, std::memory_order_relaxed)) {
  }
}

void updateMin(std::atomic<std::uint64_t>& counter, std::uint64_t value) {
  if (!enabled()) {
    return;
  }
  auto current = counter.load(std::memory_order_relaxed);
  while ((current == 0 || current > value) &&
         !counter.compare_exchange_weak(current, value,
                                        std::memory_order_relaxed)) {
  }
}

void sampleProcessMemory() {
  observations::DiagnosticContext sample;
  task_vm_info_data_t taskInfo{};
  mach_msg_type_number_t taskInfoCount = TASK_VM_INFO_COUNT;
  if (task_info(mach_task_self(), TASK_VM_INFO,
                reinterpret_cast<task_info_t>(&taskInfo),
                &taskInfoCount) != KERN_SUCCESS) {
    add(counters().processMemoryQueryFailures);
    sample.timestamp = sample.generation ? tracing::now_ns() : 0;
    observations::value(observations::Source::ProcessMemory, "sample_status", 0, "bool:sample-failed", sample);
    return;
  }
  // task_info is versioned: never report fields beyond the returned word
  // count, even when the kernel call itself succeeded.
  if (taskInfoCount < TASK_VM_INFO_COUNT) {
    add(counters().processMemoryQueryFailures);
    sample.timestamp = sample.generation ? tracing::now_ns() : 0;
    observations::value(observations::Source::ProcessMemory, "sample_status", 0, "bool:sample-failed", sample);
    return;
  }

  LowAddressMapSummary low4{};
  mach_vm_address_t address = 0;
  natural_t depth = 0;
  while (address < kLow4GiBDomainEnd) {
    mach_vm_size_t size = 0;
    vm_region_submap_info_data_64_t region{};
    mach_msg_type_number_t regionCount = VM_REGION_SUBMAP_INFO_COUNT_64;
    const auto result = mach_vm_region_recurse(
        mach_task_self(), &address, &size, &depth,
        reinterpret_cast<vm_region_recurse_info_t>(&region), &regionCount);
    if (result == KERN_INVALID_ADDRESS) {
      break;
    }
    if (result != KERN_SUCCESS || size == 0) {
      add(counters().processMemoryQueryFailures);
      sample.timestamp = sample.generation ? tracing::now_ns() : 0;
      observations::value(observations::Source::ProcessMemory, "sample_status", 0, "bool:sample-failed", sample);
      return;
    }
    if (region.is_submap) {
      ++depth;
      continue;
    }
    const auto begin = static_cast<std::uint64_t>(address);
    const auto extent = static_cast<std::uint64_t>(size);
    const auto end = extent > std::numeric_limits<std::uint64_t>::max() - begin
        ? std::numeric_limits<std::uint64_t>::max()
        : begin + extent;
    low4 = addLowAddressMappedInterval(low4, begin, end);
    if (!low4.valid || end <= begin) {
      add(counters().processMemoryQueryFailures);
      sample.timestamp = sample.generation ? tracing::now_ns() : 0;
      observations::value(observations::Source::ProcessMemory, "sample_status", 0, "bool:sample-failed", sample);
      return;
    }
    address = static_cast<mach_vm_address_t>(end);
  }
  low4 = finishLowAddressMapSummary(low4);
  if (!low4.valid) {
    add(counters().processMemoryQueryFailures);
    sample.timestamp = sample.generation ? tracing::now_ns() : 0;
    observations::value(observations::Source::ProcessMemory, "sample_status", 0, "bool:sample-failed", sample);
    return;
  }

  auto& c = counters();
  add(c.processMemorySamples);
  c.processMemoryRssBytes.store(taskInfo.resident_size,
                                std::memory_order_relaxed);
  updateMax(c.processMemoryRssPeakBytes, taskInfo.resident_size);
  c.processMemoryVmBytes.store(taskInfo.virtual_size,
                               std::memory_order_relaxed);
  updateMax(c.processMemoryVmPeakBytes, taskInfo.virtual_size);
  c.processMemoryPhysicalFootprintBytes.store(taskInfo.phys_footprint,
                                              std::memory_order_relaxed);
  updateMax(c.processMemoryPhysicalFootprintPeakBytes,
            taskInfo.phys_footprint);
  c.processMemoryLow4MappedBytes.store(low4.mappedBytes,
                                       std::memory_order_relaxed);
  updateMax(c.processMemoryLow4MappedPeakBytes, low4.mappedBytes);
  c.processMemoryLow4LargestGapBytes.store(low4.largestGapBytes,
                                           std::memory_order_relaxed);
  updateMin(c.processMemoryLow4LargestGapMinBytes, low4.largestGapBytes);
  sample.timestamp = sample.generation ? tracing::now_ns() : 0;
  observations::value(observations::Source::ProcessMemory, "sample_status", 1, "bool:sample-valid", sample);
  observations::value(observations::Source::ProcessMemory, "rss", taskInfo.resident_size, "bytes:sample", sample);
  observations::value(observations::Source::ProcessMemory, "vm", taskInfo.virtual_size, "bytes:sample", sample);
  observations::value(observations::Source::ProcessMemory, "physical_footprint", taskInfo.phys_footprint, "bytes:sample", sample);
  observations::value(observations::Source::ProcessMemory, "low4_mapped", low4.mappedBytes, "bytes:sample", sample);
  observations::value(observations::Source::ProcessMemory, "low4_largest_gap", low4.largestGapBytes, "bytes:sample", sample);
}
void store(std::atomic<std::uint64_t>& counter, std::uint64_t value) {
  if (!enabled()) {
    return;
  }
  counter.store(value, std::memory_order_relaxed);
}

void recordRing(PercentileRing& ring, std::uint64_t nanoseconds) {
  if (!enabled()) {
    return;
  }
  ring.record(nanoseconds);
}

}  // namespace

bool enabled() {
  ensureRegistered();
  return enabledFlag();
}

ScopedD3D9SnapshotUniformBuildContext::ScopedD3D9SnapshotUniformBuildContext(
    D3D9SnapshotUniformBuildContext context) noexcept
    : previous_(gD3D9SnapshotUniformBuildContext) {
  gD3D9SnapshotUniformBuildContext = context;
}

ScopedD3D9SnapshotUniformBuildContext::~ScopedD3D9SnapshotUniformBuildContext() {
  gD3D9SnapshotUniformBuildContext = previous_;
}
void countCompatibilityDrawBatchPublished(std::uint64_t draws) {
  if (!enabled()) return;
  add(counters().compatDrawBatchesPublished);
  addEnabledNonZero(counters().compatDrawBatchDraws, draws);
  if (draws > 1u) add(counters().compatDrawBatchMultiDrawBatches);
  updateMax(counters().compatDrawBatchMaxDraws, draws);
}

void countCompatibilityDrawBatchDecision(
    core::CompatibilityDrawBatchAdmission admission,
    core::CompatibilityDrawBatchCut cut) {
  if (!enabled()) return;
  switch (admission) {
  case core::CompatibilityDrawBatchAdmission::Start:
    add(counters().compatDrawBatchStarts);
    break;
  case core::CompatibilityDrawBatchAdmission::Extend:
    add(counters().compatDrawBatchExtends);
    break;
  case core::CompatibilityDrawBatchAdmission::FlushAndStart:
    add(counters().compatDrawBatchStarts);
    break;
  case core::CompatibilityDrawBatchAdmission::Unbatchable:
    add(counters().compatDrawBatchUnbatchedDraws);
    break;
  case core::CompatibilityDrawBatchAdmission::Count:
    break;
  }
  switch (cut) {
  case core::CompatibilityDrawBatchCut::Identity:
    add(counters().compatDrawBatchCutIdentity);
    break;
  case core::CompatibilityDrawBatchCut::Capacity:
    add(counters().compatDrawBatchCutCapacity);
    break;
  case core::CompatibilityDrawBatchCut::Unbatchable:
    add(counters().compatDrawBatchCutUnbatchable);
    break;
  case core::CompatibilityDrawBatchCut::None:
  case core::CompatibilityDrawBatchCut::Count:
    break;
  }
}

void countRingArenaHeapFallback(RingArenaKind kind, std::uint64_t bytes) {
  if (!enabled()) return;
  add(counters().ringArenaHeapFallbackCount);
  add(counters().ringArenaHeapFallbackBytes, bytes);
  switch (kind) {
    case RingArenaKind::Argbuf:
      add(counters().ringArenaHeapFallbackCountArgbuf);
      break;
    case RingArenaKind::LambdaStore:
      add(counters().ringArenaHeapFallbackCountLambda);
      break;
    case RingArenaKind::Staging:
      add(counters().ringArenaHeapFallbackCountStaging);
      break;
    case RingArenaKind::CopyTemp:
      add(counters().ringArenaHeapFallbackCountCopyTemp);
      break;
    case RingArenaKind::Unknown:
      break;
  }
}
void countStretchBlitCopy() {
  add(counters().stretchBlitCopy);
}

void countStretchRenderPass() {
  add(counters().stretchRenderPass);
}

void countStretchFullscreen() {
  add(counters().stretchFullscreen);
}
void countCommandBuffer() {
  add(counters().commandBuffers);
}
void countGpuCommandBufferError() {
  add(counters().gpuCommandBufferErrors);
}

void countMetalBuffer(std::size_t bytes) {
  add(counters().metalBuffers);
  add(counters().metalBufferBytes, static_cast<std::uint64_t>(bytes));
}
void countPipelineBuild() {
  add(counters().pipelineBuilds);
}

void countPipelineCacheHit(PipelineKind kind) {
  add(pipelineHitCounter(counters(), kind));
}

void countPipelineCacheMiss(PipelineKind kind) {
  add(pipelineMissCounter(counters(), kind));
}

void countPipelineBuild(PipelineKind kind) {
  countPipelineBuild();
  add(pipelineBuildCounter(counters(), kind));
}
void recordSourceLibraryEntryCount(std::uint64_t count) {
  if (!enabled()) {
    return;
  }
  counters().sourceLibraryEntries.store(count, std::memory_order_relaxed);
  updateMax(counters().sourceLibraryEntriesMax, count);
}

bool psoCacheDiagnosticsEnabled() {
  return enabled() && psoCacheDiagnosticsFlag();
}

void recordPsoCacheProbeLookup(PsoCacheLookupDisposition disposition) noexcept {
  if (!psoCacheDiagnosticsEnabled()) {
    return;
  }
  auto& c = counters();
  c.psoCacheProbeLookups.fetch_add(1, std::memory_order_relaxed);
  switch (disposition) {
    case PsoCacheLookupDisposition::Hit:
      c.psoCacheProbeHits.fetch_add(1, std::memory_order_relaxed);
      break;
    case PsoCacheLookupDisposition::Miss:
      c.psoCacheProbeMisses.fetch_add(1, std::memory_order_relaxed);
      break;
    case PsoCacheLookupDisposition::Stale:
      c.psoCacheProbeStale.fetch_add(1, std::memory_order_relaxed);
      break;
  }
}

void recordPsoCacheFinalLookup(PsoCacheLookupDisposition disposition,
                               bool hitAfterSource) noexcept {
  if (!psoCacheDiagnosticsEnabled()) {
    return;
  }
  auto& c = counters();
  c.psoCacheFinalLookups.fetch_add(1, std::memory_order_relaxed);
  switch (disposition) {
    case PsoCacheLookupDisposition::Hit:
      c.psoCacheFinalHits.fetch_add(1, std::memory_order_relaxed);
      break;
    case PsoCacheLookupDisposition::Miss:
      c.psoCacheFinalMisses.fetch_add(1, std::memory_order_relaxed);
      break;
    case PsoCacheLookupDisposition::Stale:
      // A final-key stale entry is conservatively classified as a miss. The
      // stale spelling is reserved for the probe table, whose generation
      // check is independently observable.
      c.psoCacheFinalMisses.fetch_add(1, std::memory_order_relaxed);
      break;
  }
  if (hitAfterSource) {
    c.psoCacheFinalHitsAfterSource.fetch_add(1, std::memory_order_relaxed);
  }
}

void recordPsoCacheFinalInsertion() noexcept {
  if (!psoCacheDiagnosticsEnabled()) {
    return;
  }
  counters().psoCacheFinalInsertions.fetch_add(1, std::memory_order_relaxed);
}

void recordPsoCacheSourceGeneration(bool success,
                                    std::uint64_t sourceBytes) noexcept {
  if (!psoCacheDiagnosticsEnabled()) {
    return;
  }
  auto& c = counters();
  c.psoCacheSourceGenerationAttempts.fetch_add(1, std::memory_order_relaxed);
  if (success) {
    c.psoCacheSourceGenerationSuccess.fetch_add(1,
                                                std::memory_order_relaxed);
  } else {
    c.psoCacheSourceGenerationFailure.fetch_add(1,
                                                std::memory_order_relaxed);
  }
  if (sourceBytes != 0) {
    c.psoCacheSourceGenerationBytes.fetch_add(sourceBytes,
                                              std::memory_order_relaxed);
  }
}

void recordPsoCacheSourceLibraryLookup(bool hit, bool insertion) noexcept {
  if (!psoCacheDiagnosticsEnabled()) {
    return;
  }
  auto& c = counters();
  c.psoCacheSourceLibraryLookups.fetch_add(1, std::memory_order_relaxed);
  if (hit) {
    c.psoCacheSourceLibraryHits.fetch_add(1, std::memory_order_relaxed);
  } else {
    c.psoCacheSourceLibraryMisses.fetch_add(1, std::memory_order_relaxed);
  }
  if (insertion) {
    c.psoCacheSourceLibraryInsertions.fetch_add(1,
                                                std::memory_order_relaxed);
  }
}
void recordPsoCacheDiagnosticTrackerOverflow() noexcept {
  if (!psoCacheDiagnosticsEnabled()) {
    return;
  }
  counters().psoCacheDiagnosticTrackerOverflow.fetch_add(
      1, std::memory_order_relaxed);
}

void recordPsoCacheDistinctKeyAxis(PsoCacheKeyAxis axis) noexcept {
  if (!psoCacheDiagnosticsEnabled()) {
    return;
  }
  auto& c = counters();
  std::atomic<std::uint64_t>* counter = nullptr;
  switch (axis) {
    case PsoCacheKeyAxis::SourceTuple:
      counter = &c.psoCacheDistinctSourceTuples;
      break;
    case PsoCacheKeyAxis::BackendIdentity:
      counter = &c.psoCacheDistinctBackendIdentities;
      break;
    case PsoCacheKeyAxis::VertexSource:
      counter = &c.psoCacheDistinctVertexSources;
      break;
    case PsoCacheKeyAxis::FragmentSource:
      counter = &c.psoCacheDistinctFragmentSources;
      break;
    case PsoCacheKeyAxis::TileSource:
      counter = &c.psoCacheDistinctTileSources;
      break;
    case PsoCacheKeyAxis::VsoutShape:
      counter = &c.psoCacheDistinctVsoutShapes;
      break;
    case PsoCacheKeyAxis::TextureMask:
      counter = &c.psoCacheDistinctTextureMasks;
      break;
    case PsoCacheKeyAxis::TextureTypes:
      counter = &c.psoCacheDistinctTextureTypes;
      break;
    case PsoCacheKeyAxis::SampledDepthShape:
      counter = &c.psoCacheDistinctSampledDepthShapes;
      break;
    case PsoCacheKeyAxis::Fetch4Shape:
      counter = &c.psoCacheDistinctFetch4Shapes;
      break;
    case PsoCacheKeyAxis::X8Shape:
      counter = &c.psoCacheDistinctX8Shapes;
      break;
    case PsoCacheKeyAxis::SampleCount:
      counter = &c.psoCacheDistinctSampleCounts;
      break;
    case PsoCacheKeyAxis::ColorFormatShape:
      counter = &c.psoCacheDistinctColorFormatShapes;
      break;
    case PsoCacheKeyAxis::BlendShape:
      counter = &c.psoCacheDistinctBlendShapes;
      break;
    case PsoCacheKeyAxis::DepthStencilShape:
      counter = &c.psoCacheDistinctDepthStencilShapes;
      break;
    case PsoCacheKeyAxis::ModeBits:
      counter = &c.psoCacheDistinctModeBits;
      break;
  }
  counter->fetch_add(1, std::memory_order_relaxed);
}

void recordPsoBackendDistinctIdentityAxis(
    PsoBackendIdentityAxis axis) noexcept {
  if (!psoCacheDiagnosticsEnabled()) {
    return;
  }
  auto& c = counters();
  std::atomic<std::uint64_t>* counter = nullptr;
  switch (axis) {
    case PsoBackendIdentityAxis::VertexShader:
      counter = &c.psoBackendDistinctVertexShaderIdentities;
      break;
    case PsoBackendIdentityAxis::PixelShader:
      counter = &c.psoBackendDistinctPixelShaderIdentities;
      break;
    case PsoBackendIdentityAxis::ClipPlaneMask:
      counter = &c.psoBackendDistinctClipPlaneMasks;
      break;
    case PsoBackendIdentityAxis::VertexLayout:
      counter = &c.psoBackendDistinctVertexLayouts;
      break;
    case PsoBackendIdentityAxis::VertexElementLayout:
      counter = &c.psoBackendDistinctVertexElementLayouts;
      break;
    case PsoBackendIdentityAxis::Stream0Offset:
      counter = &c.psoBackendDistinctStream0Offsets;
      break;
    case PsoBackendIdentityAxis::ExtraStreamOffsets:
      counter = &c.psoBackendDistinctExtraStreamOffsetShapes;
      break;
    case PsoBackendIdentityAxis::Stream0Stride:
      counter = &c.psoBackendDistinctStream0Strides;
      break;
    case PsoBackendIdentityAxis::ExtraStreamStrides:
      counter = &c.psoBackendDistinctExtraStreamStrideShapes;
      break;
    case PsoBackendIdentityAxis::Fvf:
      counter = &c.psoBackendDistinctFvfs;
      break;
    case PsoBackendIdentityAxis::DepthFormat:
      counter = &c.psoBackendDistinctDepthFormats;
      break;
    case PsoBackendIdentityAxis::StencilFormat:
      counter = &c.psoBackendDistinctStencilFormats;
      break;
  }
  counter->fetch_add(1, std::memory_order_relaxed);
}

void recordPsoCacheFinalFanout(std::uint64_t fanout) noexcept {
  if (!psoCacheDiagnosticsEnabled()) {
    return;
  }
  updateMax(counters().psoCacheMaxFinalFanoutPerSourceTuple, fanout);
}

void countPipelineBuildFailDraw() {
  add(counters().pipelineBuildFailDraw);
}

void countPipelineBuildFailLibrary() {
  add(counters().pipelineBuildFailLibrary);
}

void countPipelineBuildFailFunction() {
  add(counters().pipelineBuildFailFunction);
}

void countPipelineBuildFailPso() {
  add(counters().pipelineBuildFailPso);
}
void countShaderVariantKeyHashCpuTime(std::uint64_t nanoseconds) {
  add(counters().shaderVariantKeyHashCpuNs, nanoseconds);
  updateMax(counters().shaderVariantKeyHashCpuMaxNs, nanoseconds);
  recordRing(counters().shaderVariantKeyHashCpuRing, nanoseconds);
}

void countRenderPassBegin() {
  add(counters().renderPassBegin);
}

void countRenderPassEnd(EncoderSplitReason reason) {
  add(counters().renderPassEnd);
  add(splitReasonCounter(counters(), reason));
}

void countD3D9DrawStateCacheLookup(bool hit, bool includeIndexBuffer) {
  auto& c = counters();
  if (hit) {
    add(c.d3d9DrawStateCacheHits);
    add(includeIndexBuffer ? c.d3d9DrawStateCacheHitWithIndex
                           : c.d3d9DrawStateCacheHitNoIndex);
  } else {
    add(c.d3d9DrawStateCacheMisses);
    add(includeIndexBuffer ? c.d3d9DrawStateCacheMissWithIndex
                           : c.d3d9DrawStateCacheMissNoIndex);
  }
}

void countD3D9DrawStateCacheDirectLookup(bool hit, bool includeIndexBuffer) {
  auto& c = counters();
  if (hit) {
    add(c.d3d9DrawStateCacheDirectHits);
    add(includeIndexBuffer ? c.d3d9DrawStateCacheDirectHitWithIndex
                           : c.d3d9DrawStateCacheDirectHitNoIndex);
  } else {
    add(c.d3d9DrawStateCacheDirectMisses);
    add(includeIndexBuffer ? c.d3d9DrawStateCacheDirectMissWithIndex
                           : c.d3d9DrawStateCacheDirectMissNoIndex);
  }
}

void countD3D9DrawStateCacheBatchLookup(bool hit) {
  auto& c = counters();
  add(hit ? c.d3d9DrawStateCacheBatchHits
          : c.d3d9DrawStateCacheBatchMisses);
}

void countD3D9DrawStateCacheUniformRefresh() {
  add(counters().d3d9DrawStateCacheUniformRefreshes);
}

void countD3D9DrawStateCacheBatchMissReason(std::uint32_t reasonMask) {
  auto& c = counters();
  using namespace dxmt9::core;
  if (reasonMask == DrawStateInvalidationUnknown) {
    add(c.d3d9DrawStateCacheBatchMissReasonUnknown);
    return;
  }

  enum Category : std::uint32_t {
    CategoryRenderState = 1u << 0,
    CategoryTexture = 1u << 1,
    CategoryFvfVdecl = 1u << 2,
    CategoryShader = 1u << 3,
    CategoryRtDepth = 1u << 4,
    CategoryViewportScissor = 1u << 5,
    CategoryTssSampler = 1u << 6,
    CategoryFfpClip = 1u << 7,
    CategoryBroad = 1u << 8,
  };

  std::uint32_t categories = 0;
  const auto includeIf = [&](std::uint32_t bits, Category category) {
    if ((reasonMask & bits) != 0) {
      categories |= category;
    }
  };

  includeIf(DrawStateInvalidationRenderState, CategoryRenderState);
  includeIf(DrawStateInvalidationTexture | DrawStateInvalidationTextureLod,
            CategoryTexture);
  includeIf(DrawStateInvalidationFvfVdecl, CategoryFvfVdecl);
  includeIf(DrawStateInvalidationShader, CategoryShader);
  includeIf(DrawStateInvalidationRenderTargetDepth, CategoryRtDepth);
  includeIf(DrawStateInvalidationViewportScissor, CategoryViewportScissor);
  includeIf(DrawStateInvalidationTextureStageSampler |
                DrawStateInvalidationTextureStageState |
                DrawStateInvalidationSamplerState,
            CategoryTssSampler);
  includeIf(DrawStateInvalidationFfpState | DrawStateInvalidationClipPlane,
            CategoryFfpClip);
  includeIf(DrawStateInvalidationMutableState |
                DrawStateInvalidationStateBlock |
                DrawStateInvalidationReset |
                DrawStateInvalidationSwapChain |
                DrawStateInvalidationStreamFrequency,
            CategoryBroad);

  if (categories == 0) {
    add(c.d3d9DrawStateCacheBatchMissReasonBindingOnly);
    return;
  }

  const auto addIfCategory = [&](Category category, auto& counter) {
    if ((categories & category) != 0) {
      add(counter);
    }
  };
  addIfCategory(CategoryRenderState,
                c.d3d9DrawStateCacheBatchMissReasonHasRenderState);
  addIfCategory(CategoryTexture,
                c.d3d9DrawStateCacheBatchMissReasonHasTexture);
  addIfCategory(CategoryFvfVdecl,
                c.d3d9DrawStateCacheBatchMissReasonHasFvfVdecl);
  addIfCategory(CategoryShader,
                c.d3d9DrawStateCacheBatchMissReasonHasShader);
  addIfCategory(CategoryRtDepth,
                c.d3d9DrawStateCacheBatchMissReasonHasRtDepth);
  addIfCategory(CategoryViewportScissor,
                c.d3d9DrawStateCacheBatchMissReasonHasViewportScissor);
  addIfCategory(CategoryTssSampler,
                c.d3d9DrawStateCacheBatchMissReasonHasTssSampler);
  addIfCategory(CategoryFfpClip,
                c.d3d9DrawStateCacheBatchMissReasonHasFfpClip);
  addIfCategory(CategoryBroad,
                c.d3d9DrawStateCacheBatchMissReasonHasBroad);
  const auto addIfAllCategories = [&](std::uint32_t mask, auto& counter) {
    if ((categories & mask) == mask) {
      add(counter);
    }
  };
  addIfAllCategories(CategoryTexture | CategoryShader,
                     c.d3d9DrawStateCacheBatchMissReasonHasTextureShader);
  addIfAllCategories(CategoryTexture | CategoryFvfVdecl,
                     c.d3d9DrawStateCacheBatchMissReasonHasTextureFvfVdecl);
  addIfAllCategories(CategoryShader | CategoryFvfVdecl,
                     c.d3d9DrawStateCacheBatchMissReasonHasShaderFvfVdecl);
  addIfAllCategories(CategoryTexture | CategoryTssSampler,
                     c.d3d9DrawStateCacheBatchMissReasonHasTextureTssSampler);
  addIfAllCategories(CategoryTexture | CategoryShader | CategoryFvfVdecl,
                     c.d3d9DrawStateCacheBatchMissReasonHasTextureShaderFvfVdecl);
  addIfAllCategories(CategoryTexture | CategoryShader | CategoryTssSampler,
                     c.d3d9DrawStateCacheBatchMissReasonHasTextureShaderTssSampler);
  addIfAllCategories(CategoryTexture | CategoryFvfVdecl | CategoryTssSampler,
                     c.d3d9DrawStateCacheBatchMissReasonHasTextureFvfVdeclTssSampler);
  addIfAllCategories(CategoryShader | CategoryFvfVdecl | CategoryTssSampler,
                     c.d3d9DrawStateCacheBatchMissReasonHasShaderFvfVdeclTssSampler);
  addIfAllCategories(
      CategoryTexture | CategoryShader | CategoryFvfVdecl | CategoryTssSampler,
      c.d3d9DrawStateCacheBatchMissReasonHasTextureShaderFvfVdeclTssSampler);

  const auto countBits = [](std::uint32_t value) {
    std::uint32_t count = 0;
    while (value != 0) {
      value &= value - 1;
      ++count;
    }
    return count;
  };
  const auto categoryCount = countBits(categories);
  if (categoryCount >= 4) {
    add(c.d3d9DrawStateCacheBatchMissReasonMixed4Plus);
    return;
  }
  if (categoryCount == 3) {
    add(c.d3d9DrawStateCacheBatchMissReasonMixed3);
    return;
  }
  if (categoryCount == 2) {
    add(c.d3d9DrawStateCacheBatchMissReasonMixed2);
    return;
  }

  switch (categories) {
  case CategoryRenderState:
    add(c.d3d9DrawStateCacheBatchMissReasonSingleRenderState);
    break;
  case CategoryTexture:
    add(c.d3d9DrawStateCacheBatchMissReasonSingleTexture);
    break;
  case CategoryFvfVdecl:
    add(c.d3d9DrawStateCacheBatchMissReasonSingleFvfVdecl);
    break;
  case CategoryShader:
    add(c.d3d9DrawStateCacheBatchMissReasonSingleShader);
    break;
  case CategoryRtDepth:
    add(c.d3d9DrawStateCacheBatchMissReasonSingleRtDepth);
    break;
  case CategoryViewportScissor:
    add(c.d3d9DrawStateCacheBatchMissReasonSingleViewportScissor);
    break;
  case CategoryTssSampler:
    add(c.d3d9DrawStateCacheBatchMissReasonSingleTssSampler);
    break;
  case CategoryFfpClip:
    add(c.d3d9DrawStateCacheBatchMissReasonSingleFfpClip);
    break;
  case CategoryBroad:
    add(c.d3d9DrawStateCacheBatchMissReasonSingleBroad);
    break;
  default:
    add(c.d3d9DrawStateCacheBatchMissReasonUnknown);
    break;
  }
}

void countD3D9SnapshotCacheBatchMissSemanticReuseProbe(bool hit,
                                                       std::uint32_t distance) {
  auto& c = counters();
  add(c.d3d9SnapshotCacheBatchMissSemanticReuseProbeSamples);
  if (!hit) {
    add(c.d3d9SnapshotCacheBatchMissSemanticReuseProbeMisses);
    return;
  }

  add(c.d3d9SnapshotCacheBatchMissSemanticReuseProbeHits);
  if (distance <= 1u) {
    add(c.d3d9SnapshotCacheBatchMissSemanticReuseProbeHitDistance1);
  } else if (distance == 2u) {
    add(c.d3d9SnapshotCacheBatchMissSemanticReuseProbeHitDistance2);
  } else if (distance <= 4u) {
    add(c.d3d9SnapshotCacheBatchMissSemanticReuseProbeHitDistance3To4);
  } else {
    add(c.d3d9SnapshotCacheBatchMissSemanticReuseProbeHitDistance5To8);
  }
}

void countD3D9SnapshotCacheBatchMissSemanticObservation(
    bool sameSemantic, bool shaderLayoutChanged,
    bool uniformGenerationChanged, bool uniformPayloadChanged,
    bool resourceIdentityChanged) {
  auto& c = counters();
  add(c.d3d9SnapshotCacheBatchMissSemanticObserverSamples);
  add(sameSemantic ? c.d3d9SnapshotCacheBatchMissSemanticObserverSame
                   : c.d3d9SnapshotCacheBatchMissSemanticObserverChanged);
  if (shaderLayoutChanged) {
    add(c.d3d9SnapshotCacheBatchMissSemanticObserverShaderLayout);
  }
  if (uniformGenerationChanged) {
    add(c.d3d9SnapshotCacheBatchMissSemanticObserverUniformGeneration);
  }
  if (uniformPayloadChanged) {
    add(c.d3d9SnapshotCacheBatchMissSemanticObserverUniformPayload);
  }
  if (resourceIdentityChanged) {
    add(c.d3d9SnapshotCacheBatchMissSemanticObserverResourceIdentity);
  }
}

void countD3D9SnapshotCacheStateBlockEffectObservation(
    bool sameCanonical, bool shaderLayoutChanged, bool keyChanged,
    bool uniformGenerationChanged, bool uniformPayloadChanged,
    bool resourceIdentityChanged) {
  auto& c = counters();
  add(c.d3d9SnapshotCacheStateBlockEffectObserverSamples);
  add(sameCanonical ? c.d3d9SnapshotCacheStateBlockEffectObserverSame
                    : c.d3d9SnapshotCacheStateBlockEffectObserverChanged);
  if (shaderLayoutChanged) {
    add(c.d3d9SnapshotCacheStateBlockEffectObserverShaderLayout);
  }
  if (keyChanged) {
    add(c.d3d9SnapshotCacheStateBlockEffectObserverKey);
  }
  if (uniformGenerationChanged) {
    add(c.d3d9SnapshotCacheStateBlockEffectObserverUniformGeneration);
  }
  if (uniformPayloadChanged) {
    add(c.d3d9SnapshotCacheStateBlockEffectObserverUniformPayload);
  }
  if (resourceIdentityChanged) {
    add(c.d3d9SnapshotCacheStateBlockEffectObserverResourceIdentity);
  }
}
void countD3D9DrawStateCacheMissReason(std::uint32_t reasonMask) {
  auto& c = counters();
  if (reasonMask == dxmt9::core::DrawStateInvalidationUnknown) {
    add(c.d3d9DrawStateCacheMissAfterUnknown);
    return;
  }
  const auto countIf = [&](std::uint32_t bit, auto& counter) {
    if ((reasonMask & bit) != 0) {
      add(counter);
    }
  };
  countIf(dxmt9::core::DrawStateInvalidationMutableState,
          c.d3d9DrawStateCacheMissAfterMutableState);
  countIf(dxmt9::core::DrawStateInvalidationDrawPacket,
          c.d3d9DrawStateCacheMissAfterDrawPacket);
  countIf(dxmt9::core::DrawStateInvalidationRenderState,
          c.d3d9DrawStateCacheMissAfterRenderState);
  countIf(dxmt9::core::DrawStateInvalidationTexture,
          c.d3d9DrawStateCacheMissAfterTexture);
  countIf(dxmt9::core::DrawStateInvalidationStream |
              dxmt9::core::DrawStateInvalidationStreamFrequency,
          c.d3d9DrawStateCacheMissAfterStream);
  countIf(dxmt9::core::DrawStateInvalidationIndexBuffer,
          c.d3d9DrawStateCacheMissAfterIndexBuffer);
  countIf(dxmt9::core::DrawStateInvalidationFvfVdecl,
          c.d3d9DrawStateCacheMissAfterFvfVdecl);
  countIf(dxmt9::core::DrawStateInvalidationShader,
          c.d3d9DrawStateCacheMissAfterShader);
  countIf(dxmt9::core::DrawStateInvalidationRenderTargetDepth,
          c.d3d9DrawStateCacheMissAfterRenderTargetDepth);
  countIf(dxmt9::core::DrawStateInvalidationViewportScissor,
          c.d3d9DrawStateCacheMissAfterViewportScissor);
  countIf(dxmt9::core::DrawStateInvalidationTextureStageSampler,
          c.d3d9DrawStateCacheMissAfterTextureStageSampler);
  countIf(dxmt9::core::DrawStateInvalidationFfpState,
          c.d3d9DrawStateCacheMissAfterFfpState);
  countIf(dxmt9::core::DrawStateInvalidationClipPlane,
          c.d3d9DrawStateCacheMissAfterClipPlane);
  countIf(dxmt9::core::DrawStateInvalidationStateBlock,
          c.d3d9DrawStateCacheMissAfterStateBlock);
  countIf(dxmt9::core::DrawStateInvalidationReset,
          c.d3d9DrawStateCacheMissAfterReset);
  countIf(dxmt9::core::DrawStateInvalidationSwapChain,
          c.d3d9DrawStateCacheMissAfterSwapChain);
  countIf(dxmt9::core::DrawStateInvalidationTextureLod,
          c.d3d9DrawStateCacheMissAfterTextureLod);
}

void countDrawCall(std::uint32_t primitiveType,
                   std::uint32_t primitiveCount,
                   std::uint64_t vertexCount,
                   bool indexed,
                   bool expandedIndexed,
                   std::size_t userVertexBytes,
                   std::size_t userIndexBytes) {
  add(counters().drawCalls);
  if (indexed) {
    add(counters().drawIndexedCalls);
  }
  if (expandedIndexed) {
    add(counters().drawExpandedIndexedCalls);
  }
  add(counters().drawPrimitiveCount, primitiveCount);
  add(counters().drawTriangleEstimate, triangleEstimate(primitiveType, primitiveCount));
  add(counters().drawVertexCount, vertexCount);
  add(counters().drawUpVertexBytes, static_cast<std::uint64_t>(userVertexBytes));
  add(counters().drawUpIndexBytes, static_cast<std::uint64_t>(userIndexBytes));
}

void countBaseStateBind(std::uint32_t textureBinds,
                        std::uint32_t samplerBinds,
                        std::uint32_t vertexBufferBinds,
                        std::uint32_t indexBufferBinds,
                        std::uint32_t uniformBufferBinds,
                        std::uint32_t pipelineBinds,
                        std::uint32_t depthStateBinds,
                        std::uint32_t viewportBinds,
                        std::uint32_t scissorBinds,
                        std::uint32_t rasterizerBinds) {
  if (!enabled()) return;
  auto& c = counters();
  addEnabledNonZero(c.bindTexture, textureBinds);
  addEnabledNonZero(c.bindSampler, samplerBinds);
  addEnabledNonZero(c.bindVertexBuffer, vertexBufferBinds);
  addEnabledNonZero(c.bindIndexBuffer, indexBufferBinds);
  addEnabledNonZero(c.bindUniformBuffer, uniformBufferBinds);
  addEnabledNonZero(c.bindPipeline, pipelineBinds);
  addEnabledNonZero(c.bindDepthState, depthStateBinds);
  addEnabledNonZero(c.bindViewport, viewportBinds);
  addEnabledNonZero(c.bindScissor, scissorBinds);
  addEnabledNonZero(c.bindRasterizer, rasterizerBinds);
}

void countBaseStateBindSkip(std::uint32_t textureBinds,
                            std::uint32_t samplerBinds) {
  if (!enabled()) return;
  auto& c = counters();
  addEnabledNonZero(c.bindTextureSkipped, textureBinds);
  addEnabledNonZero(c.bindSamplerSkipped, samplerBinds);
}

void countBaseStateBindSkipExtended(std::uint32_t vertexBufferBinds,
                                    std::uint32_t indexBufferBinds,
                                    std::uint32_t pipelineBinds,
                                    std::uint32_t depthStateBinds,
                                    std::uint32_t viewportBinds,
                                    std::uint32_t scissorBinds,
                                    std::uint32_t rasterizerBinds) {
  if (!enabled()) return;
  auto& c = counters();
  addEnabledNonZero(c.bindVertexBufferSkipped, vertexBufferBinds);
  addEnabledNonZero(c.bindIndexBufferSkipped, indexBufferBinds);
  addEnabledNonZero(c.bindPipelineSkipped, pipelineBinds);
  addEnabledNonZero(c.bindDepthStateSkipped, depthStateBinds);
  addEnabledNonZero(c.bindViewportSkipped, viewportBinds);
  addEnabledNonZero(c.bindScissorSkipped, scissorBinds);
  addEnabledNonZero(c.bindRasterizerSkipped, rasterizerBinds);
}
void countDrawGeometryDiagnostics(bool fixedFunctionPath,
                                  bool indexed,
                                  bool index32,
                                  bool direct,
                                  bool up,
                                  bool expanded,
                                  bool nonZeroBaseVertex,
                                  bool nonZeroStartIndex,
                                  bool nonZeroStream0Offset,
                                  std::uint32_t stream0Stride,
                                  std::uint64_t vertexDeclHash) {
  if (!enabled()) {
    return;
  }
  auto& c = counters();
  add(c.drawGeometrySamples);
  add(fixedFunctionPath ? c.drawGeometryFfp : c.drawGeometryVs);
  if (indexed) {
    add(c.drawGeometryIndexed);
    add(index32 ? c.drawGeometryIndex32 : c.drawGeometryIndex16);
  }
  if (direct) {
    add(c.drawGeometryDirect);
  }
  if (up) {
    add(c.drawGeometryUp);
  }
  if (expanded) {
    add(c.drawGeometryExpanded);
  }
  if (nonZeroBaseVertex) {
    add(c.drawGeometryNonZeroBaseVertex);
  }
  if (nonZeroStartIndex) {
    add(c.drawGeometryNonZeroStartIndex);
  }
  if (nonZeroStream0Offset) {
    add(c.drawGeometryNonZeroStream0Offset);
  }
  store(c.drawGeometryLastStream0Stride, stream0Stride);
  store(c.drawGeometryLastVertexDeclHash, vertexDeclHash);
}
void countGpuCommandBufferTime(std::uint64_t nanoseconds) {
  add(counters().gpuCommandBufferTimeNs, nanoseconds);
  add(counters().gpuCommandBufferTimeSamples);
  updateMax(counters().gpuCommandBufferTimeMaxNs, nanoseconds);
  recordRing(counters().gpuCommandBufferTimeRing, nanoseconds);
}

void countD3D9SnapshotCacheHitCpuTime(std::uint64_t nanoseconds) {
  add(counters().d3d9SnapshotCacheHitCpuNs, nanoseconds);
}

void countD3D9SnapshotCacheMissCpuTime(std::uint64_t nanoseconds) {
  add(counters().d3d9SnapshotCacheMissCpuNs, nanoseconds);
}

void countD3D9SnapshotCacheDirectHitCpuTime(std::uint64_t nanoseconds) {
  add(counters().d3d9SnapshotCacheDirectHitCpuNs, nanoseconds);
}

void countD3D9SnapshotCacheDirectMissCpuTime(std::uint64_t nanoseconds) {
  add(counters().d3d9SnapshotCacheDirectMissCpuNs, nanoseconds);
}

void countD3D9SnapshotCacheBatchHitCpuTime(std::uint64_t nanoseconds) {
  add(counters().d3d9SnapshotCacheBatchHitCpuNs, nanoseconds);
}

void countD3D9SnapshotCacheBatchMissCpuTime(std::uint64_t nanoseconds) {
  add(counters().d3d9SnapshotCacheBatchMissCpuNs, nanoseconds);
}

void countD3D9SnapshotCacheBindingLayoutCpuTime(std::uint64_t nanoseconds) {
  add(counters().d3d9SnapshotCacheBindingLayoutCpuNs, nanoseconds);
}

void countD3D9SnapshotCacheUniformRefreshCpuTime(std::uint64_t nanoseconds) {
  add(counters().d3d9SnapshotCacheUniformRefreshCpuNs, nanoseconds);
}

void countD3D9SnapshotCacheUniformBuildCpuTime(std::uint64_t nanoseconds) {
  add(counters().d3d9SnapshotCacheUniformBuildCpuNs, nanoseconds);
}

void countD3D9SnapshotCacheUniformHashCpuTime(std::uint64_t nanoseconds) {
  add(counters().d3d9SnapshotCacheUniformHashCpuNs, nanoseconds);
}

void countD3D9SnapshotCacheMissShaderLayoutCpuTime(std::uint64_t nanoseconds) {
  add(counters().d3d9SnapshotCacheMissShaderLayoutCpuNs, nanoseconds);
}

void countD3D9SnapshotCacheMissUniformBuildCpuTime(std::uint64_t nanoseconds) {
  add(counters().d3d9SnapshotCacheMissUniformBuildCpuNs, nanoseconds);
}

void countD3D9SnapshotCacheMissHotBuildCpuTime(std::uint64_t nanoseconds) {
  add(counters().d3d9SnapshotCacheMissHotBuildCpuNs, nanoseconds);
}

void countD3D9SnapshotCacheDirectMissShaderLayoutCpuTime(std::uint64_t nanoseconds) {
  add(counters().d3d9SnapshotCacheDirectMissShaderLayoutCpuNs, nanoseconds);
}

void countD3D9SnapshotCacheDirectMissUniformBuildCpuTime(std::uint64_t nanoseconds) {
  add(counters().d3d9SnapshotCacheDirectMissUniformBuildCpuNs, nanoseconds);
}

void countD3D9SnapshotCacheDirectMissHotBuildCpuTime(std::uint64_t nanoseconds) {
  add(counters().d3d9SnapshotCacheDirectMissHotBuildCpuNs, nanoseconds);
}

void countD3D9SnapshotCacheBatchMissShaderLayoutCpuTime(std::uint64_t nanoseconds) {
  add(counters().d3d9SnapshotCacheBatchMissShaderLayoutCpuNs, nanoseconds);
}

void countD3D9SnapshotCacheBatchMissShaderLayoutCompatible(bool compatible) {
  auto& c = counters();
  add(compatible ? c.d3d9SnapshotCacheBatchMissShaderLayoutCompatibleHits
                 : c.d3d9SnapshotCacheBatchMissShaderLayoutCompatibleMisses);
}

void countD3D9SnapshotCacheBatchMissShaderLayoutReuse(bool reused) {
  auto& c = counters();
  add(reused ? c.d3d9SnapshotCacheBatchMissShaderLayoutReuseHits
             : c.d3d9SnapshotCacheBatchMissShaderLayoutReuseMisses);
}

void countD3D9SnapshotCacheBatchMissUniformBuildCpuTime(std::uint64_t nanoseconds) {
  add(counters().d3d9SnapshotCacheBatchMissUniformBuildCpuNs, nanoseconds);
}

void countD3D9SnapshotCacheBatchMissHotBuildCpuTime(std::uint64_t nanoseconds) {
  add(counters().d3d9SnapshotCacheBatchMissHotBuildCpuNs, nanoseconds);
}

void countD3D9SnapshotCacheBatchMissHotBuildZeroInitCpuTime(std::uint64_t nanoseconds) {
  add(counters().d3d9SnapshotCacheBatchMissHotBuildZeroInitCpuNs, nanoseconds);
}

void countD3D9SnapshotCacheBatchMissHotBuildKeyCpuTime(std::uint64_t nanoseconds) {
  add(counters().d3d9SnapshotCacheBatchMissHotBuildKeyCpuNs, nanoseconds);
}

void countD3D9SnapshotCacheBatchMissHotBuildKeyZeroInitCpuTime(std::uint64_t nanoseconds) {
  add(counters().d3d9SnapshotCacheBatchMissHotBuildKeyZeroInitCpuNs, nanoseconds);
}

void countD3D9SnapshotCacheBatchMissHotBuildKeyStreamCpuTime(std::uint64_t nanoseconds) {
  add(counters().d3d9SnapshotCacheBatchMissHotBuildKeyStreamCpuNs, nanoseconds);
}

void countD3D9SnapshotCacheBatchMissHotBuildKeyShaderCpuTime(std::uint64_t nanoseconds) {
  add(counters().d3d9SnapshotCacheBatchMissHotBuildKeyShaderCpuNs, nanoseconds);
}

void countD3D9SnapshotCacheBatchMissHotBuildKeyConstantCpuTime(std::uint64_t nanoseconds) {
  add(counters().d3d9SnapshotCacheBatchMissHotBuildKeyConstantCpuNs, nanoseconds);
}

void countD3D9SnapshotCacheBatchMissHotBuildKeyTextureCpuTime(std::uint64_t nanoseconds) {
  add(counters().d3d9SnapshotCacheBatchMissHotBuildKeyTextureCpuNs, nanoseconds);
}

void countD3D9SnapshotCacheBatchMissHotBuildKeySamplerCpuTime(std::uint64_t nanoseconds) {
  add(counters().d3d9SnapshotCacheBatchMissHotBuildKeySamplerCpuNs, nanoseconds);
}

void countD3D9SnapshotCacheBatchMissHotBuildKeyRenderStateCpuTime(std::uint64_t nanoseconds) {
  add(counters().d3d9SnapshotCacheBatchMissHotBuildKeyRenderStateCpuNs, nanoseconds);
}

void countD3D9SnapshotCacheBatchMissHotBuildKeyAttachmentCpuTime(std::uint64_t nanoseconds) {
  add(counters().d3d9SnapshotCacheBatchMissHotBuildKeyAttachmentCpuNs, nanoseconds);
}

void countD3D9SnapshotCacheBatchMissHotBuildKeyUniformCpuTime(std::uint64_t nanoseconds) {
  add(counters().d3d9SnapshotCacheBatchMissHotBuildKeyUniformCpuNs, nanoseconds);
}

void countD3D9SnapshotCacheBatchMissHotBuildBindingCopyCpuTime(std::uint64_t nanoseconds) {
  add(counters().d3d9SnapshotCacheBatchMissHotBuildBindingCopyCpuNs, nanoseconds);
}

void countD3D9SnapshotCacheBatchMissHotBuildRenderStateCpuTime(std::uint64_t nanoseconds) {
  add(counters().d3d9SnapshotCacheBatchMissHotBuildRenderStateCpuNs, nanoseconds);
}

void countD3D9SnapshotCacheBatchMissHotBuildTextureStageStateCpuTime(std::uint64_t nanoseconds) {
  add(counters().d3d9SnapshotCacheBatchMissHotBuildTextureStageStateCpuNs, nanoseconds);
}

void countD3D9SnapshotCacheBatchMissHotBuildSamplerStateCpuTime(std::uint64_t nanoseconds) {
  add(counters().d3d9SnapshotCacheBatchMissHotBuildSamplerStateCpuNs, nanoseconds);
}

void countD3D9SnapshotCacheBatchMissHotBuildTailCopyCpuTime(std::uint64_t nanoseconds) {
  add(counters().d3d9SnapshotCacheBatchMissHotBuildTailCopyCpuNs, nanoseconds);
}

void countD3D9SnapshotCacheBatchMissHotBuildFlatRenderReuse(bool reused) {
  auto& c = counters();
  add(reused ? c.d3d9SnapshotCacheBatchMissHotBuildFlatRenderReuseHits
             : c.d3d9SnapshotCacheBatchMissHotBuildFlatRenderReuseMisses);
}

void countD3D9SnapshotCacheBatchMissHotBuildFlatTssReuse(bool reused) {
  auto& c = counters();
  add(reused ? c.d3d9SnapshotCacheBatchMissHotBuildFlatTssReuseHits
             : c.d3d9SnapshotCacheBatchMissHotBuildFlatTssReuseMisses);
}

void countD3D9SnapshotCacheBatchMissHotBuildFlatSamplerReuse(bool reused) {
  auto& c = counters();
  add(reused ? c.d3d9SnapshotCacheBatchMissHotBuildFlatSamplerReuseHits
             : c.d3d9SnapshotCacheBatchMissHotBuildFlatSamplerReuseMisses);
}

void countD3D9SnapshotCacheBatchMissUniformNonConstHashReuse(bool reused) {
  auto& c = counters();
  add(reused ? c.d3d9SnapshotCacheBatchMissUniformNonConstHashReuseHits
             : c.d3d9SnapshotCacheBatchMissUniformNonConstHashReuseMisses);
}

void countD3D9SnapshotCacheBatchMissUniformPayloadPath(
    bool reusedFullPayload,
    bool reusedNonConstantPayload) {
  auto& c = counters();
  if (reusedFullPayload) {
    add(c.d3d9SnapshotCacheBatchMissUniformPayloadReuseFull);
  } else if (reusedNonConstantPayload) {
    add(c.d3d9SnapshotCacheBatchMissUniformPayloadReuseNonConst);
  } else {
    add(c.d3d9SnapshotCacheBatchMissUniformPayloadFullBuild);
  }
}

void countD3D9SnapshotCacheBatchMissUniformVsConstHashPath(bool reused) {
  auto& c = counters();
  add(reused ? c.d3d9SnapshotCacheBatchMissUniformVsConstHashReuse
             : c.d3d9SnapshotCacheBatchMissUniformVsConstHashBuild);
}

void countD3D9SnapshotCacheBatchMissUniformPsConstHashPath(bool reused) {
  auto& c = counters();
  add(reused ? c.d3d9SnapshotCacheBatchMissUniformPsConstHashReuse
             : c.d3d9SnapshotCacheBatchMissUniformPsConstHashBuild);
}

void countD3D9SnapshotCacheBatchMissUniformVsConstHashMemoProbe(bool hit) {
  auto& c = counters();
  add(c.d3d9SnapshotCacheBatchMissUniformVsConstHashMemoProbe);
  add(hit ? c.d3d9SnapshotCacheBatchMissUniformVsConstHashMemoHits
          : c.d3d9SnapshotCacheBatchMissUniformVsConstHashMemoMisses);
}

void countD3D9SnapshotCacheBatchMissUniformPsConstHashMemoProbe(bool hit) {
  auto& c = counters();
  add(c.d3d9SnapshotCacheBatchMissUniformPsConstHashMemoProbe);
  add(hit ? c.d3d9SnapshotCacheBatchMissUniformPsConstHashMemoHits
          : c.d3d9SnapshotCacheBatchMissUniformPsConstHashMemoMisses);
}

void countD3D9SnapshotCacheBatchMissUniformVsConstHashMemoStore() {
  add(counters().d3d9SnapshotCacheBatchMissUniformVsConstHashMemoStores);
}

void countD3D9SnapshotCacheBatchMissUniformPsConstHashMemoStore() {
  add(counters().d3d9SnapshotCacheBatchMissUniformPsConstHashMemoStores);
}

void countD3D9SnapshotUniformBuildCall() {
  add(counters().d3d9SnapshotUniformBuildCalls);
  addBatchMissUniformBuild(
      counters().d3d9SnapshotCacheBatchMissUniformBuildCalls);
}

void countD3D9SnapshotUniformBuildVsConstCopyCpuTime(std::uint64_t nanoseconds) {
  add(counters().d3d9SnapshotUniformBuildVsConstCopyCpuNs, nanoseconds);
  addBatchMissUniformBuild(
      counters().d3d9SnapshotCacheBatchMissUniformBuildVsConstCopyCpuNs,
      nanoseconds);
}

void countD3D9SnapshotUniformBuildPsConstCopyCpuTime(std::uint64_t nanoseconds) {
  add(counters().d3d9SnapshotUniformBuildPsConstCopyCpuNs, nanoseconds);
  addBatchMissUniformBuild(
      counters().d3d9SnapshotCacheBatchMissUniformBuildPsConstCopyCpuNs,
      nanoseconds);
}

void countD3D9SnapshotUniformBuildFfpMatrixCpuTime(std::uint64_t nanoseconds) {
  add(counters().d3d9SnapshotUniformBuildFfpMatrixCpuNs, nanoseconds);
  addBatchMissUniformBuild(
      counters().d3d9SnapshotCacheBatchMissUniformBuildFfpMatrixCpuNs,
      nanoseconds);
}

void countD3D9SnapshotUniformBuildFfpMaterialLightCpuTime(std::uint64_t nanoseconds) {
  add(counters().d3d9SnapshotUniformBuildFfpMaterialLightCpuNs, nanoseconds);
  addBatchMissUniformBuild(
      counters().d3d9SnapshotCacheBatchMissUniformBuildFfpMaterialLightCpuNs,
      nanoseconds);
}

void countD3D9SnapshotUniformBuildTextureTransformCpuTime(std::uint64_t nanoseconds) {
  add(counters().d3d9SnapshotUniformBuildTextureTransformCpuNs, nanoseconds);
  addBatchMissUniformBuild(
      counters().d3d9SnapshotCacheBatchMissUniformBuildTextureTransformCpuNs,
      nanoseconds);
}

void countD3D9SnapshotUniformBuildClipPlaneCpuTime(std::uint64_t nanoseconds) {
  add(counters().d3d9SnapshotUniformBuildClipPlaneCpuNs, nanoseconds);
  addBatchMissUniformBuild(
      counters().d3d9SnapshotCacheBatchMissUniformBuildClipPlaneCpuNs,
      nanoseconds);
}

void countD3D9SnapshotUniformBuildHashCpuTime(std::uint64_t nanoseconds) {
  add(counters().d3d9SnapshotUniformBuildHashCpuNs, nanoseconds);
  addBatchMissUniformBuild(
      counters().d3d9SnapshotCacheBatchMissUniformBuildHashCpuNs,
      nanoseconds);
}

void countD3D9SnapshotUniformBuildVsConstHashCpuTime(std::uint64_t nanoseconds) {
  add(counters().d3d9SnapshotUniformBuildVsConstHashCpuNs, nanoseconds);
  addBatchMissUniformBuild(
      counters().d3d9SnapshotCacheBatchMissUniformBuildVsConstHashCpuNs,
      nanoseconds);
}

void countD3D9SnapshotUniformBuildPsConstHashCpuTime(std::uint64_t nanoseconds) {
  add(counters().d3d9SnapshotUniformBuildPsConstHashCpuNs, nanoseconds);
  addBatchMissUniformBuild(
      counters().d3d9SnapshotCacheBatchMissUniformBuildPsConstHashCpuNs,
      nanoseconds);
}

void countD3D9SnapshotUniformBuildNonConstHashCpuTime(std::uint64_t nanoseconds) {
  add(counters().d3d9SnapshotUniformBuildNonConstHashCpuNs, nanoseconds);
  addBatchMissUniformBuild(
      counters().d3d9SnapshotCacheBatchMissUniformBuildNonConstHashCpuNs,
      nanoseconds);
}

void countD3D9SnapshotUniformBuildNonConstHashWorldViewProjCpuTime(std::uint64_t nanoseconds) {
  add(counters().d3d9SnapshotUniformBuildNonConstHashWorldViewProjCpuNs, nanoseconds);
  addBatchMissUniformBuild(
      counters().d3d9SnapshotCacheBatchMissUniformBuildNonConstHashWorldViewProjCpuNs,
      nanoseconds);
}

void countD3D9SnapshotUniformBuildNonConstHashFfpWorldViewCpuTime(std::uint64_t nanoseconds) {
  add(counters().d3d9SnapshotUniformBuildNonConstHashFfpWorldViewCpuNs, nanoseconds);
  addBatchMissUniformBuild(
      counters().d3d9SnapshotCacheBatchMissUniformBuildNonConstHashFfpWorldViewCpuNs,
      nanoseconds);
}

void countD3D9SnapshotUniformBuildNonConstHashFfpNormalMatrixCpuTime(std::uint64_t nanoseconds) {
  add(counters().d3d9SnapshotUniformBuildNonConstHashFfpNormalMatrixCpuNs, nanoseconds);
  addBatchMissUniformBuild(
      counters().d3d9SnapshotCacheBatchMissUniformBuildNonConstHashFfpNormalMatrixCpuNs,
      nanoseconds);
}

void countD3D9SnapshotUniformBuildNonConstHashMaterialCpuTime(std::uint64_t nanoseconds) {
  add(counters().d3d9SnapshotUniformBuildNonConstHashMaterialCpuNs, nanoseconds);
  addBatchMissUniformBuild(
      counters().d3d9SnapshotCacheBatchMissUniformBuildNonConstHashMaterialCpuNs,
      nanoseconds);
}

void countD3D9SnapshotUniformBuildNonConstHashLightsCpuTime(std::uint64_t nanoseconds) {
  add(counters().d3d9SnapshotUniformBuildNonConstHashLightsCpuNs, nanoseconds);
  addBatchMissUniformBuild(
      counters().d3d9SnapshotCacheBatchMissUniformBuildNonConstHashLightsCpuNs,
      nanoseconds);
}

void countD3D9SnapshotUniformBuildNonConstHashFfpBlendWvpCpuTime(std::uint64_t nanoseconds) {
  add(counters().d3d9SnapshotUniformBuildNonConstHashFfpBlendWvpCpuNs, nanoseconds);
  addBatchMissUniformBuild(
      counters().d3d9SnapshotCacheBatchMissUniformBuildNonConstHashFfpBlendWvpCpuNs,
      nanoseconds);
}

void countD3D9SnapshotUniformBuildNonConstHashTextureTransformsCpuTime(std::uint64_t nanoseconds) {
  add(counters().d3d9SnapshotUniformBuildNonConstHashTextureTransformsCpuNs, nanoseconds);
  addBatchMissUniformBuild(
      counters().d3d9SnapshotCacheBatchMissUniformBuildNonConstHashTextureTransformsCpuNs,
      nanoseconds);
}

void countD3D9SnapshotUniformBuildNonConstHashClipPlanesCpuTime(std::uint64_t nanoseconds) {
  add(counters().d3d9SnapshotUniformBuildNonConstHashClipPlanesCpuNs, nanoseconds);
  addBatchMissUniformBuild(
      counters().d3d9SnapshotCacheBatchMissUniformBuildNonConstHashClipPlanesCpuNs,
      nanoseconds);
}

void countD3D9SnapshotUniformBuildPayloadCombineHashCpuTime(std::uint64_t nanoseconds) {
  add(counters().d3d9SnapshotUniformBuildPayloadCombineHashCpuNs, nanoseconds);
  addBatchMissUniformBuild(
      counters().d3d9SnapshotCacheBatchMissUniformBuildPayloadCombineHashCpuNs,
      nanoseconds);
}

void countD3D9SnapshotUniformBuildVsConstHashFull() {
  add(counters().d3d9SnapshotUniformBuildVsConstHashFull);
  addBatchMissUniformBuild(
      counters().d3d9SnapshotCacheBatchMissUniformBuildVsConstHashFull);
}

void countD3D9SnapshotUniformBuildPsConstHashFull() {
  add(counters().d3d9SnapshotUniformBuildPsConstHashFull);
  addBatchMissUniformBuild(
      counters().d3d9SnapshotCacheBatchMissUniformBuildPsConstHashFull);
}

void countD3D9SnapshotUniformBuildVsConstHashFullNoUsage() {
  add(counters().d3d9SnapshotUniformBuildVsConstHashFullNoUsage);
  addBatchMissUniformBuild(
      counters().d3d9SnapshotCacheBatchMissUniformBuildVsConstHashFullNoUsage);
}

void countD3D9SnapshotUniformBuildPsConstHashFullNoUsage() {
  add(counters().d3d9SnapshotUniformBuildPsConstHashFullNoUsage);
  addBatchMissUniformBuild(
      counters().d3d9SnapshotCacheBatchMissUniformBuildPsConstHashFullNoUsage);
}

void countD3D9SnapshotUniformBuildVsConstHashFullUnknown() {
  add(counters().d3d9SnapshotUniformBuildVsConstHashFullUnknown);
  addBatchMissUniformBuild(
      counters().d3d9SnapshotCacheBatchMissUniformBuildVsConstHashFullUnknown);
}

void countD3D9SnapshotUniformBuildPsConstHashFullUnknown() {
  add(counters().d3d9SnapshotUniformBuildPsConstHashFullUnknown);
  addBatchMissUniformBuild(
      counters().d3d9SnapshotCacheBatchMissUniformBuildPsConstHashFullUnknown);
}

void countD3D9SnapshotUniformBuildVsConstHashFullUnknownBytecode() {
  add(counters().d3d9SnapshotUniformBuildVsConstHashFullUnknownBytecode);
  addBatchMissUniformBuild(
      counters().d3d9SnapshotCacheBatchMissUniformBuildVsConstHashFullUnknownBytecode);
}

void countD3D9SnapshotUniformBuildPsConstHashFullUnknownBytecode() {
  add(counters().d3d9SnapshotUniformBuildPsConstHashFullUnknownBytecode);
  addBatchMissUniformBuild(
      counters().d3d9SnapshotCacheBatchMissUniformBuildPsConstHashFullUnknownBytecode);
}

void countD3D9SnapshotUniformBuildVsConstHashFullUnknownNonBytecode() {
  add(counters().d3d9SnapshotUniformBuildVsConstHashFullUnknownNonBytecode);
  addBatchMissUniformBuild(
      counters().d3d9SnapshotCacheBatchMissUniformBuildVsConstHashFullUnknownNonBytecode);
}

void countD3D9SnapshotUniformBuildPsConstHashFullUnknownNonBytecode() {
  add(counters().d3d9SnapshotUniformBuildPsConstHashFullUnknownNonBytecode);
  addBatchMissUniformBuild(
      counters().d3d9SnapshotCacheBatchMissUniformBuildPsConstHashFullUnknownNonBytecode);
}

void countD3D9SnapshotUniformBuildVsConstHashFullIndexedFloat() {
  add(counters().d3d9SnapshotUniformBuildVsConstHashFullIndexedFloat);
  addBatchMissUniformBuild(
      counters().d3d9SnapshotCacheBatchMissUniformBuildVsConstHashFullIndexedFloat);
}

void countD3D9SnapshotUniformBuildVsConstHashFullIndexedFloatMinSafeBytes(
    std::uint64_t bytes) {
  add(counters().d3d9SnapshotUniformBuildVsConstHashFullIndexedFloatMinSafeBytes,
      bytes);
  addBatchMissUniformBuild(
      counters().d3d9SnapshotCacheBatchMissUniformBuildVsConstHashFullIndexedFloatMinSafeBytes,
      bytes);
}

void countD3D9SnapshotUniformBuildVsConstHashFullIndexedFloatPotentialSavedBytes(
    std::uint64_t bytes) {
  add(counters().d3d9SnapshotUniformBuildVsConstHashFullIndexedFloatPotentialSavedBytes,
      bytes);
  addBatchMissUniformBuild(
      counters().d3d9SnapshotCacheBatchMissUniformBuildVsConstHashFullIndexedFloatPotentialSavedBytes,
      bytes);
}

void countD3D9SnapshotUniformBuildPsConstHashFullIndexedFloat() {
  add(counters().d3d9SnapshotUniformBuildPsConstHashFullIndexedFloat);
  addBatchMissUniformBuild(
      counters().d3d9SnapshotCacheBatchMissUniformBuildPsConstHashFullIndexedFloat);
}

void countD3D9SnapshotUniformBuildVsConstHashFullIndexedInt() {
  add(counters().d3d9SnapshotUniformBuildVsConstHashFullIndexedInt);
  addBatchMissUniformBuild(
      counters().d3d9SnapshotCacheBatchMissUniformBuildVsConstHashFullIndexedInt);
}

void countD3D9SnapshotUniformBuildPsConstHashFullIndexedInt() {
  add(counters().d3d9SnapshotUniformBuildPsConstHashFullIndexedInt);
  addBatchMissUniformBuild(
      counters().d3d9SnapshotCacheBatchMissUniformBuildPsConstHashFullIndexedInt);
}

void countD3D9SnapshotUniformBuildVsConstHashFullIndexedBool() {
  add(counters().d3d9SnapshotUniformBuildVsConstHashFullIndexedBool);
  addBatchMissUniformBuild(
      counters().d3d9SnapshotCacheBatchMissUniformBuildVsConstHashFullIndexedBool);
}

void countD3D9SnapshotUniformBuildPsConstHashFullIndexedBool() {
  add(counters().d3d9SnapshotUniformBuildPsConstHashFullIndexedBool);
  addBatchMissUniformBuild(
      counters().d3d9SnapshotCacheBatchMissUniformBuildPsConstHashFullIndexedBool);
}

void countD3D9SnapshotUniformBuildVsConstHashBytes(std::uint64_t bytes) {
  add(counters().d3d9SnapshotUniformBuildVsConstHashBytes, bytes);
  addBatchMissUniformBuild(
      counters().d3d9SnapshotCacheBatchMissUniformBuildVsConstHashBytes,
      bytes);
}

void countD3D9SnapshotUniformBuildPsConstHashBytes(std::uint64_t bytes) {
  add(counters().d3d9SnapshotUniformBuildPsConstHashBytes, bytes);
  addBatchMissUniformBuild(
      counters().d3d9SnapshotCacheBatchMissUniformBuildPsConstHashBytes,
      bytes);
}
void countTransientUploadCpuTime(std::uint64_t nanoseconds, std::size_t bytes) {
  add(counters().transientUploadCalls);
  add(counters().transientUploadBytes, static_cast<std::uint64_t>(bytes));
  add(counters().transientUploadCpuNs, nanoseconds);
  updateMax(counters().transientUploadCpuMaxNs, nanoseconds);
  recordRing(counters().transientUploadCpuRing, nanoseconds);
}

void countD3D9BufferLock(std::uint64_t nanoseconds,
                         std::uint64_t bytes,
                         std::uint64_t shadowAllocNanoseconds,
                         std::uint64_t shadowCopyNanoseconds,
                         std::uint32_t d3dFlags,
                         std::uint32_t usage,
                         std::uint32_t pool,
                         bool fullResource,
                         bool shadowCopy) {
  static constexpr std::uint32_t kD3DLockReadOnly = 0x00000010u;
  static constexpr std::uint32_t kD3DLockNoOverwrite = 0x00001000u;
  static constexpr std::uint32_t kD3DLockDiscard = 0x00002000u;
  static constexpr std::uint32_t kUsageDynamic = 1u << 3;
  static constexpr std::uint32_t kUsageWriteOnly = 1u << 7;
  auto& c = counters();
  add(c.d3d9BufferLockCalls);
  add(c.d3d9BufferLockNs, nanoseconds);
  updateMax(c.d3d9BufferLockMaxNs, nanoseconds);
  recordRing(c.d3d9BufferLockRing, nanoseconds);
  add(c.d3d9BufferLockBytes, bytes);
  const bool discard = (d3dFlags & kD3DLockDiscard) != 0;
  const bool noOverwrite = (d3dFlags & kD3DLockNoOverwrite) != 0;
  if (discard) add(c.d3d9BufferLockDiscard);
  if (noOverwrite) add(c.d3d9BufferLockNoOverwrite);
  if ((d3dFlags & kD3DLockReadOnly) != 0) add(c.d3d9BufferLockReadOnly);
  if (!discard && !noOverwrite) add(c.d3d9BufferLockPlain);
  if (fullResource) add(c.d3d9BufferLockFullResource);
  if (shadowCopy) {
    add(c.d3d9BufferLockShadow);
    add(c.d3d9BufferLockShadowBytes, bytes);
    add(c.d3d9BufferLockShadowAllocNs, shadowAllocNanoseconds);
    updateMax(c.d3d9BufferLockShadowAllocMaxNs, shadowAllocNanoseconds);
    recordRing(c.d3d9BufferLockShadowAllocRing, shadowAllocNanoseconds);
    add(c.d3d9BufferLockShadowCopyNs, shadowCopyNanoseconds);
    updateMax(c.d3d9BufferLockShadowCopyMaxNs, shadowCopyNanoseconds);
    recordRing(c.d3d9BufferLockShadowCopyRing, shadowCopyNanoseconds);
  }
  switch (pool) {
    case 0:
      add(c.d3d9BufferLockDefaultPool);
      break;
    case 1:
      add(c.d3d9BufferLockManagedPool);
      break;
    case 2:
      add(c.d3d9BufferLockSystemMemPool);
      break;
    case 3:
      add(c.d3d9BufferLockScratchPool);
      break;
    default:
      break;
  }
  if ((usage & kUsageDynamic) != 0) add(c.d3d9BufferLockDynamic);
  if ((usage & kUsageWriteOnly) != 0) add(c.d3d9BufferLockWriteOnly);
}

void countD3D9BufferUnlock(std::uint64_t nanoseconds,
                           std::uint64_t writebackNanoseconds,
                           std::uint64_t coreNanoseconds,
                           std::uint64_t writebackBytes,
                           bool uploaded,
                           bool shadowActive) {
  auto& c = counters();
  add(c.d3d9BufferUnlockCalls);
  add(c.d3d9BufferUnlockCpuNs, nanoseconds);
  updateMax(c.d3d9BufferUnlockCpuMaxNs, nanoseconds);
  recordRing(c.d3d9BufferUnlockCpuRing, nanoseconds);
  add(c.d3d9BufferUnlockWritebackNs, writebackNanoseconds);
  updateMax(c.d3d9BufferUnlockWritebackMaxNs, writebackNanoseconds);
  add(c.d3d9BufferUnlockWritebackBytes, writebackBytes);
  add(c.d3d9BufferUnlockCoreNs, coreNanoseconds);
  updateMax(c.d3d9BufferUnlockCoreMaxNs, coreNanoseconds);
  if (uploaded) {
    add(c.d3d9BufferUnlockUploadCalls);
  } else {
    add(c.d3d9BufferUnlockReadonlyCalls);
  }
  if (shadowActive) add(c.d3d9BufferUnlockShadowCalls);
}
void countD3D9BufferUploadFull(std::uint64_t nanoseconds,
                                std::uint64_t bytes,
                                std::uint32_t pool) {
  auto& c = counters();
  add(c.d3d9BufferUploadFullCalls);
  add(c.d3d9BufferUploadFullNs, nanoseconds);
  updateMax(c.d3d9BufferUploadFullMaxNs, nanoseconds);
  add(c.d3d9BufferUploadFullBytes, bytes);
  switch (pool) {
    case 0:
      add(c.d3d9BufferUploadFullDefaultCalls);
      add(c.d3d9BufferUploadFullDefaultBytes, bytes);
      break;
    case 1:
      add(c.d3d9BufferUploadFullManagedCalls);
      add(c.d3d9BufferUploadFullManagedBytes, bytes);
      break;
    default:
      break;
  }
}

void countD3D9BufferUploadRange(std::uint64_t nanoseconds, std::uint64_t bytes,
                                 bool discard) {
  auto& c = counters();
  add(c.d3d9BufferUploadRangeCalls);
  add(c.d3d9BufferUploadRangeNs, nanoseconds);
  updateMax(c.d3d9BufferUploadRangeMaxNs, nanoseconds);
  add(c.d3d9BufferUploadRangeBytes, bytes);
  if (discard) {
    add(c.d3d9BufferUploadRangeDiscardCalls);
    add(c.d3d9BufferUploadRangeDiscardBytes, bytes);
  }
}

void countD3D9BufferUnmap(std::uint64_t nanoseconds) {
  auto& c = counters();
  add(c.d3d9BufferUnmapCalls);
  add(c.d3d9BufferUnmapNs, nanoseconds);
  updateMax(c.d3d9BufferUnmapMaxNs, nanoseconds);
}

void countD3D9SurfaceLockRect(std::uint64_t coreNanoseconds,
                              std::uint64_t shadowNanoseconds,
                              std::uint64_t bytes,
                              bool discard) {
  auto& c = counters();
  add(c.surfaceLockRectCalls);
  add(c.surfaceLockRectCoreNs, coreNanoseconds);
  add(c.surfaceLockRectShadowNs, shadowNanoseconds);
  add(c.surfaceLockRectBytes, bytes);
  if (discard) add(c.surfaceLockRectDiscardCalls);
}

void countSurfaceLockShadowAlloc(std::uint64_t nanoseconds, std::uint64_t bytes) {
  auto& c = counters();
  add(c.surfaceLockShadowAllocCalls);
  add(c.surfaceLockShadowAllocNs, nanoseconds);
  add(c.surfaceLockShadowAllocBytes, bytes);
}

void countSurfaceLockShadowCopy(std::uint64_t nanoseconds, std::uint64_t bytes) {
  auto& c = counters();
  add(c.surfaceLockShadowCopyNs, nanoseconds);
  add(c.surfaceLockShadowCopyBytes, bytes);
}

void countD3D9TextureLockRect(std::uint64_t coreNanoseconds,
                              std::uint64_t shadowNanoseconds,
                              std::uint64_t bytes,
                              bool discard) {
  auto& c = counters();
  add(c.textureLockRectCalls);
  add(c.textureLockRectCoreNs, coreNanoseconds);
  add(c.textureLockRectShadowNs, shadowNanoseconds);
  add(c.textureLockRectBytes, bytes);
  if (discard) add(c.textureLockRectDiscardCalls);
}

void countTextureLockDiscardFillCpuTime(std::uint64_t nanoseconds, std::uint64_t bytes) {
  auto& c = counters();
  add(c.textureLockDiscardFillNs, nanoseconds);
  add(c.textureLockDiscardFillBytes, bytes);
}

void countUniformVsConsts(std::size_t bytes) {
  add(counters().uniformVsConstsCalls);
  add(counters().uniformVsConstsBytes, static_cast<std::uint64_t>(bytes));
}

void countUniformPsConsts(std::size_t bytes) {
  add(counters().uniformPsConstsCalls);
  add(counters().uniformPsConstsBytes, static_cast<std::uint64_t>(bytes));
}
// R-BACK-5.7. Increment only on the discrete path (no hasUnifiedMemory).
// Apple Silicon must never call this. Bytes argument is the staging-copy
// size so a regression's volume is observable, not just its frequency.
void countManagedTextureUploadBlit(std::uint64_t bytes) {
  add(counters().managedTextureUploadBlitCount);
  add(counters().managedTextureUploadBlitBytes, bytes);
}

void countTexturePixelFormatViewSuppressedRt(std::uint64_t bytes) {
  add(counters().texturePixelFormatViewSuppressedRtCount);
  add(counters().texturePixelFormatViewSuppressedRtBytes, bytes);
}

// R-BACK-14.* — MTLHeap pooling counters.
void countHeapAlloc(std::uint64_t bytes) {
  add(counters().heapAllocCount);
  add(counters().heapBytesAllocated, bytes);
}
void countHeapInstance() { add(counters().heapInstanceCount); }
void countHeapDirectFallback() { add(counters().heapDirectFallbackCount); }
void countHeapFragmentationFailure() { add(counters().heapFragmentationFailureCount); }
void countHeapCompaction() { add(counters().heapCompactionCount); }
void countHeapAllocFailure() { add(counters().heapAllocFailureCount); }
void countUseHeap() { add(counters().useHeapCalls); }
void countUseResource() { add(counters().useResourceCalls); }

void countSurfaceLockShadowPoolHit() { add(counters().surfaceLockShadowPoolHits); }
void countSurfaceLockShadowPoolMiss() { add(counters().surfaceLockShadowPoolMisses); }
void countSurfaceLockShadowPoolEviction() { add(counters().surfaceLockShadowPoolEvictions); }
// R-BACK-3.7 / 3.8 / 4.8 — MTLBinaryArchive prewarming + cross-process.
void countPrewarmEntriesLoaded(std::uint64_t entries) {
  add(counters().prewarmEntriesLoaded, entries);
}
void countPrewarmLoadCpuTime(std::uint64_t nanoseconds) {
  add(counters().prewarmLoadCpuNs, nanoseconds);
}
void countPrewarmFailureCorrupt() {
  add(counters().prewarmFailureCorrupt);
}
void countPrewarmFailureSchema() {
  add(counters().prewarmFailureSchema);
}
void countPrewarmFailureLockBusy() {
  add(counters().prewarmFailureLockBusy);
}
void countPrewarmFailureMissing() {
  add(counters().prewarmFailureMissing);
}
void countColdCompileAfterWarm() {
  add(counters().coldCompileCountAfterWarm);
}
void countArchiveBytes(std::uint64_t bytes) {
  counters().archiveBytes.store(bytes, std::memory_order_relaxed);
}
void countPrewarmDemotedBySize() {
  add(counters().prewarmDemotedBySize);
}
void countPrewarmAsyncCompletionCpuTime(std::uint64_t nanoseconds) {
  add(counters().prewarmAsyncCompletionCpuNs, nanoseconds);
}
void countPrewarmMilestoneSave() {
  add(counters().prewarmMilestoneSaveCount);
}
void countPrewarmSaveSkippedDebugEnv() {
  add(counters().prewarmSaveSkippedDebugEnvCount);
}

// D3DBC bytecode safe-rejection — see dxmt9_perf_counters.hpp for the
// reject-bucket taxonomy. These bumps fire from the shader decoder's
// catch site (translateD3DBytecodeToSpirv in dxmt9_shader_decoder.cpp)
// after a malformed-input check converts a parser failure into an
// empty SpirvModule. None of these counters allocate; logging is at
// trace level and gated by dxmt9::util::shouldLog.
void countShaderDecoderRejectTruncated() {
  add(counters().shaderDecoderRejectTruncated);
}
void countShaderDecoderRejectUnsupportedVersion() {
  add(counters().shaderDecoderRejectUnsupportedVersion);
}
void countShaderDecoderRejectOobRegister() {
  add(counters().shaderDecoderRejectOobRegister);
}
void countShaderDecoderRejectMissingEnd() {
  add(counters().shaderDecoderRejectMissingEnd);
}
void countShaderDecoderRejectInvalidOpcode() {
  add(counters().shaderDecoderRejectInvalidOpcode);
}
void countShaderDecoderRejectTempFloat16Unsupported() {
  add(counters().shaderDecoderRejectTempFloat16Unsupported);
}
void countShaderDecoderRejectLabelUnsupported() {
  add(counters().shaderDecoderRejectLabelUnsupported);
}
void countShaderDecoderRejectDeclUsageUnsupported() {
  add(counters().shaderDecoderRejectDeclUsageUnsupported);
}
void countShaderDecoderRejectDeclMethodUnsupported() {
  add(counters().shaderDecoderRejectDeclMethodUnsupported);
}
// WMTStoreAction: DontCare=0, Store=1, MultisampleResolve=2,
// StoreAndMultisampleResolve=3 (winemetal.h). The combined value bumps both
// store and resolve buckets so each attachment contributes the actions it
// actually performs.
void countRenderPassStoreActionColor(std::uint32_t action) {
  auto& c = counters();
  switch (action) {
    case 0: add(c.renderPassStoreActionDontCare); break;
    case 1: add(c.renderPassStoreActionStore); break;
    case 2: add(c.renderPassStoreActionResolve); break;
    case 3:
      add(c.renderPassStoreActionStore);
      add(c.renderPassStoreActionResolve);
      break;
    default: break;
  }
}

void countRenderPassStoreActionDepth(std::uint32_t action) {
  auto& c = counters();
  switch (action) {
    case 0: add(c.renderPassStoreActionDepthDontCare); break;
    case 1: add(c.renderPassStoreActionDepthStore); break;
    default: break;
  }
}

void countRenderPassStoreActionStencil(std::uint32_t action) {
  auto& c = counters();
  switch (action) {
    case 0: add(c.renderPassStoreActionStencilDontCare); break;
    case 1: add(c.renderPassStoreActionStencilStore); break;
    default: break;
  }
}
void countSyncWait(std::uint64_t nanoseconds) {
  add(counters().syncWaits);
  add(counters().syncWaitNs, nanoseconds);
  updateMax(counters().syncWaitMaxNs, nanoseconds);
  recordRing(counters().syncWaitRing, nanoseconds);
}
void countManagedBufferUpload(std::uint64_t bytes) {
  add(counters().managedBufferUploads);
  add(counters().managedBufferUploadBytes, bytes);
}

void countManagedBufferBackingInPlace() {
  add(counters().managedBufferBackingInPlace);
}

void countManagedBufferBackingReuse() {
  add(counters().managedBufferBackingReuse);
}

void countManagedBufferBackingFresh() {
  add(counters().managedBufferBackingFresh);
}
void countPresentOrdinalBoundaryWait() {
  add(counters().presentOrdinalBoundaryWaits);
}

void countPresentOrdinalBoundaryWaitNs(std::uint64_t nanoseconds) {
  add(counters().presentOrdinalBoundaryWaitNs, nanoseconds);
}

void countCompletedPresentOrdinal() {
  add(counters().completedPresentOrdinal);
}

void countPresentEncoded() {
  if (!enabled()) {
    return;
  }
  const auto value =
      counters().presentEncoded.fetch_add(1, std::memory_order_relaxed) + 1;
  if (::dxmt9::supply::enabled()) ::dxmt9::supply::present(value);
  if (::dxmt9::waittrace::enabled()) ::dxmt9::waittrace::present(value);
  const auto memoryInterval = processMemoryPresentInterval();
  if (memoryInterval != 0 && value % memoryInterval == 0) {
    sampleProcessMemory();
  }
  const auto interval = periodicPresentInterval();
  if (interval != 0 && value % interval == 0) {
    detail::report();
  }
}

void countPresentSkipped() {
  add(counters().presentSkipped);
}

void countPresentFullscreen() {
  add(counters().presentFullscreen);
}
void countPresentSourceResolved(bool hasSurface,
                                bool hasTexture,
                                bool hasResolveTexture,
                                bool invalidSize,
                                std::uint32_t width,
                                std::uint32_t height,
                                std::uint32_t format,
                                std::uint32_t sampleCount,
                                std::uint64_t sourceHandle,
                                std::uint64_t textureHandle) {
  if (!enabled()) {
    return;
  }
  add(counters().presentSourceChecks);
  if (!hasSurface) {
    add(counters().presentSourceMissingSurface);
  } else if (!hasTexture) {
    add(counters().presentSourceMissingTexture);
  } else {
    add(counters().presentSourceValid);
  }
  if (hasResolveTexture) {
    add(counters().presentSourceResolve);
  }
  if (invalidSize) {
    add(counters().presentSourceInvalidSize);
  }
  store(counters().presentSourceWidth, width);
  store(counters().presentSourceHeight, height);
  store(counters().presentSourceFormat, format);
  store(counters().presentSourceSampleCount, sampleCount);
  store(counters().presentSourceHandle, sourceHandle);
  store(counters().presentSourceTextureHandle, textureHandle);
}

void countPresentPass(std::uint32_t sourceWidth,
                      std::uint32_t sourceHeight,
                      std::uint64_t targetWidth,
                      std::uint64_t targetHeight) {
  if (!enabled()) {
    return;
  }
  add(counters().presentPass);
  store(counters().presentPassSrcWidth, sourceWidth);
  store(counters().presentPassSrcHeight, sourceHeight);
  store(counters().presentPassDstWidth, targetWidth);
  store(counters().presentPassDstHeight, targetHeight);
  updateMax(counters().presentPassDstMaxWidth, targetWidth);
  updateMax(counters().presentPassDstMaxHeight, targetHeight);
}

void countPresentSchedule(bool requestedDisplaySync, double minimumPresentDuration) {
  if (!enabled()) {
    return;
  }
  if (requestedDisplaySync) {
    add(counters().presentScheduleRequestedSync);
  } else {
    add(counters().presentScheduleRequestedImmediate);
  }
  if (minimumPresentDuration > 0.0) {
    add(counters().presentScheduleAfterMinimumDuration);
    const auto nanoseconds =
        static_cast<std::uint64_t>(minimumPresentDuration * 1000000000.0 + 0.5);
    add(counters().presentMinimumDurationNs, nanoseconds);
    updateMax(counters().presentMinimumDurationMaxNs, nanoseconds);
  } else {
    add(counters().presentScheduleImmediate);
  }
}

void countPresentAcquireWait(std::uint64_t nanoseconds) {
  add(counters().presentAcquireWaits);
  add(counters().presentAcquireWaitNs, nanoseconds);
  updateMax(counters().presentAcquireWaitMaxNs, nanoseconds);
  if (nanoseconds >= 1000000ull) {
    add(counters().presentAcquireSlowWaits);
  }
  recordRing(counters().presentAcquireWaitRing, nanoseconds);
}
void countPresentAsyncAcquireWait(std::uint64_t nanoseconds) {
  add(counters().presentAsyncAcquireWaits);
  add(counters().presentAsyncAcquireWaitNs, nanoseconds);
  updateMax(counters().presentAsyncAcquireWaitMaxNs, nanoseconds);
  if (nanoseconds >= 1000000ull) {
    add(counters().presentAsyncAcquireSlowWaits);
  }
  recordRing(counters().presentAsyncAcquireWaitRing, nanoseconds);
}

void countPresentTokenWait(std::uint64_t nanoseconds) {
  add(counters().presentTokenWaits);
  add(counters().presentTokenWaitNs, nanoseconds);
  updateMax(counters().presentTokenWaitMaxNs, nanoseconds);
  if (nanoseconds >= 1000000ull) {
    add(counters().presentTokenSlowWaits);
  }
  recordRing(counters().presentTokenWaitRing, nanoseconds);
}

void countPresentPreAcquireRequest() {
  add(counters().presentPreAcquireRequests);
}

void countPresentPreAcquireHit() {
  add(counters().presentPreAcquireHits);
}

void countPresentPreAcquireMiss() {
  add(counters().presentPreAcquireMisses);
}

void countPresentPreAcquireWait(std::uint64_t nanoseconds) {
  add(counters().presentPreAcquireWaitNs, nanoseconds);
  updateMax(counters().presentPreAcquireWaitMaxNs, nanoseconds);
  recordRing(counters().presentPreAcquireWaitRing, nanoseconds);
}

void countPresentSetPropsWait(std::uint64_t nanoseconds) {
  add(counters().presentSetPropsWaits);
  add(counters().presentSetPropsWaitNs, nanoseconds);
  recordRing(counters().presentSetPropsWaitRing, nanoseconds);
}

}  // namespace dxmt9::perf
