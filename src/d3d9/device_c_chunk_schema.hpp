#pragma once

#include "dxmt9/device_c.h"

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <type_traits>

namespace dxmt9::d3d9 {

static_assert(std::endian::native == std::endian::little,
              "command chunk wire canonical requires a little-endian target");
static_assert(std::is_standard_layout_v<D9CCommandChunkProducerIdentity>);
static_assert(std::is_trivially_copyable_v<D9CCommandChunkProducerIdentity>);
static_assert(sizeof(D9CCommandChunkProducerIdentity) == 32u);
static_assert(std::is_standard_layout_v<D9CCommandChunkSegmentedTransportV1>);
static_assert(std::is_trivially_copyable_v<
              D9CCommandChunkSegmentedTransportV1>);
static_assert(sizeof(D9CCommandChunkSegmentedTransportV1) ==
              D9C_COMMAND_CHUNK_SEGMENTED_TRANSPORT_V1_SIZE);
static_assert(alignof(D9CCommandChunkSegmentedTransportV1) == 8u);
static_assert(offsetof(D9CCommandChunkSegmentedTransportV1, header) == 0u);
static_assert(offsetof(D9CCommandChunkSegmentedTransportV1, records) == 48u);
static_assert(offsetof(D9CCommandChunkSegmentedTransportV1, recordBytes) == 56u);
static_assert(offsetof(D9CCommandChunkSegmentedTransportV1, handles) == 64u);
static_assert(offsetof(D9CCommandChunkSegmentedTransportV1, handleBytes) == 72u);
static_assert(offsetof(D9CCommandChunkSegmentedTransportV1, payload) == 80u);
static_assert(offsetof(D9CCommandChunkSegmentedTransportV1, payloadBytes) == 88u);
static_assert(offsetof(D9CCommandChunkSegmentedTransportV1,
                       renderTapeCaptureToken) == 96u);
static_assert(offsetof(D9CCommandChunkSegmentedTransportV1,
                       renderTapeEventOrdinal) == 104u);
static_assert(offsetof(D9CCommandChunkSegmentedTransportV1,
                       producerIdentity) == 112u);

constexpr bool commandChunkProducerIdentityAbsent(
    const D9CCommandChunkProducerIdentity& identity) noexcept {
  return identity.firstEventOrdinal == 0u &&
      identity.lastEventOrdinal == 0u && identity.firstSourceOrdinal == 0u &&
      identity.lastSourceOrdinal == 0u;
}

constexpr bool commandChunkProducerIdentityValid(
    const D9CCommandChunkProducerIdentity& identity) noexcept {
  return identity.firstEventOrdinal != 0u &&
      identity.lastEventOrdinal >= identity.firstEventOrdinal &&
      identity.firstSourceOrdinal != 0u &&
      identity.lastSourceOrdinal >= identity.firstSourceOrdinal;
}

constexpr bool commandChunkProducerIdentityImportable(
    const D9CCommandChunkProducerIdentity& identity) noexcept {
  return commandChunkProducerIdentityAbsent(identity) ||
      commandChunkProducerIdentityValid(identity);
}

constexpr bool commandChunkProducerIdentityEqual(
    const D9CCommandChunkProducerIdentity& lhs,
    const D9CCommandChunkProducerIdentity& rhs) noexcept {
  return lhs.firstEventOrdinal == rhs.firstEventOrdinal &&
      lhs.lastEventOrdinal == rhs.lastEventOrdinal &&
      lhs.firstSourceOrdinal == rhs.firstSourceOrdinal &&
      lhs.lastSourceOrdinal == rhs.lastSourceOrdinal;
}

enum RecordRuleFlags : std::uint32_t {
  RecordRuleNone = 0u,
  RecordRuleVariableTail = 1u << 0,
  RecordRuleDraw = 1u << 1,
  RecordRuleOrderingBoundary = 1u << 2,
  RecordRuleSynchronousBoundary = 1u << 3,
  RecordRuleSparseState = 1u << 4,
  RecordRuleHandleRefs = 1u << 5,
};

struct RecordRule {
  std::uint32_t type;
  std::uint32_t fixedPayloadSize;
  std::uint32_t payloadAlignment;
  std::uint32_t allowedRecordFlags;
  std::uint32_t ruleFlags;
};

inline constexpr std::array<RecordRule, 22> kRecordRules = {{
    {D9C_COMMAND_RECORD_DRAW_PRIMITIVE,
     sizeof(D9CCommandChunkWireDrawHeader), 4u,
     D9C_COMMAND_CHUNK_RECORD_FLAG_NONE,
     RecordRuleVariableTail | RecordRuleDraw |
         RecordRuleSparseState | RecordRuleHandleRefs},
    {D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE,
     sizeof(D9CCommandChunkWireDrawHeader), 4u,
     D9C_COMMAND_CHUNK_RECORD_FLAG_NONE,
     RecordRuleVariableTail | RecordRuleDraw |
         RecordRuleSparseState | RecordRuleHandleRefs},
    {D9C_COMMAND_RECORD_DRAW_PRIMITIVE_UP,
     sizeof(D9CCommandChunkWireDrawHeader), 4u,
     D9C_COMMAND_CHUNK_RECORD_FLAG_NONE,
     RecordRuleVariableTail | RecordRuleDraw |
         RecordRuleSparseState | RecordRuleHandleRefs},
    {D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE_UP,
     sizeof(D9CCommandChunkWireDrawHeader), 4u,
     D9C_COMMAND_CHUNK_RECORD_FLAG_NONE,
     RecordRuleVariableTail | RecordRuleDraw |
         RecordRuleSparseState | RecordRuleHandleRefs},
    {D9C_COMMAND_RECORD_SET_VS_CONST_F,
     sizeof(D9CCommandChunkWireSetConst), 4u,
     D9C_COMMAND_CHUNK_RECORD_FLAG_NONE, RecordRuleVariableTail},
    {D9C_COMMAND_RECORD_SET_VS_CONST_I,
     sizeof(D9CCommandChunkWireSetConst), 4u,
     D9C_COMMAND_CHUNK_RECORD_FLAG_NONE, RecordRuleVariableTail},
    {D9C_COMMAND_RECORD_SET_VS_CONST_B,
     sizeof(D9CCommandChunkWireSetConst), 4u,
     D9C_COMMAND_CHUNK_RECORD_FLAG_NONE, RecordRuleVariableTail},
    {D9C_COMMAND_RECORD_SET_PS_CONST_F,
     sizeof(D9CCommandChunkWireSetConst), 4u,
     D9C_COMMAND_CHUNK_RECORD_FLAG_NONE, RecordRuleVariableTail},
    {D9C_COMMAND_RECORD_SET_PS_CONST_I,
     sizeof(D9CCommandChunkWireSetConst), 4u,
     D9C_COMMAND_CHUNK_RECORD_FLAG_NONE, RecordRuleVariableTail},
    {D9C_COMMAND_RECORD_SET_PS_CONST_B,
     sizeof(D9CCommandChunkWireSetConst), 4u,
     D9C_COMMAND_CHUNK_RECORD_FLAG_NONE, RecordRuleVariableTail},
    {D9C_COMMAND_RECORD_CLEAR, sizeof(D9CCommandChunkWireClear), 4u,
     D9C_COMMAND_CHUNK_RECORD_FLAG_NONE,
     RecordRuleVariableTail | RecordRuleOrderingBoundary},
    {D9C_COMMAND_RECORD_PRESENT, sizeof(D9CCommandChunkWirePresent), 8u,
     D9C_COMMAND_CHUNK_RECORD_FLAG_NONE,
     RecordRuleOrderingBoundary | RecordRuleHandleRefs},
    {D9C_COMMAND_RECORD_STRETCH_RECT,
     sizeof(D9CCommandChunkWireStretchRect), 4u,
     D9C_COMMAND_CHUNK_RECORD_FLAG_NONE,
     RecordRuleOrderingBoundary | RecordRuleHandleRefs},
    {D9C_COMMAND_RECORD_COLOR_FILL,
     sizeof(D9CCommandChunkWireColorFill), 4u,
     D9C_COMMAND_CHUNK_RECORD_FLAG_NONE,
     RecordRuleOrderingBoundary | RecordRuleHandleRefs},
    {D9C_COMMAND_RECORD_UPDATE_TEXTURE,
     sizeof(D9CCommandChunkWireUpdateTexture), 4u,
     D9C_COMMAND_CHUNK_RECORD_FLAG_NONE,
     RecordRuleOrderingBoundary | RecordRuleHandleRefs},
    {D9C_COMMAND_RECORD_UPDATE_SURFACE,
     sizeof(D9CCommandChunkWireUpdateSurface), 4u,
     D9C_COMMAND_CHUNK_RECORD_FLAG_NONE,
     RecordRuleOrderingBoundary | RecordRuleHandleRefs},
    {D9C_COMMAND_RECORD_QUERY_ISSUE,
     sizeof(D9CCommandChunkWireQueryIssue), 4u,
     D9C_COMMAND_CHUNK_RECORD_FLAG_NONE,
     RecordRuleOrderingBoundary | RecordRuleHandleRefs},
    {D9C_COMMAND_RECORD_READBACK, sizeof(D9CCommandChunkWireReadback), 4u,
     D9C_COMMAND_CHUNK_RECORD_FLAG_NONE,
     RecordRuleOrderingBoundary | RecordRuleSynchronousBoundary |
         RecordRuleHandleRefs},
    {D9C_COMMAND_RECORD_APPLY_STATE,
     sizeof(D9CCommandChunkWireDrawHeader), 4u,
     D9C_COMMAND_CHUNK_RECORD_FLAG_NONE,
     RecordRuleVariableTail | RecordRuleSparseState |
         RecordRuleHandleRefs},
    {D9C_COMMAND_RECORD_RESZ_DEPTH_RESOLVE,
     sizeof(D9CCommandChunkWireReszDepthResolve), 4u,
     D9C_COMMAND_CHUNK_RECORD_FLAG_NONE,
     RecordRuleOrderingBoundary | RecordRuleHandleRefs},
    {D9C_COMMAND_RECORD_GENERATE_MIPMAPS,
     sizeof(D9CCommandChunkWireGenerateMipmaps), 4u,
     D9C_COMMAND_CHUNK_RECORD_FLAG_NONE,
     RecordRuleOrderingBoundary | RecordRuleHandleRefs},
    {D9C_COMMAND_RECORD_COMMIT_SHARED_UPLOAD_RANGES,
     sizeof(D9CCommandRecordCommitSharedUploadRanges) +
         sizeof(D9CBufferRangeUpload),
     4u, D9C_COMMAND_CHUNK_RECORD_FLAG_NONE, RecordRuleVariableTail},
}};

enum SectionRuleFlags : std::uint32_t {
  SectionRuleNone = 0u,
  SectionRuleSingle = 1u << 0,
  SectionRuleHandleRefs = 1u << 1,
  SectionRuleConstantRange = 1u << 2,
  SectionRuleRawBytes = 1u << 3,
  SectionRuleFullSnapshotSlots = 1u << 4,
};

inline constexpr std::uint32_t kNoHandleKind =
    std::numeric_limits<std::uint32_t>::max();

struct SectionRule {
  std::uint16_t kind;
  std::uint16_t elementSize;
  std::uint32_t payloadAlignment;
  std::uint32_t maxCount;
  std::uint32_t ruleFlags;
  std::uint32_t handleKind;
};

struct RecordHandleFieldRule {
  std::uint32_t recordType;
  std::uint32_t payloadOffset;
  std::uint32_t handleKind;
  bool nullable;
};

inline constexpr std::array<RecordHandleFieldRule, 14>
    kRecordHandleFieldRules = {{
        {D9C_COMMAND_RECORD_PRESENT,
         offsetof(D9CCommandChunkWirePresent, sourceHandleIndex),
         D9C_CHUNK_HANDLE_KIND_SURFACE, false},
        {D9C_COMMAND_RECORD_STRETCH_RECT,
         offsetof(D9CCommandChunkWireStretchRect, srcHandleIndex),
         D9C_CHUNK_HANDLE_KIND_SURFACE, false},
        {D9C_COMMAND_RECORD_STRETCH_RECT,
         offsetof(D9CCommandChunkWireStretchRect, dstHandleIndex),
         D9C_CHUNK_HANDLE_KIND_SURFACE, false},
        {D9C_COMMAND_RECORD_COLOR_FILL,
         offsetof(D9CCommandChunkWireColorFill, surfaceHandleIndex),
         D9C_CHUNK_HANDLE_KIND_SURFACE, false},
        {D9C_COMMAND_RECORD_UPDATE_TEXTURE,
         offsetof(D9CCommandChunkWireUpdateTexture, srcHandleIndex),
         D9C_CHUNK_HANDLE_KIND_TEXTURE, false},
        {D9C_COMMAND_RECORD_UPDATE_TEXTURE,
         offsetof(D9CCommandChunkWireUpdateTexture, dstHandleIndex),
         D9C_CHUNK_HANDLE_KIND_TEXTURE, false},
        {D9C_COMMAND_RECORD_UPDATE_SURFACE,
         offsetof(D9CCommandChunkWireUpdateSurface, srcHandleIndex),
         D9C_CHUNK_HANDLE_KIND_SURFACE, false},
        {D9C_COMMAND_RECORD_UPDATE_SURFACE,
         offsetof(D9CCommandChunkWireUpdateSurface, dstHandleIndex),
         D9C_CHUNK_HANDLE_KIND_SURFACE, false},
        {D9C_COMMAND_RECORD_QUERY_ISSUE,
         offsetof(D9CCommandChunkWireQueryIssue, queryHandleIndex),
         D9C_CHUNK_HANDLE_KIND_QUERY, false},
        {D9C_COMMAND_RECORD_READBACK,
         offsetof(D9CCommandChunkWireReadback, srcHandleIndex),
         D9C_CHUNK_HANDLE_KIND_SURFACE, false},
        {D9C_COMMAND_RECORD_READBACK,
         offsetof(D9CCommandChunkWireReadback, dstHandleIndex),
         D9C_CHUNK_HANDLE_KIND_SURFACE, false},
        {D9C_COMMAND_RECORD_RESZ_DEPTH_RESOLVE,
         offsetof(D9CCommandChunkWireReszDepthResolve,
                  msaaDepthHandleIndex),
         D9C_CHUNK_HANDLE_KIND_SURFACE, false},
        {D9C_COMMAND_RECORD_RESZ_DEPTH_RESOLVE,
         offsetof(D9CCommandChunkWireReszDepthResolve,
                  intzDestHandleIndex),
         D9C_CHUNK_HANDLE_KIND_TEXTURE, false},
        {D9C_COMMAND_RECORD_GENERATE_MIPMAPS,
         offsetof(D9CCommandChunkWireGenerateMipmaps, textureHandleIndex),
         D9C_CHUNK_HANDLE_KIND_TEXTURE, false},
    }};

struct SectionHandleFieldRule {
  std::uint16_t sectionKind;
  std::uint16_t payloadOffset;
  std::uint32_t handleKind;
  bool nullable;
};

inline constexpr std::array<SectionHandleFieldRule, 7>
    kSectionHandleFieldRules = {{
        {D9C_COMMAND_CHUNK_SECTION_TEXTURE,
         offsetof(D9CCommandChunkWireTextureBinding, handleIndex),
         D9C_CHUNK_HANDLE_KIND_TEXTURE, true},
        {D9C_COMMAND_CHUNK_SECTION_STREAM,
         offsetof(D9CCommandChunkWireStreamBinding, handleIndex),
         D9C_CHUNK_HANDLE_KIND_BUFFER, true},
        {D9C_COMMAND_CHUNK_SECTION_SHADER,
         offsetof(D9CCommandChunkWireShaderBinding, handleIndex),
         D9C_CHUNK_HANDLE_KIND_SHADER, true},
        {D9C_COMMAND_CHUNK_SECTION_VERTEX_INPUT,
         offsetof(D9CCommandChunkWireVertexInput, handleIndex),
         D9C_CHUNK_HANDLE_KIND_VERTEX_DECL, true},
        {D9C_COMMAND_CHUNK_SECTION_INDEX_BUFFER,
         offsetof(D9CCommandChunkWireIndexBinding, handleIndex),
         D9C_CHUNK_HANDLE_KIND_BUFFER, true},
        {D9C_COMMAND_CHUNK_SECTION_RENDER_TARGET,
         offsetof(D9CCommandChunkWireRenderTargetBinding, handleIndex),
         D9C_CHUNK_HANDLE_KIND_SURFACE, true},
        {D9C_COMMAND_CHUNK_SECTION_DEPTH_STENCIL,
         offsetof(D9CCommandChunkWireDepthStencilBinding, handleIndex),
         D9C_CHUNK_HANDLE_KIND_SURFACE, true},
    }};

inline constexpr std::array<SectionRule,
                            D9C_COMMAND_CHUNK_SECTION_COUNT>
    kSectionRules = {{
        {D9C_COMMAND_CHUNK_SECTION_RENDER_STATE,
         sizeof(D9CCommandChunkWireRenderState), 4u,
         D9C_DRAW_PACKET_MAX_RENDER_STATES, SectionRuleNone,
         kNoHandleKind},
        {D9C_COMMAND_CHUNK_SECTION_TEXTURE,
         sizeof(D9CCommandChunkWireTextureBinding), 4u,
         D9C_DRAW_PACKET_MAX_TEXTURES,
         SectionRuleHandleRefs | SectionRuleFullSnapshotSlots,
         D9C_CHUNK_HANDLE_KIND_TEXTURE},
        {D9C_COMMAND_CHUNK_SECTION_STREAM,
         sizeof(D9CCommandChunkWireStreamBinding), 4u,
         D9C_DRAW_PACKET_MAX_STREAMS,
         SectionRuleHandleRefs | SectionRuleFullSnapshotSlots,
         D9C_CHUNK_HANDLE_KIND_BUFFER},
        {D9C_COMMAND_CHUNK_SECTION_SHADER,
         sizeof(D9CCommandChunkWireShaderBinding), 4u, 2u,
         SectionRuleHandleRefs, D9C_CHUNK_HANDLE_KIND_SHADER},
        {D9C_COMMAND_CHUNK_SECTION_VERTEX_INPUT,
         sizeof(D9CCommandChunkWireVertexInput), 4u, 1u,
         SectionRuleSingle | SectionRuleHandleRefs,
         D9C_CHUNK_HANDLE_KIND_VERTEX_DECL},
        {D9C_COMMAND_CHUNK_SECTION_INDEX_BUFFER,
         sizeof(D9CCommandChunkWireIndexBinding), 4u, 1u,
         SectionRuleSingle | SectionRuleHandleRefs,
         D9C_CHUNK_HANDLE_KIND_BUFFER},
        {D9C_COMMAND_CHUNK_SECTION_RENDER_TARGET,
         sizeof(D9CCommandChunkWireRenderTargetBinding), 4u,
         D9C_DRAW_PACKET_MAX_RENDER_TARGETS, SectionRuleHandleRefs,
         D9C_CHUNK_HANDLE_KIND_SURFACE},
        {D9C_COMMAND_CHUNK_SECTION_DEPTH_STENCIL,
         sizeof(D9CCommandChunkWireDepthStencilBinding), 4u, 1u,
         SectionRuleSingle | SectionRuleHandleRefs,
         D9C_CHUNK_HANDLE_KIND_SURFACE},
        {D9C_COMMAND_CHUNK_SECTION_VIEWPORT, sizeof(D9CViewport), 4u, 1u,
         SectionRuleSingle, kNoHandleKind},
        {D9C_COMMAND_CHUNK_SECTION_SCISSOR, sizeof(D9CRect), 4u, 1u,
         SectionRuleSingle, kNoHandleKind},
        {D9C_COMMAND_CHUNK_SECTION_MATERIAL, sizeof(D9CMaterial), 4u, 1u,
         SectionRuleSingle, kNoHandleKind},
        {D9C_COMMAND_CHUNK_SECTION_CLIP_PLANE,
         sizeof(D9CCommandChunkWireClipPlane), 4u, 6u, SectionRuleNone,
         kNoHandleKind},
        {D9C_COMMAND_CHUNK_SECTION_TEXTURE_STAGE_STATE,
         sizeof(D9CDrawPacketTextureStageState), 4u, D9C_DRAW_PACKET_MAX_TSS,
         SectionRuleNone, kNoHandleKind},
        {D9C_COMMAND_CHUNK_SECTION_SAMPLER_STATE,
         sizeof(D9CDrawPacketSamplerState), 4u, D9C_DRAW_PACKET_MAX_SAMPLER,
         SectionRuleNone, kNoHandleKind},
        {D9C_COMMAND_CHUNK_SECTION_TRANSFORM,
         sizeof(D9CDrawPacketTransform), 4u, D9C_DRAW_PACKET_MAX_TRANSFORMS,
         SectionRuleNone, kNoHandleKind},
        {D9C_COMMAND_CHUNK_SECTION_LIGHT,
         sizeof(D9CCommandChunkWireLight), 4u, D9C_DRAW_PACKET_MAX_LIGHTS,
         SectionRuleNone, kNoHandleKind},
        {D9C_COMMAND_CHUNK_SECTION_LIGHT_ENABLE,
         sizeof(D9CCommandChunkWireLightEnable), 4u,
         D9C_DRAW_PACKET_MAX_LIGHTS, SectionRuleNone, kNoHandleKind},
        {D9C_COMMAND_CHUNK_SECTION_VS_CONST_F, 16u, 4u,
         D9C_DRAW_PACKET_MAX_CONST_VS_F, SectionRuleConstantRange,
         kNoHandleKind},
        {D9C_COMMAND_CHUNK_SECTION_VS_CONST_I, 16u, 4u,
         D9C_DRAW_PACKET_MAX_CONST_VS_I, SectionRuleConstantRange,
         kNoHandleKind},
        {D9C_COMMAND_CHUNK_SECTION_VS_CONST_B, 4u, 4u,
         D9C_DRAW_PACKET_MAX_CONST_VS_B, SectionRuleConstantRange,
         kNoHandleKind},
        {D9C_COMMAND_CHUNK_SECTION_PS_CONST_F, 16u, 4u,
         D9C_DRAW_PACKET_MAX_CONST_PS_F, SectionRuleConstantRange,
         kNoHandleKind},
        {D9C_COMMAND_CHUNK_SECTION_PS_CONST_I, 16u, 4u,
         D9C_DRAW_PACKET_MAX_CONST_PS_I, SectionRuleConstantRange,
         kNoHandleKind},
        {D9C_COMMAND_CHUNK_SECTION_PS_CONST_B, 4u, 4u,
         D9C_DRAW_PACKET_MAX_CONST_PS_B, SectionRuleConstantRange,
         kNoHandleKind},
        {D9C_COMMAND_CHUNK_SECTION_UP_INDEX_DATA, 1u, 4u,
         std::numeric_limits<std::uint32_t>::max(), SectionRuleRawBytes,
         kNoHandleKind},
        {D9C_COMMAND_CHUNK_SECTION_UP_VERTEX_DATA, 1u, 4u,
         std::numeric_limits<std::uint32_t>::max(), SectionRuleRawBytes,
         kNoHandleKind},
    }};

// Closed exhaustive replay topology over the live record alphabet.
//
// `kRecordRules` is the single structural authority for the 21 live record
// kinds; this table is its semantic twin and must stay row-aligned with it.
// Before it existed, four independent hand-written switches
// (`classifyDirectChunkSlotRange`, `makeDirectSlotCapacity`,
// `addDirectRecordCapacity`, `classifyDirectChunkSlotReplay`) each carried a
// private opinion about the same alphabet and had already drifted on six
// kinds. Widening the direct/island alphabet is now a one-row edit with a
// compile-time conservation check instead of four coordinated edits.
enum class RecordReplayTopology : std::uint8_t {
  // A: island-eligible GPU-producing draw. `primitivePredicate` still
  // excludes TriangleFan at plan time; the wire kind alone is not sufficient.
  DirectDraw = 0,
  // B: island-resident record that mutates replay state and emits no
  // final-Slot command header.
  DirectStateOnly,
  // C: coordinator command with a typed final-Slot vector, an assembler
  // direct-branch appender, and an encode case. It terminates a draw island
  // and keeps its exact serial position.
  CoordinatorCommand,
  // E: ordered control that must release the CPU-ready session before it
  // dispatches. Never enters a direct transaction.
  OrderedControl,
  // UP draws: structurally valid, replayed by the compatibility sink, never
  // island-eligible (the sink bypasses the direct appender entirely).
  CompatibilityDraw,
  Count,
};

struct RecordTopologyRule {
  std::uint32_t type;
  RecordReplayTopology topology;
  // Draw records additionally require a runtime primitive-type check
  // (non-TriangleFan) before island admission.
  bool primitivePredicate;
  // True when the kind materializes a final-Slot command header. Mirrors
  // `recordProducesArenaCommand`.
  bool producesSlotCommand;
  // True when a direct island may contain this kind with no separator.
  bool islandResident;
};

inline constexpr std::array<RecordTopologyRule, 22> kRecordTopology = {{
    {D9C_COMMAND_RECORD_DRAW_PRIMITIVE,
     RecordReplayTopology::DirectDraw, true, true, true},
    {D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE,
     RecordReplayTopology::DirectDraw, true, true, true},
    {D9C_COMMAND_RECORD_DRAW_PRIMITIVE_UP,
     RecordReplayTopology::CompatibilityDraw, true, true, false},
    {D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE_UP,
     RecordReplayTopology::CompatibilityDraw, true, true, false},
    {D9C_COMMAND_RECORD_SET_VS_CONST_F,
     RecordReplayTopology::DirectStateOnly, false, false, true},
    {D9C_COMMAND_RECORD_SET_VS_CONST_I,
     RecordReplayTopology::DirectStateOnly, false, false, true},
    {D9C_COMMAND_RECORD_SET_VS_CONST_B,
     RecordReplayTopology::DirectStateOnly, false, false, true},
    {D9C_COMMAND_RECORD_SET_PS_CONST_F,
     RecordReplayTopology::DirectStateOnly, false, false, true},
    {D9C_COMMAND_RECORD_SET_PS_CONST_I,
     RecordReplayTopology::DirectStateOnly, false, false, true},
    {D9C_COMMAND_RECORD_SET_PS_CONST_B,
     RecordReplayTopology::DirectStateOnly, false, false, true},
    {D9C_COMMAND_RECORD_CLEAR,
     RecordReplayTopology::CoordinatorCommand, false, true, false},
    {D9C_COMMAND_RECORD_PRESENT,
     RecordReplayTopology::CoordinatorCommand, false, true, false},
    {D9C_COMMAND_RECORD_STRETCH_RECT,
     RecordReplayTopology::CoordinatorCommand, false, true, false},
    {D9C_COMMAND_RECORD_COLOR_FILL,
     RecordReplayTopology::CoordinatorCommand, false, true, false},
    {D9C_COMMAND_RECORD_UPDATE_TEXTURE,
     RecordReplayTopology::OrderedControl, false, false, false},
    {D9C_COMMAND_RECORD_UPDATE_SURFACE,
     RecordReplayTopology::CoordinatorCommand, false, true, false},
    {D9C_COMMAND_RECORD_QUERY_ISSUE,
     RecordReplayTopology::OrderedControl, false, false, false},
    {D9C_COMMAND_RECORD_READBACK,
     RecordReplayTopology::OrderedControl, false, false, false},
    {D9C_COMMAND_RECORD_APPLY_STATE,
     RecordReplayTopology::DirectStateOnly, false, false, true},
    {D9C_COMMAND_RECORD_RESZ_DEPTH_RESOLVE,
     RecordReplayTopology::CoordinatorCommand, false, true, false},
    {D9C_COMMAND_RECORD_GENERATE_MIPMAPS,
     RecordReplayTopology::CoordinatorCommand, false, true, false},
    {D9C_COMMAND_RECORD_COMMIT_SHARED_UPLOAD_RANGES,
     RecordReplayTopology::DirectStateOnly, false, false, true},
}};

static_assert(kRecordTopology.size() == kRecordRules.size(),
              "replay topology must stay row-aligned with kRecordRules");

// Conservation between the structural and semantic tables. Each of these has
// exactly one production consumer today; keeping them compile-time means a
// future row edit cannot silently disagree with the wire rules.
static_assert([] {
  for (std::size_t i = 0; i < kRecordTopology.size(); ++i) {
    const auto& topology = kRecordTopology[i];
    const auto& rule = kRecordRules[i];
    if (topology.type != rule.type) return false;
    if (topology.topology == RecordReplayTopology::Count) return false;
    // A synchronous read boundary is always an ordered control.
    if ((rule.ruleFlags & RecordRuleSynchronousBoundary) != 0u &&
        topology.topology != RecordReplayTopology::OrderedControl) {
      return false;
    }
    // The wire Draw flag and the semantic draw classes are the same set.
    const bool wireDraw = (rule.ruleFlags & RecordRuleDraw) != 0u;
    const bool semanticDraw =
        topology.topology == RecordReplayTopology::DirectDraw ||
        topology.topology == RecordReplayTopology::CompatibilityDraw;
    if (wireDraw != semanticDraw) return false;
    if (topology.primitivePredicate != semanticDraw) return false;
    // Island residency is exactly {DirectDraw, DirectStateOnly}.
    const bool resident =
        topology.topology == RecordReplayTopology::DirectDraw ||
        topology.topology == RecordReplayTopology::DirectStateOnly;
    if (topology.islandResident != resident) return false;
    // State-only records emit no final-Slot command header; ordered controls
    // are dispatched by the coordinator and emit none either.
    const bool emits =
        topology.topology != RecordReplayTopology::DirectStateOnly &&
        topology.topology != RecordReplayTopology::OrderedControl;
    if (topology.producesSlotCommand != emits) return false;
  }
  return true;
}(), "replay topology and kRecordRules must agree on every live record kind");

constexpr const RecordTopologyRule* recordTopology(std::uint32_t type) {
  for (const auto& rule : kRecordTopology) {
    if (rule.type == type) {
      return &rule;
    }
  }
  return nullptr;
}

inline constexpr std::array<std::int8_t, 32> kRecordRuleIndex = [] {
  std::array<std::int8_t, 32> map{};
  map.fill(-1);
  for (std::size_t i = 0; i < kRecordRules.size(); ++i) {
    const auto t = kRecordRules[i].type;
    if (t < map.size()) {
      map[t] = static_cast<std::int8_t>(i);
    }
  }
  return map;
}();

static_assert([] {
  for (std::size_t i = 0; i < kRecordRules.size(); ++i) {
    const auto t = kRecordRules[i].type;
    if (t >= kRecordRuleIndex.size() || kRecordRuleIndex[t] != static_cast<std::int8_t>(i)) {
      return false;
    }
  }
  return true;
}(), "kRecordRuleIndex must densely map all kRecordRules");

constexpr const RecordRule* recordRule(std::uint32_t type) {
  if (type >= kRecordRuleIndex.size()) {
    return nullptr;
  }
  const auto index = kRecordRuleIndex[type];
  return index >= 0 ? &kRecordRules[static_cast<std::size_t>(index)] : nullptr;
}

static_assert([] {
  for (std::size_t i = 0; i < kSectionRules.size(); ++i) {
    if (kSectionRules[i].kind != i + 1u) return false;
  }
  return true;
}(), "kSectionRules must remain densely indexed by section kind 1..N");

inline constexpr std::array<std::int8_t, D9C_COMMAND_CHUNK_SECTION_COUNT + 1>
    kSectionHandleFieldRuleIndex = [] {
      std::array<std::int8_t, D9C_COMMAND_CHUNK_SECTION_COUNT + 1> map{};
      map.fill(-1);
      for (std::size_t i = 0; i < kSectionHandleFieldRules.size(); ++i) {
        const auto kind = kSectionHandleFieldRules[i].sectionKind;
        if (kind >= 1u && kind <= D9C_COMMAND_CHUNK_SECTION_COUNT) {
          map[kind] = static_cast<std::int8_t>(i);
        }
      }
      return map;
    }();

constexpr const SectionRule* sectionRule(std::uint16_t kind) {
  if (kind == 0u || kind > kSectionRules.size()) {
    return nullptr;
  }
  return &kSectionRules[kind - 1u];
}

constexpr const SectionHandleFieldRule* sectionHandleFieldRule(
    std::uint16_t kind) {
  if (kind == 0u || kind > D9C_COMMAND_CHUNK_SECTION_COUNT) {
    return nullptr;
  }
  const auto index = kSectionHandleFieldRuleIndex[kind];
  return index >= 0 ? &kSectionHandleFieldRules[static_cast<std::size_t>(index)]
                    : nullptr;
}

constexpr bool recordSchemaComplete() {
  constexpr std::array<std::uint32_t, 22> expected = {{
      D9C_COMMAND_RECORD_DRAW_PRIMITIVE,
      D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE,
      D9C_COMMAND_RECORD_DRAW_PRIMITIVE_UP,
      D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE_UP,
      D9C_COMMAND_RECORD_SET_VS_CONST_F,
      D9C_COMMAND_RECORD_SET_VS_CONST_I,
      D9C_COMMAND_RECORD_SET_VS_CONST_B,
      D9C_COMMAND_RECORD_SET_PS_CONST_F,
      D9C_COMMAND_RECORD_SET_PS_CONST_I,
      D9C_COMMAND_RECORD_SET_PS_CONST_B,
      D9C_COMMAND_RECORD_CLEAR,
      D9C_COMMAND_RECORD_PRESENT,
      D9C_COMMAND_RECORD_STRETCH_RECT,
      D9C_COMMAND_RECORD_COLOR_FILL,
      D9C_COMMAND_RECORD_UPDATE_TEXTURE,
      D9C_COMMAND_RECORD_UPDATE_SURFACE,
      D9C_COMMAND_RECORD_QUERY_ISSUE,
      D9C_COMMAND_RECORD_READBACK,
      D9C_COMMAND_RECORD_APPLY_STATE,
      D9C_COMMAND_RECORD_RESZ_DEPTH_RESOLVE,
      D9C_COMMAND_RECORD_GENERATE_MIPMAPS,
      D9C_COMMAND_RECORD_COMMIT_SHARED_UPLOAD_RANGES,
  }};

  for (std::size_t i = 0; i < expected.size(); ++i) {
    if (kRecordRules[i].type != expected[i]) {
      return false;
    }
    for (std::size_t j = i + 1; j < kRecordRules.size(); ++j) {
      if (kRecordRules[i].type == kRecordRules[j].type) {
        return false;
      }
    }
  }
  return true;
}

constexpr bool sectionSchemaComplete() {
  for (std::size_t i = 0; i < kSectionRules.size(); ++i) {
    if (kSectionRules[i].kind != i + 1u ||
        kSectionRules[i].elementSize == 0u ||
        kSectionRules[i].payloadAlignment == 0u ||
        kSectionRules[i].maxCount == 0u) {
      return false;
    }
  }
  return true;
}

constexpr bool handleFieldSchemaComplete() {
  for (const auto& recordRule : kRecordRules) {
    if ((recordRule.ruleFlags & RecordRuleHandleRefs) == 0u ||
        (recordRule.ruleFlags & RecordRuleSparseState) != 0u) {
      continue;
    }
    bool found = false;
    for (const auto& field : kRecordHandleFieldRules) {
      if (field.recordType != recordRule.type) {
        continue;
      }
      found = true;
      if (field.payloadOffset + sizeof(std::uint32_t) >
              recordRule.fixedPayloadSize ||
          field.handleKind > D9C_CHUNK_HANDLE_KIND_QUERY) {
        return false;
      }
    }
    if (!found) {
      return false;
    }
  }
  for (const auto& field : kSectionHandleFieldRules) {
    const auto* section = sectionRule(field.sectionKind);
    if (!section ||
        (section->ruleFlags & SectionRuleHandleRefs) == 0u ||
        field.payloadOffset + sizeof(std::uint32_t) > section->elementSize ||
        field.handleKind != section->handleKind) {
      return false;
    }
  }
  return true;
}

static_assert(recordSchemaComplete());
static_assert(sectionSchemaComplete());
static_assert(handleFieldSchemaComplete());
static_assert(sizeof(D9CCommandChunkWireHeader) ==
              D9C_COMMAND_CHUNK_WIRE_HEADER_SIZE);
static_assert(alignof(D9CCommandChunkWireHeader) == 4u);
static_assert(sizeof(D9CCommandChunkWireRecordHeader) ==
              D9C_COMMAND_CHUNK_WIRE_RECORD_HEADER_SIZE);
static_assert(alignof(D9CCommandChunkWireRecordHeader) == 4u);
static_assert(sizeof(D9CCommandChunkWireHandleEntry) ==
              D9C_COMMAND_CHUNK_WIRE_HANDLE_ENTRY_SIZE);
static_assert(alignof(D9CCommandChunkWireHandleEntry) == 8u);
static_assert(sizeof(D9CCommandChunkWireSectionDesc) ==
              D9C_COMMAND_CHUNK_WIRE_SECTION_DESC_SIZE);
static_assert(alignof(D9CCommandChunkWireSectionDesc) == 4u);
static_assert(sizeof(D9CCommandChunkWireDrawHeader) ==
              D9C_COMMAND_CHUNK_WIRE_DRAW_HEADER_SIZE);
static_assert(alignof(D9CCommandChunkWireDrawHeader) == 4u);

}  // namespace dxmt9::d3d9
