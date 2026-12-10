#include "d3d9_pe_producer.hpp"

#include "d3d9_pe_sparse_iteration.hpp"
#include "d3d9_pe_wire_handle.hpp"
#include "dxmt9/assert.hpp"
#include "util/log/log.hpp"

#include <cstddef>
#include <cstdint>
#include <bit>
#include <cstring>
#include <span>

namespace dxmt9::d3d9::pe {

namespace {

constexpr std::uint32_t lowMask(std::uint32_t count) noexcept {
  return count >= 32u ? 0xffffffffu : (1u << count) - 1u;
}

struct SparseStatePlanBuildGuard {
  explicit SparseStatePlanBuildGuard(SparseStatePlan& value) noexcept
      : plan(value) {}

  SparseStatePlan& plan;
  bool published = false;

  ~SparseStatePlanBuildGuard() {
    if (!published) plan.invalidate();
  }
};

bool prepareConstantRanges(PeConstShadowBlock& constants,
                           bool inlineConstDelta,
                           SparseStatePlan::SourceFacts& source) noexcept {
  if (!inlineConstDelta) {
    return true;
  }
  struct ConstRange {
    ConstShadow* shadow;
    SparseConstantRangeInput* out;
    std::size_t elementSize;
  };
  const ConstRange ranges[D9C_DRAW_PACKET_CONST_DELTA_COUNT] = {
      {&constants.vsConstF, &source.vsFloatConstants, 16u},
      {&constants.vsConstI, &source.vsIntConstants, 16u},
      {&constants.vsConstB, &source.vsBoolConstants, 4u},
      {&constants.psConstF, &source.psFloatConstants, 16u},
      {&constants.psConstI, &source.psIntConstants, 16u},
      {&constants.psConstB, &source.psBoolConstants, 4u},
  };
  bool anyRange = false;
  for (std::uint32_t kind = 0u; kind < D9C_DRAW_PACKET_CONST_DELTA_COUNT;
       ++kind) {
    auto& shadow = *ranges[kind].shadow;
    if (!shadow.dirty()) {
      continue;
    }
    const std::uint32_t start = shadow.dirtyStart;
    const std::uint32_t count = shadow.dirtyEnd - shadow.dirtyStart;
    if (!d9c_draw_packet_const_delta_section_range_valid(kind, start, count)) {
      return false;
    }
    const auto offset = static_cast<std::size_t>(start) *
                        ranges[kind].elementSize;
    const auto bytes = static_cast<std::size_t>(count) *
                       ranges[kind].elementSize;
    if (shadow.values.size() < offset + bytes) {
      return false;
    }
    *ranges[kind].out = SparseConstantRangeInput{
        .startRegister = start,
        .registerCount = count,
        .registerBytes = std::span<const std::byte>(
            reinterpret_cast<const std::byte*>(shadow.values.data()) + offset,
            bytes),
    };
    anyRange = true;
  }
  source.hasConstantRanges = anyRange;
  return true;
}

bool constantRangeStillDirty(const ConstShadow& shadow,
                             const SparseConstantRangeInput& range) noexcept {
  if (!range.present()) {
    return true;
  }
  return shadow.dirty() && shadow.dirtyStart == range.startRegister &&
         shadow.dirtyEnd - shadow.dirtyStart == range.registerCount;
}

}  // namespace

bool buildSparseStatePlan(const RecorderLockCapability& access,
                          const PeHotStateShadow& shadow,
                          PeConstShadowBlock& constants,
                          const PeBindingView& bindings,
                          const PeDrawPayloads& payloads,
                          const PeDrawParams& params,
                          bool forceFullSnapshot,
                          bool inlineConstDelta,
                          SparseStatePlan& plan) noexcept {
  if (params.recordType == 0u) {
    plan.invalidate();
    return false;
  }
  plan.reset();
  SparseStatePlanBuildGuard buildGuard{plan};
  if (!plan.bindSources(access, shadow, constants, bindings)) {
    return false;
  }
  plan.source_.pendingTicket = shadow.pendingTicket();
  plan.source_.pendingDelta = shadow.pendingDeltaView(plan.source_.pendingTicket);
  if (!plan.source_.pendingDelta.valid()) {
    return false;
  }
  plan.source_.draw = params;
  plan.source_.fullSnapshot =
      forceFullSnapshot || dxmt9PeFullSnapshotEnabled();
  plan.source_.payloads = payloads;

  const auto renderStateCount = plan.source_.fullSnapshot
      ? shadow.renderStateShadowTyped().size()
      : plan.source_.pendingDelta.pendingRenderStatesTyped().size();
  const auto tssCount = plan.source_.fullSnapshot
      ? shadow.tssShadowTyped().size()
      : plan.source_.pendingDelta.pendingTssTyped().size();
  const auto samplerStateCount = plan.source_.fullSnapshot
      ? shadow.samplerStateShadowTyped().size()
      : plan.source_.pendingDelta.pendingSamplerStatesTyped().size();
  const auto transformCount = plan.source_.fullSnapshot
      ? shadow.transformShadowTyped().size()
      : plan.source_.pendingDelta.pendingTransformsTyped().size();
  if (renderStateCount > detail::sectionMaxCount(
          D9C_COMMAND_CHUNK_SECTION_RENDER_STATE) ||
      tssCount > detail::sectionMaxCount(
          D9C_COMMAND_CHUNK_SECTION_TEXTURE_STAGE_STATE) ||
      samplerStateCount > detail::sectionMaxCount(
          D9C_COMMAND_CHUNK_SECTION_SAMPLER_STATE) ||
      transformCount > detail::sectionMaxCount(
          D9C_COMMAND_CHUNK_SECTION_TRANSFORM)) {
    return false;
  }
  plan.source_.renderStateCount = renderStateCount;
  plan.source_.textureStageStateCount = tssCount;
  plan.source_.samplerStateCount = samplerStateCount;
  plan.source_.transformCount = transformCount;

  plan.source_.textureMask = plan.source_.fullSnapshot
      ? lowMask(D9C_DRAW_PACKET_MAX_TEXTURES)
      : plan.source_.pendingDelta.pendingTextureMask();
  plan.source_.selectedStreamMask = plan.source_.fullSnapshot
      ? lowMask(D9C_DRAW_PACKET_MAX_STREAMS)
      : plan.source_.pendingDelta.pendingStreamMask();
  plan.destination_.streamMask = plan.source_.selectedStreamMask;
  if (plan.source_.fullSnapshot || plan.source_.pendingDelta.pendingVs()) {
    plan.source_.shaderMask |= 1u << D9C_COMMAND_CHUNK_SHADER_STAGE_VERTEX;
  }
  if (plan.source_.fullSnapshot || plan.source_.pendingDelta.pendingPs()) {
    plan.source_.shaderMask |= 1u << D9C_COMMAND_CHUNK_SHADER_STAGE_PIXEL;
  }
  plan.source_.vertexInput = plan.source_.fullSnapshot ||
                             plan.source_.pendingDelta.pendingVdecl() ||
                             plan.source_.pendingDelta.pendingFvf();
  if (plan.source_.vertexInput) {
    plan.source_.vertexInputKind =
        plan.source_.fullSnapshot || plan.source_.pendingDelta.pendingVdecl()
            ? D9C_COMMAND_CHUNK_VERTEX_INPUT_DECLARATION
            : D9C_COMMAND_CHUNK_VERTEX_INPUT_FVF;
  }
  plan.source_.selectedIndexBuffer =
      params.recordType == D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE &&
      plan.source_.pendingDelta.pendingIb();
  plan.destination_.indexBuffer = plan.source_.selectedIndexBuffer;

  if (plan.source_.fullSnapshot) {
    for (std::uint32_t slot = 0u;
         slot < D9C_DRAW_PACKET_MAX_RENDER_TARGETS; ++slot) {
      if (bindings.rtExplicitMask[slot] ||
          bindings.renderTargets[slot].object != nullptr) {
        plan.source_.renderTargetMask |= 1u << slot;
      }
    }
  } else {
    plan.source_.renderTargetMask = plan.source_.pendingDelta.pendingRtMask();
  }
  plan.source_.depthStencil = plan.source_.fullSnapshot ||
                              plan.source_.pendingDelta.pendingDs();
  plan.source_.viewport = plan.source_.fullSnapshot ||
                          plan.source_.pendingDelta.pendingViewport();
  plan.source_.scissor = plan.source_.fullSnapshot ||
                         plan.source_.pendingDelta.pendingScissor();
  plan.source_.material = plan.source_.fullSnapshot ||
                          plan.source_.pendingDelta.pendingMaterial();
  plan.source_.clipPlaneMask = plan.source_.fullSnapshot
      ? lowMask(6u)
      : plan.source_.pendingDelta.pendingClipPlaneMask();
  plan.source_.lightMask = plan.source_.fullSnapshot
      ? lowMask(D9C_DRAW_PACKET_MAX_LIGHTS)
      : plan.source_.pendingDelta.pendingLightSlotMask();
  plan.source_.lightEnableMask = plan.source_.fullSnapshot
      ? lowMask(D9C_DRAW_PACKET_MAX_LIGHTS)
      : plan.source_.pendingDelta.pendingLightEnableValidMask();

  if (!prepareConstantRanges(constants, inlineConstDelta, plan.source_)) {
    return false;
  }

  constexpr auto allTextures = lowMask(D9C_DRAW_PACKET_MAX_TEXTURES);
  constexpr auto allStreams = lowMask(D9C_DRAW_PACKET_MAX_STREAMS);
  if (plan.source_.fullSnapshot ||
      (plan.source_.pendingDelta.pendingTextureMask() == allTextures &&
       plan.source_.pendingDelta.pendingStreamMask() == allStreams)) {
    plan.source_.drawFlags |= D9C_COMMAND_CHUNK_DRAW_FLAG_FULL_SNAPSHOT;
  }

  const auto usable = [](const PeWireObjectRef& ref,
                         std::uint32_t kind) noexcept {
    return ref.object == nullptr || ref.valid(kind);
  };
  if (!forEachSetBitAscending(
          plan.source_.textureMask & lowMask(D9C_DRAW_PACKET_MAX_TEXTURES),
          [&](std::uint32_t slot) noexcept {
            return usable(bindings.textures[slot],
                          D9C_CHUNK_HANDLE_KIND_TEXTURE);
          }) ||
      !forEachSetBitAscending(
          plan.destination_.streamMask & lowMask(D9C_DRAW_PACKET_MAX_STREAMS),
          [&](std::uint32_t slot) noexcept {
            return usable(bindings.streams[slot].buffer,
                          D9C_CHUNK_HANDLE_KIND_BUFFER);
          }))
    return false;
  if (((plan.source_.shaderMask & 1u) != 0u &&
       !usable(bindings.vs, D9C_CHUNK_HANDLE_KIND_SHADER)) ||
      ((plan.source_.shaderMask & 2u) != 0u &&
       !usable(bindings.ps, D9C_CHUNK_HANDLE_KIND_SHADER)) ||
      (plan.source_.vertexInput &&
       plan.source_.vertexInputKind ==
           D9C_COMMAND_CHUNK_VERTEX_INPUT_DECLARATION &&
       !usable(bindings.vdecl, D9C_CHUNK_HANDLE_KIND_VERTEX_DECL)) ||
      (plan.destination_.indexBuffer &&
       !usable(bindings.indexBuffer, D9C_CHUNK_HANDLE_KIND_BUFFER)) ||
      (plan.source_.depthStencil &&
       !usable(bindings.depthStencil, D9C_CHUNK_HANDLE_KIND_SURFACE))) {
    return false;
  }
  if (!forEachSetBitAscending(
          plan.source_.renderTargetMask &
              lowMask(D9C_DRAW_PACKET_MAX_RENDER_TARGETS),
          [&](std::uint32_t slot) noexcept {
            return usable(bindings.renderTargets[slot],
                          D9C_CHUNK_HANDLE_KIND_SURFACE);
          }))
    return false;

  const bool destinationDependent =
      params.recordType == D9C_COMMAND_RECORD_DRAW_PRIMITIVE ||
      params.recordType == D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE;
  plan.destination_.chunkContextFinalized = !destinationDependent;
  plan.source_.prepared = true;
  buildGuard.published = true;
  return true;
}

bool finalizeSparseStatePlanChunkContext(
    const RecorderLockCapability& access, const PeChunkContext& chunk,
    SparseStatePlan& plan) noexcept {
  const auto* const source = plan.source(access);
  if (!source) return false;
  return plan.withBindingSource(
             access, [&](const PeBindingView& bindings) noexcept {
               plan.destination_.streamMask = source->selectedStreamMask;
               if (!source->fullSnapshot) {
                 for (std::uint32_t slot = 0u;
                      slot < D9C_DRAW_PACKET_MAX_STREAMS; ++slot) {
                   const bool bound =
                       bindings.streams[slot].buffer.object != nullptr;
                   const bool retained =
                       (chunk.retainedStreamMask & (1u << slot)) != 0u;
                   if (bound && !retained) {
                     plan.destination_.streamMask |= 1u << slot;
                   }
                 }
               }
               if (source->draw.recordType ==
                   D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE) {
                 const std::uint64_t wire = d9cWireHandleValue(
                     toWireHandle(bindings.indexBuffer.object));
                 const bool bound = bindings.indexBuffer.object != nullptr;
                 plan.destination_.indexBuffer =
                     source->selectedIndexBuffer ||
                     !chunk.indexBufferKnown ||
                     chunk.submittedIndexBufferWire != wire ||
                     (!chunk.indexBufferRetained && bound);
               } else {
                 plan.destination_.indexBuffer = false;
               }
               plan.destination_.chunkContextFinalized = true;
             });
}

std::size_t sparseStateInputConstantPayloadBytes(
    const SparseStateInput& state) noexcept {
  return state.vsFloatConstants.registerBytes.size() +
         state.vsIntConstants.registerBytes.size() +
         state.vsBoolConstants.registerBytes.size() +
         state.psFloatConstants.registerBytes.size() +
         state.psIntConstants.registerBytes.size() +
         state.psBoolConstants.registerBytes.size();
}

static bool acceptSparseStatePlanWithSources(
    PeHotStateShadow& shadow, PeConstShadowBlock& constants,
    const PeBindingView& bindings,
    const SparseStatePlan::SourceFacts& source,
    const SparseStatePlan::DestinationFacts& destination,
    const AppendPlan& plan, PeScalarSemanticTokenLedger* tokens,
    std::uint64_t recordOrdinal,
    PendingDeltaTicket transactionTicket) noexcept {
  const PendingDeltaTicket settlementTicket = transactionTicket.valid()
      ? transactionTicket
      : source.pendingTicket;
  if (!plan.valid() || !plan.consumeRepresentedPending() ||
      !plan.recordDurable() || !source.prepared ||
      !destination.chunkContextFinalized || !source.pendingDelta.valid() ||
      (settlementTicket.valid() &&
       !shadow.pendingTicketMatches(settlementTicket))) {
    return false;
  }

  const auto renderStateCount = source.fullSnapshot
      ? shadow.renderStateShadowTyped().size()
      : shadow.pendingRenderStatesTyped().size();
  const auto tssCount = source.fullSnapshot
      ? shadow.tssShadowTyped().size()
      : shadow.pendingTssTyped().size();
  const auto samplerStateCount = source.fullSnapshot
      ? shadow.samplerStateShadowTyped().size()
      : shadow.pendingSamplerStatesTyped().size();
  const auto transformCount = source.fullSnapshot
      ? shadow.transformShadowTyped().size()
      : shadow.pendingTransformsTyped().size();
  if (renderStateCount != source.renderStateCount ||
      tssCount != source.textureStageStateCount ||
      samplerStateCount != source.samplerStateCount ||
      transformCount != source.transformCount) {
    return false;
  }

  // Normal compact records reuse producer-issued source facts. Full snapshots
  // intentionally cover the whole current state, so retain the live-state
  // validation for that route only.
  if (source.fullSnapshot) {
    const auto expectedTextureMask = lowMask(D9C_DRAW_PACKET_MAX_TEXTURES);
    const auto expectedSelectedStreamMask = lowMask(D9C_DRAW_PACKET_MAX_STREAMS);
    const auto expectedShaderMask = std::uint8_t{3u};
    const auto expectedVertexInputKind =
        std::uint8_t{D9C_COMMAND_CHUNK_VERTEX_INPUT_DECLARATION};
    const bool expectedSelectedIndex =
        source.draw.recordType ==
            D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE &&
        shadow.pendingIb();
    std::uint32_t expectedRenderTargetMask = 0u;
    for (std::uint32_t slot = 0u;
         slot < D9C_DRAW_PACKET_MAX_RENDER_TARGETS; ++slot) {
      if (bindings.rtExplicitMask[slot] ||
          bindings.renderTargets[slot].object != nullptr) {
        expectedRenderTargetMask |= 1u << slot;
      }
    }
    if (source.textureMask != expectedTextureMask ||
        source.selectedStreamMask != expectedSelectedStreamMask ||
        source.shaderMask != expectedShaderMask || !source.vertexInput ||
        source.vertexInputKind != expectedVertexInputKind ||
        source.selectedIndexBuffer != expectedSelectedIndex ||
        source.renderTargetMask != expectedRenderTargetMask ||
        !source.depthStencil || !source.viewport || !source.scissor ||
        !source.material || source.clipPlaneMask != lowMask(6u) ||
        source.lightMask != lowMask(D9C_DRAW_PACKET_MAX_LIGHTS) ||
        source.lightEnableMask != lowMask(D9C_DRAW_PACKET_MAX_LIGHTS)) {
      return false;
    }
  }
  const std::uint32_t validStreamMask =
      lowMask(D9C_DRAW_PACKET_MAX_STREAMS);
  if ((destination.streamMask & source.selectedStreamMask) !=
          source.selectedStreamMask ||
      (destination.streamMask & ~validStreamMask) != 0u) {
    return false;
  }
  const std::uint32_t addedStreams =
      destination.streamMask & ~source.selectedStreamMask;
  if (!forEachSetBitAscending(
          addedStreams & lowMask(D9C_DRAW_PACKET_MAX_STREAMS),
          [&](std::uint32_t slot) noexcept {
            return bindings.streams[slot].buffer.object != nullptr;
          }))
    return false;
  if (destination.indexBuffer &&
      source.draw.recordType !=
          D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE) {
    return false;
  }

  const SparseConstantRangeInput* acceptedConstants[] = {
      &source.vsFloatConstants, &source.vsIntConstants,
      &source.vsBoolConstants,  &source.psFloatConstants,
      &source.psIntConstants,   &source.psBoolConstants,
  };
  ConstShadow* constantShadows[] = {
      &constants.vsConstF, &constants.vsConstI, &constants.vsConstB,
      &constants.psConstF, &constants.psConstI, &constants.psConstB,
  };
  if (source.hasConstantRanges) {
    for (std::size_t i = 0u; i < std::size(acceptedConstants); ++i) {
      if (!constantRangeStillDirty(*constantShadows[i],
                                  *acceptedConstants[i])) {
        return false;
      }
    }
  }

  const auto validateToken = [&](ScalarSemanticCategory category,
                                 std::uint32_t key, std::uint32_t index,
                                 std::uint32_t value) noexcept {
    if (!tokens) return true;
    ScalarSemanticProjectionTuple tuple{};
    return tokens->project(category, key, index, value, recordOrdinal,
                           tuple) && tokens->canConsumeProjected(tuple);
  };
  // Normal compact records reuse producer-authenticated selection facts. Full
  // snapshots still compare live values, while the observer path still
  // projects and authenticates tokens; neither path treats a source borrow as
  // proof that its payload bytes are immutable.
  if (source.fullSnapshot || tokens) {
    bool scalarValid = true;
    shadow.pendingRenderStatesTyped().forEach(
        [&](RenderStateSlot key, std::uint32_t value) {
          std::uint32_t live = 0u;
          scalarValid = scalarValid &&
              (!source.fullSnapshot ||
               (shadow.renderStateShadowTyped().get(key, live) &&
                live == value)) &&
              validateToken(ScalarSemanticCategory::RenderState,
                            rawSlot(key), 0u, value);
        });
    shadow.pendingTssTyped().forEach(
        [&](TextureStageIndex stage, TextureStageStateType type,
            std::uint32_t value) {
          std::uint32_t live = 0u;
          scalarValid = scalarValid &&
              (!source.fullSnapshot ||
               (shadow.tssShadowTyped().get(stage, type, live) &&
                live == value)) &&
              validateToken(ScalarSemanticCategory::TextureStageState,
                            rawSlot(stage), rawSlot(type), value);
        });
    shadow.pendingSamplerStatesTyped().forEach(
        [&](SamplerIndex sampler, SamplerStateType type,
            std::uint32_t value) {
          std::uint32_t live = 0u;
          scalarValid = scalarValid &&
              (!source.fullSnapshot ||
               (shadow.samplerStateShadowTyped().get(sampler, type, live) &&
                live == value)) &&
              validateToken(ScalarSemanticCategory::SamplerState,
                            rawSlot(sampler), rawSlot(type), value);
        });
    if (!scalarValid) {
      return false;
    }
  }

  if (source.hasConstantRanges) {
    for (std::size_t i = 0u; i < std::size(acceptedConstants); ++i) {
      if (acceptedConstants[i]->present()) {
        constantShadows[i]->clear();
      }
    }
  }

  if (tokens) {
    const auto consumeToken = [&](ScalarSemanticCategory category,
                                  std::uint32_t key, std::uint32_t index,
                                  std::uint32_t value) noexcept {
      ScalarSemanticProjectionTuple tuple{};
      return tokens->project(category, key, index, value, recordOrdinal,
                             tuple) && tokens->consumeProjected(tuple);
    };
    bool consumed = true;
    shadow.pendingRenderStatesTyped().forEach(
        [&](RenderStateSlot key, std::uint32_t value) {
          consumed = consumed && consumeToken(
              ScalarSemanticCategory::RenderState, rawSlot(key), 0u, value);
        });
    shadow.pendingTssTyped().forEach(
        [&](TextureStageIndex stage, TextureStageStateType type,
            std::uint32_t value) {
          consumed = consumed && consumeToken(
              ScalarSemanticCategory::TextureStageState, rawSlot(stage),
              rawSlot(type), value);
        });
    shadow.pendingSamplerStatesTyped().forEach(
        [&](SamplerIndex sampler, SamplerStateType type,
            std::uint32_t value) {
          consumed = consumed && consumeToken(
              ScalarSemanticCategory::SamplerState, rawSlot(sampler),
              rawSlot(type), value);
        });
    if (!consumed) {
      return false;
    }
  }

  // The entry check remains current: constant clears and the concrete token
  // ledger above cannot mutate PendingDelta or call an invalidating callback.
  // Keep this interval synchronous under the issuing recorder capability.
  auto consumer = shadow.consume();
  consumer.acceptAllRenderStates();
  consumer.acceptAllTextureStageStates();
  consumer.acceptAllSamplerStates();
  consumer.acceptAllTransforms();
  consumer.acceptTextureMask(source.textureMask);
  consumer.acceptStreamMask(destination.streamMask);
  if ((source.shaderMask & 1u) != 0u) consumer.acceptVertexShader();
  if ((source.shaderMask & 2u) != 0u) consumer.acceptPixelShader();
  if (source.vertexInput) {
    if (source.vertexInputKind ==
        D9C_COMMAND_CHUNK_VERTEX_INPUT_DECLARATION) {
      consumer.acceptVertexDeclaration();
    } else {
      consumer.acceptFvf();
    }
  }
  if (destination.indexBuffer) consumer.acceptIndexBuffer();
  consumer.acceptRenderTargetMask(source.renderTargetMask);
  if (source.depthStencil) consumer.acceptDepthStencil();
  if (source.viewport) consumer.acceptViewport();
  if (source.scissor) consumer.acceptScissor();
  if (source.material) consumer.acceptMaterial();
  consumer.acceptClipPlaneMask(source.clipPlaneMask);
  consumer.acceptLightMask(source.lightMask);
  consumer.acceptLightEnableMask(source.lightEnableMask);
  return true;
}

bool acceptSparseStatePlan(const RecorderLockCapability& access,
                           PeHotStateShadow& shadow,
                           PeConstShadowBlock& constants,
                           const SparseStatePlan& state,
                           const AppendPlan& plan,
                           PeScalarSemanticTokenLedger* tokens,
                           std::uint64_t recordOrdinal,
                           PendingDeltaTicket transactionTicket) noexcept {
  bool accepted = false;
  const bool qualified = state.withQualifiedSources(
      access,
      [&](const SparseStatePlan::QualifiedSources& sources) noexcept {
        if (&sources.shadow != &shadow || &sources.constants != &constants) {
          return;
        }
        accepted = acceptSparseStatePlanWithSources(
            shadow, constants, sources.bindings, sources.source,
            sources.destination, plan, tokens, recordOrdinal,
            transactionTicket);
      });
  return qualified && accepted;
}

// Fills SparseStateInput straight from the shadows and the binding view.
//
// Section content and ORDER must match what the legacy shim's
// populateLegacySparseState (deleted with the legacy format) produced from
// the fat packet, because the
// differential compares emitted chunk bytes. Every walk therefore goes slot 0
// upward, which is also what appendSparseRecord's orderedSlot() requires.
bool buildSparseState(const PeHotStateShadow& shadow,
                        PeConstShadowBlock& constants,
                        const PeBindingView& bindings,
                        const PeDrawPayloads& payloads,
                        const PeDrawParams& params,
                        bool forceFullSnapshot,
                        bool inlineConstDelta,
                        PeSparseScratch& scratch,
                        D9CCommandChunkWireDrawHeader& header,
                        SparseStateInput& out) noexcept {
  // Snapshot mode drains the whole shadow instead of the pending set, so the
  // record is self-contained and replayable out of order. Same gate the fat-
  // packet producer used.
  const bool snapshot = forceFullSnapshot || dxmt9PeFullSnapshotEnabled();
  out = SparseStateInput{};
  out.fullSnapshot = snapshot;

  // --- render states -------------------------------------------------------
  std::size_t renderStateCount = 0;
  auto emitRenderTable = [&](const auto& renderStateTable) {
    if (renderStateTable.size() > scratch.renderStates.size()) {
      return false;  // over cap: seal the chunk rather than truncate
    }
    renderStateTable.forEach([&](RenderStateSlot state, std::uint32_t value) {
      scratch.renderStates[renderStateCount++] =
          D9CCommandChunkWireRenderState{.state = rawSlot(state), .value = value};
    });
    return true;
  };
  if (!(snapshot ? emitRenderTable(shadow.renderStateShadowTyped())
                 : emitRenderTable(shadow.pendingRenderStatesTyped()))) {
    return false;
  }
  out.renderStates = std::span(scratch.renderStates).first(renderStateCount);

  // --- textures ------------------------------------------------------------
  std::size_t textureCount = 0;
  if (snapshot || shadow.pendingTextureMask() != 0u) {
    for (std::uint32_t slot = 0; slot < D9C_DRAW_PACKET_MAX_TEXTURES; ++slot) {
      if (!snapshot && (shadow.pendingTextureMask() & (1u << slot)) == 0u) {
        continue;
      }
      auto& entry = scratch.textures[textureCount++];
      entry.wire = D9CCommandChunkWireTextureBinding{};
      entry.wire.slot = slot;
      entry.wire.valid = 1u;
      entry.object = bindings.textures[slot];
    }
  }
  out.textures = std::span(scratch.textures).first(textureCount);

  // --- streams -------------------------------------------------------------
  std::size_t streamCount = 0;
  if (snapshot || shadow.pendingStreamMask() != 0u) {
    for (std::uint32_t slot = 0; slot < D9C_DRAW_PACKET_MAX_STREAMS; ++slot) {
      if (!snapshot && (shadow.pendingStreamMask() & (1u << slot)) == 0u) {
        continue;
      }
      auto& entry = scratch.streams[streamCount++];
      entry.wire = D9CCommandChunkWireStreamBinding{};
      entry.wire.slot = slot;
      entry.wire.valid = 1u;
      entry.wire.offset = bindings.streams[slot].offset;
      entry.wire.stride = bindings.streams[slot].stride;
      entry.wire.frequency = bindings.streamFrequencies[slot];
      entry.object = bindings.streams[slot].buffer;
    }
  }
  out.streams = std::span(scratch.streams).first(streamCount);

  // --- shaders -------------------------------------------------------------
  std::size_t shaderCount = 0;
  const auto appendShader = [&](std::uint32_t stage, bool valid,
                                const PeWireObjectRef& ref) {
    if (!valid) {
      return;
    }
    auto& entry = scratch.shaders[shaderCount++];
    entry.wire = D9CCommandChunkWireShaderBinding{};
    entry.wire.stage = stage;
    entry.wire.valid = 1u;
    entry.object = ref;
  };
  appendShader(D9C_COMMAND_CHUNK_SHADER_STAGE_VERTEX,
               snapshot || shadow.pendingVs(), bindings.vs);
  appendShader(D9C_COMMAND_CHUNK_SHADER_STAGE_PIXEL,
               snapshot || shadow.pendingPs(), bindings.ps);
  out.shaders = std::span(scratch.shaders).first(shaderCount);

  // --- vertex input --------------------------------------------------------
  // One entry, never two: declaration wins when both are dirty and `value`
  // carries the FVF either way.
  std::size_t vertexInputCount = 0;
  if (snapshot || shadow.pendingVdecl() || shadow.pendingFvf()) {
    auto& entry = scratch.vertexInputs[vertexInputCount++];
    // Reset BOTH halves. PeSparseScratch is a reused device member, so the FVF
    // branch below must not inherit a vdecl ref left by an earlier
    // DECLARATION build: vertexInputPrepare rejects an FVF entry whose object
    // is non-null (`return !object.object;`) and fails the whole record through
    // failActiveRecord() with no log line.
    entry = SparseBindingInput<D9CCommandChunkWireVertexInput>{};
    entry.wire.valid = 1u;
    entry.wire.value = bindings.fvf;
    // In snapshot mode the fat-packet producer set BOTH vdeclValid and
    // fvfValid, and the shim's declaration-wins rule then selected the
    // declaration. Keep that outcome.
    if (snapshot || shadow.pendingVdecl()) {
      entry.wire.kind = D9C_COMMAND_CHUNK_VERTEX_INPUT_DECLARATION;
      entry.object = bindings.vdecl;
    } else {
      entry.wire.kind = D9C_COMMAND_CHUNK_VERTEX_INPUT_FVF;
    }
  }
  out.vertexInputs = std::span(scratch.vertexInputs).first(vertexInputCount);

  // --- index buffer --------------------------------------------------------
  // Only indexed draws carry one. APPLY_STATE never does, matching the shim,
  // which emitted this section only when `indexed && indexed->ibValid`.
  std::size_t indexBufferCount = 0;
  // DRAW_INDEXED_PRIMITIVE only -- deliberately NOT the _UP variant. An
  // indexed-UP draw carries its indices inline in the record payload and binds
  // no index buffer, and the shim proves it: appendLegacySparseRecord sets its
  // `indexed` packet pointer only for DRAW_INDEXED_PRIMITIVE, leaving it null
  // for _UP, so its `indexed && indexed->ibValid` gate
  // never fired and no index-buffer section was produced. Including _UP here
  // emits a section production never emitted, plus a retained handle the record
  // does not need. Pinned by the differential's "indexed UP draw ignores a dirty
  // index buffer" fixture, which caught this before the UP call sites were
  // wired: 3 handles / 408 bytes against legacy's 2 / 368.
  const bool indexedDraw =
      params.recordType == D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE;
  if (indexedDraw && shadow.pendingIb()) {
    auto& entry = scratch.indexBuffers[indexBufferCount++];
    entry.wire = D9CCommandChunkWireIndexBinding{};
    entry.wire.valid = 1u;
    entry.object = bindings.indexBuffer;
  }
  out.indexBuffers = std::span(scratch.indexBuffers).first(indexBufferCount);

  // --- attachments ---------------------------------------------------------
  std::size_t renderTargetCount = 0;
  if (snapshot || shadow.pendingRtMask() != 0u) {
    for (std::uint32_t slot = 0; slot < D9C_DRAW_PACKET_MAX_RENDER_TARGETS;
         ++slot) {
      // populateDrawPacketAttachmentSnapshot's rule: a slot is present when it
      // is explicitly set or holds a non-null surface.
      const bool present =
          snapshot ? (bindings.rtExplicitMask[slot] ||
                      bindings.renderTargets[slot].object != nullptr)
                   : (shadow.pendingRtMask() & (1u << slot)) != 0u;
      if (!present) {
        continue;
      }
      auto& entry = scratch.renderTargets[renderTargetCount++];
      entry.wire = D9CCommandChunkWireRenderTargetBinding{};
      entry.wire.slot = slot;
      entry.wire.valid = 1u;
      entry.object = bindings.renderTargets[slot];
    }
  }
  out.renderTargets = std::span(scratch.renderTargets).first(renderTargetCount);

  std::size_t depthStencilCount = 0;
  if (snapshot || shadow.pendingDs()) {
    auto& entry = scratch.depthStencils[depthStencilCount++];
    entry.wire = D9CCommandChunkWireDepthStencilBinding{};
    entry.wire.valid = 1u;
    entry.object = bindings.depthStencil;
  }
  out.depthStencils = std::span(scratch.depthStencils).first(depthStencilCount);

  // --- scalar sections -----------------------------------------------------
  if (snapshot || shadow.pendingViewport()) {
    scratch.viewports[0] = shadow.viewportShadow();
    out.viewports = scratch.viewports;
  }
  if (snapshot || shadow.pendingScissor()) {
    scratch.scissors[0] = shadow.scissorShadow();
    out.scissors = scratch.scissors;
  }
  if (snapshot || shadow.pendingMaterial()) {
    scratch.materials[0] = shadow.materialShadow();
    out.materials = scratch.materials;
  }

  // --- clip planes ---------------------------------------------------------
  std::size_t clipPlaneCount = 0;
  if (snapshot || shadow.pendingClipPlaneMask() != 0u) {
    for (std::uint32_t slot = 0; slot < 6u; ++slot) {
      // Snapshot emits every plane (the packet set clipPlaneMask = 0x3F).
      if (!snapshot && (shadow.pendingClipPlaneMask() & (1u << slot)) == 0u) {
        continue;
      }
      auto& entry = scratch.clipPlanes[clipPlaneCount++];
      entry.slot = slot;
      std::memcpy(entry.values, &shadow.clipPlaneShadow()[slot * 4u],
                  sizeof(entry.values));
    }
  }
  out.clipPlanes = std::span(scratch.clipPlanes).first(clipPlaneCount);

  // --- TSS / sampler / transform tables ------------------------------------
  std::size_t tssCount = 0;
  auto emitTss = [&](const auto& tssTable) {
    if (tssTable.size() > scratch.textureStageStates.size()) return false;
    tssTable.forEach(
        [&](TextureStageIndex stage, TextureStageStateType type,
            std::uint32_t value) {
          scratch.textureStageStates[tssCount++] =
              D9CDrawPacketTextureStageState{rawSlot(stage), rawSlot(type), value};
        });
    return true;
  };
  std::size_t samplerCount = 0;
  auto emitSamplers = [&](const auto& samplerTable) {
    if (samplerTable.size() > scratch.samplerStates.size()) return false;
    samplerTable.forEach(
        [&](SamplerIndex sampler, SamplerStateType type, std::uint32_t value) {
          scratch.samplerStates[samplerCount++] =
              D9CDrawPacketSamplerState{rawSlot(sampler), rawSlot(type), value};
        });
    return true;
  };
  std::size_t transformCount = 0;
  auto emitTransforms = [&](const auto& transformTable) {
    if (transformTable.size() > scratch.transforms.size()) return false;
    transformTable.forEach(
        [&](TransformState state, const D9CMatrix& matrix) {
          auto& entry = scratch.transforms[transformCount++];
          entry.state = rawSlot(state);
          entry.reserved = 0u;
          entry.matrix = matrix;
        });
    return true;
  };
  if (!(snapshot ? emitTss(shadow.tssShadowTyped())
                 : emitTss(shadow.pendingTssTyped())) ||
      !(snapshot ? emitSamplers(shadow.samplerStateShadowTyped())
                 : emitSamplers(shadow.pendingSamplerStatesTyped())) ||
      !(snapshot ? emitTransforms(shadow.transformShadowTyped())
                 : emitTransforms(shadow.pendingTransformsTyped()))) {
    return false;
  }
  out.textureStageStates =
      std::span(scratch.textureStageStates).first(tssCount);
  out.samplerStates = std::span(scratch.samplerStates).first(samplerCount);
  out.transforms = std::span(scratch.transforms).first(transformCount);

  // --- lights --------------------------------------------------------------
  // One pass over slots emitting into both arrays, matching the shim: a slot
  // can contribute a light, an enable, or both.
  std::size_t lightCount = 0;
  std::size_t lightEnableCount = 0;
  if (snapshot ||
      (shadow.pendingLightSlotMask() | shadow.pendingLightEnableValidMask()) !=
          0u) {
    for (std::uint32_t slot = 0; slot < D9C_DRAW_PACKET_MAX_LIGHTS; ++slot) {
      if (snapshot || (shadow.pendingLightSlotMask() & (1u << slot)) != 0u) {
        auto& entry = scratch.lights[lightCount++];
        entry.slot = slot;
        entry.light = shadow.lightShadow()[slot];
      }
      if (snapshot ||
          (shadow.pendingLightEnableValidMask() & (1u << slot)) != 0u) {
        auto& entry = scratch.lightEnables[lightEnableCount++];
        entry.slot = slot;
        // Snapshot reads the shadow; delta reads the pending value mask.
        const std::uint32_t source = snapshot ? shadow.lightEnableShadow()
                                              : shadow.pendingLightEnableMask();
        entry.enabled = (source & (1u << slot)) != 0u;
      }
    }
  }
  out.lights = std::span(scratch.lights).first(lightCount);
  out.lightEnables = std::span(scratch.lightEnables).first(lightEnableCount);

  // --- constants -----------------------------------------------------------
  // Under DXMT9_PE_INLINE_CONST_DELTA the draw sites deliberately do NOT call
  // flushPendingConsts, and the dirty ranges ride inside the draw record
  // instead. The legacy shape folded them into the fat packet's
  // constDeltaSections; canonical expresses the same thing natively as
  // constant-range sections, so this prepares those sections directly.
  //
  // Preparation is non-consuming. The caller settles these exact ranges only
  // after appendSparseRecord accepts the record; a failed append therefore
  // leaves retry input unchanged.
  //
  // registerBytes points into the shadow's own storage, which is device-owned
  // and outlives the append that consumes the span.
  if (inlineConstDelta) {
    struct ConstRange {
      ConstShadow* shadow;
      SparseConstantRangeInput* out;
      std::size_t elemSize;
    };
    const ConstRange ranges[D9C_DRAW_PACKET_CONST_DELTA_COUNT] = {
        {&constants.vsConstF, &out.vsFloatConstants, 16u},
        {&constants.vsConstI, &out.vsIntConstants, 16u},
        {&constants.vsConstB, &out.vsBoolConstants, 4u},
        {&constants.psConstF, &out.psFloatConstants, 16u},
        {&constants.psConstI, &out.psIntConstants, 16u},
        {&constants.psConstB, &out.psBoolConstants, 4u},
    };
    for (std::uint32_t kind = 0u; kind < D9C_DRAW_PACKET_CONST_DELTA_COUNT;
         ++kind) {
      auto& shadowRange = *ranges[kind].shadow;
      if (!shadowRange.dirty()) {
        continue;
      }
      const std::uint32_t start = shadowRange.dirtyStart;
      const std::uint32_t count = shadowRange.dirtyEnd - shadowRange.dirtyStart;
      if (!d9c_draw_packet_const_delta_section_range_valid(kind, start, count)) {
        return false;
      }
      const auto offset = static_cast<std::size_t>(start) * ranges[kind].elemSize;
      const auto bytes = static_cast<std::size_t>(count) * ranges[kind].elemSize;
      if (shadowRange.values.size() < offset + bytes) {
        return false;
      }
      *ranges[kind].out = SparseConstantRangeInput{
          .startRegister = start,
          .registerCount = count,
          .registerBytes = std::span<const std::byte>(
              reinterpret_cast<const std::byte*>(shadowRange.values.data()) +
                  offset,
              bytes),
      };
    }
  }

  // --- payloads and draw header -------------------------------------------
  // Every ref that reached a section must carry a usable identity. Without
  // this, a caller that fills only `object` produces sections that
  // CommandChunkBuilder::appendHandle silently rejects -- it calls
  // PeWireObjectRef::valid(), fails the record through failActiveRecord() with
  // NO log line, and the app sees a bare D3DERR_INVALIDCALL from whatever API
  // call happened to trigger the barrier. That is exactly how the APPLY_STATE
  // migration first surfaced: "IDirect3DDevice9::Clear failed: Invalid call",
  // with the experiment harness still reporting status=pass because it does not
  // gate on the rendered image. In debug builds this turns that into an
  // immediate, located abort.
  // DXMT_ASSERT compiles to ((void)0) in release, so both the parameter and
  // the loop variable would otherwise read as unused there.
  // Release-safe, not just DXMT_ASSERT: every lane that runs under Wine is a
  // release build (b_ndebug=if-release), so an assert-only guard would compile
  // out of precisely the configuration where this bug class manifests --
  // Public binding setters live in the TU no native test can compile. Logged once
  // per process so a hot path cannot flood the log.
  const auto reportUnusableRef = [](const char* section) {
    static bool reported = false;
    if (reported) {
      return;
    }
    reported = true;
    dxmt9::util::logf(dxmt9::util::LogLevel::Error, "dxmt9-pe",
                      "buildSparseState: %s section carries a bound object "
                      "with an unusable wire identity; appendHandle will reject "
                      "the record and the caller will see a bare "
                      "D3DERR_INVALIDCALL. The binding view was filled without "
                      "identity.",
                      section);
  };
  const auto checkUsableRefs = [&](auto sections, std::uint32_t kind,
                                   const char* section) {
    for (const auto& entry : sections) {
      if (entry.object.object != nullptr && !entry.object.valid(kind)) {
        reportUnusableRef(section);
        DXMT_ASSERT(false);
      }
    }
  };
  checkUsableRefs(out.textures, D9C_CHUNK_HANDLE_KIND_TEXTURE, "texture");
  checkUsableRefs(out.streams, D9C_CHUNK_HANDLE_KIND_BUFFER, "stream");
  checkUsableRefs(out.shaders, D9C_CHUNK_HANDLE_KIND_SHADER, "shader");
  checkUsableRefs(out.indexBuffers, D9C_CHUNK_HANDLE_KIND_BUFFER, "index buffer");
  checkUsableRefs(out.renderTargets, D9C_CHUNK_HANDLE_KIND_SURFACE, "render target");
  checkUsableRefs(out.depthStencils, D9C_CHUNK_HANDLE_KIND_SURFACE, "depth stencil");
  for (const auto& entry : out.vertexInputs) {
    if (entry.wire.kind == D9C_COMMAND_CHUNK_VERTEX_INPUT_DECLARATION &&
        entry.object.object != nullptr &&
        !entry.object.valid(D9C_CHUNK_HANDLE_KIND_VERTEX_DECL)) {
      reportUnusableRef("vertex declaration");
      DXMT_ASSERT(false);
    }
  }

  out.upIndexData = payloads.upIndex;
  out.upVertexData = payloads.upVertex;

  // The draw header carries a DIFFERENT SUBSET per record type, and the fields
  // a type does not use must stay zero or the emitted bytes differ. This
  // mirrors appendLegacySparseRecord's per-case fill exactly:
  //
  //   DRAW_PRIMITIVE            primitiveType, startVertex, primitiveCount
  //   DRAW_INDEXED_PRIMITIVE    primitiveType, baseVertex, minVertex,
  //                             numVertices, startIndex, primitiveCount
  //   DRAW_PRIMITIVE_UP         primitiveType, primitiveCount, stride
  //   DRAW_INDEXED_PRIMITIVE_UP primitiveType, minVertex, numVertices,
  //                             primitiveCount, stride, indexFormat
  //
  // Note what is NOT shared: stride belongs to the UP variants only (their
  // vertex data is inline), startVertex to the non-indexed non-UP case only,
  // startIndex to the indexed non-UP case only, and indexFormat to the indexed
  // UP case only. Setting all of them unconditionally is what a first cut does,
  // and the differential catches it as a one-word byte difference.
  header = D9CCommandChunkWireDrawHeader{};
  header.primitiveType = params.primitiveType;
  switch (params.recordType) {
    case D9C_COMMAND_RECORD_DRAW_PRIMITIVE:
      header.startVertex = params.startVertex;
      header.primitiveCount = params.primitiveCount;
      break;
    case D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE:
      header.baseVertex = params.baseVertex;
      header.minVertex = params.minVertex;
      header.numVertices = params.numVertices;
      header.startIndex = params.startIndex;
      header.primitiveCount = params.primitiveCount;
      break;
    case D9C_COMMAND_RECORD_DRAW_PRIMITIVE_UP:
      header.primitiveCount = params.primitiveCount;
      header.stride = params.stride;
      break;
    case D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE_UP:
      header.minVertex = params.minVertex;
      header.numVertices = params.numVertices;
      header.primitiveCount = params.primitiveCount;
      header.stride = params.stride;
      header.indexFormat = params.indexFormat;
      break;
    default:
      // APPLY_STATE and the unset type carry no draw parameters;
      // appendApplyState takes only the flags.
      break;
  }
  // The shim set FULL_SNAPSHOT from all-ones texture and stream masks, which
  // means it also fires for a delta that happens to touch every slot. Keep the
  // heuristic exactly, or the emitted flags differ.
  constexpr auto allTextures = (1u << D9C_DRAW_PACKET_MAX_TEXTURES) - 1u;
  constexpr auto allStreams = (1u << D9C_DRAW_PACKET_MAX_STREAMS) - 1u;
  if (snapshot || (shadow.pendingTextureMask() == allTextures &&
                   shadow.pendingStreamMask() == allStreams)) {
    header.flags |= D9C_COMMAND_CHUNK_DRAW_FLAG_FULL_SNAPSHOT;
  }
  return true;
}

bool acceptInlineConstantDelta(PeConstShadowBlock& constants,
                               const SparseStateInput& state,
                               const AppendPlan& plan) noexcept {
  if (!plan.valid() || !plan.consumeRepresentedPending() ||
      !plan.recordDurable()) {
    return false;
  }
  struct ConstRange {
    ConstShadow* shadow;
    const SparseConstantRangeInput* accepted;
  };
  const ConstRange ranges[D9C_DRAW_PACKET_CONST_DELTA_COUNT] = {
      {&constants.vsConstF, &state.vsFloatConstants},
      {&constants.vsConstI, &state.vsIntConstants},
      {&constants.vsConstB, &state.vsBoolConstants},
      {&constants.psConstF, &state.psFloatConstants},
      {&constants.psConstI, &state.psIntConstants},
      {&constants.psConstB, &state.psBoolConstants},
  };
  for (const auto& range : ranges) {
    if (!range.accepted->present()) {
      continue;
    }
    if (!range.shadow->dirty() ||
        range.shadow->dirtyStart != range.accepted->startRegister ||
        range.shadow->dirtyEnd - range.shadow->dirtyStart !=
            range.accepted->registerCount) {
      return false;
    }
  }
  for (const auto& range : ranges) {
    if (range.accepted->present()) {
      range.shadow->clear();
    }
  }
  return true;
}

bool acceptPreparedSparseState(PeHotStateShadow& shadow,
                               PeConstShadowBlock& constants,
                               const SparseStateInput& state,
                               const AppendPlan& plan,
                               PeScalarSemanticTokenLedger* tokens,
                               std::uint64_t recordOrdinal,
                               PendingDeltaTicket transactionTicket) noexcept {
  if (!plan.valid() || !plan.consumeRepresentedPending() ||
      !plan.recordDurable()) {
    return false;
  }
  // The allocation-free production preflight owns category/key/index/value
  // exactness. Canonical preparation is strictly ordered, so a duplicate or
  // permutation is rejected before constants, PendingDelta, or the optional
  // source-ordinal observer can be consumed.
  const auto strictlyOrdered = [](auto rows, auto key) noexcept {
    std::uint64_t prior = 0u;
    bool first = true;
    for (const auto& row : rows) {
      const std::uint64_t current = key(row);
      if (!first && current <= prior) return false;
      prior = current;
      first = false;
    }
    return true;
  };
  if (!strictlyOrdered(state.renderStates, [](const auto& row) noexcept {
        return static_cast<std::uint64_t>(row.state);
      }) ||
      !strictlyOrdered(state.textureStageStates, [](const auto& row) noexcept {
        return (static_cast<std::uint64_t>(row.stage) << 32u) | row.type;
      }) ||
      !strictlyOrdered(state.samplerStates, [](const auto& row) noexcept {
        return (static_cast<std::uint64_t>(row.sampler) << 32u) | row.type;
      })) {
    return false;
  }

  // When explicitly enabled, the cold observer strengthens the same
  // production transition with exact source and record ordinals. It is proof
  // instrumentation, not a premise of default-path correctness.
  const auto validateToken = [&](ScalarSemanticCategory category,
                                 std::uint32_t key, std::uint32_t index,
                                 std::uint32_t value) noexcept {
    if (!tokens) return true;
    ScalarSemanticProjectionTuple tuple{};
    return tokens->project(category, key, index, value, recordOrdinal,
                           tuple) &&
           tokens->canConsumeProjected(tuple);
  };
  for (const auto& entry : state.renderStates) {
    std::uint32_t pending = 0u;
    const bool hasPending = shadow.pendingRenderStatesTyped().get(
        renderStateSlotKey(entry.state), pending);
    if (state.fullSnapshot && !hasPending) {
      if (tokens && tokens->has(ScalarSemanticCategory::RenderState,
                                entry.state, 0u)) return false;
      continue;
    }
    if (!hasPending || pending != entry.value ||
        !validateToken(ScalarSemanticCategory::RenderState, entry.state, 0u,
                       entry.value)) return false;
  }
  for (const auto& entry : state.textureStageStates) {
    std::uint32_t pending = 0u;
    const bool hasPending = shadow.pendingTssTyped().get(
        textureStageIndexKey(entry.stage),
        textureStageStateTypeKey(entry.type), pending);
    if (state.fullSnapshot && !hasPending) {
      if (tokens && tokens->has(ScalarSemanticCategory::TextureStageState,
                                entry.stage, entry.type)) return false;
      continue;
    }
    if (!hasPending || pending != entry.value ||
        !validateToken(ScalarSemanticCategory::TextureStageState, entry.stage,
                       entry.type, entry.value)) return false;
  }
  for (const auto& entry : state.samplerStates) {
    std::uint32_t pending = 0u;
    const bool hasPending = shadow.pendingSamplerStatesTyped().get(
        SamplerIndex::fromRaw(entry.sampler),
        SamplerStateType::fromRaw(entry.type), pending);
    if (state.fullSnapshot && !hasPending) {
      if (tokens && tokens->has(ScalarSemanticCategory::SamplerState,
                                entry.sampler, entry.type)) return false;
      continue;
    }
    if (!hasPending || pending != entry.value ||
        !validateToken(ScalarSemanticCategory::SamplerState, entry.sampler,
                       entry.type, entry.value)) return false;
  }

  // All scalar PendingDelta/value/ordinal checks have passed. Only now may a
  // second preflight consume constant dirty ranges; every subsequent consume
  // is therefore effect-free with respect to validation failures.
  if (!acceptInlineConstantDelta(constants, state, plan)) return false;

  const PendingDeltaTicket settlementTicket = transactionTicket;
  if (settlementTicket.valid() &&
      !shadow.pendingTicketMatches(settlementTicket)) {
    return false;
  }
  auto consumer = shadow.consume();
  consumer.acceptRenderStateBatch(state.renderStates, plan);
  consumer.acceptTextureStageStateBatch(state.textureStageStates, plan);
  consumer.acceptSamplerStateBatch(state.samplerStates, plan);
  consumer.acceptTransformBatch(state.transforms, plan);

  if (tokens) {
    const auto consume = [&](ScalarSemanticCategory category,
                             std::uint32_t key, std::uint32_t index,
                             std::uint32_t value) noexcept {
      ScalarSemanticProjectionTuple tuple{};
      return tokens->project(category, key, index, value, recordOrdinal,
                             tuple) &&
             tokens->consumeProjected(tuple);
    };
    for (const auto& entry : state.renderStates) {
      if (state.fullSnapshot &&
          !tokens->has(ScalarSemanticCategory::RenderState, entry.state,
                       0u)) {
        continue;
      }
      if (!consume(ScalarSemanticCategory::RenderState, entry.state, 0u,
                   entry.value)) return false;
    }
    for (const auto& entry : state.textureStageStates) {
      if (state.fullSnapshot &&
          !tokens->has(ScalarSemanticCategory::TextureStageState, entry.stage,
                       entry.type)) {
        continue;
      }
      if (!consume(ScalarSemanticCategory::TextureStageState, entry.stage,
                   entry.type, entry.value)) return false;
    }
    for (const auto& entry : state.samplerStates) {
      if (state.fullSnapshot &&
          !tokens->has(ScalarSemanticCategory::SamplerState, entry.sampler,
                       entry.type)) {
        continue;
      }
      if (!consume(ScalarSemanticCategory::SamplerState, entry.sampler,
                   entry.type, entry.value)) return false;
    }
  }

  for (const auto& entry : state.textures) {
    if (entry.wire.slot < 32u) {
      shadow.consume().acceptTexture(entry.wire.slot);
    }
  }
  for (const auto& entry : state.streams) {
    if (entry.wire.slot < 32u) {
      shadow.consume().acceptStream(entry.wire.slot);
    }
  }
  for (const auto& entry : state.shaders) {
    if (entry.wire.stage == D9C_COMMAND_CHUNK_SHADER_STAGE_VERTEX) {
      shadow.consume().acceptVertexShader();
    } else if (entry.wire.stage ==
               D9C_COMMAND_CHUNK_SHADER_STAGE_PIXEL) {
      shadow.consume().acceptPixelShader();
    }
  }
  for (const auto& entry : state.vertexInputs) {
    if (entry.wire.kind == D9C_COMMAND_CHUNK_VERTEX_INPUT_DECLARATION) {
      // Declaration wins over a co-pending FVF and carries its effective
      // value, so the single durable entry represents both pending writes.
      shadow.consume().acceptVertexDeclaration();
    } else if (entry.wire.kind == D9C_COMMAND_CHUNK_VERTEX_INPUT_FVF) {
      shadow.consume().acceptFvf();
    }
  }
  if (!state.indexBuffers.empty()) shadow.consume().acceptIndexBuffer();
  for (const auto& entry : state.renderTargets) {
    if (entry.wire.slot < 32u) {
      shadow.consume().acceptRenderTarget(entry.wire.slot);
    }
  }
  if (!state.depthStencils.empty()) shadow.consume().acceptDepthStencil();
  if (!state.viewports.empty()) shadow.consume().acceptViewport();
  if (!state.scissors.empty()) shadow.consume().acceptScissor();
  if (!state.materials.empty()) shadow.consume().acceptMaterial();
  for (const auto& entry : state.clipPlanes) {
    if (entry.slot < 32u) {
      shadow.consume().acceptClipPlane(entry.slot);
    }
  }
  for (const auto& entry : state.lights) {
    if (entry.slot < 32u) {
      shadow.consume().acceptLight(entry.slot);
    }
  }
  for (const auto& entry : state.lightEnables) {
    if (entry.slot < 32u) {
      shadow.consume().acceptLightEnable(entry.slot);
    }
  }
  return true;
}

bool buildFullSnapshotState(
    const PeHotStateShadow& shadow, PeConstShadowBlock& constants,
    const PeBindingView& bindings, PeSparseScratch& scratch,
    D9CCommandChunkWireDrawHeader& header, SparseStateInput& out) noexcept {
  if (!buildSparseState(shadow, constants, bindings, PeDrawPayloads{},
                        PeDrawParams{.recordType = D9C_COMMAND_RECORD_APPLY_STATE},
                        true, false, scratch, header, out)) {
    return false;
  }

  const auto setRange = [](const ConstShadow& source,
                           SparseConstantRangeInput& destination,
                           std::size_t elementSize,
                           std::uint32_t maxRegisters) noexcept {
    if (source.values.empty() || source.values.size() % elementSize != 0u) {
      destination = {};
      return source.values.empty();
    }
    destination = SparseConstantRangeInput{
        .startRegister = 0u,
        .registerCount = static_cast<std::uint32_t>(source.values.size() /
                                                     elementSize),
        .registerBytes = std::span<const std::byte>(
            reinterpret_cast<const std::byte*>(source.values.data()),
            source.values.size()),
    };
    return destination.registerCount <= maxRegisters;
  };
  return setRange(constants.vsConstF, out.vsFloatConstants, 16u,
                  D9C_DRAW_PACKET_MAX_CONST_VS_F) &&
         setRange(constants.vsConstI, out.vsIntConstants, 16u,
                  D9C_DRAW_PACKET_MAX_CONST_VS_I) &&
         setRange(constants.vsConstB, out.vsBoolConstants, 4u,
                  D9C_DRAW_PACKET_MAX_CONST_VS_B) &&
         setRange(constants.psConstF, out.psFloatConstants, 16u,
                  D9C_DRAW_PACKET_MAX_CONST_PS_F) &&
         setRange(constants.psConstI, out.psIntConstants, 16u,
                  D9C_DRAW_PACKET_MAX_CONST_PS_I) &&
         setRange(constants.psConstB, out.psBoolConstants, 4u,
                  D9C_DRAW_PACKET_MAX_CONST_PS_B);
}

namespace {

// Fail loudly on an unstamped recordType instead of silently deciding "not
// indexed". D9C_COMMAND_RECORD_* starts at 1, so 0 is never a real record.
// This is not hypothetical: the first wiring of the draw call sites reached
// addChunkContextSections with recordType == 0, because the device forwarder
// stamped it onto a by-value copy of params. The stream/index rebuild then WIPED
// the index section buildSparseState had already emitted for pendingIb, and
// since SetIndices records nothing standalone in chunk mode, every indexed draw
// replayed against a stale index buffer -- GT1 rendered sliver triangles with
// garbled HUD digits while the harness still reported status=pass. The offline
// differential passed byte-equality throughout, because its fixtures stamp
// params themselves and so never reproduce the device's threading of it.
// Refusing the record (the caller turns this into D3DERR_INVALIDCALL) beats
// rendering garbage.
//
// Release-safe rather than DXMT_ASSERT-only: every lane that runs under Wine is
// a release build (b_ndebug=if-release), which is exactly the configuration
// where this manifested. And deliberately no DXMT_ASSERT alongside it: the
// native build is debugoptimized, so an assert here is LIVE and would abort the
// very test that pins this guard.
bool validRecordType(const PeDrawParams& params, const char* where) noexcept {
  if (params.recordType != 0u) {
    return true;
  }
  static bool reported = false;
  if (!reported) {
    reported = true;
    dxmt9::util::logf(dxmt9::util::LogLevel::Error, "dxmt9-pe",
                      "%s: params.recordType is 0. The caller did not stamp it, "
                      "so the index-buffer section would be suppressed and every "
                      "indexed draw would replay against a stale index buffer.",
                      where);
  }
  return false;
}

}  // namespace

bool addChunkContextSections(const PeChunkContext& chunk,
                             const PeHotStateShadow& shadow,
                             const PeBindingView& bindings,
                             const PeDrawParams& params,
                             PeSparseScratch& scratch,
                             SparseStateInput& out) noexcept {
  if (!validRecordType(params, "addChunkContextSections")) {
    return false;
  }
  // Snapshot mode: buildSparseState already emitted all 16 stream sections,
  // null unbinds included, and legacy's add-only mask semantics left an all-ones
  // mask untouched here. The rebuild below is a REPLACEMENT, so running it under
  // snapshot silently drops every bound-but-retained-and-clean slot and every
  // null unbind -- pinned by the differential's "draw under snapshot keeps every
  // stream section" fixture (legacy 2396 bytes / 3 handles against a rebuilt
  // 1916 / 2). The emitted set is already a superset of anything retention could
  // add, so there is nothing to do.
  const bool snapshot = out.fullSnapshot;
  // Streams: dirty, OR bound and not yet retained by this chunk. One ascending
  // pass so the section order is correct by construction.
  std::size_t streamCount = 0;
  for (std::uint32_t slot = 0; !snapshot && slot < D9C_DRAW_PACKET_MAX_STREAMS;
       ++slot) {
    const bool dirty = (shadow.pendingStreamMask() & (1u << slot)) != 0u;
    const bool bound = bindings.streams[slot].buffer.object != nullptr;
    const bool retained = (chunk.retainedStreamMask & (1u << slot)) != 0u;
    if (!dirty && !(bound && !retained)) {
      continue;
    }
    auto& entry = scratch.streams[streamCount++];
    entry = SparseBindingInput<D9CCommandChunkWireStreamBinding>{};
    entry.wire.slot = slot;
    entry.wire.valid = 1u;
    entry.wire.offset = bindings.streams[slot].offset;
    entry.wire.stride = bindings.streams[slot].stride;
    entry.wire.frequency = bindings.streamFrequencies[slot];
    entry.object = bindings.streams[slot].buffer;
  }
  if (!snapshot) {
    out.streams = std::span(scratch.streams).first(streamCount);
  }

  // Index buffer: INDEXED RECORDS ONLY. A non-indexed draw has no index
  // binding at all -- the legacy packet's ibValid field lives on
  // D9CDrawIndexedPrimitivePacket and the call sites ran
  // populateDrawPacketIndexDependency only for indexed draws. Emitting one here
  // for a non-indexed draw adds a section production never produced.
  //
  // Three independent reasons, matching production's two sites. The third
  // clause is the retention leg; without it the chunk can end up replaying a
  // draw against a buffer it never retained.
  // DRAW_INDEXED_PRIMITIVE only -- deliberately NOT the _UP variant. An
  // indexed-UP draw carries its indices inline in the record payload and binds
  // no index buffer, and the shim proves it: appendLegacySparseRecord sets its
  // `indexed` packet pointer only for DRAW_INDEXED_PRIMITIVE, leaving it null
  // for _UP, so its `indexed && indexed->ibValid` gate
  // never fired and no index-buffer section was produced. Including _UP here
  // emits a section production never emitted, plus a retained handle the record
  // does not need. Pinned by the differential's "indexed UP draw ignores a dirty
  // index buffer" fixture, which caught this before the UP call sites were
  // wired: 3 handles / 408 bytes against legacy's 2 / 368.
  const bool indexedDraw =
      params.recordType == D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE;
  const std::uint64_t ibWire =
      d9cWireHandleValue(toWireHandle(bindings.indexBuffer.object));
  const bool ibBound = bindings.indexBuffer.object != nullptr;
  const bool emitIndex =
      indexedDraw &&
      (shadow.pendingIb() || !chunk.indexBufferKnown ||
       chunk.submittedIndexBufferWire != ibWire ||
       (!chunk.indexBufferRetained && ibBound));
  std::size_t indexCount = 0;
  if (emitIndex) {
    auto& entry = scratch.indexBuffers[indexCount++];
    entry = SparseBindingInput<D9CCommandChunkWireIndexBinding>{};
    entry.wire.valid = 1u;
    entry.object = bindings.indexBuffer;
  }
  out.indexBuffers = std::span(scratch.indexBuffers).first(indexCount);
  return true;
}

}  // namespace dxmt9::d3d9::pe
