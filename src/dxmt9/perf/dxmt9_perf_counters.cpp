#include "dxmt9_perf_counters.hpp"
#include "../observations/diagnostic_sink.hpp"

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
using detail::counters;
using detail::load;
using detail::PercentileRing;

namespace {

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
void addEnabledNonZero(std::atomic<std::uint64_t>& counter, std::uint64_t value) {
  if (value != 0) {
    counter.fetch_add(value, std::memory_order_relaxed);
  }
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
         !counter.compare_exchange_weak(current, value, std::memory_order_relaxed)) {
  }
}

void sampleProcessMemory() {
  observations::DiagnosticContext sample;
  task_vm_info_data_t taskInfo{};
  mach_msg_type_number_t taskInfoCount = TASK_VM_INFO_COUNT;
  if (task_info(mach_task_self(), TASK_VM_INFO, reinterpret_cast<task_info_t>(&taskInfo),
                &taskInfoCount) != KERN_SUCCESS) {
    add(counters().processMemoryQueryFailures);
    sample.timestamp = sample.generation ? tracing::now_ns() : 0;
    observations::value(observations::Source::ProcessMemory, "sample_status", 0,
                        "bool:sample-failed", sample);
    return;
  }
  // task_info is versioned: never report fields beyond the returned word
  // count, even when the kernel call itself succeeded.
  if (taskInfoCount < TASK_VM_INFO_COUNT) {
    add(counters().processMemoryQueryFailures);
    sample.timestamp = sample.generation ? tracing::now_ns() : 0;
    observations::value(observations::Source::ProcessMemory, "sample_status", 0,
                        "bool:sample-failed", sample);
    return;
  }

  LowAddressMapSummary low4{};
  mach_vm_address_t address = 0;
  natural_t depth = 0;
  while (address < kLow4GiBDomainEnd) {
    mach_vm_size_t size = 0;
    vm_region_submap_info_data_64_t region{};
    mach_msg_type_number_t regionCount = VM_REGION_SUBMAP_INFO_COUNT_64;
    const auto result =
        mach_vm_region_recurse(mach_task_self(), &address, &size, &depth,
                               reinterpret_cast<vm_region_recurse_info_t>(&region), &regionCount);
    if (result == KERN_INVALID_ADDRESS) {
      break;
    }
    if (result != KERN_SUCCESS || size == 0) {
      add(counters().processMemoryQueryFailures);
      sample.timestamp = sample.generation ? tracing::now_ns() : 0;
      observations::value(observations::Source::ProcessMemory, "sample_status", 0,
                          "bool:sample-failed", sample);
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
      observations::value(observations::Source::ProcessMemory, "sample_status", 0,
                          "bool:sample-failed", sample);
      return;
    }
    address = static_cast<mach_vm_address_t>(end);
  }
  low4 = finishLowAddressMapSummary(low4);
  if (!low4.valid) {
    add(counters().processMemoryQueryFailures);
    sample.timestamp = sample.generation ? tracing::now_ns() : 0;
    observations::value(observations::Source::ProcessMemory, "sample_status", 0,
                        "bool:sample-failed", sample);
    return;
  }

  auto& c = counters();
  add(c.processMemorySamples);
  c.processMemoryRssBytes.store(taskInfo.resident_size, std::memory_order_relaxed);
  updateMax(c.processMemoryRssPeakBytes, taskInfo.resident_size);
  c.processMemoryVmBytes.store(taskInfo.virtual_size, std::memory_order_relaxed);
  updateMax(c.processMemoryVmPeakBytes, taskInfo.virtual_size);
  c.processMemoryPhysicalFootprintBytes.store(taskInfo.phys_footprint, std::memory_order_relaxed);
  updateMax(c.processMemoryPhysicalFootprintPeakBytes, taskInfo.phys_footprint);
  c.processMemoryLow4MappedBytes.store(low4.mappedBytes, std::memory_order_relaxed);
  updateMax(c.processMemoryLow4MappedPeakBytes, low4.mappedBytes);
  c.processMemoryLow4LargestGapBytes.store(low4.largestGapBytes, std::memory_order_relaxed);
  updateMin(c.processMemoryLow4LargestGapMinBytes, low4.largestGapBytes);
  sample.timestamp = sample.generation ? tracing::now_ns() : 0;
  observations::value(observations::Source::ProcessMemory, "sample_status", 1, "bool:sample-valid",
                      sample);
  observations::value(observations::Source::ProcessMemory, "rss", taskInfo.resident_size,
                      "bytes:sample", sample);
  observations::value(observations::Source::ProcessMemory, "vm", taskInfo.virtual_size,
                      "bytes:sample", sample);
  observations::value(observations::Source::ProcessMemory, "physical_footprint",
                      taskInfo.phys_footprint, "bytes:sample", sample);
  observations::value(observations::Source::ProcessMemory, "low4_mapped", low4.mappedBytes,
                      "bytes:sample", sample);
  observations::value(observations::Source::ProcessMemory, "low4_largest_gap", low4.largestGapBytes,
                      "bytes:sample", sample);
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

void recordPsoCacheSourceGeneration(bool success, std::uint64_t sourceBytes) noexcept {
  if (!psoCacheDiagnosticsEnabled()) {
    return;
  }
  auto& c = counters();
  c.psoCacheSourceGenerationAttempts.fetch_add(1, std::memory_order_relaxed);
  if (success) {
    c.psoCacheSourceGenerationSuccess.fetch_add(1, std::memory_order_relaxed);
  } else {
    c.psoCacheSourceGenerationFailure.fetch_add(1, std::memory_order_relaxed);
  }
  if (sourceBytes != 0) {
    c.psoCacheSourceGenerationBytes.fetch_add(sourceBytes, std::memory_order_relaxed);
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
    c.psoCacheSourceLibraryInsertions.fetch_add(1, std::memory_order_relaxed);
  }
}
void recordPsoCacheDiagnosticTrackerOverflow() noexcept {
  if (!psoCacheDiagnosticsEnabled()) {
    return;
  }
  counters().psoCacheDiagnosticTrackerOverflow.fetch_add(1, std::memory_order_relaxed);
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

void recordPsoBackendDistinctIdentityAxis(PsoBackendIdentityAxis axis) noexcept {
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

void countDrawCall(std::uint32_t primitiveType, std::uint32_t primitiveCount,
                   std::uint64_t vertexCount, bool indexed, bool expandedIndexed,
                   std::size_t userVertexBytes, std::size_t userIndexBytes) {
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

void countBaseStateBind(std::uint32_t textureBinds, std::uint32_t samplerBinds,
                        std::uint32_t vertexBufferBinds, std::uint32_t indexBufferBinds,
                        std::uint32_t uniformBufferBinds, std::uint32_t pipelineBinds,
                        std::uint32_t depthStateBinds, std::uint32_t viewportBinds,
                        std::uint32_t scissorBinds, std::uint32_t rasterizerBinds) {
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

void countBaseStateBindSkip(std::uint32_t textureBinds, std::uint32_t samplerBinds) {
  if (!enabled()) return;
  auto& c = counters();
  addEnabledNonZero(c.bindTextureSkipped, textureBinds);
  addEnabledNonZero(c.bindSamplerSkipped, samplerBinds);
}

void countBaseStateBindSkipExtended(std::uint32_t vertexBufferBinds, std::uint32_t indexBufferBinds,
                                    std::uint32_t pipelineBinds, std::uint32_t depthStateBinds,
                                    std::uint32_t viewportBinds, std::uint32_t scissorBinds,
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
void countDrawGeometryDiagnostics(bool fixedFunctionPath, bool indexed, bool index32, bool direct,
                                  bool up, bool expanded, bool nonZeroBaseVertex,
                                  bool nonZeroStartIndex, bool nonZeroStream0Offset,
                                  std::uint32_t stream0Stride, std::uint64_t vertexDeclHash) {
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


void countD3D9BufferLock(std::uint64_t nanoseconds, std::uint64_t bytes,
                         std::uint64_t shadowAllocNanoseconds, std::uint64_t shadowCopyNanoseconds,
                         std::uint32_t d3dFlags, std::uint32_t usage, std::uint32_t pool,
                         bool fullResource, bool shadowCopy) {
  static constexpr std::uint32_t kD3DLockReadOnly = 0x00000010u;
  static constexpr std::uint32_t kD3DLockNoOverwrite = 0x00001000u;
  static constexpr std::uint32_t kD3DLockDiscard = 0x00002000u;
  static constexpr std::uint32_t kUsageWriteOnly = 0x00000008u;
  static constexpr std::uint32_t kUsageDynamic = 0x00000200u;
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

void countD3D9BufferUnlock(std::uint64_t nanoseconds, std::uint64_t writebackNanoseconds,
                           std::uint64_t coreNanoseconds, std::uint64_t writebackBytes,
                           bool uploaded, bool shadowActive) {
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
void countD3D9BufferUploadFull(std::uint64_t nanoseconds, std::uint64_t bytes, std::uint32_t pool) {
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

void countD3D9BufferUploadRange(std::uint64_t nanoseconds, std::uint64_t bytes, bool discard) {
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

void countD3D9SurfaceLockRect(std::uint64_t coreNanoseconds, std::uint64_t shadowNanoseconds,
                              std::uint64_t bytes, bool discard) {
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

void countD3D9TextureLockRect(std::uint64_t coreNanoseconds, std::uint64_t shadowNanoseconds,
                              std::uint64_t bytes, bool discard) {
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

void noteUmaRingActive(bool active) {
  if (!enabled()) return;
  counters().umaRingActive.store(active ? 1u : 0u, std::memory_order_relaxed);
}

void countUmaRingBufZeroCopyHit() {
  add(counters().umaRingBufZeroCopyHits);
}

void countUmaRingBufCopyFallback() {
  add(counters().umaRingBufCopyFallbacks);
}

void countUmaRingTexUpload(std::uint64_t bytes, bool zeroCopy) {
  add(counters().umaRingTexUploads);
  add(counters().umaRingTexUploadBytes, bytes);
  if (zeroCopy) add(counters().umaRingTexZeroCopyHits);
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
void countHeapInstance() {
  add(counters().heapInstanceCount);
}
void countHeapDirectFallback() {
  add(counters().heapDirectFallbackCount);
}
void countHeapFragmentationFailure() {
  add(counters().heapFragmentationFailureCount);
}
void countHeapCompaction() {
  add(counters().heapCompactionCount);
}
void countHeapAllocFailure() {
  add(counters().heapAllocFailureCount);
}

void countSurfaceLockShadowPoolHit() {
  add(counters().surfaceLockShadowPoolHits);
}
void countSurfaceLockShadowPoolMiss() {
  add(counters().surfaceLockShadowPoolMisses);
}
void countSurfaceLockShadowPoolEviction() {
  add(counters().surfaceLockShadowPoolEvictions);
}
// R-BACK-3.7 / 3.8 / 4.8 — MTL4Archive prewarming + cross-process.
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
    case 0:
      add(c.renderPassStoreActionDontCare);
      break;
    case 1:
      add(c.renderPassStoreActionStore);
      break;
    case 2:
      add(c.renderPassStoreActionResolve);
      break;
    case 3:
      add(c.renderPassStoreActionStore);
      add(c.renderPassStoreActionResolve);
      break;
    default:
      break;
  }
}

void countRenderPassStoreActionDepth(std::uint32_t action) {
  auto& c = counters();
  switch (action) {
    case 0:
      add(c.renderPassStoreActionDepthDontCare);
      break;
    case 1:
      add(c.renderPassStoreActionDepthStore);
      break;
    default:
      break;
  }
}

void countRenderPassStoreActionStencil(std::uint32_t action) {
  auto& c = counters();
  switch (action) {
    case 0:
      add(c.renderPassStoreActionStencilDontCare);
      break;
    case 1:
      add(c.renderPassStoreActionStencilStore);
      break;
    default:
      break;
  }
}

void countRenderPassLoadActionColorDontCare(bool fullscreenOverwrite) {
  auto& c = counters();
  add(c.renderPassLoadActionDontCare);
  if (fullscreenOverwrite) {
    add(c.renderPassFullscreenOverwriteDontCare);
  }
}

void countSubpassFusionDiag(SubpassFusionDiagBucket bucket, std::uint64_t delta) {
  if (delta == 0u) return;
  auto& c = counters();
  switch (bucket) {
    case SubpassFusionDiagBucket::FusedSubpasses:
      add(c.subpassFusionFusedSubpasses, delta);
      break;
    case SubpassFusionDiagBucket::ElidedStores:
      add(c.subpassFusionElidedStores, delta);
      break;
    case SubpassFusionDiagBucket::AdjacentPairs:
      add(c.subpassFusionAdjacentPairs, delta);
      break;
    case SubpassFusionDiagBucket::IslandsAnalyzed:
      add(c.subpassFusionIslandsAnalyzed, delta);
      break;
    case SubpassFusionDiagBucket::ChunkSkipInStreamUpload:
      add(c.subpassFusionChunkSkipInStreamUpload, delta);
      break;
    case SubpassFusionDiagBucket::RejectSizeMismatch:
      add(c.subpassFusionRejectSizeMismatch, delta);
      break;
    case SubpassFusionDiagBucket::RejectDsMismatch:
      add(c.subpassFusionRejectDsMismatch, delta);
      break;
    case SubpassFusionDiagBucket::RejectComplexClear:
      add(c.subpassFusionRejectComplexClear, delta);
      break;
    case SubpassFusionDiagBucket::RejectSurfaceIneligible:
      add(c.subpassFusionRejectSurfaceIneligible, delta);
      break;
    case SubpassFusionDiagBucket::RejectNoPs:
      add(c.subpassFusionRejectNoPs, delta);
      break;
    case SubpassFusionDiagBucket::RejectViewport:
      add(c.subpassFusionRejectViewport, delta);
      break;
    case SubpassFusionDiagBucket::RejectSrgb:
      add(c.subpassFusionRejectSrgb, delta);
      break;
    case SubpassFusionDiagBucket::RejectUnreadableBuffer:
      add(c.subpassFusionRejectUnreadableBuffer, delta);
      break;
    case SubpassFusionDiagBucket::RejectPrimCount:
      add(c.subpassFusionRejectPrimCount, delta);
      break;
    case SubpassFusionDiagBucket::RejectVsNotPassthrough:
      add(c.subpassFusionRejectVsNotPassthrough, delta);
      break;
    case SubpassFusionDiagBucket::RejectPsCoord:
      add(c.subpassFusionRejectPsCoord, delta);
      break;
    case SubpassFusionDiagBucket::RejectTexFormat:
      add(c.subpassFusionRejectTexFormat, delta);
      break;
    case SubpassFusionDiagBucket::RejectVertexData:
      add(c.subpassFusionRejectVertexData, delta);
      break;
    case SubpassFusionDiagBucket::RejectMultiDrawMismatch:
      add(c.subpassFusionRejectMultiDrawMismatch, delta);
      break;
    case SubpassFusionDiagBucket::RejectWarAlias:
      add(c.subpassFusionRejectWarAlias, delta);
      break;
    case SubpassFusionDiagBucket::RejectPlannerOther:
      add(c.subpassFusionRejectPlannerOther, delta);
      break;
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
  const auto value = counters().presentEncoded.fetch_add(1, std::memory_order_relaxed) + 1;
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
void countPresentSourceResolved(bool hasSurface, bool hasTexture, bool hasResolveTexture,
                                bool invalidSize, std::uint32_t width, std::uint32_t height,
                                std::uint32_t format, std::uint32_t sampleCount,
                                std::uint64_t sourceHandle, std::uint64_t textureHandle) {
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

void countPresentPass(std::uint32_t sourceWidth, std::uint32_t sourceHeight,
                      std::uint64_t targetWidth, std::uint64_t targetHeight) {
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
