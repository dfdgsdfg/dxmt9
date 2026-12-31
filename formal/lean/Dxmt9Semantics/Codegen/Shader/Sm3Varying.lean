import Dxmt9Semantics
import Dxmt9Semantics.Codegen.Common
import Dxmt9Semantics.Codegen.CppExtract

open Dxmt9Semantics.Shader

namespace Dxmt9Semantics.Codegen

-- ============================================================================
-- Target 3: `src/dxmt9/shader/generated/dxmt9_sm3_varying_tables.generated.hpp`
-- ============================================================================

private def sm3KindCpp : Sm3VaryingKind → String
  | .position0 => "Sm3VaryingKind::Position0"
  | .pointSize0 => "Sm3VaryingKind::PointSize0"
  | .color0 => "Sm3VaryingKind::Color0"
  | .color1 => "Sm3VaryingKind::Color1"
  | .texcoord => "Sm3VaryingKind::Texcoord"
  | .fog0 => "Sm3VaryingKind::Fog0"
  | .extra => "Sm3VaryingKind::Extra"

def emitSm3VaryingHeader : String :=
  let kindRows : List String :=
    (List.range 14).map fun u =>
      let cols := (List.range 16).map fun i => sm3KindCpp (classifySm3Varying u i)
      s!"    \{\{{String.intercalate ", " cols}}},"
  let tcLocns : String :=
    String.intercalate ", " ((List.range 16).map fun i => s!"{texcoordLocn i}u")
  let extraLocns : String :=
    String.intercalate ", " ((List.range 10).map fun i => s!"{extraVaryingLocn i}u")
  let alphaRows : List String :=
    [false, true].map fun en =>
      let cols := (List.range 10).map fun fn => s!"{resolveFragmentAlphaTestMode en fn}u"
      s!"    \{\{{String.intercalate ", " cols}}},"
  let fogRows : List String :=
    (List.range 5).map fun mode =>
      let c0 := encodeFogConfig (mode, 0)
      let c1 := encodeFogConfig (mode, 1)
      s!"    \{\{{c0}u, {c1}u}},"
  let lutBlock : String :=
    joinLines <|
      [ ""
      , "// Complete Fin 14 x Fin 16 (224-entry) SM3.0 (D3DDECLUSAGE, usageIndex)"
      , "// varying classification table proved in ShaderSemantics.lean."
      , "inline constexpr std::array<std::array<Sm3VaryingKind, 16>, 14> kSm3VaryingKindTable = {{"
      ] ++ kindRows ++
      [ "}};"
      , ""
      , "inline constexpr std::array<std::uint32_t, 16> kTexcoordLocationTable = {{"
      , s!"    {tcLocns}"
      , "}};"
      , ""
      , "inline constexpr std::array<std::uint32_t, 10> kExtraVaryingLocationTable = {{"
      , s!"    {extraLocns}"
      , "}};"
      , ""
      , "// Encoded fragment alpha-test mode table [enabled ? 1 : 0][func] (R-VERIF-19.4)."
      , "inline constexpr std::array<std::array<std::uint8_t, 10>, 2> kAlphaTestModeTable = {{"
      ] ++ alphaRows ++
      [ "}};"
      , ""
      , "// Encoded FFP fog config table [fogMode][fogSource != 0] (R-VERIF-19.4)."
      , "inline constexpr std::array<std::array<std::uint8_t, 2>, 5> kFogConfigTable = {{"
      ] ++ fogRows ++
      [ "}};" ]
  dxmt9_cpp_header%
    namespace "dxmt9::shaders::generated"
    source "formal/lean/Dxmt9Semantics/ShaderSemantics.lean (R-VERIF-19.4, R-VERIF-19.5)"
    includes ("<array>", "<variant>")
    {
      verbatim "inline constexpr std::uint32_t kSm3MaxUsageCount = 14u;\ninline constexpr std::uint32_t kSm3MaxUsageIndexCount = 16u;"
      export_enum Dxmt9Semantics.Shader.Sm3VaryingKind as "Sm3VaryingKind"
      verbatim "// Tier-2 closed sum type for resolved SM3.0 varying bindings.\n// Makes illegal states (e.g. Fallback with a Metal locn) unrepresentable.\nstruct Sm3SystemPosition {};\nstruct Sm3SystemPointSize {};\nstruct Sm3LocnFloat4 {\n  std::uint32_t locn = 0u;\n  int extraSlot = -1;\n};\nstruct Sm3LocnScalarF32 {\n  std::uint32_t locn = 0u;\n};\nstruct Sm3FallbackOne {};\nstruct Sm3FallbackZero {};\nstruct Sm3FallbackTexDefault {};\n\nusing Sm3ResolvedVarying = std::variant<Sm3SystemPosition, Sm3SystemPointSize, Sm3LocnFloat4,\n                                        Sm3LocnScalarF32, Sm3FallbackOne, Sm3FallbackZero,\n                                        Sm3FallbackTexDefault>;"
      export_enum Dxmt9Semantics.Shader.ResolvedVaryingKind as "ResolvedVaryingKind"
      export_struct Dxmt9Semantics.Shader.ResolvedVaryingSlot as "ResolvedVaryingSlot"
        (kind : "ResolvedVaryingKind" = "ResolvedVaryingKind::FallbackZero",
         extraSlot : "int" = "-1")
      verbatim "[[nodiscard]] inline constexpr bool operator==(const ResolvedVaryingSlot& a,\n                                               const ResolvedVaryingSlot& b) noexcept {\n  return a.kind == b.kind && a.locn == b.locn && a.extraSlot == b.extraSlot;\n}"
      raw_expr lutBlock
      export_fn Dxmt9Semantics.Shader.texcoordLocn
        as "texcoordLocationIndex" (tcIdx : "std::uint32_t") -> "std::uint32_t"
      export_fn Dxmt9Semantics.Shader.extraVaryingLocn
        as "extraVaryingLocationIndex" (extraIdx : "std::uint32_t") -> "std::uint32_t"
      export_fn Dxmt9Semantics.Shader.classifySm3Varying
        as "classifySm3Varying"
        (usage : "std::uint32_t", usageIndex : "std::uint32_t") -> "Sm3VaryingKind"
      export_fn Dxmt9Semantics.Shader.isSm3Interpolator
        as "isSm3Interpolator"
        (usage : "std::uint32_t", usageIndex : "std::uint32_t") -> "bool"
      export_fn Dxmt9Semantics.Shader.resolveSm3VaryingSlotFlat
        as "resolveSm3VaryingSlotFlat"
        (hasColor : "bool", hasSecondary : "bool", hasFog : "bool",
         texcoordMask : "std::uint32_t", extraSlot : "int",
         usage : "std::uint32_t", usageIndex : "std::uint32_t") -> "ResolvedVaryingSlot"
        default "ResolvedVaryingSlot{ResolvedVaryingKind::FallbackZero, 0u, -1}"
      export_fn Dxmt9Semantics.Shader.resolveSm3VaryingAdtFlat
        as "resolveSm3VaryingAdtFlat"
        (hasColor : "bool", hasSecondary : "bool", hasFog : "bool",
         texcoordMask : "std::uint32_t", extraSlot : "int",
         usage : "std::uint32_t", usageIndex : "std::uint32_t") -> "Sm3ResolvedVarying"
        ctors (Dxmt9Semantics.Shader.Sm3ResolvedVarying.systemPosition => "Sm3SystemPosition{}",
               Dxmt9Semantics.Shader.Sm3ResolvedVarying.systemPointSize => "Sm3SystemPointSize{}",
               Dxmt9Semantics.Shader.Sm3ResolvedVarying.fallbackOne => "Sm3FallbackOne{}",
               Dxmt9Semantics.Shader.Sm3ResolvedVarying.fallbackZero => "Sm3FallbackZero{}",
               Dxmt9Semantics.Shader.Sm3ResolvedVarying.fallbackTexDefault => "Sm3FallbackTexDefault{}")
        structs (Dxmt9Semantics.Shader.Sm3ResolvedVarying.locnFloat4 => "Sm3LocnFloat4" ["std::uint32_t", "int"],
                 Dxmt9Semantics.Shader.Sm3ResolvedVarying.locnScalarF32 => "Sm3LocnScalarF32" ["std::uint32_t"])
        default "Sm3FallbackZero{}"
    }

end Dxmt9Semantics.Codegen
