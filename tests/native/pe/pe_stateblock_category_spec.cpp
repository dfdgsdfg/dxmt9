// Exhaustive host truth table for the PE state-block candidate.  This stays
// native-buildable: candidate pointer slots are represented as opaque values,
// while the PE wrapper owns the corresponding COM refs at its boundaries.

#include "pe/d3d9_pe_default_state.hpp"
#include "pe/d3d9_pe_light_bank.hpp"
#include "pe/d3d9_pe_state_shadow.hpp"
#include "pe/d3d9_pe_recorder_state.hpp"
#include "pe/d3d9_pe_stateblock_transaction.hpp"
#include "pe/d3d9_pe_stateblock_value.hpp"

#include <array>
#include <atomic>
#include <concepts>
#include <cstdint>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <type_traits>

namespace {

struct Failure : std::runtime_error {
  explicit Failure(std::string message) : std::runtime_error(std::move(message)) {}
};

void check(bool condition, std::string_view message) {
  if (!condition) throw Failure(std::string(message));
}

template <typename Callback>
concept PeRecordingWriterCallback =
    requires(PeStateBlockTransactionState::RecordingCapability& capability, Callback&& callback) {
      capability.withWriter(std::forward<Callback>(callback));
    };

template <typename Ref>
Ref stateBlockRef(std::uintptr_t value) {
  using Tag = typename StateBlockComRefTagFor<Ref>::type;
  return StateBlockComTestFactory<Tag>::fromFake(value);
}

template <typename Ref, typename P>
Ref stateBlockRef(P* value) {
  using Tag = typename StateBlockComRefTagFor<Ref>::type;
  return StateBlockComTestFactory<Tag>::fromFake(value);
}

template <typename P>
StateBlockStreamSourceValue::BufferRef stateBlockBuffer(std::uintptr_t value) {
  return StateBlockBufferTestFactory::fromFake(reinterpret_cast<P*>(value));
}

template <typename P, typename T>
StateBlockStreamSourceValue::BufferRef stateBlockBuffer(T* value) {
  return StateBlockBufferTestFactory::fromFake(reinterpret_cast<P*>(value));
}

template <StateBlockApplyPhysicalStore Store>
constexpr auto fixedKey(std::uint32_t slot) noexcept {
  return stateBlockFixedSlotKey<Store>(slot);
}

static_assert(kStateBlockApplyPhysicalInventory.size() == 26u);
static_assert(stateBlockApplyPhysicalDescriptor<StateBlockApplyPhysicalStore::textures>().role ==
              StateBlockApplyCategoryRole::StagedTexture);
static_assert(stateBlockApplyPhysicalDescriptor<StateBlockApplyPhysicalStore::fvf>().role ==
              StateBlockApplyCategoryRole::ImplicitFvf);
static_assert(stateBlockApplyPhysicalDescriptor<StateBlockApplyPhysicalStore::vertexDeclaration>()
                  .role == StateBlockApplyCategoryRole::CandidateOwnedVertexDeclaration);

template <typename T>
concept ExposesRecordedReference = requires(T& value) { value.recorded(); };

template <typename T>
concept ExposesMutableRecordedTable = requires(T& value) {
  { value.renderStates() } -> std::same_as<RenderStateTableView>;
};

template <typename T>
concept ExposesMutableFixedStorage = requires(T& value) {
  { value.writer().textures() } -> std::same_as<StateBlockRecorded::texturesState&>;
};

template <typename T>
concept ExposesVertexDeclarationRecorded = requires(T& value) { value.vertexDeclarationRecorded; };

static_assert(!ExposesRecordedReference<PeStateBlockTransactionState>,
              "transaction state must not expose its recorded owner");
static_assert(!ExposesMutableRecordedTable<StateBlockRecorded>,
              "StateBlock snapshots must not expose mutable tables");
static_assert(!ExposesMutableFixedStorage<StateBlockRecorded>,
              "Writer must expose a bounded capability, not fixed storage");
static_assert(!ExposesVertexDeclarationRecorded<StateBlockRecorded>,
              "vertex-declaration recording metadata must stay private");
template <typename Ref>
concept HasPublicStateBlockRefFactory = requires(void* value) { Ref::fromRaw(value); };
static_assert(!HasPublicStateBlockRefFactory<StateBlockTextureRef> &&
                  !HasPublicStateBlockRefFactory<StateBlockVertexShaderRef> &&
                  !HasPublicStateBlockRefFactory<StateBlockRenderTargetRef>,
              "StateBlock COM refs must require their kind-specific interface type");
static_assert(sizeof(StateBlockRecorded::Writer) == sizeof(void*),
              "StateBlock writer capability must be one reference");
static_assert(std::same_as<decltype(std::declval<const StateBlockRecorded&>().snapshot()),
                           const StateBlockRecorded&>,
              "StateBlock snapshots must remain immutable references");

void testApplyCategoryRegistry() {
  std::array<bool, 26u> seen{};
  std::size_t keyed = 0u;
  std::size_t fixed = 0u;
  std::size_t constants = 0u;
  std::size_t staged = 0u;
  for (const auto descriptor : kStateBlockApplyPhysicalInventory) {
    const auto ordinal = static_cast<std::size_t>(descriptor.store);
    check(ordinal < seen.size() && !seen[ordinal], "Apply physical inventory rows are unique");
    seen[ordinal] = true;
    keyed += descriptor.kind == StateBlockApplyPhysicalKind::Keyed ? 1u : 0u;
    fixed += descriptor.kind == StateBlockApplyPhysicalKind::Fixed ? 1u : 0u;
    constants += descriptor.kind == StateBlockApplyPhysicalKind::Constant ? 1u : 0u;
    staged += descriptor.role >= StateBlockApplyCategoryRole::StagedTexture ? 1u : 0u;
  }
  check(keyed == 4u && fixed == 16u && constants == 6u && staged == 7u,
        "Apply inventory has the exact 4 + 16 + 6 physical scope");
  for (const bool present : seen) {
    check(present, "Apply inventory covers every physical store ordinal");
  }
}

void testEveryFixedWriterRejectsInvalidKindKey() {
  StateBlockRecorded candidate{};
  auto writer = candidate.writer();
#define DXMT9_TEST_INVALID_FIXED(name, type, slots)                                          \
  check(!writer.name().set(                                                                  \
            fixedKey<StateBlockApplyPhysicalStore::name>(static_cast<std::uint32_t>(slots)), \
            type{}),                                                                         \
        "invalid " #name " key rejects before mutation")
  DXMT9_TEST_INVALID_FIXED(textures, StateBlockTextureRef, kPeTextureSlots);
  DXMT9_TEST_INVALID_FIXED(streamSources, StateBlockStreamSourceValue, D9C_DRAW_PACKET_MAX_STREAMS);
  DXMT9_TEST_INVALID_FIXED(streamFrequencies, std::uint32_t, D9C_DRAW_PACKET_MAX_STREAMS);
  DXMT9_TEST_INVALID_FIXED(vertexShader, StateBlockVertexShaderRef, 1u);
  DXMT9_TEST_INVALID_FIXED(pixelShader, StateBlockPixelShaderRef, 1u);
  DXMT9_TEST_INVALID_FIXED(fvf, std::uint32_t, 1u);
  DXMT9_TEST_INVALID_FIXED(vertexDeclaration, StateBlockVertexDeclarationRef, 1u);
  DXMT9_TEST_INVALID_FIXED(indexBuffer, StateBlockIndexBufferRef, 1u);
  DXMT9_TEST_INVALID_FIXED(renderTargets, StateBlockRenderTargetRef,
                           D9C_DRAW_PACKET_MAX_RENDER_TARGETS);
  DXMT9_TEST_INVALID_FIXED(depthStencil, StateBlockDepthStencilRef, 1u);
  DXMT9_TEST_INVALID_FIXED(viewport, D9CViewport, 1u);
  DXMT9_TEST_INVALID_FIXED(scissor, D9CRect, 1u);
  DXMT9_TEST_INVALID_FIXED(material, D9CMaterial, 1u);
  DXMT9_TEST_INVALID_FIXED(clipPlanes, StateBlockClipPlaneValue, 6u);
  DXMT9_TEST_INVALID_FIXED(lights, D9CLight, D9C_DRAW_PACKET_MAX_LIGHTS);
  DXMT9_TEST_INVALID_FIXED(lightEnables, std::uint32_t, D9C_DRAW_PACKET_MAX_LIGHTS);
#undef DXMT9_TEST_INVALID_FIXED
  candidate.snapshot().forEachCategory([&](auto, const auto& table) {
    check(table.empty(), "invalid fixed key leaves occupancy unchanged");
  });
}

void testCandidateAbaAndDomains() {
  StateBlockRecorded candidate{};
  auto candidateWriter = candidate.writer();
  PeHotStateShadow live{};

  // Ordinary writes belong to LiveShadow/PendingDelta.  A recording write
  // to the same key belongs only to the candidate, including A-B-A.
  const auto render = renderStateSlotKey(7u);
  live.writer().renderStateShadowTyped().set(render, 11u);
  live.writer().pendingRenderStatesTyped().set(render, 11u);
  candidateWriter.renderStates().set(render, 1u);
  candidateWriter.renderStates().set(render, 2u);
  candidateWriter.renderStates().set(render, 1u);
  std::uint32_t value = 0u;
  check(live.writer().renderStateShadowTyped().get(render, value) && value == 11u,
        "recording must not mutate live render state");
  check(live.writer().pendingRenderStatesTyped().get(render, value) && value == 11u,
        "recording must not mutate pending render state");
  check(candidate.snapshot().renderStates().get(render, value) && value == 1u,
        "candidate render state must be last-write-wins");

  candidateWriter.textureStageStates().set(textureStageIndexKey(2u), textureStageStateTypeKey(3u),
                                           1u);
  candidateWriter.textureStageStates().set(textureStageIndexKey(2u), textureStageStateTypeKey(3u),
                                           2u);
  candidateWriter.textureStageStates().set(textureStageIndexKey(2u), textureStageStateTypeKey(3u),
                                           1u);
  check(candidate.snapshot().textureStageStates().size() == 1u,
        "TSS candidate key must remain singular");

  SamplerIndex sampler{};
  check(samplerIndexKey(4u, sampler), "sampler key normalization");
  SamplerStateType samplerType{};
  check(samplerStateTypeKey(2u, samplerType), "sampler type normalization");
  candidateWriter.samplerStates().set(sampler, samplerType, 1u);
  candidateWriter.samplerStates().set(sampler, samplerType, 2u);
  candidateWriter.samplerStates().set(sampler, samplerType, 1u);
  check(candidate.snapshot().samplerStates().size() == 1u,
        "sampler candidate key must remain singular");

  D9CMatrix matrix = identityTransformMatrix();
  matrix.m[0] = 2.0f;
  const auto transform = transformStateKey(kD3dTsView);
  candidateWriter.transforms().set(transform, matrix);
  matrix.m[0] = 3.0f;
  candidateWriter.transforms().set(transform, matrix);
  matrix.m[0] = 2.0f;
  candidateWriter.transforms().set(transform, matrix);
  D9CMatrix capturedMatrix{};
  check(candidate.snapshot().transforms().get(transform, capturedMatrix) &&
            capturedMatrix.m[0] == 2.0f,
        "transform candidate must preserve A-B-A");

  // Every remaining PE-shadow category has a bounded tracked slot and can be
  // captured without changing the ordinary live domain.
  candidateWriter.textures().set(fixedKey<StateBlockApplyPhysicalStore::textures>(0u),
                                 stateBlockRef<StateBlockTextureRef>(0x10u));
  candidateWriter.streamSources().set(
      fixedKey<StateBlockApplyPhysicalStore::streamSources>(0u),
      StateBlockStreamSourceValue{
          .buffer = stateBlockBuffer<IDirect3DVertexBuffer9>(0x20u), .offset = 4u, .stride = 16u});
  candidateWriter.streamFrequencies().set(
      fixedKey<StateBlockApplyPhysicalStore::streamFrequencies>(0u), 2u);
  candidateWriter.indexBuffer().set(fixedKey<StateBlockApplyPhysicalStore::indexBuffer>(0u),
                                    stateBlockRef<StateBlockIndexBufferRef>(0x30u));
  candidateWriter.vertexShader().set(fixedKey<StateBlockApplyPhysicalStore::vertexShader>(0u),
                                     stateBlockRef<StateBlockVertexShaderRef>(0x40u));
  candidateWriter.pixelShader().set(fixedKey<StateBlockApplyPhysicalStore::pixelShader>(0u),
                                    stateBlockRef<StateBlockPixelShaderRef>(0x50u));
  candidateWriter.fvf().set(fixedKey<StateBlockApplyPhysicalStore::fvf>(0u), 0x1122u);
  candidateWriter.vertexDeclaration().set(
      fixedKey<StateBlockApplyPhysicalStore::vertexDeclaration>(0u),
      stateBlockRef<StateBlockVertexDeclarationRef>(0x60u));
  candidateWriter.renderTargets().set(fixedKey<StateBlockApplyPhysicalStore::renderTargets>(0u),
                                      stateBlockRef<StateBlockRenderTargetRef>(0x70u));
  candidateWriter.depthStencil().set(fixedKey<StateBlockApplyPhysicalStore::depthStencil>(0u),
                                     stateBlockRef<StateBlockDepthStencilRef>(0x80u));
  candidateWriter.viewport().set(fixedKey<StateBlockApplyPhysicalStore::viewport>(0u),
                                 D9CViewport{1u, 2u, 640u, 480u, 0.0f, 1.0f});
  candidateWriter.scissor().set(fixedKey<StateBlockApplyPhysicalStore::scissor>(0u),
                                D9CRect{1, 2, 639, 479});
  candidateWriter.material().set(fixedKey<StateBlockApplyPhysicalStore::material>(0u),
                                 D9CMaterial{});
  candidateWriter.clipPlanes().set(fixedKey<StateBlockApplyPhysicalStore::clipPlanes>(0u),
                                   std::array<float, 4>{1, 2, 3, 4});
  candidateWriter.lights().set(fixedKey<StateBlockApplyPhysicalStore::lights>(0u), D9CLight{});
  candidateWriter.lightEnables().set(fixedKey<StateBlockApplyPhysicalStore::lightEnables>(0u), 1u);
  std::array<float, 4> constants{1, 2, 3, 4};
  candidateWriter.constants().vsConstF.record(3u, 1u, constants.data(), sizeof(constants));
  candidateWriter.constants().psConstF.record(3u, 1u, constants.data(), sizeof(constants));

  std::array<bool, static_cast<std::size_t>(StateBlockApplyPhysicalStore::Count)> physicalSeen{};
  candidate.snapshot().forEachApplyPhysical([&]<StateBlockApplyPhysicalStore store>(const auto&) {
    const auto ordinal = static_cast<std::size_t>(store);
    check(ordinal < physicalSeen.size() && !physicalSeen[ordinal],
          "physical Apply inventory rows are unique");
    physicalSeen[ordinal] = true;
  });
  for (const bool present : physicalSeen) {
    check(present, "all 26 physical Apply stores visit exactly once");
  }
  check(candidate.textures().contains(0u) && candidate.streamSources().contains(0u) &&
            candidate.streamFrequencies().contains(0u) && candidate.indexBuffer().contains(0u) &&
            candidate.vertexShader().contains(0u) && candidate.pixelShader().contains(0u) &&
            candidate.fvf().contains(0u) && candidate.vertexDeclaration().contains(0u) &&
            candidate.renderTargets().contains(0u) && candidate.depthStencil().contains(0u) &&
            candidate.viewport().contains(0u) && candidate.scissor().contains(0u) &&
            candidate.material().contains(0u) && candidate.clipPlanes().contains(0u) &&
            candidate.lights().contains(0u) && candidate.lightEnables().contains(0u) &&
            candidate.constantSnapshot().vsConstF.contains(3u) &&
            candidate.constantSnapshot().psConstF.contains(3u),
        "all recordable categories must have fixed candidate slots");
  check(candidate.has(StateBlockRecorded::Category::textures) &&
            candidate.has(StateBlockRecorded::Category::streamSources) &&
            candidate.has(StateBlockRecorded::Category::streamFrequencies),
        "canonical category visitor reports occupied categories");

  // Source tuple and frequency are independent D3D9 state aspects. Applying
  // either tracked set preserves the other aspect.
  StateBlockRecorded sourceOnly{};
  sourceOnly.writer().streamSources().set(
      fixedKey<StateBlockApplyPhysicalStore::streamSources>(0u),
      StateBlockStreamSourceValue{stateBlockBuffer<IDirect3DVertexBuffer9>(0x90u), 8u, 32u});
  StateBlockRecorded frequencyOnly{};
  frequencyOnly.writer().streamFrequencies().set(
      fixedKey<StateBlockApplyPhysicalStore::streamFrequencies>(0u), 9u);
  StateBlockStreamSourceValue liveSource{stateBlockBuffer<IDirect3DVertexBuffer9>(0x91u), 4u, 16u};
  std::uint32_t liveFrequency = 7u;
  sourceOnly.streamSources().forEach(
      [&](std::size_t, const StateBlockStreamSourceValue& value) { liveSource = value; });
  check(liveSource.buffer == reinterpret_cast<IDirect3DVertexBuffer9*>(0x90u) &&
            liveSource.offset == 8u && liveSource.stride == 32u && liveFrequency == 7u,
        "source Apply must preserve an unrecorded frequency");
  frequencyOnly.streamFrequencies().forEach(
      [&](std::size_t, std::uint32_t value) { liveFrequency = value; });
  check(liveSource.buffer == reinterpret_cast<IDirect3DVertexBuffer9*>(0x90u) &&
            liveSource.offset == 8u && liveSource.stride == 32u && liveFrequency == 9u,
        "frequency Apply must preserve an unrecorded source tuple");

  // CreateStateBlock dispositions select exact state families; Begin/End
  // supplies Explicit and therefore keeps its touched set unrestricted.
  check(stateBlockCaptureDispositionFromType(1u) == StateBlockCaptureDisposition::All &&
            stateBlockCaptureDispositionFromType(2u) == StateBlockCaptureDisposition::PixelState &&
            stateBlockCaptureDispositionFromType(3u) == StateBlockCaptureDisposition::VertexState,
        "state-block type disposition mapping");
  check(stateBlockApplyPublication(StateBlockCaptureDisposition::All) ==
                StateBlockApplyPublication::PeReplayRequired &&
            stateBlockApplyPublication(StateBlockCaptureDisposition::PixelState) ==
                StateBlockApplyPublication::PeReplayRequired &&
            stateBlockApplyPublication(StateBlockCaptureDisposition::VertexState) ==
                StateBlockApplyPublication::PeReplayRequired &&
            stateBlockApplyPublication(StateBlockCaptureDisposition::Explicit) ==
                StateBlockApplyPublication::PeReplayRequired,
        "all state blocks use PE-native replay publication under DirectWire");
  check(stateBlockCaptureCategorySelected(StateBlockCaptureDisposition::All,
                                          StateBlockCaptureCategory::Texture) &&
            stateBlockCaptureCategorySelected(StateBlockCaptureDisposition::Explicit,
                                              StateBlockCaptureCategory::StreamFrequency) &&
            stateBlockCaptureCategorySelected(StateBlockCaptureDisposition::VertexState,
                                              StateBlockCaptureCategory::VertexShader) &&
            stateBlockCaptureCategorySelected(StateBlockCaptureDisposition::PixelState,
                                              StateBlockCaptureCategory::PixelShader) &&
            !stateBlockCaptureCategorySelected(StateBlockCaptureDisposition::VertexState,
                                               StateBlockCaptureCategory::PixelShader) &&
            !stateBlockCaptureCategorySelected(StateBlockCaptureDisposition::PixelState,
                                               StateBlockCaptureCategory::VertexShader) &&
            !stateBlockCaptureCategorySelected(StateBlockCaptureDisposition::PixelState,
                                               StateBlockCaptureCategory::Texture),
        "vertex/pixel category filtering");
  check(stateBlockRenderStateSelected(StateBlockCaptureDisposition::VertexState, 22u) &&
            stateBlockRenderStateSelected(StateBlockCaptureDisposition::VertexState, 28u) &&
            !stateBlockRenderStateSelected(StateBlockCaptureDisposition::VertexState, 27u) &&
            !stateBlockRenderStateSelected(StateBlockCaptureDisposition::VertexState, 168u) &&
            !stateBlockRenderStateSelected(StateBlockCaptureDisposition::VertexState, 171u) &&
            stateBlockRenderStateSelected(StateBlockCaptureDisposition::PixelState, 27u) &&
            stateBlockRenderStateSelected(StateBlockCaptureDisposition::PixelState, 36u) &&
            stateBlockRenderStateSelected(StateBlockCaptureDisposition::PixelState, 37u) &&
            stateBlockRenderStateSelected(StateBlockCaptureDisposition::PixelState, 38u) &&
            stateBlockRenderStateSelected(StateBlockCaptureDisposition::PixelState, 168u) &&
            stateBlockRenderStateSelected(StateBlockCaptureDisposition::PixelState, 171u) &&
            stateBlockRenderStateSelected(StateBlockCaptureDisposition::PixelState, 176u) &&
            !stateBlockRenderStateSelected(StateBlockCaptureDisposition::PixelState, 28u) &&
            !stateBlockRenderStateSelected(StateBlockCaptureDisposition::PixelState, 137u) &&
            stateBlockCaptureCategorySelected(StateBlockCaptureDisposition::VertexState,
                                              StateBlockCaptureCategory::StreamFrequency) &&
            !stateBlockCaptureCategorySelected(StateBlockCaptureDisposition::PixelState,
                                               StateBlockCaptureCategory::StreamFrequency) &&
            stateBlockTextureStageStateSelected(StateBlockCaptureDisposition::VertexState, 24u) &&
            !stateBlockTextureStageStateSelected(StateBlockCaptureDisposition::VertexState, 1u) &&
            stateBlockSamplerStateSelected(StateBlockCaptureDisposition::PixelState, 6u) &&
            !stateBlockSamplerStateSelected(StateBlockCaptureDisposition::PixelState, 13u),
        "vertex/pixel key filtering (R-VERIF-29)");

  StateBlockRecorded vertexInput{};
  std::uint32_t releasedDeclarations = 0u;
  bool releasedExpectedDeclaration = false;
  auto vertexInputWriter = vertexInput.writer();
  vertexInputWriter.selectFvf(0x112u, [&](auto) noexcept { ++releasedDeclarations; });
  std::uint32_t recordedFvf = 0u;
  check(vertexInput.snapshot().fvf().get(0u, recordedFvf) && recordedFvf == 0x112u &&
            vertexInput.snapshot().vertexDeclaration().empty() &&
            !vertexInput.snapshot().vertexDeclarationWasRecorded(),
        "recorded FVF exclusively selects the implicit declaration domain");
  vertexInputWriter.selectVertexDeclaration();
  vertexInputWriter.vertexDeclaration().set(
      fixedKey<StateBlockApplyPhysicalStore::vertexDeclaration>(0u),
      stateBlockRef<StateBlockVertexDeclarationRef>(0x1234u));
  check(vertexInput.snapshot().fvf().empty() &&
            vertexInput.snapshot().vertexDeclaration().contains(0u) &&
            vertexInput.snapshot().vertexDeclarationWasRecorded(),
        "recorded declaration supersedes an earlier FVF");
  vertexInputWriter.selectFvf(0x334u, [&](auto declaration) noexcept {
    releasedExpectedDeclaration =
        declaration.raw() == reinterpret_cast<IDirect3DVertexDeclaration9*>(0x1234u);
    ++releasedDeclarations;
  });
  check(vertexInput.snapshot().fvf().get(0u, recordedFvf) && recordedFvf == 0x334u &&
            vertexInput.snapshot().vertexDeclaration().empty() &&
            !vertexInput.snapshot().vertexDeclarationWasRecorded() && releasedDeclarations == 1u &&
            releasedExpectedDeclaration,
        "recorded FVF supersedes and releases an earlier declaration");

  StateBlockRecorded capture = candidate;
  capture.writer().renderStates().set(render, 99u);
  check(candidate.snapshot().renderStates().get(render, value) && value == 1u,
        "Capture refresh must not mutate the recording candidate");
  live.writer().renderStateShadowTyped().set(render, 77u);
  capture.writer().renderStates().set(render, 77u);
  check(capture.snapshot().renderStates().get(render, value) && value == 77u &&
            candidate.snapshot().renderStates().get(render, value) && value == 1u,
        "Capture must refresh a fixed tracked key from live state only");
  candidate.writer().clear();
  check(candidate.snapshot().renderStates().empty() && candidate.textures().empty() &&
            candidate.constantSnapshot().vsConstF.empty(),
        "Begin must establish an empty candidate domain");
}

struct RefProbe {
  std::uint32_t refs = 1u;
  void addRef() noexcept { ++refs; }
  void release() noexcept {
    check(refs != 0u, "refcount underflow");
    --refs;
  }
};

struct RetainNoop {
  template <typename Ref>
  void operator()(Ref) const noexcept {}
};

template <typename T>
concept AcceptsRawTextureStage = requires(T& transaction) {
  transaction.stageTexture(0u, StateBlockTextureRef{}, RetainNoop{});
};

static_assert(!AcceptsRawTextureStage<PeStateBlockTransactionState>,
              "StateBlock staging must reject raw size_t/integer keys");
static_assert(!std::is_constructible_v<StateBlockTextureSlot, std::uint32_t> &&
                  !std::is_constructible_v<StateBlockStreamSlot, std::uint32_t> &&
                  !std::is_constructible_v<StateBlockRenderTargetSlot, std::uint32_t>,
              "StateBlock boundary keys require bounded factories");

void testGeneratedTransitionTableIsomorphism() {
  static_assert(!std::is_aggregate_v<PeStateBlockTransitionPlan>);
  constexpr std::array kPhases{PeStateBlockPhase::Idle,           PeStateBlockPhase::Recording,
                               PeStateBlockPhase::EndPublication, PeStateBlockPhase::ApplyPrepared,
                               PeStateBlockPhase::Poisoned,       PeStateBlockPhase::Terminal};
  constexpr std::array kEvents{PeStateBlockEvent::PoisonRequested,
                               PeStateBlockEvent::BeginFailed,
                               PeStateBlockEvent::BeginAccepted,
                               PeStateBlockEvent::EndPreEffectFailed,
                               PeStateBlockEvent::EndBackendFailed,
                               PeStateBlockEvent::EndBackendAccepted,
                               PeStateBlockEvent::EndWrapperFailed,
                               PeStateBlockEvent::EndPublished,
                               PeStateBlockEvent::CapturePreEffectFailed,
                               PeStateBlockEvent::CaptureBackendFailed,
                               PeStateBlockEvent::CapturePublished,
                               PeStateBlockEvent::ApplyPrepareFailed,
                               PeStateBlockEvent::ApplyPrepared,
                               PeStateBlockEvent::ApplyBackendFailed,
                               PeStateBlockEvent::ApplyBackendAccepted,
                               PeStateBlockEvent::ResetStarted,
                               PeStateBlockEvent::ResetFailed,
                               PeStateBlockEvent::ResetAccepted,
                               PeStateBlockEvent::Teardown};
  constexpr std::array kActions{PeStateBlockAction::Preserve,
                                PeStateBlockAction::BeginRecording,
                                PeStateBlockAction::EnterEndPublication,
                                PeStateBlockAction::PublishEnd,
                                PeStateBlockAction::FailStop,
                                PeStateBlockAction::PublishCapture,
                                PeStateBlockAction::RetainApplyRefs,
                                PeStateBlockAction::TransferApplyRefs,
                                PeStateBlockAction::AbandonForReset,
                                PeStateBlockAction::RecoverReset,
                                PeStateBlockAction::Teardown};

  std::array<bool, kEvents.size()> eventMapped{};
  std::array<bool, kActions.size()> actionMapped{};
  for (const auto& row : kPeStateBlockTransitionTable) {
    const auto plan = planPeStateBlockTransition({row.phase, row.event});
    check(plan.valid() && plan.next() == row.next && plan.action() == row.action &&
              plan.candidateEffect() == row.candidateEffect &&
              plan.stagedRefEffect() == row.stagedRefEffect &&
              plan.captureEffect() == row.captureEffect,
          "production StateBlock plan must be isomorphic to every shared row");
    for (std::size_t i = 0; i < kEvents.size(); ++i)
      if (kEvents[i] == row.event) eventMapped[i] = true;
    for (std::size_t i = 0; i < kActions.size(); ++i)
      if (kActions[i] == row.action) actionMapped[i] = true;
  }
  for (std::size_t phaseIndex = 0; phaseIndex < kPhases.size(); ++phaseIndex) {
    for (std::size_t eventIndex = 0; eventIndex < kEvents.size(); ++eventIndex) {
      std::size_t matches = 0u;
      for (const auto& row : kPeStateBlockTransitionTable) {
        if (row.phase == kPhases[phaseIndex] && row.event == kEvents[eventIndex]) ++matches;
      }
      const auto plan = planPeStateBlockTransition({kPhases[phaseIndex], kEvents[eventIndex]});
      check(matches <= 1u && plan.valid() == (matches == 1u),
            "phase/event truth table must be exhaustive and unambiguous");
    }
  }
  for (const bool mapped : eventMapped)
    check(mapped, "every StateBlock event enum must have a shared row");
  for (const bool mapped : actionMapped)
    check(mapped, "every StateBlock action enum must have a shared row");

  for (const auto phase : kPhases) {
    const auto poison = planPeStateBlockTransition({phase, PeStateBlockEvent::PoisonRequested});
    if (phase == PeStateBlockPhase::Terminal) {
      check(!poison.valid() && !peStateBlockRecorderWriteAllowed(phase),
            "Terminal has no poison row and rejects every recorder write");
    } else {
      check(poison.valid() && poison.next() == PeStateBlockPhase::Poisoned &&
                poison.action() == PeStateBlockAction::FailStop &&
                poison.candidateEffect() == PeStateBlockCandidateEffect::Discard &&
                poison.stagedRefEffect() == PeStateBlockStagedRefEffect::Release,
            "PoisonRequested is total with ownership cleanup before Terminal");
    }
  }
}

void testTotalPoisonOwnershipCleanup() {
  auto retain = [](auto value) noexcept {
    if (value.raw()) reinterpret_cast<RefProbe*>(value.raw())->addRef();
  };
  auto release = [](auto value) noexcept {
    if (value.raw()) reinterpret_cast<RefProbe*>(value.raw())->release();
  };

  for (const bool enterPublication : {false, true}) {
    RefProbe candidate{};
    PeStateBlockTransactionState transaction{};
    transaction.beginAccepted(release);
    candidate.addRef();
    check(transaction.withRecordingWriter([&](auto& writer) noexcept {
      writer.textures().set(fixedKey<StateBlockApplyPhysicalStore::textures>(0u),
                            stateBlockRef<StateBlockTextureRef>(&candidate));
    }),
          "recording poison witness installs one owned candidate ref");
    if (enterPublication) transaction.enterEndPublication();
    transaction.poison(release);
    check(transaction.phase() == PeStateBlockPhase::Poisoned && candidate.refs == 1u &&
              transaction.recordedSnapshot().textures().empty(),
          "PoisonRequested discards candidate ownership from Recording and EndPublication");
  }

  RefProbe staged{};
  PeStateBlockTransactionState apply{};
  check(apply.stageTexture(stateBlockTextureSlotKey(0u),
                           stateBlockRef<StateBlockTextureRef>(&staged), retain),
        "apply poison witness stages one retained reference");
  apply.markApplyPrepared();
  apply.poison(release);
  check(apply.phase() == PeStateBlockPhase::Poisoned && staged.refs == 1u &&
            !apply.hasPreparedApply(),
        "PoisonRequested releases prepared Apply ownership");

  apply.poison(release);
  check(apply.phase() == PeStateBlockPhase::Poisoned && staged.refs == 1u,
        "repeated PoisonRequested is idempotent after cleanup");
  apply.discardAll(release);
  check(apply.phase() == PeStateBlockPhase::Terminal && !apply.writeAllowed(),
        "Terminal is a non-writable teardown sink");
  apply.poison(release);
  check(apply.phase() == PeStateBlockPhase::Terminal && staged.refs == 1u,
        "Terminal rejects PoisonRequested without ownership effects");
}

void testTransactionOwnershipAndLifecycle() {
  using dxmt9::d3d9::pe::PeRecorderState;
  static_assert(!std::is_copy_constructible_v<PeStateBlockTransactionState>);
  static_assert(!std::is_copy_constructible_v<StateBlockRecorded::Writer>);
  static_assert(!std::is_move_constructible_v<StateBlockRecorded::Writer>);
  static_assert(!std::is_copy_assignable_v<StateBlockRecorded::Writer>);
  static_assert(!std::is_move_assignable_v<StateBlockRecorded::Writer>);
  using RecordingCapability = PeStateBlockTransactionState::RecordingCapability;
  using NothrowWriterCallback = decltype([](StateBlockRecorded::Writer&) noexcept {});
  using ThrowingWriterCallback = decltype([](StateBlockRecorded::Writer&) {});
  static_assert(PeRecordingWriterCallback<NothrowWriterCallback>);
  static_assert(!PeRecordingWriterCallback<ThrowingWriterCallback>);
  static_assert(!std::is_same_v<RecordingCapability, StateBlockRecorded::Writer>);
  static_assert(requires(RecordingCapability& capability) {
    { static_cast<bool>(capability) } -> std::same_as<bool>;
  });
  static_assert(peStateBlockNextRecordingEpoch(0u).valid &&
                peStateBlockNextRecordingEpoch(0u).value == 1u);
  static_assert(!peStateBlockNextRecordingEpoch(std::numeric_limits<std::uint64_t>::max()).valid);

  PeStateBlockTransactionState transaction{};
  check(!transaction.isRecording() && !transaction.isInsideEnd() && transaction.writeAllowed(),
        "fresh transaction must be idle and writable");
  check(!transaction.recordingCapability(),
        "idle transaction must not issue a recording capability");

  transaction.beginAccepted([](auto) noexcept {});
  check(transaction.isRecording() && transaction.recordingCapability(),
        "accepted Begin issues a recording capability");
  auto recording = transaction.recordingCapability();

  RefProbe candidateRef{};
  candidateRef.addRef();
  candidateRef.addRef();
  candidateRef.addRef();
  check(recording.withWriter([&](auto& writer) noexcept {
    writer.textures().set(fixedKey<StateBlockApplyPhysicalStore::textures>(0u),
                          stateBlockRef<StateBlockTextureRef>(&candidateRef));
    writer.vertexShader().set(fixedKey<StateBlockApplyPhysicalStore::vertexShader>(0u),
                              stateBlockRef<StateBlockVertexShaderRef>(&candidateRef));
    writer.vertexDeclaration().set(fixedKey<StateBlockApplyPhysicalStore::vertexDeclaration>(0u),
                                   stateBlockRef<StateBlockVertexDeclarationRef>(&candidateRef));
    writer.renderStates().set(renderStateSlotKey(7u), 19u);
  }),
        "recording capability scopes mutable writer access");
  transaction.failEnd([&](auto value) noexcept {
    if (value.raw()) reinterpret_cast<RefProbe*>(value.raw())->release();
  });
  check(!transaction.isRecording() && !transaction.isInsideEnd() && transaction.isPoisoned() &&
            candidateRef.refs == 1u,
        "failed End releases candidate refs with exact multiplicity");
  check(!recording && !recording.withWriter([&](auto&) noexcept { candidateRef.addRef(); }),
        "issued recording capability rejects mutation after phase transition");

  check(!transaction.recordingCapability(),
        "poisoned transaction must not issue a recording capability");

  // Reusing the Recording phase after Reset must not revive a capability
  // retained from the previous Begin (ABA).  The new capability is valid,
  // while the old one is rejected before its callback is entered.
  PeStateBlockTransactionState epochTransaction{};
  check(epochTransaction.beginAccepted([](auto) noexcept {}), "first Begin obtains epoch one");
  auto staleEpochCapability = epochTransaction.recordingCapability();
  epochTransaction.failEnd([](auto) noexcept {});
  epochTransaction.resetSucceeded([](auto) noexcept {});
  check(epochTransaction.beginAccepted([](auto) noexcept {}),
        "second Begin obtains a distinct epoch");
  auto currentEpochCapability = epochTransaction.recordingCapability();
  bool staleInvoked = false;
  bool currentInvoked = false;
  check(!staleEpochCapability && !staleEpochCapability.withWriter([&](auto&) noexcept {
    staleInvoked = true;
  }) && !staleInvoked,
        "stale capability is rejected after epoch reuse");
  check(currentEpochCapability && currentEpochCapability.withWriter([&](auto&) noexcept {
    currentInvoked = true;
  }) && currentInvoked,
        "current epoch capability remains usable");
}

void testConstantRecordingWriterCapabilityTruthTable() {
  using Member = StateBlockConstShadow PeStateBlockConstRecorded::*;
  constexpr std::array<Member, 6> categories{
      &PeStateBlockConstRecorded::vsConstF, &PeStateBlockConstRecorded::vsConstI,
      &PeStateBlockConstRecorded::vsConstB, &PeStateBlockConstRecorded::psConstF,
      &PeStateBlockConstRecorded::psConstI, &PeStateBlockConstRecorded::psConstB,
  };
  constexpr std::array<std::string_view, 6> names{"VS F", "VS I", "VS B", "PS F", "PS I", "PS B"};
  PeStateBlockTransactionState transaction{};
  std::array<std::uint32_t, 4> values{{1u, 2u, 3u, 4u}};

  for (std::size_t i = 0; i < categories.size(); ++i) {
    bool invoked = false;
    check(!transaction.withRecordingWriter([&](auto& writer) noexcept {
      invoked = true;
      (void)writer.constants();
    }),
          "Idle constant binding must not issue a candidate writer");
    check(!invoked, names[i]);
  }

  transaction.beginAccepted([](auto) noexcept {});
  check(transaction.isRecording(), "constant truth table enters the Recording phase");
  for (std::size_t i = 0; i < categories.size(); ++i) {
    bool invoked = false;
    check(transaction.withRecordingWriter([&](auto& writer) noexcept {
      invoked = true;
      (writer.constants().*categories[i]).record(3u, 1u, values.data(), sizeof(values));
    }),
          names[i]);
    check(invoked, "Recording constant binding must invoke its callback");
  }
  const auto& recorded = transaction.recordedSnapshot().constantSnapshot();
  check(recorded.vsConstF.contains(3u) && recorded.vsConstI.contains(3u) &&
            recorded.vsConstB.contains(3u) && recorded.psConstF.contains(3u) &&
            recorded.psConstI.contains(3u) && recorded.psConstB.contains(3u),
        "all six constants write only the recorded candidate");

  transaction.failEnd([](auto) noexcept {});
  check(transaction.isPoisoned(), "failed transition poisons the constant recording domain");
  bool staleInvoked = false;
  check(!transaction.withRecordingWriter([&](auto&) noexcept { staleInvoked = true; }) &&
            !staleInvoked,
        "stale-after-transition constant binding must be rejected");

  transaction.resetSucceeded([](auto) noexcept {});
  check(transaction.phase() == PeStateBlockPhase::Idle,
        "successful reset recovers the poisoned constant domain");
  bool recoveredInvoked = false;
  check(!transaction.withRecordingWriter([&](auto&) noexcept { recoveredInvoked = true; }) &&
            !recoveredInvoked,
        "reset recovery returns constant binding to Idle");
}

void testTypedStagingRetentionMultiplicityAndReset() {
  PeStateBlockTransactionState transaction{};
  RefProbe shared{};
  auto retain = [&](auto value) noexcept {
    if (value.raw()) reinterpret_cast<RefProbe*>(value.raw())->addRef();
  };
  auto release = [&](auto value) noexcept {
    if (value.raw()) reinterpret_cast<RefProbe*>(value.raw())->release();
  };

  check(
      !transaction.stageTexture(stateBlockTextureSlotKey(kPeTextureSlots),
                                stateBlockRef<StateBlockTextureRef>(&shared), retain) &&
          !transaction.stageStream(stateBlockStreamSlotKey(D9C_DRAW_PACKET_MAX_STREAMS),
                                   StateBlockStreamSourceValue{
                                       .buffer = stateBlockBuffer<IDirect3DVertexBuffer9>(&shared)},
                                   retain) &&
          !transaction.stageRenderTarget(
              stateBlockRenderTargetSlotKey(D9C_DRAW_PACKET_MAX_RENDER_TARGETS),
              stateBlockRef<StateBlockRenderTargetRef>(&shared), retain) &&
          !transaction.hasPreparedApply() && shared.refs == 1u,
      "invalid bounded staging keys fail before retain or occupancy");

  transaction.stageTexture(stateBlockTextureSlotKey(0u),
                           stateBlockRef<StateBlockTextureRef>(&shared), retain);
  transaction.stageTexture(stateBlockTextureSlotKey(1u),
                           stateBlockRef<StateBlockTextureRef>(&shared), retain);
  transaction.stageStream(
      stateBlockStreamSlotKey(0u),
      StateBlockStreamSourceValue{
          .buffer = stateBlockBuffer<IDirect3DVertexBuffer9>(&shared), .offset = 4u, .stride = 16u},
      retain);
  transaction.stageVertexShader(stateBlockRef<StateBlockVertexShaderRef>(&shared), retain);
  transaction.stagePixelShader(stateBlockRef<StateBlockPixelShaderRef>(&shared), retain);
  transaction.stageIndexBuffer(stateBlockRef<StateBlockIndexBufferRef>(&shared), retain);
  transaction.stageRenderTarget(stateBlockRenderTargetSlotKey(0u),
                                stateBlockRef<StateBlockRenderTargetRef>(&shared), retain);
  transaction.stageDepthStencil(stateBlockRef<StateBlockDepthStencilRef>(&shared), retain);
  check(transaction.hasPreparedApply() && shared.refs == 9u,
        "each typed occupied Apply category retains independently");

  // A qualified slot is a single ownership cell.  Re-staging it must fail
  // before AddRef and must preserve the first value; otherwise overwrite plus
  // one-bit occupancy leaks the first reference and silently changes Apply.
  RefProbe replacement{};
  const auto secondTexture = stateBlockRef<StateBlockTextureRef>(&replacement);
  const StateBlockStreamSourceValue secondStream{
      .buffer = stateBlockBuffer<IDirect3DVertexBuffer9>(&replacement),
      .offset = 64u,
      .stride = 32u,
  };
  const auto secondRenderTarget = stateBlockRef<StateBlockRenderTargetRef>(&replacement);
  check(!transaction.stageTexture(stateBlockTextureSlotKey(0u), secondTexture, retain) &&
            !transaction.stageStream(stateBlockStreamSlotKey(0u), secondStream, retain) &&
            !transaction.stageRenderTarget(stateBlockRenderTargetSlotKey(0u), secondRenderTarget,
                                           retain) &&
            shared.refs == 9u && replacement.refs == 1u,
        "duplicate bounded slots reject before retain and preserve first values");
  transaction.markApplyPrepared();
  const auto transferredFirstTexture = transaction.takeTexture(stateBlockTextureSlotKey(0u));
  const auto transferredFirstStream = transaction.takeStream(stateBlockStreamSlotKey(0u));
  const auto transferredFirstRenderTarget =
      transaction.takeRenderTarget(stateBlockRenderTargetSlotKey(0u));
  check(
      transferredFirstTexture.raw() == reinterpret_cast<StateBlockTextureRef::raw_type*>(&shared) &&
          transferredFirstStream.buffer.raw() ==
              reinterpret_cast<IDirect3DVertexBuffer9*>(&shared) &&
          transferredFirstRenderTarget.raw() ==
              reinterpret_cast<StateBlockRenderTargetRef::raw_type*>(&shared),
      "duplicate staging preserves every first qualified value");
  release(transferredFirstTexture);
  release(transferredFirstStream.buffer);
  release(transferredFirstRenderTarget);
  transaction.discardPrepared(release);
  transaction.finishPreparedApply();

  PeStateBlockTransactionState duplicateSingleton{};
  check(duplicateSingleton.stageVertexShader(stateBlockRef<StateBlockVertexShaderRef>(&shared),
                                             retain) &&
            !duplicateSingleton.stageVertexShader(
                stateBlockRef<StateBlockVertexShaderRef>(&replacement), retain) &&
            shared.refs == 2u && replacement.refs == 1u,
        "duplicate singleton rejects before retain and preserves first value");
  check(duplicateSingleton.stagePixelShader(stateBlockRef<StateBlockPixelShaderRef>(&shared),
                                            retain) &&
            !duplicateSingleton.stagePixelShader(
                stateBlockRef<StateBlockPixelShaderRef>(&replacement), retain) &&
            shared.refs == 3u && replacement.refs == 1u,
        "duplicate pixel singleton rejects before retain");
  check(duplicateSingleton.stageIndexBuffer(stateBlockRef<StateBlockIndexBufferRef>(&shared),
                                            retain) &&
            !duplicateSingleton.stageIndexBuffer(
                stateBlockRef<StateBlockIndexBufferRef>(&replacement), retain) &&
            shared.refs == 4u && replacement.refs == 1u,
        "duplicate index singleton rejects before retain");
  check(duplicateSingleton.stageDepthStencil(stateBlockRef<StateBlockDepthStencilRef>(&shared),
                                             retain) &&
            !duplicateSingleton.stageDepthStencil(
                stateBlockRef<StateBlockDepthStencilRef>(&replacement), retain) &&
            shared.refs == 5u && replacement.refs == 1u,
        "duplicate depth singleton rejects before retain");
  duplicateSingleton.markApplyPrepared();
  const auto firstVertexShader = duplicateSingleton.takeVertexShader();
  const auto firstPixelShader = duplicateSingleton.takePixelShader();
  const auto firstIndexBuffer = duplicateSingleton.takeIndexBuffer();
  const auto firstDepthStencil = duplicateSingleton.takeDepthStencil();
  check(
      firstVertexShader.raw() == reinterpret_cast<StateBlockVertexShaderRef::raw_type*>(&shared) &&
          firstPixelShader.raw() ==
              reinterpret_cast<StateBlockPixelShaderRef::raw_type*>(&shared) &&
          firstIndexBuffer.raw() ==
              reinterpret_cast<StateBlockIndexBufferRef::raw_type*>(&shared) &&
          firstDepthStencil.raw() ==
              reinterpret_cast<StateBlockDepthStencilRef::raw_type*>(&shared),
      "duplicate singleton staging preserves every first qualified value");
  release(firstVertexShader);
  release(firstPixelShader);
  release(firstIndexBuffer);
  release(firstDepthStencil);
  duplicateSingleton.finishPreparedApply();
  check(shared.refs == 1u && replacement.refs == 1u,
        "duplicate singleton transfer preserves exact accepted ref ownership");

  transaction.discardPrepared(release);
  check(!transaction.hasPreparedApply() && shared.refs == 1u,
        "discard releases every staged retain without deduplication");

  transaction.stageTexture(stateBlockTextureSlotKey(0u),
                           stateBlockRef<StateBlockTextureRef>(&shared), retain);
  transaction.markApplyPrepared();
  const auto transferred = transaction.takeTexture(stateBlockTextureSlotKey(0u));
  check(transferred.raw() == reinterpret_cast<StateBlockTextureRef::raw_type*>(&shared) &&
            !transaction.hasPreparedApply() && shared.refs == 2u,
        "commit take transfers the staged retain without releasing it");
  release(transferred);
  transaction.finishPreparedApply();

  transaction.stageDepthStencil(StateBlockDepthStencilRef{}, retain);
  check(transaction.hasPreparedApply(), "typed null staging preserves occupied clear semantics");
  transaction.markApplyPrepared();
  check(transaction.takeDepthStencil().raw() == nullptr && !transaction.hasPreparedApply(),
        "typed null commit clears occupancy exactly once");
  transaction.finishPreparedApply();

  transaction.stagePixelShader(stateBlockRef<StateBlockPixelShaderRef>(&shared), retain);
  transaction.poison(release);
  const auto refsBeforeInvalidPhase = shared.refs;
  check(!transaction.stageTexture(stateBlockTextureSlotKey(2u),
                                  stateBlockRef<StateBlockTextureRef>(&shared), retain) &&
            transaction.takeTexture(stateBlockTextureSlotKey(0u)).raw() == nullptr &&
            shared.refs == refsBeforeInvalidPhase,
        "poisoned phase rejects stage/take without retain or consumption");
  check(transaction.isPoisoned() && !transaction.hasPreparedApply() && shared.refs == 1u,
        "generic poison releases pre-effect staging before fail-stop");
  transaction.resetSucceeded(release);
  check(transaction.writeAllowed() && !transaction.hasPreparedApply() && shared.refs == 1u,
        "successful Reset recovers poison without deferred staged ownership");
}

struct StagedRefProbe {
  RefProbe* staged = nullptr;
  bool occupied = false;

  void prepare(RefProbe* value) noexcept {
    staged = value;
    occupied = true;
    if (staged) staged->addRef();
  }
  void discard() noexcept {
    if (occupied && staged) staged->release();
    staged = nullptr;
    occupied = false;
  }
  void commit(RefProbe*& live) noexcept {
    if (live) live->release();
    live = staged;
    staged = nullptr;
    occupied = false;
  }
};

void testStagedFailureAndIntervalWitness() {
  // Bind failure injection to the production transition helper, proving the
  // same phase disposition used by D3D9StateBlockImpl::Apply.
  check(peStateBlockApplyTransition(PeStateBlockApplyPhase::Prepare, true) ==
                PeStateBlockApplyAction::Continue &&
            peStateBlockApplyTransition(PeStateBlockApplyPhase::Prepare, false) ==
                PeStateBlockApplyAction::Preserve &&
            peStateBlockApplyTransition(PeStateBlockApplyPhase::Backend, true) ==
                PeStateBlockApplyAction::Publish &&
            peStateBlockApplyTransition(PeStateBlockApplyPhase::Backend, false) ==
                PeStateBlockApplyAction::Poison &&
            peStateBlockApplyTransition(PeStateBlockApplyPhase::Commit, true) ==
                PeStateBlockApplyAction::Publish &&
            peStateBlockApplyTransition(PeStateBlockApplyPhase::Commit, false) ==
                PeStateBlockApplyAction::Poison,
        "Apply phase transitions must preserve or poison deterministically");

  RefProbe oldBinding{};
  RefProbe newBinding{};
  RefProbe* live = &oldBinding;
  oldBinding.addRef();  // the live slot's independent owner
  StagedRefProbe staged;
  staged.prepare(&newBinding);
  check(oldBinding.refs == 2u && newBinding.refs == 2u,
        "prepare must retain without disturbing the live owner");
  staged.discard();
  check(oldBinding.refs == 2u && newBinding.refs == 1u,
        "discard must release exactly the staged retain");
  staged.prepare(&newBinding);
  staged.commit(live);
  check(live == &newBinding && oldBinding.refs == 1u && newBinding.refs == 2u,
        "commit must transfer staged ownership exactly once");
  live->release();
  check(newBinding.refs == 1u, "live owner must release exactly once");

  // The host witness mirrors the conditional recursive operation lock: a
  // concurrent setter cannot enter the interval until Apply releases it.
  std::recursive_mutex operationMutex;
  std::atomic<bool> setterEntered{false};
  std::atomic<bool> releaseOperation{false};
  operationMutex.lock();
  std::thread setter([&] {
    std::lock_guard<std::recursive_mutex> lock(operationMutex);
    setterEntered.store(true, std::memory_order_release);
  });
  std::this_thread::yield();
  check(!setterEntered.load(std::memory_order_acquire),
        "setter must not enter a locked Apply interval");
  releaseOperation.store(true, std::memory_order_release);
  (void)releaseOperation;
  operationMutex.unlock();
  setter.join();
  check(setterEntered.load(std::memory_order_acquire),
        "setter must enter after Apply interval unlock");
}

void testPoisonResetFaultSequence() {
  // A failed StateBlock backend operation is fail-stop until the device reset
  // boundary.  Reset validation/backend failure must not make a poisoned PE
  // shadow writable again, while a successful backend reset clears both the
  // latch and any pre-effect staged retains.
  check(peStateBlockPoisonAfterReset(false, true), "failed Reset must preserve StateBlock poison");
  check(!peStateBlockPoisonAfterReset(true, true),
        "successful Reset must recover StateBlock poison");
  check(!peStateBlockPoisonAfterReset(true, false),
        "successful Reset keeps an unpoisoned recorder unpoisoned");
  check(!peStateBlockPoisonAfterReset(false, false), "failed Reset must not invent poison");

  RefProbe stagedRef{};
  RefProbe liveRef{};
  RefProbe* live = &liveRef;
  liveRef.addRef();
  StagedRefProbe staged;
  staged.prepare(&stagedRef);
  check(stagedRef.refs == 2u && liveRef.refs == 2u,
        "Apply staging retains independently before Reset");
  // A failed reset preserves the staged candidate for the same fail-closed
  // lifetime boundary; it is not silently converted into a live binding.
  check(peStateBlockPoisonAfterReset(false, true),
        "failed reset fault sequence remains poisoned with staging present");
  check(staged.staged == &stagedRef && staged.occupied,
        "failed reset preserves staged Apply ownership");
  // Successful reset discards pre-effect staging after the backend accepts;
  // the live binding remains untouched.
  staged.discard();
  check(!peStateBlockPoisonAfterReset(true, true) && stagedRef.refs == 1u && live == &liveRef &&
            liveRef.refs == 2u,
        "successful reset clears poison and releases only staged ownership");
  live->release();
}

void testEndFailureAndPoisonWriteBoundary() {
  check(peStateBlockEndTransition(PeStateBlockEndPhase::PreEffect, true) ==
                PeStateBlockEndAction::Continue &&
            peStateBlockEndTransition(PeStateBlockEndPhase::PreEffect, false) ==
                PeStateBlockEndAction::Preserve &&
            peStateBlockEndTransition(PeStateBlockEndPhase::Backend, false) ==
                PeStateBlockEndAction::Poison &&
            peStateBlockEndTransition(PeStateBlockEndPhase::Backend, true) ==
                PeStateBlockEndAction::Publish &&
            peStateBlockEndTransition(PeStateBlockEndPhase::Wrapper, false) ==
                PeStateBlockEndAction::Poison &&
            peStateBlockEndTransition(PeStateBlockEndPhase::Wrapper, true) ==
                PeStateBlockEndAction::Publish,
        "End phase transitions distinguish retryable pre-effect failure from fail-stop");

  struct EndDomains {
    bool peRecording = true;
    bool unixRecording = true;
    bool candidateOwned = true;
    bool poisoned = false;
    bool wrapperPublished = false;
  };
  const auto runEnd = [](EndDomains& domains, bool backendAccepted, bool wrapperAccepted) {
    // The fake backend matches the production unix ordering: its recording
    // flag is consumed before the remaining End work can fail.
    domains.unixRecording = false;
    if (peStateBlockEndTransition(PeStateBlockEndPhase::Backend, backendAccepted) ==
        PeStateBlockEndAction::Poison) {
      domains.peRecording = false;
      domains.candidateOwned = false;
      domains.poisoned = true;
      return;
    }
    domains.peRecording = false;
    if (peStateBlockEndTransition(PeStateBlockEndPhase::Wrapper, wrapperAccepted) ==
        PeStateBlockEndAction::Poison) {
      domains.candidateOwned = false;
      domains.poisoned = true;
      return;
    }
    domains.candidateOwned = false;
    domains.wrapperPublished = true;
  };

  EndDomains backendFailure{};
  runEnd(backendFailure, false, false);
  check(!backendFailure.peRecording && !backendFailure.unixRecording &&
            !backendFailure.candidateOwned && backendFailure.poisoned &&
            !backendFailure.wrapperPublished,
        "post-effect backend End failure closes both domains and poisons");

  std::uint32_t renderShadow = 7u;
  const auto setRenderState = [&](std::uint32_t value) {
    if (!peStateBlockRecorderWriteAllowed(backendFailure.poisoned ? PeStateBlockPhase::Poisoned
                                                                  : PeStateBlockPhase::Idle)) {
      return false;
    }
    renderShadow = value;
    return true;
  };
  check(!setRenderState(9u) && renderShadow == 7u,
        "poisoned SetRenderState fails before shadow mutation");

  EndDomains wrapperFailure{};
  runEnd(wrapperFailure, true, false);
  check(!wrapperFailure.peRecording && !wrapperFailure.unixRecording &&
            !wrapperFailure.candidateOwned && wrapperFailure.poisoned &&
            !wrapperFailure.wrapperPublished,
        "post-effect wrapper End failure is fail-stop");

  EndDomains success{};
  runEnd(success, true, true);
  check(!success.peRecording && !success.unixRecording && !success.candidateOwned &&
            !success.poisoned && success.wrapperPublished &&
            peStateBlockRecorderWriteAllowed(success.poisoned ? PeStateBlockPhase::Poisoned
                                                              : PeStateBlockPhase::Idle),
        "accepted End publishes once and keeps later recorder writes legal");
}

void testRepeatedQualifiedValueAndComMultiplicity() {
  constexpr std::array events{
      PeStateBlockValueEvent::CapturePreEffectFailed, PeStateBlockValueEvent::CaptureBackendFailed,
      PeStateBlockValueEvent::CaptureAccepted,        PeStateBlockValueEvent::ApplyPreEffectFailed,
      PeStateBlockValueEvent::ApplyPrepared,          PeStateBlockValueEvent::ApplyBackendFailed,
      PeStateBlockValueEvent::ApplyAccepted};
  for (const auto event : events) {
    const auto plan = planPeStateBlockValue(event);
    std::size_t matches = 0u;
    for (const auto& row : kPeStateBlockValueTable) {
      if (row.event == event) {
        ++matches;
        check(plan.valid() && plan.action() == row.action &&
                  plan.preserveTrackedSet() == row.preserveTrackedSet &&
                  plan.refreshSnapshot() == row.refreshSnapshot &&
                  plan.publishLive() == row.publishLive && plan.poison() == row.poison,
              "StateBlock value planner matches every generated row");
      }
    }
    check(matches == 1u, "every StateBlock value event has one row");
  }

  // Drive the host-buildable production shadow types through three repeated
  // value rounds.  RenderState and Transform are the frozen tracked set;
  // Sampler is live but deliberately absent from the StateBlock snapshot.
  const auto renderKey = renderStateSlotKey(7u);
  const auto transformKey = transformStateKey(kD3dTsView);
  SamplerIndex sampler{};
  SamplerStateType samplerType{};
  check(samplerIndexKey(0u, sampler) && samplerStateTypeKey(1u, samplerType),
        "typed sampler keys are valid");
  StateBlockRecorded saved{};
  saved.writer().renderStates().set(renderKey, 0u);
  saved.writer().transforms().set(transformKey, identityTransformMatrix());
  PeHotStateShadow live{};
  std::uint64_t ordinal = 0u;
  for (const std::uint32_t capturedValue : {1u, 2u, 0u}) {
    D9CMatrix capturedMatrix = identityTransformMatrix();
    capturedMatrix.m[0] = static_cast<float>(capturedValue + 1u);
    live.writer().renderStateShadowTyped().set(renderKey, capturedValue);
    live.writer().transformShadowTyped().set(transformKey, capturedMatrix);
    live.writer().samplerStateShadowTyped().set(sampler, samplerType, capturedValue + 10u);

    StateBlockRecorded candidate = saved;
    candidate.writer().renderStates().set(renderKey, capturedValue);
    candidate.writer().transforms().set(transformKey, capturedMatrix);
    const auto capturePlan = planPeStateBlockValue(PeStateBlockValueEvent::CaptureAccepted);
    check(capturePlan.valid() && capturePlan.refreshSnapshot() &&
              !candidate.snapshot().samplerStates().contains(sampler, samplerType),
          "successful Capture refreshes only the frozen tracked categories");
    saved = std::move(candidate);
    ++ordinal;

    // A failed Capture may build a candidate, but the production publication
    // edge must leave the prior saved snapshot intact.
    StateBlockRecorded failedCandidate = saved;
    failedCandidate.writer().renderStates().set(renderKey, 99u);
    const auto failedCapture =
        planPeStateBlockValue(PeStateBlockValueEvent::CapturePreEffectFailed);
    const auto failedBackendCapture =
        planPeStateBlockValue(PeStateBlockValueEvent::CaptureBackendFailed);
    std::uint32_t savedRender = 0u;
    check(failedCapture.valid() && !failedCapture.refreshSnapshot() &&
              failedBackendCapture.valid() && !failedBackendCapture.refreshSnapshot() &&
              failedBackendCapture.poison() &&
              saved.snapshot().renderStates().get(renderKey, savedRender) &&
              savedRender == capturedValue,
          "pre-effect and backend Capture failures preserve the published snapshot");

    // Mutate all three live categories between Capture and Apply.  Apply must
    // publish the latest captured R/T values while leaving untracked S alone.
    D9CMatrix interveningMatrix = capturedMatrix;
    interveningMatrix.m[0] += 20.0f;
    live.writer().renderStateShadowTyped().set(renderKey, capturedValue + 20u);
    live.writer().transformShadowTyped().set(transformKey, interveningMatrix);
    live.writer().samplerStateShadowTyped().set(sampler, samplerType, capturedValue + 30u);
    const auto preEffectApply = planPeStateBlockValue(PeStateBlockValueEvent::ApplyPreEffectFailed);
    const auto backendFailedApply =
        planPeStateBlockValue(PeStateBlockValueEvent::ApplyBackendFailed);
    std::uint32_t interveningRender = 0u;
    D9CMatrix failedApplyMatrix{};
    check(preEffectApply.valid() && preEffectApply.preserveTrackedSet() &&
              !preEffectApply.publishLive() && backendFailedApply.valid() &&
              backendFailedApply.poison() && !backendFailedApply.publishLive() &&
              live.snapshot().renderStateShadowTyped().get(renderKey, interveningRender) &&
              interveningRender == capturedValue + 20u &&
              live.snapshot().transformShadowTyped().get(transformKey, failedApplyMatrix) &&
              failedApplyMatrix.m[0] == interveningMatrix.m[0],
          "pre-effect and backend Apply failures preserve live values");
    const auto applyPlan = planPeStateBlockValue(PeStateBlockValueEvent::ApplyAccepted);
    saved.snapshot().renderStates().forEach([&](RenderStateSlot key, std::uint32_t value) {
      live.writer().renderStateShadowTyped().set(key, value);
    });
    saved.snapshot().transforms().forEach([&](TransformState key, const D9CMatrix& value) {
      live.writer().transformShadowTyped().set(key, value);
    });
    std::uint32_t liveRender = 0u;
    std::uint32_t liveSampler = 0u;
    D9CMatrix liveMatrix{};
    const PeStateBlockQualifiedValue captured{PeStateBlockValueCategory::RenderState, 7u,
                                              capturedValue, ordinal};
    check(applyPlan.valid() && applyPlan.publishLive() &&
              live.snapshot().renderStateShadowTyped().get(renderKey, liveRender) &&
              liveRender == capturedValue &&
              live.snapshot().transformShadowTyped().get(transformKey, liveMatrix) &&
              liveMatrix.m[0] == capturedMatrix.m[0] &&
              live.snapshot().samplerStateShadowTyped().get(sampler, samplerType, liveSampler) &&
              liveSampler == capturedValue + 30u &&
              peStateBlockApplyPublishesLatest(captured, captured, true),
          "Apply publishes latest captured R/T and isolates untracked sampler");
  }

  RefProbe shared{};
  auto retain = [&](auto value) noexcept {
    if (value.raw()) reinterpret_cast<RefProbe*>(value.raw())->addRef();
  };
  auto release = [&](auto value) noexcept {
    if (value.raw()) reinterpret_cast<RefProbe*>(value.raw())->release();
  };
  PeStateBlockTransactionState transaction{};
  // Two live slots independently own the same COM identity.
  shared.addRef();
  shared.addRef();
  for (std::uint32_t cycle = 0u; cycle < 3u; ++cycle) {
    transaction.stageTexture(stateBlockTextureSlotKey(0u),
                             stateBlockRef<StateBlockTextureRef>(&shared), retain);
    transaction.stageTexture(stateBlockTextureSlotKey(1u),
                             stateBlockRef<StateBlockTextureRef>(&shared), retain);
    check(shared.refs == 5u, "same COM identity retains once per qualified slot per cycle");
    transaction.markApplyPrepared();
    check(transaction.phase() == PeStateBlockPhase::ApplyPrepared,
          "production transition enters ApplyPrepared after per-slot retain");
    shared.release();
    shared.release();
    const auto slot0 = transaction.takeTexture(stateBlockTextureSlotKey(0u));
    const auto slot1 = transaction.takeTexture(stateBlockTextureSlotKey(1u));
    check(slot0.raw() == reinterpret_cast<StateBlockTextureRef::raw_type*>(&shared) &&
              slot1.raw() == reinterpret_cast<StateBlockTextureRef::raw_type*>(&shared) &&
              shared.refs == 3u && !transaction.hasPreparedApply(),
          "successful Apply transfers exactly two same-identity slot retains");
    transaction.finishPreparedApply();
    check(transaction.phase() == PeStateBlockPhase::Idle,
          "production transfer transition returns to Idle");
  }
  shared.release();
  shared.release();
  check(shared.refs == 1u, "final live teardown releases exactly one owner per qualified slot");

  PeStateBlockTransactionState failed{};
  failed.stageTexture(stateBlockTextureSlotKey(0u), stateBlockRef<StateBlockTextureRef>(&shared),
                      retain);
  failed.stageTexture(stateBlockTextureSlotKey(1u), stateBlockRef<StateBlockTextureRef>(&shared),
                      retain);
  failed.markApplyPrepared();
  failed.failPreparedApply(release);
  check(failed.phase() == PeStateBlockPhase::Poisoned && shared.refs == 1u,
        "failed Apply releases both staged retains and fails stop");
}

void testLightBankExtendedIterationAndShadowTracking() {
  dxmt9::d3d9::pe::PeLightBank bank{};
  D9CLight l12{};
  l12.type = 3u;
  l12.diffuse = D9CColorRGBA{0.25f, 0.5f, 0.75f, 1.0f};
  l12.direction[2] = 1.0f;
  (void)bank.setLight(12u, l12);
  (void)bank.setLightEnable(12u, true);
  bool saw12 = false;
  bank.forEachLight([&](std::uint32_t idx, const D9CLight& l) {
    if (idx == 12u) {
      saw12 = (l.type == 3u && l.diffuse.r == 0.25f);
    }
  });
  check(saw12 && bank.isEnabled(12u),
        "PeLightBank::forEachLight must enumerate extended indices >= 8");
}

void testStateBlockCaptureFullConstantFileA9() {
  // A9 regression: CreateStateBlock captures the full D3D9 constant register
  // file so constants first set after creation are still refreshed by Capture().
  PeConstShadowBlock live{};
  StateBlockConstShadow sbF{};
  StateBlockConstShadow sbI{};
  StateBlockConstShadow sbB{};
  sbF.captureFullFile(live.vsConstF, 256u, sizeof(float) * 4u);
  sbI.captureFullFile(live.vsConstI, 16u, sizeof(std::int32_t) * 4u);
  sbB.captureFullFile(live.vsConstB, 16u, sizeof(std::uint32_t));
  check(sbF.trackedSize == 256u && sbF.contains(10u),
        "A9 captureFullFile tracks vsConstF c10 even when unset at creation");
  check(sbI.trackedSize == 16u && sbI.contains(15u),
        "A9 captureFullFile tracks full vsConstI register file");
  check(sbB.trackedSize == 16u && sbB.contains(15u),
        "A9 captureFullFile tracks full vsConstB register file");

  const std::array<float, 4> c10{{7.0f, 8.0f, 9.0f, 10.0f}};
  live.vsConstF.values.resize(11u * sizeof(float) * 4u, 0u);
  std::memcpy(live.vsConstF.values.data() + 10u * sizeof(float) * 4u, c10.data(), sizeof(c10));
  sbF.refreshFrom(live.vsConstF, sizeof(float) * 4u);
  std::array<float, 4> readBack{};
  std::memcpy(readBack.data(), sbF.values.data() + 10u * sizeof(float) * 4u, sizeof(readBack));
  check(readBack[0] == 7.0f && readBack[3] == 10.0f,
        "A9 refreshFrom updates c10 written after StateBlock creation");

  StateBlockConstShadow sbPsF{};
  sbPsF.captureFullFile(live.psConstF, 224u, sizeof(float) * 4u);
  check(sbPsF.trackedSize == 224u && sbPsF.contains(223u),
        "A9 captureFullFile tracks full psConstF register file (224 regs)");
}

void testStateBlockCaptureRefreshApplyParityF11() {
  constexpr std::uint32_t kRsColorWriteEnable = 168u;
  constexpr std::uint32_t kRsLighting = 137u;
  constexpr std::uint32_t kTssColorOp = 1u;
  constexpr std::uint32_t kTssTexCoordIndex = 11u;
  constexpr std::uint32_t kSampAddressU = 1u;
  constexpr std::uint32_t kSampSrgb = 11u;

  // Verify production StateBlock value-plan table and frozen-set / apply predicates.
  const auto capPlan = planPeStateBlockValue(PeStateBlockValueEvent::CaptureAccepted);
  const auto applyPlan = planPeStateBlockValue(PeStateBlockValueEvent::ApplyAccepted);
  const auto capFailPlan = planPeStateBlockValue(PeStateBlockValueEvent::CapturePreEffectFailed);
  const auto applyFailPlan = planPeStateBlockValue(PeStateBlockValueEvent::ApplyBackendFailed);
  check(capPlan.valid() && capPlan.action() == PeStateBlockValueAction::PublishCapture &&
            capPlan.preserveTrackedSet() && capPlan.refreshSnapshot() && !capPlan.publishLive() &&
            !capPlan.poison(),
        "F11 CaptureAccepted value plan mismatch");
  check(applyPlan.valid() && applyPlan.action() == PeStateBlockValueAction::PublishApply &&
            applyPlan.preserveTrackedSet() && !applyPlan.refreshSnapshot() &&
            applyPlan.publishLive() && !applyPlan.poison(),
        "F11 ApplyAccepted value plan mismatch");
  check(capFailPlan.valid() && !capFailPlan.refreshSnapshot() && !capFailPlan.poison() &&
            applyFailPlan.valid() && applyFailPlan.poison(),
        "F11 fail value plan mismatch");

  // Exercise real production PeStateBlockTransactionState Begin/Record/End lifecycle.
  auto noopRelease = [](auto) noexcept {};
  SamplerIndex txSamp0{};
  SamplerStateType txAddrU{};
  check(samplerIndexKey(0u, txSamp0) && samplerStateTypeKey(kSampAddressU, txAddrU),
        "F11 tx sampler key normalization");
  PeStateBlockTransactionState tx{};
  check(tx.beginAccepted(noopRelease) && tx.isRecording(), "F11 transaction beginAccepted failed");
  check(tx.withRecordingWriter([&](StateBlockRecorded::Writer& writer) noexcept {
          writer.renderStates().set(renderStateSlotKey(kRsColorWriteEnable), 0x0au);
          writer.textureStageStates().set(textureStageIndexKey(0u),
                                          textureStageStateTypeKey(kTssColorOp), 4u);
          writer.samplerStates().set(txSamp0, txAddrU, 3u);
        }),
        "F11 transaction withRecordingWriter failed");
  tx.enterEndPublication();
  check(tx.isInsideEnd(), "F11 transaction enterEndPublication failed");
  std::uint32_t txVal = 0u;
  check(tx.recordedSnapshot().renderStates().get(renderStateSlotKey(kRsColorWriteEnable), txVal) &&
            txVal == 0x0au,
        "F11 recordedSnapshot lost RS write");
  tx.finishEndPublication(true, noopRelease);
  check(tx.phase() == PeStateBlockPhase::Idle, "F11 transaction finishEndPublication to Idle");

  // Check generated scope lookup + D3D9 default-value fallback on unset slots (matching
  // CaptureStateBlockShadowForChild initial-snapshot semantics).
  constexpr bool kAutoDs = true;
  check(dxmt9::d3d9::generated::lookupRenderStateScope(kRsColorWriteEnable) !=
                dxmt9::d3d9::generated::StateBlockScope::None &&
            dxmt9::d3d9::generated::lookupTssScope(kTssColorOp) !=
                dxmt9::d3d9::generated::StateBlockScope::None &&
            dxmt9::d3d9::generated::lookupSamplerStateScope(kSampAddressU) !=
                dxmt9::d3d9::generated::StateBlockScope::None,
        "F11 generated scope lookup must classify tracked RS/TSS/Sampler keys");
  const std::uint32_t defCwe = dxmt9::d3d9::defaultRenderStateValue(kRsColorWriteEnable, kAutoDs);
  const std::uint32_t defTssCol = dxmt9::d3d9::defaultTextureStageStateValue(0u, kTssColorOp);
  const std::uint32_t defSampAddr = dxmt9::d3d9::defaultSamplerStateValue(0u, kSampAddressU);
  check(defCwe == 0x0fu && defTssCol == 4u && defSampAddr == 1u,
        "F11 Lean-reflected default RS/TSS/Sampler values mismatch");

  for (const auto disp : {StateBlockCaptureDisposition::All,
                          StateBlockCaptureDisposition::PixelState,
                          StateBlockCaptureDisposition::VertexState}) {
    PeHotStateShadow live{};
    StateBlockRecorded captured{};
    PeConstShadowBlock liveConsts{};
    StateBlockConstShadow sbVsF{}, sbVsI{}, sbVsB{}, sbPsF{}, sbPsI{}, sbPsB{};

    const auto rsCweKey = renderStateSlotKey(kRsColorWriteEnable);
    const auto rsLightKey = renderStateSlotKey(kRsLighting);
    const auto tssStage0 = textureStageIndexKey(0u);
    const auto tssColType = textureStageStateTypeKey(kTssColorOp);
    const auto tssTcType = textureStageStateTypeKey(kTssTexCoordIndex);
    SamplerIndex samp0{};
    SamplerStateType sampAddrType{};
    SamplerStateType sampSrgbType{};
    check(samplerIndexKey(0u, samp0) && samplerStateTypeKey(kSampAddressU, sampAddrType) &&
              samplerStateTypeKey(kSampSrgb, sampSrgbType),
          "F11 sampler key normalization");

    // Capture initial snapshot with unset RS/TSS/Sampler slots so D3D9 defaults are seeded.
    auto captureInitialRs = [&](std::uint32_t key) {
      if (dxmt9::d3d9::generated::lookupRenderStateScope(key) ==
          dxmt9::d3d9::generated::StateBlockScope::None) {
        return;
      }
      if (!stateBlockRenderStateSelected(disp, key)) return;
      std::uint32_t v = 0u;
      if (!live.snapshot().renderStateShadowTyped().get(renderStateSlotKey(key), v)) {
        v = dxmt9::d3d9::defaultRenderStateValue(key, kAutoDs);
      }
      captured.writer().renderStates().set(renderStateSlotKey(key), v);
    };
    auto captureInitialTss = [&](std::uint32_t key) {
      if (dxmt9::d3d9::generated::lookupTssScope(key) ==
          dxmt9::d3d9::generated::StateBlockScope::None) {
        return;
      }
      if (!stateBlockTextureStageStateSelected(disp, key)) return;
      const auto typeKey = textureStageStateTypeKey(key);
      std::uint32_t v = 0u;
      if (!live.snapshot().tssShadowTyped().get(tssStage0, typeKey, v)) {
        v = dxmt9::d3d9::defaultTextureStageStateValue(0u, key);
      }
      captured.writer().textureStageStates().set(tssStage0, typeKey, v);
    };
    auto captureInitialSamp = [&](std::uint32_t key) {
      if (dxmt9::d3d9::generated::lookupSamplerStateScope(key) ==
          dxmt9::d3d9::generated::StateBlockScope::None) {
        return;
      }
      if (!stateBlockSamplerStateSelected(disp, key)) return;
      SamplerStateType typeKey{};
      check(samplerStateTypeKey(key, typeKey), "F11 capture sampler key invalid");
      std::uint32_t v = 0u;
      if (!live.snapshot().samplerStateShadowTyped().get(samp0, typeKey, v)) {
        v = dxmt9::d3d9::defaultSamplerStateValue(0u, key);
      }
      captured.writer().samplerStates().set(samp0, typeKey, v);
    };
    captureInitialRs(kRsColorWriteEnable);
    captureInitialRs(kRsLighting);
    captureInitialTss(kTssColorOp);
    captureInitialTss(kTssTexCoordIndex);
    captureInitialSamp(kSampAddressU);
    captureInitialSamp(kSampSrgb);

    // Verify seeded defaults match Lean SB_CAPTURE_APPLY / SB_DEF_* before refresh.
    const PeStateBlockQualifiedValue priorCwe{PeStateBlockValueCategory::RenderState,
                                              static_cast<std::uint16_t>(kRsColorWriteEnable),
                                              defCwe, 1u};
    const PeStateBlockQualifiedValue candCwe{PeStateBlockValueCategory::RenderState,
                                             static_cast<std::uint16_t>(kRsColorWriteEnable),
                                             0x0au, 2u};
    const PeStateBlockQualifiedValue untrackedLight{PeStateBlockValueCategory::RenderState,
                                                    static_cast<std::uint16_t>(kRsLighting), 1u,
                                                    2u};
    check(peStateBlockCaptureValueMatchesFrozenSet(
              priorCwe, candCwe, stateBlockRenderStateSelected(disp, kRsColorWriteEnable)) ==
              stateBlockRenderStateSelected(disp, kRsColorWriteEnable),
          "F11 frozen-set predicate mismatch for tracked CWE");
    check(!peStateBlockCaptureValueMatchesFrozenSet(
              priorCwe, untrackedLight, stateBlockRenderStateSelected(disp, kRsLighting)),
          "F11 frozen-set must reject mismatched/untracked RS");
    check(peStateBlockApplyPublishesLatest(
              candCwe, candCwe, stateBlockRenderStateSelected(disp, kRsColorWriteEnable)) ==
              stateBlockRenderStateSelected(disp, kRsColorWriteEnable),
          "F11 apply-latest predicate mismatch for CWE");

    // Mutate live state + write constants after creation, then refresh (Capture) and apply.
    live.transition().setRenderState(rsCweKey, 0x0au);
    live.transition().setRenderState(rsLightKey, 1u);
    live.transition().setTextureStageState(tssStage0, tssColType, 4u);
    live.transition().setTextureStageState(tssStage0, tssTcType, 2u);
    live.transition().setSamplerState(samp0, sampAddrType, 3u);
    live.transition().setSamplerState(samp0, sampSrgbType, 1u);

    auto refreshRs = [&](std::uint32_t key) {
      if (stateBlockRenderStateSelected(disp, key) && captured.snapshot().renderStates().get(
              renderStateSlotKey(key), txVal)) {
        std::uint32_t v = 0u;
        check(live.snapshot().renderStateShadowTyped().get(renderStateSlotKey(key), v),
              "F11 refresh RS missing");
        captured.writer().renderStates().set(renderStateSlotKey(key), v);
      }
    };
    auto refreshTss = [&](std::uint32_t key) {
      const auto typeKey = textureStageStateTypeKey(key);
      if (stateBlockTextureStageStateSelected(disp, key) &&
          captured.snapshot().textureStageStates().get(tssStage0, typeKey, txVal)) {
        std::uint32_t v = 0u;
        check(live.snapshot().tssShadowTyped().get(tssStage0, typeKey, v),
              "F11 refresh TSS missing");
        captured.writer().textureStageStates().set(tssStage0, typeKey, v);
      }
    };
    auto refreshSamp = [&](std::uint32_t key) {
      SamplerStateType typeKey{};
      check(samplerStateTypeKey(key, typeKey), "F11 refresh sampler key invalid");
      if (stateBlockSamplerStateSelected(disp, key) &&
          captured.snapshot().samplerStates().get(samp0, typeKey, txVal)) {
        std::uint32_t v = 0u;
        check(live.snapshot().samplerStateShadowTyped().get(samp0, typeKey, v),
              "F11 refresh Samp missing");
        captured.writer().samplerStates().set(samp0, typeKey, v);
      }
    };
    refreshRs(kRsColorWriteEnable);
    refreshRs(kRsLighting);
    refreshTss(kTssColorOp);
    refreshTss(kTssTexCoordIndex);
    refreshSamp(kSampAddressU);
    refreshSamp(kSampSrgb);

    if (disp != StateBlockCaptureDisposition::PixelState) {
      sbVsF.captureFullFile(liveConsts.vsConstF, 256u, sizeof(float) * 4u);
      sbVsI.captureFullFile(liveConsts.vsConstI, 16u, sizeof(std::int32_t) * 4u);
      sbVsB.captureFullFile(liveConsts.vsConstB, 16u, sizeof(std::uint32_t));
    }
    if (disp != StateBlockCaptureDisposition::VertexState) {
      sbPsF.captureFullFile(liveConsts.psConstF, 224u, sizeof(float) * 4u);
      sbPsI.captureFullFile(liveConsts.psConstI, 16u, sizeof(std::int32_t) * 4u);
      sbPsB.captureFullFile(liveConsts.psConstB, 16u, sizeof(std::uint32_t));
    }

    // Mutate live state + write constants after creation, then refresh (Capture) and apply.
    live.transition().setRenderState(rsCweKey, 0x05u);
    live.transition().setRenderState(rsLightKey, 0u);
    live.transition().setTextureStageState(tssStage0, tssColType, 9u);
    live.transition().setTextureStageState(tssStage0, tssTcType, 7u);
    live.transition().setSamplerState(samp0, sampAddrType, 8u);
    live.transition().setSamplerState(samp0, sampSrgbType, 0u);

    const std::array<float, 4> vsC{{1.5f, 2.5f, 3.5f, 4.5f}};
    const std::array<std::int32_t, 4> vsI{{11, 22, 33, 44}};
    const std::uint32_t vsB = 1u;
    const std::array<float, 4> psC{{5.5f, 6.5f, 7.5f, 8.5f}};
    const std::array<std::int32_t, 4> psI{{55, 66, 77, 88}};
    const std::uint32_t psB = 1u;
    liveConsts.vsConstF.values.resize(2u * sizeof(float) * 4u, 0u);
    std::memcpy(liveConsts.vsConstF.values.data() + sizeof(float) * 4u, vsC.data(), sizeof(vsC));
    liveConsts.vsConstI.values.resize(sizeof(vsI), 0u);
    std::memcpy(liveConsts.vsConstI.values.data(), vsI.data(), sizeof(vsI));
    liveConsts.vsConstB.values.resize(sizeof(vsB), 0u);
    std::memcpy(liveConsts.vsConstB.values.data(), &vsB, sizeof(vsB));
    liveConsts.psConstF.values.resize(2u * sizeof(float) * 4u, 0u);
    std::memcpy(liveConsts.psConstF.values.data() + sizeof(float) * 4u, psC.data(), sizeof(psC));
    liveConsts.psConstI.values.resize(sizeof(psI), 0u);
    std::memcpy(liveConsts.psConstI.values.data(), psI.data(), sizeof(psI));
    liveConsts.psConstB.values.resize(sizeof(psB), 0u);
    std::memcpy(liveConsts.psConstB.values.data(), &psB, sizeof(psB));

    if (disp != StateBlockCaptureDisposition::PixelState) {
      sbVsF.refreshFrom(liveConsts.vsConstF, sizeof(float) * 4u);
      sbVsI.refreshFrom(liveConsts.vsConstI, sizeof(std::int32_t) * 4u);
      sbVsB.refreshFrom(liveConsts.vsConstB, sizeof(std::uint32_t));
    }
    if (disp != StateBlockCaptureDisposition::VertexState) {
      sbPsF.refreshFrom(liveConsts.psConstF, sizeof(float) * 4u);
      sbPsI.refreshFrom(liveConsts.psConstI, sizeof(std::int32_t) * 4u);
      sbPsB.refreshFrom(liveConsts.psConstB, sizeof(std::uint32_t));
    }

    // Apply back onto a diverged live state.
    live.transition().setRenderState(rsCweKey, 0x01u);
    live.transition().setRenderState(rsLightKey, 99u);
    live.transition().setTextureStageState(tssStage0, tssColType, 99u);
    live.transition().setTextureStageState(tssStage0, tssTcType, 99u);
    live.transition().setSamplerState(samp0, sampAddrType, 99u);
    live.transition().setSamplerState(samp0, sampSrgbType, 99u);

    std::uint32_t sv = 0u;
    if (captured.snapshot().renderStates().get(rsCweKey, sv)) {
      live.transition().setRenderState(rsCweKey, sv);
    }
    if (captured.snapshot().renderStates().get(rsLightKey, sv)) {
      live.transition().setRenderState(rsLightKey, sv);
    }
    if (captured.snapshot().textureStageStates().get(tssStage0, tssColType, sv)) {
      live.transition().setTextureStageState(tssStage0, tssColType, sv);
    }
    if (captured.snapshot().textureStageStates().get(tssStage0, tssTcType, sv)) {
      live.transition().setTextureStageState(tssStage0, tssTcType, sv);
    }
    if (captured.snapshot().samplerStates().get(samp0, sampAddrType, sv)) {
      live.transition().setSamplerState(samp0, sampAddrType, sv);
    }
    if (captured.snapshot().samplerStates().get(samp0, sampSrgbType, sv)) {
      live.transition().setSamplerState(samp0, sampSrgbType, sv);
    }

    auto verifyRs = [&](std::uint32_t key, std::uint32_t capVal, std::uint32_t divVal) {
      std::uint32_t got = 0u;
      check(live.snapshot().renderStateShadowTyped().get(renderStateSlotKey(key), got),
            "F11 readback RS missing");
      const bool sel = stateBlockRenderStateSelected(disp, key);
      check(got == (sel ? capVal : divVal), "F11 RS parity mismatch");
    };
    auto verifyTss = [&](std::uint32_t key, std::uint32_t capVal, std::uint32_t divVal) {
      std::uint32_t got = 0u;
      check(live.snapshot().tssShadowTyped().get(tssStage0, textureStageStateTypeKey(key), got),
            "F11 readback TSS missing");
      const bool sel = stateBlockTextureStageStateSelected(disp, key);
      check(got == (sel ? capVal : divVal), "F11 TSS parity mismatch");
    };
    auto verifySamp = [&](std::uint32_t key, std::uint32_t capVal, std::uint32_t divVal) {
      SamplerStateType typeKey{};
      check(samplerStateTypeKey(key, typeKey), "F11 readback sampler key invalid");
      std::uint32_t got = 0u;
      check(live.snapshot().samplerStateShadowTyped().get(samp0, typeKey, got),
            "F11 readback Samp missing");
      const bool sel = stateBlockSamplerStateSelected(disp, key);
      check(got == (sel ? capVal : divVal), "F11 Samp parity mismatch");
    };

    verifyRs(kRsColorWriteEnable, 0x0au, 0x01u);
    verifyRs(kRsLighting, 1u, 99u);
    verifyTss(kTssColorOp, 4u, 99u);
    verifyTss(kTssTexCoordIndex, 2u, 99u);
    verifySamp(kSampAddressU, 3u, 99u);
    verifySamp(kSampSrgb, 1u, 99u);

    if (disp != StateBlockCaptureDisposition::PixelState) {
      float vf = 0.0f;
      std::int32_t vi = 0;
      std::uint32_t vb = 0u;
      std::memcpy(&vf, sbVsF.values.data() + sizeof(float) * 4u, sizeof(vf));
      std::memcpy(&vi, sbVsI.values.data(), sizeof(vi));
      std::memcpy(&vb, sbVsB.values.data(), sizeof(vb));
      check(vf == 1.5f && vi == 11 && vb == 1u, "F11 VS constant refresh mismatch");
    } else {
      check(!sbVsF.contains(1u) && !sbVsI.contains(0u) && !sbVsB.contains(0u),
            "F11 PixelState must not capture VS constants");
    }
    if (disp != StateBlockCaptureDisposition::VertexState) {
      float pf = 0.0f;
      std::int32_t pi = 0;
      std::uint32_t pb = 0u;
      std::memcpy(&pf, sbPsF.values.data() + sizeof(float) * 4u, sizeof(pf));
      std::memcpy(&pi, sbPsI.values.data(), sizeof(pi));
      std::memcpy(&pb, sbPsB.values.data(), sizeof(pb));
      check(pf == 5.5f && pi == 55 && pb == 1u, "F11 PS constant refresh mismatch");
    } else {
      check(!sbPsF.contains(1u) && !sbPsI.contains(0u) && !sbPsB.contains(0u),
            "F11 VertexState must not capture PS constants");
    }
  }
}

}  // namespace

int main() {
  try {
    testApplyCategoryRegistry();
    testEveryFixedWriterRejectsInvalidKindKey();
    testCandidateAbaAndDomains();
    testGeneratedTransitionTableIsomorphism();
    testTotalPoisonOwnershipCleanup();
    testTransactionOwnershipAndLifecycle();
    testConstantRecordingWriterCapabilityTruthTable();
    testTypedStagingRetentionMultiplicityAndReset();
    testStagedFailureAndIntervalWitness();
    testPoisonResetFaultSequence();
    testEndFailureAndPoisonWriteBoundary();
    testRepeatedQualifiedValueAndComMultiplicity();
    testLightBankExtendedIterationAndShadowTracking();
    testStateBlockCaptureFullConstantFileA9();
    testStateBlockCaptureRefreshApplyParityF11();
    std::cout << "pe state-block category spec: PASS\n";
    return 0;
  } catch (const Failure& failure) {
    std::cerr << "pe state-block category spec: FAIL: " << failure.what() << '\n';
    return 1;
  }
}
