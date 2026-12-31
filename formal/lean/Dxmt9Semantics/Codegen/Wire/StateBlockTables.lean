import Dxmt9Semantics
import Dxmt9Semantics.Codegen.Common
import Dxmt9Semantics.Codegen.CppExtract

open Dxmt9Semantics.StateBlock

namespace Dxmt9Semantics.Codegen

private def sbScopeCpp : StateBlockScope → String
  | .none => "StateBlockScope::None"
  | .pixelOnly => "StateBlockScope::PixelOnly"
  | .vertexOnly => "StateBlockScope::VertexOnly"
  | .pixelAndVertex => "StateBlockScope::PixelAndVertex"


def emitStateBlockTablesHeader : String :=
  let rsScopeRows : List String :=
    (chunkList 4 ((List.range 256).map fun k => sbScopeCpp (renderStateScope k))).map fun row =>
      s!"    {String.intercalate ", " row},"
  let tssScopeRows : List String :=
    (chunkList 4 ((List.range 64).map fun k => sbScopeCpp (tssScope k))).map fun row =>
      s!"    {String.intercalate ", " row},"
  let sampScopeRows : List String :=
    (chunkList 4 ((List.range 16).map fun k => sbScopeCpp (samplerStateScope k))).map fun row =>
      s!"    {String.intercalate ", " row},"
  let catScopeRows : List String :=
    (chunkList 4 (allCategories.map fun c => sbScopeCpp (categoryScope c))).map fun row =>
      s!"    {String.intercalate ", " row},"
  let defRsRows : List String :=
    (chunkList 8 ((List.range 256).map fun k =>
      let v := defaultRenderStateValue k false 0
      s!"0x{String.ofList (Nat.toDigits 16 v)}u")).map fun row =>
      s!"    {String.intercalate ", " row},"
  let defTss0Rows : List String :=
    (chunkList 8 ((List.range 64).map fun k =>
      s!"{defaultTextureStageStateValue 0 k}u")).map fun row =>
      s!"    {String.intercalate ", " row},"
  let defTssNRows : List String :=
    (chunkList 8 ((List.range 64).map fun k =>
      s!"{defaultTextureStageStateValue 1 k}u")).map fun row =>
      s!"    {String.intercalate ", " row},"
  let defSampVals : String :=
    String.intercalate ", " ((List.range 16).map fun k => s!"{defaultSamplerStateValue 0 k}u")
  joinLines <|
    banner "formal/lean/Dxmt9Semantics/StateBlockSemantics.lean (R-VERIF-29)" ++
    [ ""
    , "#include <array>"
    , "#include <cstdint>"
    , ""
    , "namespace dxmt9::d3d9::generated {"
    , ""
    , "// Closed 4-way StateBlock membership classification (R-VERIF-29.1)."
    , "enum class StateBlockScope : std::uint8_t {"
    , "  None = 0u,"
    , "  PixelOnly = 1u,"
    , "  VertexOnly = 2u,"
    , "  PixelAndVertex = 3u,"
    , "};"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.StateBlock.scopeIncludesPixel
        as "scopeIncludesPixel" (scope : "StateBlockScope") -> "bool"
        ctors (Dxmt9Semantics.StateBlock.StateBlockScope.none => "StateBlockScope::None",
               Dxmt9Semantics.StateBlock.StateBlockScope.pixelOnly => "StateBlockScope::PixelOnly",
               Dxmt9Semantics.StateBlock.StateBlockScope.vertexOnly => "StateBlockScope::VertexOnly",
               Dxmt9Semantics.StateBlock.StateBlockScope.pixelAndVertex => "StateBlockScope::PixelAndVertex")
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.StateBlock.scopeIncludesVertex
        as "scopeIncludesVertex" (scope : "StateBlockScope") -> "bool"
        ctors (Dxmt9Semantics.StateBlock.StateBlockScope.none => "StateBlockScope::None",
               Dxmt9Semantics.StateBlock.StateBlockScope.pixelOnly => "StateBlockScope::PixelOnly",
               Dxmt9Semantics.StateBlock.StateBlockScope.vertexOnly => "StateBlockScope::VertexOnly",
               Dxmt9Semantics.StateBlock.StateBlockScope.pixelAndVertex => "StateBlockScope::PixelAndVertex")
    , ""
    , "// Complete Fin 256 D3DRS_* StateBlock membership table (61 pixel, 45 vertex, 4 shared)."
    , "inline constexpr std::array<StateBlockScope, 256> kRenderStateScopeTable = {{"
    ] ++ rsScopeRows ++
    [ "}};"
    , ""
    , "// Complete Fin 64 D3DTSS_* StateBlock membership table (18 pixel, 2 vertex)."
    , "inline constexpr std::array<StateBlockScope, 64> kTssScopeTable = {{"
    ] ++ tssScopeRows ++
    [ "}};"
    , ""
    , "// Complete Fin 16 D3DSAMP_* StateBlock membership table (1..12 pixel, 13 vertex)."
    , "inline constexpr std::array<StateBlockScope, 16> kSamplerStateScopeTable = {{"
    ] ++ sampScopeRows ++
    [ "}};"
    , ""
    , "// Complete 22-entry StateBlockCaptureCategory scope table (R-VERIF-29.1)."
    , "inline constexpr std::array<StateBlockScope, 22> kCategoryScopeTable = {{"
    ] ++ catScopeRows ++
    [ "}};"
    , ""
    , "// Complete Fin 256 D3DRS_* static default value table (R-VERIF-29.2)."
    , "// Dynamic overrides: key 7 (ZENABLE = autoDS), key 166 (POINTSIZE_MAX = maxPointSize)."
    , "inline constexpr std::array<std::uint32_t, 256> kDefaultRenderStateBaseTable = {{"
    ] ++ defRsRows ++
    [ "}};"
    , ""
    , "inline constexpr std::array<std::uint32_t, 64> kDefaultTssStage0Table = {{"
    ] ++ defTss0Rows ++
    [ "}};"
    , ""
    , "inline constexpr std::array<std::uint32_t, 64> kDefaultTssStageNTable = {{"
    ] ++ defTssNRows ++
    [ "}};"
    , ""
    , "inline constexpr std::array<std::uint32_t, 16> kDefaultSamplerStateTable = {{"
    , s!"    {defSampVals}"
    , "}};"
    , ""
    , "[[nodiscard]] inline constexpr StateBlockScope lookupRenderStateScope("
    , "    std::uint32_t key) noexcept {"
    , "  return key < kRenderStateScopeTable.size() ? kRenderStateScopeTable[key]"
    , "                                             : StateBlockScope::None;"
    , "}"
    , ""
    , "[[nodiscard]] inline constexpr StateBlockScope lookupTssScope(std::uint32_t key) noexcept {"
    , "  return key < kTssScopeTable.size() ? kTssScopeTable[key] : StateBlockScope::None;"
    , "}"
    , ""
    , "[[nodiscard]] inline constexpr StateBlockScope lookupSamplerStateScope("
    , "    std::uint32_t key) noexcept {"
    , "  return key < kSamplerStateScopeTable.size() ? kSamplerStateScopeTable[key]"
    , "                                              : StateBlockScope::None;"
    , "}"
    , ""
    , "[[nodiscard]] inline constexpr StateBlockScope lookupCategoryScope("
    , "    std::uint32_t categoryOrdinal) noexcept {"
    , "  return categoryOrdinal < kCategoryScopeTable.size() ? kCategoryScopeTable[categoryOrdinal]"
    , "                                                      : StateBlockScope::None;"
    , "}"
    , ""
    , "[[nodiscard]] inline constexpr std::uint32_t lookupDefaultRenderState("
    , "    std::uint32_t key, bool enableAutoDepthStencil, std::uint32_t maxPointSizeBits) noexcept {"
    , "  if (key == 7u) return enableAutoDepthStencil ? 1u : 0u;"
    , "  if (key == 166u) return maxPointSizeBits;"
    , "  return key < kDefaultRenderStateBaseTable.size() ? kDefaultRenderStateBaseTable[key] : 0u;"
    , "}"
    , ""
    , "[[nodiscard]] inline constexpr std::uint32_t lookupDefaultTextureStageState("
    , "    std::uint32_t stage, std::uint32_t key) noexcept {"
    , "  if (stage >= 8u || key >= kDefaultTssStage0Table.size()) return 0u;"
    , "  if (key == 11u) return stage;"
    , "  return stage == 0u ? kDefaultTssStage0Table[key] : kDefaultTssStageNTable[key];"
    , "}"
    , ""
    , "[[nodiscard]] inline constexpr std::uint32_t lookupDefaultSamplerState("
    , "    std::uint32_t sampler, std::uint32_t key) noexcept {"
    , "  if (sampler >= 20u || key >= kDefaultSamplerStateTable.size()) return 0u;"
    , "  return kDefaultSamplerStateTable[key];"
    , "}"
    , ""
    , "// ============================================================================"
    , "// Wave 2: 5-State PE Chunk Commit FSM (`Dxmt9Semantics.PeRecorder`)"
    , "// ============================================================================"
    , ""
    , "enum class PeChunkCommitPhase : std::uint8_t {"
    , "  Idle = 0u,"
    , "  Collecting = 1u,"
    , "  Sealed = 2u,"
    , "  Retryable = 3u,"
    , "  Poisoned = 4u,"
    , "};"
    , ""
    , "enum class PeChunkCommitEvent : std::uint8_t {"
    , "  BeginChunk = 0u,"
    , "  EmitAccepted = 1u,"
    , "  EmitRolledBackEmpty = 2u,"
    , "  EmitRolledBackNonEmpty = 3u,"
    , "  SealAccepted = 4u,"
    , "  SealFailed = 5u,"
    , "  BridgePreFailed = 6u,"
    , "  ReopenRetry = 7u,"
    , "  BridgeAccepted = 8u,"
    , "  BridgeEffectUnknown = 9u,"
    , "  Poison = 10u,"
    , "  Discard = 11u,"
    , "};"
    , ""
    , "struct PeChunkCommitStep {"
    , "  bool valid = false;"
    , "  PeChunkCommitPhase next = PeChunkCommitPhase::Idle;"
    , "};"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.PeRecorder.stepPeChunkCommit
        as "stepPeChunkCommit"
        (phase : "PeChunkCommitPhase", ev : "PeChunkCommitEvent") -> "PeChunkCommitStep"
        ctors (Dxmt9Semantics.PeRecorder.PeChunkCommitPhase.Idle => "PeChunkCommitPhase::Idle",
               Dxmt9Semantics.PeRecorder.PeChunkCommitPhase.Collecting => "PeChunkCommitPhase::Collecting",
               Dxmt9Semantics.PeRecorder.PeChunkCommitPhase.Sealed => "PeChunkCommitPhase::Sealed",
               Dxmt9Semantics.PeRecorder.PeChunkCommitPhase.Retryable => "PeChunkCommitPhase::Retryable",
               Dxmt9Semantics.PeRecorder.PeChunkCommitPhase.Poisoned => "PeChunkCommitPhase::Poisoned",
               Dxmt9Semantics.PeRecorder.PeChunkCommitEvent.BeginChunk => "PeChunkCommitEvent::BeginChunk",
               Dxmt9Semantics.PeRecorder.PeChunkCommitEvent.EmitAccepted => "PeChunkCommitEvent::EmitAccepted",
               Dxmt9Semantics.PeRecorder.PeChunkCommitEvent.EmitRolledBackEmpty => "PeChunkCommitEvent::EmitRolledBackEmpty",
               Dxmt9Semantics.PeRecorder.PeChunkCommitEvent.EmitRolledBackNonEmpty => "PeChunkCommitEvent::EmitRolledBackNonEmpty",
               Dxmt9Semantics.PeRecorder.PeChunkCommitEvent.SealAccepted => "PeChunkCommitEvent::SealAccepted",
               Dxmt9Semantics.PeRecorder.PeChunkCommitEvent.SealFailed => "PeChunkCommitEvent::SealFailed",
               Dxmt9Semantics.PeRecorder.PeChunkCommitEvent.BridgePreFailed => "PeChunkCommitEvent::BridgePreFailed",
               Dxmt9Semantics.PeRecorder.PeChunkCommitEvent.ReopenRetry => "PeChunkCommitEvent::ReopenRetry",
               Dxmt9Semantics.PeRecorder.PeChunkCommitEvent.BridgeAccepted => "PeChunkCommitEvent::BridgeAccepted",
               Dxmt9Semantics.PeRecorder.PeChunkCommitEvent.BridgeEffectUnknown => "PeChunkCommitEvent::BridgeEffectUnknown",
               Dxmt9Semantics.PeRecorder.PeChunkCommitEvent.Poison => "PeChunkCommitEvent::Poison",
               Dxmt9Semantics.PeRecorder.PeChunkCommitEvent.Discard => "PeChunkCommitEvent::Discard")
        structs (Dxmt9Semantics.PeRecorder.PeChunkCommitStep.mk => "PeChunkCommitStep"
                   ["bool", "PeChunkCommitPhase"])
        default "PeChunkCommitStep{false, phase}"
    , ""
    , "}  // namespace dxmt9::d3d9::generated"
    ]

end Dxmt9Semantics.Codegen
