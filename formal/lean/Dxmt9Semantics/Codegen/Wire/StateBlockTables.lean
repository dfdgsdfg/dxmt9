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
  let lutBlock : String :=
    String.intercalate "\n" <|
      [ ""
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
      , "}};" ]
  dxmt9_cpp_header%
    namespace "dxmt9::d3d9::generated"
    source "formal/lean/Dxmt9Semantics/StateBlockSemantics.lean (R-VERIF-29)"
    includes ("<array>")
    {
      verbatim "// Closed 4-way StateBlock membership classification (R-VERIF-29.1)."
      export_enum Dxmt9Semantics.StateBlock.StateBlockScope as "StateBlockScope"

      export_fn Dxmt9Semantics.StateBlock.scopeIncludesPixel
        as "scopeIncludesPixel" (scope : "StateBlockScope") -> "bool"
      export_fn Dxmt9Semantics.StateBlock.scopeIncludesVertex
        as "scopeIncludesVertex" (scope : "StateBlockScope") -> "bool"

      raw_expr lutBlock

      verbatim "[[nodiscard]] inline constexpr StateBlockScope lookupRenderStateScope(\n    std::uint32_t key) noexcept {\n  return key < kRenderStateScopeTable.size() ? kRenderStateScopeTable[key]\n                                             : StateBlockScope::None;\n}\n\n[[nodiscard]] inline constexpr StateBlockScope lookupTssScope(std::uint32_t key) noexcept {\n  return key < kTssScopeTable.size() ? kTssScopeTable[key] : StateBlockScope::None;\n}\n\n[[nodiscard]] inline constexpr StateBlockScope lookupSamplerStateScope(\n    std::uint32_t key) noexcept {\n  return key < kSamplerStateScopeTable.size() ? kSamplerStateScopeTable[key]\n                                              : StateBlockScope::None;\n}\n\n[[nodiscard]] inline constexpr StateBlockScope lookupCategoryScope(\n    std::uint32_t categoryOrdinal) noexcept {\n  return categoryOrdinal < kCategoryScopeTable.size() ? kCategoryScopeTable[categoryOrdinal]\n                                                      : StateBlockScope::None;\n}\n\n[[nodiscard]] inline constexpr std::uint32_t lookupDefaultRenderState(\n    std::uint32_t key, bool enableAutoDepthStencil, std::uint32_t maxPointSizeBits) noexcept {\n  if (key == 7u) return enableAutoDepthStencil ? 1u : 0u;\n  if (key == 166u) return maxPointSizeBits;\n  return key < kDefaultRenderStateBaseTable.size() ? kDefaultRenderStateBaseTable[key] : 0u;\n}\n\n[[nodiscard]] inline constexpr std::uint32_t lookupDefaultTextureStageState(\n    std::uint32_t stage, std::uint32_t key) noexcept {\n  if (stage >= 8u || key >= kDefaultTssStage0Table.size()) return 0u;\n  if (key == 11u) return stage;\n  return stage == 0u ? kDefaultTssStage0Table[key] : kDefaultTssStageNTable[key];\n}\n\n[[nodiscard]] inline constexpr std::uint32_t lookupDefaultSamplerState(\n    std::uint32_t sampler, std::uint32_t key) noexcept {\n  if (sampler >= 20u || key >= kDefaultSamplerStateTable.size()) return 0u;\n  return kDefaultSamplerStateTable[key];\n}"

      heading "Wave 2: 5-State PE Chunk Commit FSM (`Dxmt9Semantics.PeRecorder`)"

      export_enum Dxmt9Semantics.PeRecorder.PeChunkCommitPhase as "PeChunkCommitPhase"
      export_enum Dxmt9Semantics.PeRecorder.PeChunkCommitEvent as "PeChunkCommitEvent"
      export_struct Dxmt9Semantics.PeRecorder.PeChunkCommitStep as "PeChunkCommitStep"

      export_fn Dxmt9Semantics.PeRecorder.stepPeChunkCommit
        as "stepPeChunkCommit"
        (phase : "PeChunkCommitPhase", ev : "PeChunkCommitEvent") -> "PeChunkCommitStep"
        default "PeChunkCommitStep{false, phase}"
    }

end Dxmt9Semantics.Codegen
