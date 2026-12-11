#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace dxmt9::perf::detail {

// 256-sample sliding ring of nanosecond samples used to compute P50/P95/P99
// in the shutdown report. Lock-free: writers race only on `head_` (atomic
// fetch_add, relaxed) and on the slot store (relaxed). Two threads racing for
// the same slot may overwrite each other's sample, but at the per-draw rate
// the steady-state percentile estimate is unaffected. Reading is one-shot at
// process exit, so a coarse snapshot via relaxed loads is acceptable.
//
// Capacity 256 keeps the per-counter footprint small (~2 KiB of atomics) and
// pushes P99 rank from 63/64 to 253/256, where a single late outlier no longer
// shifts the published percentile by a full bucket. Sort cost at shutdown is
// O(N log N) on N=256 — irrelevant against the rest of the report.
class PercentileRing {
public:
  static constexpr std::size_t kCapacity = 256;

  void record(std::uint64_t nanoseconds) {
    const auto slot = head_.fetch_add(1, std::memory_order_relaxed) % kCapacity;
    samples_[slot].store(nanoseconds, std::memory_order_relaxed);
    auto current = count_.load(std::memory_order_relaxed);
    while (current < kCapacity &&
           !count_.compare_exchange_weak(current, current + 1, std::memory_order_relaxed)) {
    }
  }

  std::vector<std::uint64_t> snapshot() const {
    const auto size = std::min<std::size_t>(count_.load(std::memory_order_relaxed), kCapacity);
    std::vector<std::uint64_t> out;
    out.reserve(size);
    for (std::size_t i = 0; i < size; ++i) {
      out.push_back(samples_[i].load(std::memory_order_relaxed));
    }
    std::sort(out.begin(), out.end());
    return out;
  }

  // p in [0.0, 1.0]. Returns 0 when the ring is empty. Uses nearest-rank
  // (ceil) over the sorted snapshot, stable for the kCapacity range used here
  // and matching what runbook scripts expect.
  struct Observation {
    std::uint64_t value, samples;
  };
  Observation observePercentile(double p) const {
    const auto sorted = snapshot();
    if (sorted.empty()) {
      return {0, 0};
    }
    if (p <= 0.0) {
      return {sorted.front(), sorted.size()};
    }
    if (p >= 1.0) {
      return {sorted.back(), sorted.size()};
    }
    auto rank = static_cast<std::size_t>(p * static_cast<double>(sorted.size()));
    if (rank >= sorted.size()) {
      rank = sorted.size() - 1;
    }
    return {sorted[rank], sorted.size()};
  }

  std::uint64_t percentile(double p) const { return observePercentile(p).value; }

private:
  std::array<std::atomic<std::uint64_t>, kCapacity> samples_{};
  std::atomic<std::uint32_t> head_{0};
  std::atomic<std::uint32_t> count_{0};
};

struct Counters {
  // R-BACK-2.10 / 2.27 admit + ring heap fallback gauges.
  // Canonical command-chunk counters. The emitted suffixless keys are the
  // promoted telemetry schema.
  // Populated-slot continuation admission is intentionally narrower than the
  // ordinary direct lane. These counters distinguish a proof failure from a
  // structural exclusion and make the carrier-free claim auditable.
  // Lease-span routing (R-BACK-2.102). Count-only; every row is written only
  // while perf counters are enabled.
  // R-BACK-2.105 retained-capacity reuse. `reused` is an empty-slot arm that
  // allocated nothing and settled no aggregate lease; `reuse_rejected` is the
  // predicate-vs-restore drift guard and must stay zero.
  // Heavy opt-in planReplayEmission / RecordCapacityDelta attribution. These
  // are published once per raw source from a producer-local aggregate.
  std::atomic<std::uint64_t> compatDrawBatchesPublished{0};
  std::atomic<std::uint64_t> compatDrawBatchDraws{0};
  std::atomic<std::uint64_t> compatDrawBatchMultiDrawBatches{0};
  std::atomic<std::uint64_t> compatDrawBatchMaxDraws{0};
  std::atomic<std::uint64_t> compatDrawBatchStarts{0};
  std::atomic<std::uint64_t> compatDrawBatchExtends{0};
  std::atomic<std::uint64_t> compatDrawBatchUnbatchedDraws{0};
  std::atomic<std::uint64_t> compatDrawBatchCutIdentity{0};
  std::atomic<std::uint64_t> compatDrawBatchCutCapacity{0};
  std::atomic<std::uint64_t> compatDrawBatchCutUnbatchable{0};
  std::atomic<std::uint64_t> ringArenaHeapFallbackCount{0};
  std::atomic<std::uint64_t> ringArenaHeapFallbackBytes{0};
  std::atomic<std::uint64_t> ringArenaHeapFallbackCountArgbuf{0};
  std::atomic<std::uint64_t> ringArenaHeapFallbackCountLambda{0};
  std::atomic<std::uint64_t> ringArenaHeapFallbackCountStaging{0};
  std::atomic<std::uint64_t> ringArenaHeapFallbackCountCopyTemp{0};
  std::atomic<std::uint64_t> stretchBlitCopy{0};
  std::atomic<std::uint64_t> stretchRenderPass{0};
  std::atomic<std::uint64_t> stretchFullscreen{0};
  // Tape-gated CPU-ready session join lane (DXMT9_CPU_READY_TAPE):
  // Heavy opt-in per-child phase split (`DXMT9_PERF_PARALLEL_CHILD_SPLIT`),
  // sized to calibrate the Q16.16 per-child setup term in
  // `buildParallelPassCandidateCost`. Setup covers Metal encoder obtain plus
  // binding/state prologue up to the first draw issue; body covers the draw
  // loop; end covers the child's `endEncoding()`. Sample counters are kept
  // per phase so ms/child is directly computable even if a phase is skipped
  // by an early return.
  // Typed breakdown of adapter-considered candidates whose certificate was
  // valid but the proof-core selector still rejected them
  // (`decision.certificateValid() && !decision.selected()`), keyed by
  // `ParallelPassCandidateSelectionFailure`. `None` never appears here: it
  // means the candidate was selected. Their sum equals
  // `parallelPassAdapterCertificateValid - parallelPassAdapterSelected`.
  std::atomic<std::uint64_t> commandBuffers{0};
  // R-BACK-2.29..2.32 — sub-command-buffer chain instrumentation.
  // subCommandBufferCommits aggregates every mid-chunk commit that a
  // chunk performs (one per split point that closes a non-final
  // MTLCommandBuffer in the chain). chunkSubCBCountMax is the
  // worst-case per-chunk chain length observed (mid + final commits
  // combined), folded in at encodeChunk exit via updateMax.
  // M5 — gpu_command_buffer_errors. Incremented once per Metal
  // CommandBuffer that surfaces WMTCommandBufferStatusError; intended as
  // a regression sentinel (R-BACK GPU faults) — paired with an
  // expected_counters entry on perf probes so a fault trips L3.
  std::atomic<std::uint64_t> gpuCommandBufferErrors{0};
  std::atomic<std::uint64_t> metalBuffers{0};
  std::atomic<std::uint64_t> metalBufferBytes{0};
  std::atomic<std::uint64_t> pipelineBuilds{0};
  std::atomic<std::uint64_t> pipelineHitDraw{0};
  std::atomic<std::uint64_t> pipelineHitFill{0};
  std::atomic<std::uint64_t> pipelineHitStretch{0};
  std::atomic<std::uint64_t> pipelineMissDraw{0};
  std::atomic<std::uint64_t> pipelineMissFill{0};
  std::atomic<std::uint64_t> pipelineMissStretch{0};
  std::atomic<std::uint64_t> pipelineBuildDraw{0};
  std::atomic<std::uint64_t> pipelineBuildFill{0};
  std::atomic<std::uint64_t> pipelineBuildStretch{0};
  std::atomic<std::uint64_t> pipelineBuildPresent{0};
  std::atomic<std::uint64_t> sourceLibraryEntries{0};
  std::atomic<std::uint64_t> sourceLibraryEntriesMax{0};
  // Opt-in PSO-cache diagnostics. These counters are deliberately separate
  // from the long-standing pipeline counters: the producer records lookup
  // disposition, source generation, and publication work only when both
  // `DXMT_PERF_COUNTERS` and `DXMT9_PERF_PSO_CACHE_DIAGNOSTICS` are set.
  std::atomic<std::uint64_t> psoCacheProbeLookups{0};
  std::atomic<std::uint64_t> psoCacheProbeHits{0};
  std::atomic<std::uint64_t> psoCacheProbeMisses{0};
  std::atomic<std::uint64_t> psoCacheProbeStale{0};
  std::atomic<std::uint64_t> psoCacheFinalLookups{0};
  std::atomic<std::uint64_t> psoCacheFinalHits{0};
  std::atomic<std::uint64_t> psoCacheFinalMisses{0};
  std::atomic<std::uint64_t> psoCacheFinalInsertions{0};
  std::atomic<std::uint64_t> psoCacheFinalHitsAfterSource{0};
  std::atomic<std::uint64_t> psoCacheSourceGenerationAttempts{0};
  std::atomic<std::uint64_t> psoCacheSourceGenerationSuccess{0};
  std::atomic<std::uint64_t> psoCacheSourceGenerationFailure{0};
  std::atomic<std::uint64_t> psoCacheSourceGenerationBytes{0};
  std::atomic<std::uint64_t> psoCacheSourceLibraryLookups{0};
  std::atomic<std::uint64_t> psoCacheSourceLibraryHits{0};
  std::atomic<std::uint64_t> psoCacheSourceLibraryMisses{0};
  std::atomic<std::uint64_t> psoCacheSourceLibraryInsertions{0};
  std::atomic<std::uint64_t> psoCacheDiagnosticTrackerOverflow{0};
  std::atomic<std::uint64_t> psoCacheDistinctSourceTuples{0};
  std::atomic<std::uint64_t> psoCacheMaxFinalFanoutPerSourceTuple{0};
  std::atomic<std::uint64_t> psoCacheDistinctBackendIdentities{0};
  std::atomic<std::uint64_t> psoBackendDistinctVertexShaderIdentities{0};
  std::atomic<std::uint64_t> psoBackendDistinctPixelShaderIdentities{0};
  std::atomic<std::uint64_t> psoBackendDistinctClipPlaneMasks{0};
  std::atomic<std::uint64_t> psoBackendDistinctVertexLayouts{0};
  std::atomic<std::uint64_t> psoBackendDistinctVertexElementLayouts{0};
  std::atomic<std::uint64_t> psoBackendDistinctStream0Offsets{0};
  std::atomic<std::uint64_t> psoBackendDistinctExtraStreamOffsetShapes{0};
  std::atomic<std::uint64_t> psoBackendDistinctStream0Strides{0};
  std::atomic<std::uint64_t> psoBackendDistinctExtraStreamStrideShapes{0};
  std::atomic<std::uint64_t> psoBackendDistinctFvfs{0};
  std::atomic<std::uint64_t> psoBackendDistinctDepthFormats{0};
  std::atomic<std::uint64_t> psoBackendDistinctStencilFormats{0};
  std::atomic<std::uint64_t> psoCacheDistinctVertexSources{0};
  std::atomic<std::uint64_t> psoCacheDistinctFragmentSources{0};
  std::atomic<std::uint64_t> psoCacheDistinctTileSources{0};
  std::atomic<std::uint64_t> psoCacheDistinctVsoutShapes{0};
  std::atomic<std::uint64_t> psoCacheDistinctTextureMasks{0};
  std::atomic<std::uint64_t> psoCacheDistinctTextureTypes{0};
  std::atomic<std::uint64_t> psoCacheDistinctSampledDepthShapes{0};
  std::atomic<std::uint64_t> psoCacheDistinctFetch4Shapes{0};
  std::atomic<std::uint64_t> psoCacheDistinctX8Shapes{0};
  std::atomic<std::uint64_t> psoCacheDistinctSampleCounts{0};
  std::atomic<std::uint64_t> psoCacheDistinctColorFormatShapes{0};
  std::atomic<std::uint64_t> psoCacheDistinctBlendShapes{0};
  std::atomic<std::uint64_t> psoCacheDistinctDepthStencilShapes{0};
  std::atomic<std::uint64_t> psoCacheDistinctModeBits{0};
  std::atomic<std::uint64_t> pipelineBuildFailDraw{0};
  std::atomic<std::uint64_t> pipelineBuildFailLibrary{0};
  std::atomic<std::uint64_t> pipelineBuildFailFunction{0};
  std::atomic<std::uint64_t> pipelineBuildFailPso{0};
  std::atomic<std::uint64_t> shaderVariantKeyHashCpuNs{0};
  std::atomic<std::uint64_t> shaderVariantKeyHashCpuMaxNs{0};
  std::atomic<std::uint64_t> renderPassBegin{0};
  std::atomic<std::uint64_t> renderPassEnd{0};
  std::atomic<std::uint64_t> renderSplitFinal{0};
  std::atomic<std::uint64_t> renderSplitRenderTargetChange{0};
  std::atomic<std::uint64_t> renderSplitHazard{0};
  std::atomic<std::uint64_t> renderSplitClearBarrier{0};
  std::atomic<std::uint64_t> renderSplitSurfaceCopy{0};
  std::atomic<std::uint64_t> renderSplitStretchRect{0};
  std::atomic<std::uint64_t> renderSplitReadback{0};
  std::atomic<std::uint64_t> renderSplitColorFill{0};
  std::atomic<std::uint64_t> renderSplitPresent{0};
  std::atomic<std::uint64_t> renderSplitPresentAcquire{0};
  std::atomic<std::uint64_t> renderSplitTileMidPassIneligible{0};
  std::atomic<std::uint64_t> renderSplitOrderedControl{0};
  // Historical importer/replay detail columns remain in the JSON schema
  // at zero for result-parser compatibility. Fields in this block that still
  // have a count* entry are shared by the canonical replay path.
  std::atomic<std::uint64_t> d3d9DrawStateCacheHits{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheMisses{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheHitWithIndex{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheMissWithIndex{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheHitNoIndex{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheMissNoIndex{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheDirectHits{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheDirectMisses{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheDirectHitWithIndex{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheDirectMissWithIndex{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheDirectHitNoIndex{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheDirectMissNoIndex{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheBatchHits{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheBatchMisses{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheUniformRefreshes{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheBatchMissReasonUnknown{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheBatchMissReasonBindingOnly{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheBatchMissReasonSingleRenderState{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheBatchMissReasonSingleTexture{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheBatchMissReasonSingleFvfVdecl{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheBatchMissReasonSingleShader{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheBatchMissReasonSingleRtDepth{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheBatchMissReasonSingleViewportScissor{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheBatchMissReasonSingleTssSampler{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheBatchMissReasonSingleFfpClip{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheBatchMissReasonSingleBroad{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheBatchMissReasonMixed2{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheBatchMissReasonMixed3{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheBatchMissReasonMixed4Plus{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheBatchMissReasonHasRenderState{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheBatchMissReasonHasTexture{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheBatchMissReasonHasFvfVdecl{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheBatchMissReasonHasShader{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheBatchMissReasonHasRtDepth{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheBatchMissReasonHasViewportScissor{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheBatchMissReasonHasTssSampler{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheBatchMissReasonHasFfpClip{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheBatchMissReasonHasBroad{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheBatchMissReasonHasTextureShader{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheBatchMissReasonHasTextureFvfVdecl{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheBatchMissReasonHasShaderFvfVdecl{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheBatchMissReasonHasTextureTssSampler{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheBatchMissReasonHasTextureShaderFvfVdecl{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheBatchMissReasonHasTextureShaderTssSampler{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheBatchMissReasonHasTextureFvfVdeclTssSampler{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheBatchMissReasonHasShaderFvfVdeclTssSampler{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheBatchMissReasonHasTextureShaderFvfVdeclTssSampler{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissSemanticReuseProbeSamples{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissSemanticReuseProbeHits{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissSemanticReuseProbeMisses{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissSemanticReuseProbeHitDistance1{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissSemanticReuseProbeHitDistance2{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissSemanticReuseProbeHitDistance3To4{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissSemanticReuseProbeHitDistance5To8{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissSemanticObserverSamples{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissSemanticObserverSame{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissSemanticObserverChanged{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissSemanticObserverShaderLayout{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissSemanticObserverUniformGeneration{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissSemanticObserverUniformPayload{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissSemanticObserverResourceIdentity{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheStateBlockEffectObserverSamples{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheStateBlockEffectObserverSame{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheStateBlockEffectObserverChanged{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheStateBlockEffectObserverShaderLayout{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheStateBlockEffectObserverKey{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheStateBlockEffectObserverUniformGeneration{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheStateBlockEffectObserverUniformPayload{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheStateBlockEffectObserverResourceIdentity{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheMissAfterUnknown{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheMissAfterMutableState{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheMissAfterDrawPacket{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheMissAfterRenderState{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheMissAfterTexture{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheMissAfterStream{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheMissAfterIndexBuffer{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheMissAfterFvfVdecl{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheMissAfterShader{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheMissAfterRenderTargetDepth{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheMissAfterViewportScissor{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheMissAfterTextureStageSampler{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheMissAfterFfpState{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheMissAfterClipPlane{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheMissAfterStateBlock{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheMissAfterReset{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheMissAfterSwapChain{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheMissAfterTextureLod{0};
  std::atomic<std::uint64_t> drawCalls{0};
  std::atomic<std::uint64_t> drawIndexedCalls{0};
  std::atomic<std::uint64_t> drawExpandedIndexedCalls{0};
  std::atomic<std::uint64_t> drawPrimitiveCount{0};
  std::atomic<std::uint64_t> drawTriangleEstimate{0};
  std::atomic<std::uint64_t> drawVertexCount{0};
  std::atomic<std::uint64_t> drawUpVertexBytes{0};
  std::atomic<std::uint64_t> drawUpIndexBytes{0};
  std::atomic<std::uint64_t> bindTexture{0};
  std::atomic<std::uint64_t> bindSampler{0};
  std::atomic<std::uint64_t> bindTextureSkipped{0};
  std::atomic<std::uint64_t> bindSamplerSkipped{0};
  std::atomic<std::uint64_t> bindVertexBuffer{0};
  std::atomic<std::uint64_t> bindVertexBufferSkipped{0};
  std::atomic<std::uint64_t> bindIndexBuffer{0};
  std::atomic<std::uint64_t> bindIndexBufferSkipped{0};
  std::atomic<std::uint64_t> bindUniformBuffer{0};
  std::atomic<std::uint64_t> bindPipeline{0};
  std::atomic<std::uint64_t> bindPipelineSkipped{0};
  std::atomic<std::uint64_t> bindDepthState{0};
  std::atomic<std::uint64_t> bindDepthStateSkipped{0};
  std::atomic<std::uint64_t> bindViewport{0};
  std::atomic<std::uint64_t> bindViewportSkipped{0};
  std::atomic<std::uint64_t> bindScissor{0};
  std::atomic<std::uint64_t> bindScissorSkipped{0};
  std::atomic<std::uint64_t> bindRasterizer{0};
  std::atomic<std::uint64_t> bindRasterizerSkipped{0};
  std::atomic<std::uint64_t> drawGeometrySamples{0};
  std::atomic<std::uint64_t> drawGeometryFfp{0};
  std::atomic<std::uint64_t> drawGeometryVs{0};
  std::atomic<std::uint64_t> drawGeometryIndexed{0};
  std::atomic<std::uint64_t> drawGeometryIndex16{0};
  std::atomic<std::uint64_t> drawGeometryIndex32{0};
  std::atomic<std::uint64_t> drawGeometryDirect{0};
  std::atomic<std::uint64_t> drawGeometryUp{0};
  std::atomic<std::uint64_t> drawGeometryExpanded{0};
  std::atomic<std::uint64_t> drawGeometryNonZeroBaseVertex{0};
  std::atomic<std::uint64_t> drawGeometryNonZeroStartIndex{0};
  std::atomic<std::uint64_t> drawGeometryNonZeroStream0Offset{0};
  std::atomic<std::uint64_t> drawGeometryLastStream0Stride{0};
  std::atomic<std::uint64_t> drawGeometryLastVertexDeclHash{0};
  // M4 — per-command-buffer GPU time, sampled via MTLCommandBuffer.GPUStartTime
  // / GPUEndTime when the buffer reaches Completed. Skipped on samples where
  // the driver returns 0 / non-monotonic values.
  std::atomic<std::uint64_t> gpuCommandBufferTimeNs{0};
  std::atomic<std::uint64_t> gpuCommandBufferTimeMaxNs{0};
  std::atomic<std::uint64_t> gpuCommandBufferTimeSamples{0};
  // Stage-boundary MTLCounterSampleBuffer path. These counters close the
  // in-process feedback loop that previously required xctrace's
  // metal-gpu-intervals table for per-render-encoder timings.
  std::atomic<std::uint64_t> d3d9SnapshotCacheHitCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheMissCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheDirectHitCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheDirectMissCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchHitCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBindingLayoutCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheUniformRefreshCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheUniformBuildCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheUniformHashCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheMissShaderLayoutCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheMissUniformBuildCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheMissHotBuildCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheDirectMissShaderLayoutCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheDirectMissUniformBuildCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheDirectMissHotBuildCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissShaderLayoutCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissShaderLayoutCompatibleHits{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissShaderLayoutCompatibleMisses{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissShaderLayoutReuseHits{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissShaderLayoutReuseMisses{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformBuildCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissHotBuildCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissHotBuildZeroInitCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissHotBuildKeyCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissHotBuildKeyZeroInitCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissHotBuildKeyStreamCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissHotBuildKeyShaderCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissHotBuildKeyConstantCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissHotBuildKeyTextureCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissHotBuildKeySamplerCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissHotBuildKeyRenderStateCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissHotBuildKeyAttachmentCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissHotBuildKeyUniformCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissHotBuildBindingCopyCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissHotBuildRenderStateCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissHotBuildTextureStageStateCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissHotBuildSamplerStateCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissHotBuildTailCopyCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissHotBuildFlatRenderReuseHits{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissHotBuildFlatRenderReuseMisses{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissHotBuildFlatTssReuseHits{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissHotBuildFlatTssReuseMisses{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissHotBuildFlatSamplerReuseHits{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissHotBuildFlatSamplerReuseMisses{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformNonConstHashReuseHits{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformNonConstHashReuseMisses{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformPayloadReuseFull{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformPayloadReuseNonConst{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformPayloadFullBuild{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformVsConstHashReuse{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformVsConstHashBuild{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformPsConstHashReuse{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformPsConstHashBuild{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformVsConstHashMemoProbe{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformVsConstHashMemoHits{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformVsConstHashMemoMisses{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformVsConstHashMemoStores{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformPsConstHashMemoProbe{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformPsConstHashMemoHits{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformPsConstHashMemoMisses{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformPsConstHashMemoStores{0};
  std::atomic<std::uint64_t> d3d9SnapshotUniformBuildCalls{0};
  std::atomic<std::uint64_t> d3d9SnapshotUniformBuildVsConstCopyCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotUniformBuildPsConstCopyCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotUniformBuildFfpMatrixCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotUniformBuildFfpMaterialLightCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotUniformBuildTextureTransformCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotUniformBuildClipPlaneCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotUniformBuildHashCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotUniformBuildVsConstHashCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotUniformBuildPsConstHashCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotUniformBuildNonConstHashCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotUniformBuildNonConstHashWorldViewProjCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotUniformBuildNonConstHashFfpWorldViewCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotUniformBuildNonConstHashFfpNormalMatrixCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotUniformBuildNonConstHashMaterialCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotUniformBuildNonConstHashLightsCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotUniformBuildNonConstHashFfpBlendWvpCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotUniformBuildNonConstHashTextureTransformsCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotUniformBuildNonConstHashClipPlanesCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotUniformBuildPayloadCombineHashCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotUniformBuildVsConstHashFull{0};
  std::atomic<std::uint64_t> d3d9SnapshotUniformBuildPsConstHashFull{0};
  std::atomic<std::uint64_t> d3d9SnapshotUniformBuildVsConstHashFullNoUsage{0};
  std::atomic<std::uint64_t> d3d9SnapshotUniformBuildPsConstHashFullNoUsage{0};
  std::atomic<std::uint64_t> d3d9SnapshotUniformBuildVsConstHashFullUnknown{0};
  std::atomic<std::uint64_t> d3d9SnapshotUniformBuildPsConstHashFullUnknown{0};
  std::atomic<std::uint64_t> d3d9SnapshotUniformBuildVsConstHashFullUnknownBytecode{0};
  std::atomic<std::uint64_t> d3d9SnapshotUniformBuildPsConstHashFullUnknownBytecode{0};
  std::atomic<std::uint64_t> d3d9SnapshotUniformBuildVsConstHashFullUnknownNonBytecode{0};
  std::atomic<std::uint64_t> d3d9SnapshotUniformBuildPsConstHashFullUnknownNonBytecode{0};
  std::atomic<std::uint64_t> d3d9SnapshotUniformBuildVsConstHashFullIndexedFloat{0};
  std::atomic<std::uint64_t> d3d9SnapshotUniformBuildVsConstHashFullIndexedFloatMinSafeBytes{0};
  std::atomic<std::uint64_t> d3d9SnapshotUniformBuildVsConstHashFullIndexedFloatPotentialSavedBytes{
      0};
  std::atomic<std::uint64_t> d3d9SnapshotUniformBuildPsConstHashFullIndexedFloat{0};
  std::atomic<std::uint64_t> d3d9SnapshotUniformBuildVsConstHashFullIndexedInt{0};
  std::atomic<std::uint64_t> d3d9SnapshotUniformBuildPsConstHashFullIndexedInt{0};
  std::atomic<std::uint64_t> d3d9SnapshotUniformBuildVsConstHashFullIndexedBool{0};
  std::atomic<std::uint64_t> d3d9SnapshotUniformBuildPsConstHashFullIndexedBool{0};
  std::atomic<std::uint64_t> d3d9SnapshotUniformBuildVsConstHashBytes{0};
  std::atomic<std::uint64_t> d3d9SnapshotUniformBuildPsConstHashBytes{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformBuildCalls{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformBuildVsConstCopyCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformBuildPsConstCopyCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformBuildFfpMatrixCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformBuildFfpMaterialLightCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformBuildTextureTransformCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformBuildClipPlaneCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformBuildHashCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformBuildVsConstHashCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformBuildPsConstHashCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformBuildNonConstHashCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformBuildNonConstHashWorldViewProjCpuNs{
      0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformBuildNonConstHashFfpWorldViewCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformBuildNonConstHashFfpNormalMatrixCpuNs{
      0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformBuildNonConstHashMaterialCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformBuildNonConstHashLightsCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformBuildNonConstHashFfpBlendWvpCpuNs{0};
  std::atomic<std::uint64_t>
      d3d9SnapshotCacheBatchMissUniformBuildNonConstHashTextureTransformsCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformBuildNonConstHashClipPlanesCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformBuildPayloadCombineHashCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformBuildVsConstHashFull{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformBuildPsConstHashFull{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformBuildVsConstHashFullNoUsage{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformBuildPsConstHashFullNoUsage{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformBuildVsConstHashFullUnknown{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformBuildPsConstHashFullUnknown{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformBuildVsConstHashFullUnknownBytecode{
      0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformBuildPsConstHashFullUnknownBytecode{
      0};
  std::atomic<std::uint64_t>
      d3d9SnapshotCacheBatchMissUniformBuildVsConstHashFullUnknownNonBytecode{0};
  std::atomic<std::uint64_t>
      d3d9SnapshotCacheBatchMissUniformBuildPsConstHashFullUnknownNonBytecode{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformBuildVsConstHashFullIndexedFloat{0};
  std::atomic<std::uint64_t>
      d3d9SnapshotCacheBatchMissUniformBuildVsConstHashFullIndexedFloatMinSafeBytes{0};
  std::atomic<std::uint64_t>
      d3d9SnapshotCacheBatchMissUniformBuildVsConstHashFullIndexedFloatPotentialSavedBytes{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformBuildPsConstHashFullIndexedFloat{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformBuildVsConstHashFullIndexedInt{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformBuildPsConstHashFullIndexedInt{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformBuildVsConstHashFullIndexedBool{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformBuildPsConstHashFullIndexedBool{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformBuildVsConstHashBytes{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformBuildPsConstHashBytes{0};
  std::atomic<std::uint64_t> transientUploadCalls{0};
  std::atomic<std::uint64_t> transientUploadBytes{0};
  std::atomic<std::uint64_t> transientUploadCpuNs{0};
  std::atomic<std::uint64_t> transientUploadCpuMaxNs{0};
  std::atomic<std::uint64_t> d3d9BufferLockCalls{0};
  std::atomic<std::uint64_t> d3d9BufferLockNs{0};
  std::atomic<std::uint64_t> d3d9BufferLockMaxNs{0};
  std::atomic<std::uint64_t> d3d9BufferLockBytes{0};
  std::atomic<std::uint64_t> d3d9BufferLockDiscard{0};
  std::atomic<std::uint64_t> d3d9BufferLockNoOverwrite{0};
  std::atomic<std::uint64_t> d3d9BufferLockReadOnly{0};
  std::atomic<std::uint64_t> d3d9BufferLockPlain{0};
  std::atomic<std::uint64_t> d3d9BufferLockFullResource{0};
  std::atomic<std::uint64_t> d3d9BufferLockShadow{0};
  std::atomic<std::uint64_t> d3d9BufferLockShadowBytes{0};
  std::atomic<std::uint64_t> d3d9BufferLockShadowAllocNs{0};
  std::atomic<std::uint64_t> d3d9BufferLockShadowAllocMaxNs{0};
  std::atomic<std::uint64_t> d3d9BufferLockShadowCopyNs{0};
  std::atomic<std::uint64_t> d3d9BufferLockShadowCopyMaxNs{0};
  std::atomic<std::uint64_t> d3d9BufferLockDefaultPool{0};
  std::atomic<std::uint64_t> d3d9BufferLockManagedPool{0};
  std::atomic<std::uint64_t> d3d9BufferLockSystemMemPool{0};
  std::atomic<std::uint64_t> d3d9BufferLockScratchPool{0};
  std::atomic<std::uint64_t> d3d9BufferLockDynamic{0};
  std::atomic<std::uint64_t> d3d9BufferLockWriteOnly{0};
  std::atomic<std::uint64_t> d3d9BufferUnlockCalls{0};
  std::atomic<std::uint64_t> d3d9BufferUnlockCpuNs{0};
  std::atomic<std::uint64_t> d3d9BufferUnlockCpuMaxNs{0};
  std::atomic<std::uint64_t> d3d9BufferUnlockWritebackNs{0};
  std::atomic<std::uint64_t> d3d9BufferUnlockWritebackMaxNs{0};
  std::atomic<std::uint64_t> d3d9BufferUnlockWritebackBytes{0};
  std::atomic<std::uint64_t> d3d9BufferUnlockCoreNs{0};
  std::atomic<std::uint64_t> d3d9BufferUnlockCoreMaxNs{0};
  std::atomic<std::uint64_t> d3d9BufferUnlockUploadCalls{0};
  std::atomic<std::uint64_t> d3d9BufferUnlockReadonlyCalls{0};
  std::atomic<std::uint64_t> d3d9BufferUnlockShadowCalls{0};
  // R-BACK-44.2 — the Managed mutation-offload subset of the family above.
  // `Deferred*` counts the unlocks whose byte materialization was handed to the
  // replay offload worker (so they contribute nothing to
  // `d3d9_buffer_upload_full_*`); `DeferredRejected*` counts admitted-class
  // unlocks whose reserve/stage step failed pre-effect and therefore returned a
  // retryable failure with every layer's lock state intact.
  // Buffer::unlock backend-call split (present-pacing-bridge-crossing-decomposition.237
  // R-237.4).
  std::atomic<std::uint64_t> d3d9BufferUploadFullCalls{0};
  std::atomic<std::uint64_t> d3d9BufferUploadFullNs{0};
  std::atomic<std::uint64_t> d3d9BufferUploadFullMaxNs{0};
  std::atomic<std::uint64_t> d3d9BufferUploadFullBytes{0};
  std::atomic<std::uint64_t> d3d9BufferUploadFullDefaultCalls{0};
  std::atomic<std::uint64_t> d3d9BufferUploadFullDefaultBytes{0};
  std::atomic<std::uint64_t> d3d9BufferUploadFullManagedCalls{0};
  std::atomic<std::uint64_t> d3d9BufferUploadFullManagedBytes{0};
  std::atomic<std::uint64_t> d3d9BufferUploadRangeCalls{0};
  std::atomic<std::uint64_t> d3d9BufferUploadRangeNs{0};
  std::atomic<std::uint64_t> d3d9BufferUploadRangeMaxNs{0};
  std::atomic<std::uint64_t> d3d9BufferUploadRangeBytes{0};
  // R-237.5: DISCARD-range subset of the range family above, gated behind
  // DXMT9_DISCARD_RANGE_UPLOAD; calls/bytes only (no ms — the parent
  // d3d9_buffer_upload_range_ms/_max_ms already time every range upload).
  std::atomic<std::uint64_t> d3d9BufferUploadRangeDiscardCalls{0};
  std::atomic<std::uint64_t> d3d9BufferUploadRangeDiscardBytes{0};
  std::atomic<std::uint64_t> d3d9BufferUnmapCalls{0};
  std::atomic<std::uint64_t> d3d9BufferUnmapNs{0};
  std::atomic<std::uint64_t> d3d9BufferUnmapMaxNs{0};
  // dxmt9c_surface_lock_rect / dxmt9c_texture_lock_rect attribution
  // (state-churn-encode-append-decomposition.24/.26). *_core_ns times the
  // obj->lockRect(...) call into core; *_shadow_ns times the wow64 pointer-
  // shadow alloc+copy block (32-bit GT2 lane is where this is live).
  std::atomic<std::uint64_t> surfaceLockRectCalls{0};
  std::atomic<std::uint64_t> surfaceLockRectCoreNs{0};
  std::atomic<std::uint64_t> surfaceLockRectShadowNs{0};
  std::atomic<std::uint64_t> surfaceLockShadowAllocCalls{0};
  std::atomic<std::uint64_t> surfaceLockShadowAllocNs{0};
  std::atomic<std::uint64_t> surfaceLockShadowAllocBytes{0};
  std::atomic<std::uint64_t> surfaceLockShadowCopyNs{0};
  std::atomic<std::uint64_t> surfaceLockShadowCopyBytes{0};
  std::atomic<std::uint64_t> surfaceLockRectDiscardCalls{0};
  std::atomic<std::uint64_t> surfaceLockRectBytes{0};
  std::atomic<std::uint64_t> textureLockRectCalls{0};
  std::atomic<std::uint64_t> textureLockRectCoreNs{0};
  std::atomic<std::uint64_t> textureLockRectShadowNs{0};
  std::atomic<std::uint64_t> textureLockRectDiscardCalls{0};
  std::atomic<std::uint64_t> textureLockRectBytes{0};
  // Shared core Texture::lockRect D3DLOCK_DISCARD zero-fill (see
  // countTextureLockDiscardFillCpuTime for the entry-point coverage note).
  std::atomic<std::uint64_t> textureLockDiscardFillNs{0};
  std::atomic<std::uint64_t> textureLockDiscardFillBytes{0};
  std::atomic<std::uint64_t> uniformVsConstsCalls{0};
  std::atomic<std::uint64_t> uniformVsConstsBytes{0};
  std::atomic<std::uint64_t> uniformPsConstsCalls{0};
  std::atomic<std::uint64_t> uniformPsConstsBytes{0};
  // R-BACK-5.7: managed-texture upload blit counter. Apple Silicon
  // (hasUnifiedMemory) must keep this at 0; non-zero indicates the
  // staging-copy fallback was hit when it should not have been.
  std::atomic<std::uint64_t> managedTextureUploadBlitCount{0};
  std::atomic<std::uint64_t> managedTextureUploadBlitBytes{0};
  std::atomic<std::uint64_t> umaRingActive{0};
  std::atomic<std::uint64_t> umaRingBufZeroCopyHits{0};
  std::atomic<std::uint64_t> umaRingBufCopyFallbacks{0};
  std::atomic<std::uint64_t> umaRingTexUploads{0};
  std::atomic<std::uint64_t> umaRingTexUploadBytes{0};
  std::atomic<std::uint64_t> umaRingTexZeroCopyHits{0};
  std::atomic<std::uint64_t> texturePixelFormatViewSuppressedRtCount{0};
  std::atomic<std::uint64_t> texturePixelFormatViewSuppressedRtBytes{0};
  // R-BACK-14.* — MTLHeap small-resource pooling counters. Aggregate across
  // all heap families (priv-tex / shared-tex-um / shared-buf); per-family
  // breakdown can be added later if profiling shows mis-allocation between
  // families. `direct_fallback` advances on usage-flag mismatch fall-throughs;
  // `fragmentation_failure` advances on heap.makeTexture nil while not full;
  // `compaction` advances on heap retirement; `alloc_failure` on
  // newHeapWithDescriptor failure → fall-through to direct allocation.
  std::atomic<std::uint64_t> heapAllocCount{0};
  std::atomic<std::uint64_t> heapBytesAllocated{0};
  std::atomic<std::uint64_t> heapInstanceCount{0};
  std::atomic<std::uint64_t> heapDirectFallbackCount{0};
  std::atomic<std::uint64_t> heapFragmentationFailureCount{0};
  std::atomic<std::uint64_t> heapCompactionCount{0};
  std::atomic<std::uint64_t> heapAllocFailureCount{0};
  std::atomic<std::uint64_t> useResourceCalls{0};
  // Wow64 shadow-lock low-4GB block pool (see device_c_low4gb_pool.hpp).
  std::atomic<std::uint64_t> surfaceLockShadowPoolHits{0};
  std::atomic<std::uint64_t> surfaceLockShadowPoolMisses{0};
  std::atomic<std::uint64_t> surfaceLockShadowPoolEvictions{0};
  // R-BACK-13.* — Tile-Shader FFP fast-path counters (Apple Silicon only).
  // R-BACK-12.22~12.26 — Stage 2 Argbuf hybrid counters.
  // R-BACK-3.7 / 3.8 / 4.8: binary-archive prewarming counters.
  std::atomic<std::uint64_t> prewarmEntriesLoaded{0};
  std::atomic<std::uint64_t> prewarmLoadCpuNs{0};
  std::atomic<std::uint64_t> prewarmFailureCorrupt{0};
  std::atomic<std::uint64_t> prewarmFailureSchema{0};
  std::atomic<std::uint64_t> prewarmFailureLockBusy{0};
  std::atomic<std::uint64_t> prewarmFailureMissing{0};
  std::atomic<std::uint64_t> coldCompileCountAfterWarm{0};
  std::atomic<std::uint64_t> archiveBytes{0};
  // R-BACK-3.9 / 3.10 / 3.11 — async prewarm hardening counters.
  std::atomic<std::uint64_t> prewarmDemotedBySize{0};
  std::atomic<std::uint64_t> prewarmAsyncCompletionCpuNs{0};
  std::atomic<std::uint64_t> prewarmMilestoneSaveCount{0};
  std::atomic<std::uint64_t> prewarmSaveSkippedDebugEnvCount{0};
  // D3DBC shader-decoder safe-rejection buckets (declarations in
  // dxmt9_perf_counters.hpp). Each counter MUST be a healthy 0 on a
  // passing probe — non-zero indicates a translator input regressed
  // or a workload genuinely fed malformed bytecode. The contract is
  // that a non-zero count here pairs with an empty SpirvModule +
  // fallback MSL stub, never a process abort.
  std::atomic<std::uint64_t> shaderDecoderRejectTruncated{0};
  std::atomic<std::uint64_t> shaderDecoderRejectUnsupportedVersion{0};
  std::atomic<std::uint64_t> shaderDecoderRejectOobRegister{0};
  std::atomic<std::uint64_t> shaderDecoderRejectMissingEnd{0};
  std::atomic<std::uint64_t> shaderDecoderRejectInvalidOpcode{0};
  // SM3 unsupported register kinds — see specs/d3d9.plan.md §3 P1-2.
  // `kD3DSPR_TEMPFLOAT16` (16) and `kD3DSPR_LABEL` (18) have no MSL
  // lowering; the decoder safe-rejects instead of misbinding.
  std::atomic<std::uint64_t> shaderDecoderRejectTempFloat16Unsupported{0};
  std::atomic<std::uint64_t> shaderDecoderRejectLabelUnsupported{0};
  // D3DDECLUSAGE / D3DDECLMETHOD safe-reject buckets — see
  // specs/d3d9/gap_d3d9.md §A.4 / §A.5. A category-level counter per side
  // keeps kCounterTable compact while still surfacing a real binary
  // that hits one of the unsupported codes.
  std::atomic<std::uint64_t> shaderDecoderRejectDeclUsageUnsupported{0};
  std::atomic<std::uint64_t> shaderDecoderRejectDeclMethodUnsupported{0};
  std::atomic<std::uint64_t> renderPassStoreActionStore{0};
  std::atomic<std::uint64_t> renderPassStoreActionDontCare{0};
  std::atomic<std::uint64_t> renderPassStoreActionResolve{0};
  std::atomic<std::uint64_t> renderPassStoreActionDepthStore{0};
  std::atomic<std::uint64_t> renderPassStoreActionDepthDontCare{0};
  std::atomic<std::uint64_t> renderPassStoreActionStencilStore{0};
  std::atomic<std::uint64_t> renderPassStoreActionStencilDontCare{0};
  // Command-chunk boundary B2 — commit_chunk bridge-call latency
  // (countBridgeCommitLatencyNs). This is broader than the bridge ABI
  // crossing: it includes unix-side import/replay/queue-submit work, but
  // excludes asynchronous encode and GPU work after commit_chunk returns.
  // Retired importer phase columns are kept at zero for stable perf output.
  // The raw-enqueue phase columns are retired; the canonical offload counters
  // beginning at offloadReplayCpuNs remain live.
  // Drain-fence prologue (drainDeferredReplay).
  // Offload backpressure attribution: app-thread commit wall (entry to
  // offload-branch return, incl. push/ordinal waits), producer push waits
  // against the bounded raw queue, and worker pop-idle time.
  // Heavy opt-in phase split of the synchronous half of commit_chunk
  // (DXMT9_PERF_COMMIT_CHUNK_PHASE_SPLIT). offloadCommitAppNs is one clock pair
  // around the whole call; these five decompose it. presentWait is separated
  // deliberately because it is a blocking wait the parent timer includes, so
  // leaving it lumped makes the CPU terms look larger than they are.
  // Sub-phase split of the mark phase (see dxmt9_perf_counters.hpp for the
  // owner mapping): PE-side handle-dedup loop, the upperDevice mark/capture
  // call, and the buffer-snapshot sort, plus per-call handle/buffer counts.
  // R-BACK-43.6 frozen-ticket re-stamp protocol
  // (`restampIfTicketAdvancedLocked`, src/dxmt9/dxmt9_command_queue.cpp). The
  // window it closes is model-checked but was unmeasured in the wild: `checks`
  // counts every frozen-ticket re-read, `fires` the subset where the ticket
  // had actually moved and the stamp loop was replayed. `fires/checks` is how
  // often a concurrent publish really lands inside a lock-free mark window.
  // R-BACK-44.3 — worker-side application of Managed buffer mutation tasks.
  // `CopyForwardBytes` is what the untouched region cost (pool shadow -> leased
  // backing) and `PatchBytes` what the app actually wrote, so the ratio sizes
  // how much of the old full-buffer upload the staged-dirty-span split removed.
  std::atomic<std::uint64_t> syncWaits{0};
  std::atomic<std::uint64_t> syncWaitNs{0};
  std::atomic<std::uint64_t> syncWaitMaxNs{0};
  std::atomic<std::uint64_t> managedBufferUploads{0};
  std::atomic<std::uint64_t> managedBufferUploadBytes{0};
  std::atomic<std::uint64_t> managedBufferBackingInPlace{0};
  std::atomic<std::uint64_t> managedBufferBackingReuse{0};
  std::atomic<std::uint64_t> managedBufferBackingFresh{0};
  std::atomic<std::uint64_t> presentOrdinalBoundaryWaits{0};
  std::atomic<std::uint64_t> presentOrdinalBoundaryWaitNs{0};
  std::atomic<std::uint64_t> completedPresentOrdinal{0};
  std::atomic<std::uint64_t> presentEncoded{0};
  std::atomic<std::uint64_t> processMemorySamples{0};
  std::atomic<std::uint64_t> processMemoryQueryFailures{0};
  std::atomic<std::uint64_t> processMemoryRssBytes{0};
  std::atomic<std::uint64_t> processMemoryRssPeakBytes{0};
  std::atomic<std::uint64_t> processMemoryVmBytes{0};
  std::atomic<std::uint64_t> processMemoryVmPeakBytes{0};
  std::atomic<std::uint64_t> processMemoryPhysicalFootprintBytes{0};
  std::atomic<std::uint64_t> processMemoryPhysicalFootprintPeakBytes{0};
  std::atomic<std::uint64_t> processMemoryLow4MappedBytes{0};
  std::atomic<std::uint64_t> processMemoryLow4MappedPeakBytes{0};
  std::atomic<std::uint64_t> processMemoryLow4LargestGapBytes{0};
  std::atomic<std::uint64_t> processMemoryLow4LargestGapMinBytes{0};
  std::atomic<std::uint64_t> presentSkipped{0};
  std::atomic<std::uint64_t> presentFullscreen{0};
  std::atomic<std::uint64_t> presentSourceChecks{0};
  std::atomic<std::uint64_t> presentSourceValid{0};
  std::atomic<std::uint64_t> presentSourceMissingSurface{0};
  std::atomic<std::uint64_t> presentSourceMissingTexture{0};
  std::atomic<std::uint64_t> presentSourceResolve{0};
  std::atomic<std::uint64_t> presentSourceInvalidSize{0};
  std::atomic<std::uint64_t> presentSourceWidth{0};
  std::atomic<std::uint64_t> presentSourceHeight{0};
  std::atomic<std::uint64_t> presentSourceFormat{0};
  std::atomic<std::uint64_t> presentSourceSampleCount{0};
  std::atomic<std::uint64_t> presentSourceHandle{0};
  std::atomic<std::uint64_t> presentSourceTextureHandle{0};
  std::atomic<std::uint64_t> presentPass{0};
  std::atomic<std::uint64_t> presentPassSrcWidth{0};
  std::atomic<std::uint64_t> presentPassSrcHeight{0};
  std::atomic<std::uint64_t> presentPassDstWidth{0};
  std::atomic<std::uint64_t> presentPassDstHeight{0};
  std::atomic<std::uint64_t> presentPassDstMaxWidth{0};
  std::atomic<std::uint64_t> presentPassDstMaxHeight{0};
  std::atomic<std::uint64_t> presentScheduleRequestedSync{0};
  std::atomic<std::uint64_t> presentScheduleRequestedImmediate{0};
  std::atomic<std::uint64_t> presentScheduleAfterMinimumDuration{0};
  std::atomic<std::uint64_t> presentScheduleImmediate{0};
  std::atomic<std::uint64_t> presentMinimumDurationNs{0};
  std::atomic<std::uint64_t> presentMinimumDurationMaxNs{0};
  std::atomic<std::uint64_t> presentAcquireWaits{0};
  std::atomic<std::uint64_t> presentAcquireWaitNs{0};
  std::atomic<std::uint64_t> presentAcquireWaitMaxNs{0};
  std::atomic<std::uint64_t> presentAcquireSlowWaits{0};
  std::atomic<std::uint64_t> presentAsyncAcquireWaits{0};
  std::atomic<std::uint64_t> presentAsyncAcquireWaitNs{0};
  std::atomic<std::uint64_t> presentAsyncAcquireWaitMaxNs{0};
  std::atomic<std::uint64_t> presentAsyncAcquireSlowWaits{0};
  std::atomic<std::uint64_t> presentTokenWaits{0};
  std::atomic<std::uint64_t> presentTokenWaitNs{0};
  std::atomic<std::uint64_t> presentTokenWaitMaxNs{0};
  std::atomic<std::uint64_t> presentTokenSlowWaits{0};
  std::atomic<std::uint64_t> presentPreAcquireRequests{0};
  std::atomic<std::uint64_t> presentPreAcquireHits{0};
  std::atomic<std::uint64_t> presentPreAcquireMisses{0};
  std::atomic<std::uint64_t> presentPreAcquireWaitNs{0};
  std::atomic<std::uint64_t> presentPreAcquireWaitMaxNs{0};
  std::atomic<std::uint64_t> presentSetPropsWaits{0};
  std::atomic<std::uint64_t> presentSetPropsWaitNs{0};
  // R-BACK-39.2 (Task B11, L1 subset) — frame-graph observe-path gauges.
  // Wired from the FrameGraphBackend observe path (framegraph_backend.cpp):
  // built/coalesced/dead/memoryless reflect the FrameGraph + OptimizerStats
  // that runOptimizer produces per observed chunk; dagDumpsWritten counts
  // observe invocations that ran the build+optimize export side-channel.
  // L2/L3 / on-device counters (framegraph_icb_*,
  // framegraph_virtual_attachment_misclassification_stale_persistent) are
  // DEFERRED — they have no L1 callsite and would trip the callsite audit.
  // Sliding rings (R-BENCH-1.2): 64-sample percentile windows paired with the
  // *_max_ms counters above. Used to emit P50/P95/P99 in the shutdown report
  // so regression detection isn't outlier-driven by a single GC pause.
  PercentileRing gpuCommandBufferTimeRing;
  PercentileRing shaderVariantKeyHashCpuRing;
  PercentileRing transientUploadCpuRing;
  PercentileRing d3d9BufferLockRing;
  PercentileRing d3d9BufferLockShadowAllocRing;
  PercentileRing d3d9BufferLockShadowCopyRing;
  PercentileRing d3d9BufferUnlockCpuRing;
  // Historical boundary B2 — paired with bridgeCommitLatency*Ns above.
  PercentileRing syncWaitRing;
  PercentileRing presentAcquireWaitRing;
  PercentileRing presentAsyncAcquireWaitRing;
  PercentileRing presentTokenWaitRing;
  PercentileRing presentPreAcquireWaitRing;
  PercentileRing presentSetPropsWaitRing;
};

__attribute__((visibility("hidden"))) Counters& counters();
__attribute__((visibility("hidden"))) std::uint64_t load(const std::atomic<std::uint64_t>& value);
__attribute__((visibility("hidden"))) void report();

}  // namespace dxmt9::perf::detail
