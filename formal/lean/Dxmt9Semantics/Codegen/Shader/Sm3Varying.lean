import Dxmt9Semantics
import Dxmt9Semantics.Codegen.Common
import Dxmt9Semantics.Codegen.CppExtract

open Dxmt9Semantics.Shader

namespace Dxmt9Semantics.Codegen

-- ============================================================================
-- Target 3: `src/dxmt9/shader/dxmt9_sm3_varying_tables.generated.hpp`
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
  joinLines <|
    banner "formal/lean/Dxmt9Semantics/ShaderSemantics.lean (R-VERIF-19.4, R-VERIF-19.5)" ++
    [ ""
    , "#include <array>"
    , "#include <cstdint>"
    , "#include <variant>"
    , ""
    , "namespace dxmt9::shaders::generated {"
    , ""
    , "inline constexpr std::uint32_t kSm3MaxUsageCount = 14u;"
    , "inline constexpr std::uint32_t kSm3MaxUsageIndexCount = 16u;"
    , ""
    , "enum class Sm3VaryingKind : std::uint8_t {"
    , "  Position0 = 0u,"
    , "  PointSize0 = 1u,"
    , "  Color0 = 2u,"
    , "  Color1 = 3u,"
    , "  Texcoord = 4u,"
    , "  Fog0 = 5u,"
    , "  Extra = 6u,"
    , "};"
    , ""
    , "// Tier-2 closed sum type for resolved SM3.0 varying bindings."
    , "// Makes illegal states (e.g. Fallback with a Metal locn) unrepresentable."
    , "struct Sm3SystemPosition {};"
    , "struct Sm3SystemPointSize {};"
    , "struct Sm3LocnFloat4 {"
    , "  std::uint32_t locn = 0u;"
    , "  int extraSlot = -1;"
    , "};"
    , "struct Sm3LocnScalarF32 {"
    , "  std::uint32_t locn = 0u;"
    , "};"
    , "struct Sm3FallbackOne {};"
    , "struct Sm3FallbackZero {};"
    , "struct Sm3FallbackTexDefault {};"
    , ""
    , "using Sm3ResolvedVarying = std::variant<Sm3SystemPosition, Sm3SystemPointSize, Sm3LocnFloat4,"
    , "                                        Sm3LocnScalarF32, Sm3FallbackOne, Sm3FallbackZero,"
    , "                                        Sm3FallbackTexDefault>;"
    , ""
    , "enum class ResolvedVaryingKind : std::uint8_t {"
    , "  SystemPosition = 0u,"
    , "  SystemPointSize = 1u,"
    , "  LocnFloat4 = 2u,"
    , "  LocnScalarF32 = 3u,"
    , "  FallbackOne = 4u,"
    , "  FallbackZero = 5u,"
    , "  FallbackTexDefault = 6u,"
    , "};"
    , ""
    , "struct ResolvedVaryingSlot {"
    , "  ResolvedVaryingKind kind = ResolvedVaryingKind::FallbackZero;"
    , "  std::uint32_t locn = 0u;"
    , "  int extraSlot = -1;"
    , ""
    , "  constexpr bool operator==(const ResolvedVaryingSlot&) const noexcept = default;"
    , "};"
    , ""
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
    [ "}};"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.Shader.texcoordLocn
        as "texcoordLocationIndex" (tcIdx : "std::uint32_t") -> "std::uint32_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.Shader.extraVaryingLocn
        as "extraVaryingLocationIndex" (extraIdx : "std::uint32_t") -> "std::uint32_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.Shader.classifySm3Varying
        as "classifySm3Varying"
        (usage : "std::uint32_t", usageIndex : "std::uint32_t") -> "Sm3VaryingKind"
        ctors (Dxmt9Semantics.Shader.Sm3VaryingKind.position0 => "Sm3VaryingKind::Position0",
               Dxmt9Semantics.Shader.Sm3VaryingKind.pointSize0 => "Sm3VaryingKind::PointSize0",
               Dxmt9Semantics.Shader.Sm3VaryingKind.color0 => "Sm3VaryingKind::Color0",
               Dxmt9Semantics.Shader.Sm3VaryingKind.color1 => "Sm3VaryingKind::Color1",
               Dxmt9Semantics.Shader.Sm3VaryingKind.texcoord => "Sm3VaryingKind::Texcoord",
               Dxmt9Semantics.Shader.Sm3VaryingKind.fog0 => "Sm3VaryingKind::Fog0",
               Dxmt9Semantics.Shader.Sm3VaryingKind.extra => "Sm3VaryingKind::Extra")
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.Shader.isSm3Interpolator
        as "isSm3Interpolator"
        (usage : "std::uint32_t", usageIndex : "std::uint32_t") -> "bool"
        using (Dxmt9Semantics.Shader.classifySm3Varying => "classifySm3Varying")
        ctors (Dxmt9Semantics.Shader.Sm3VaryingKind.position0 => "Sm3VaryingKind::Position0",
               Dxmt9Semantics.Shader.Sm3VaryingKind.pointSize0 => "Sm3VaryingKind::PointSize0",
               Dxmt9Semantics.Shader.Sm3VaryingKind.color0 => "Sm3VaryingKind::Color0",
               Dxmt9Semantics.Shader.Sm3VaryingKind.color1 => "Sm3VaryingKind::Color1",
               Dxmt9Semantics.Shader.Sm3VaryingKind.texcoord => "Sm3VaryingKind::Texcoord",
               Dxmt9Semantics.Shader.Sm3VaryingKind.fog0 => "Sm3VaryingKind::Fog0",
               Dxmt9Semantics.Shader.Sm3VaryingKind.extra => "Sm3VaryingKind::Extra")
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.Shader.resolveSm3VaryingSlotFlat
        as "resolveSm3VaryingSlotFlat"
        (hasColor : "bool", hasSecondary : "bool", hasFog : "bool",
         texcoordMask : "std::uint32_t", extraSlot : "int",
         usage : "std::uint32_t", usageIndex : "std::uint32_t") -> "ResolvedVaryingSlot"
        using (Dxmt9Semantics.Shader.classifySm3Varying => "classifySm3Varying",
               Dxmt9Semantics.Shader.texcoordLocn => "texcoordLocationIndex",
               Dxmt9Semantics.Shader.extraVaryingLocn => "extraVaryingLocationIndex")
        ctors (Dxmt9Semantics.Shader.Sm3VaryingKind.position0 => "Sm3VaryingKind::Position0",
               Dxmt9Semantics.Shader.Sm3VaryingKind.pointSize0 => "Sm3VaryingKind::PointSize0",
               Dxmt9Semantics.Shader.Sm3VaryingKind.color0 => "Sm3VaryingKind::Color0",
               Dxmt9Semantics.Shader.Sm3VaryingKind.color1 => "Sm3VaryingKind::Color1",
               Dxmt9Semantics.Shader.Sm3VaryingKind.texcoord => "Sm3VaryingKind::Texcoord",
               Dxmt9Semantics.Shader.Sm3VaryingKind.fog0 => "Sm3VaryingKind::Fog0",
               Dxmt9Semantics.Shader.Sm3VaryingKind.extra => "Sm3VaryingKind::Extra",
               Dxmt9Semantics.Shader.ResolvedVaryingKind.systemPosition => "ResolvedVaryingKind::SystemPosition",
               Dxmt9Semantics.Shader.ResolvedVaryingKind.systemPointSize => "ResolvedVaryingKind::SystemPointSize",
               Dxmt9Semantics.Shader.ResolvedVaryingKind.locnFloat4 => "ResolvedVaryingKind::LocnFloat4",
               Dxmt9Semantics.Shader.ResolvedVaryingKind.locnScalarF32 => "ResolvedVaryingKind::LocnScalarF32",
               Dxmt9Semantics.Shader.ResolvedVaryingKind.fallbackOne => "ResolvedVaryingKind::FallbackOne",
               Dxmt9Semantics.Shader.ResolvedVaryingKind.fallbackZero => "ResolvedVaryingKind::FallbackZero",
               Dxmt9Semantics.Shader.ResolvedVaryingKind.fallbackTexDefault => "ResolvedVaryingKind::FallbackTexDefault")
        structs (Dxmt9Semantics.Shader.ResolvedVaryingSlot.mk => "ResolvedVaryingSlot" ["ResolvedVaryingKind", "std::uint32_t", "int"])
        default "ResolvedVaryingSlot{ResolvedVaryingKind::FallbackZero, 0u, -1}"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.Shader.resolveSm3VaryingAdtFlat
        as "resolveSm3VaryingAdtFlat"
        (hasColor : "bool", hasSecondary : "bool", hasFog : "bool",
         texcoordMask : "std::uint32_t", extraSlot : "int",
         usage : "std::uint32_t", usageIndex : "std::uint32_t") -> "Sm3ResolvedVarying"
        using (Dxmt9Semantics.Shader.resolveSm3VaryingSlotFlat => "resolveSm3VaryingSlotFlat")
        ctors (Dxmt9Semantics.Shader.ResolvedVaryingKind.systemPosition => "ResolvedVaryingKind::SystemPosition",
               Dxmt9Semantics.Shader.ResolvedVaryingKind.systemPointSize => "ResolvedVaryingKind::SystemPointSize",
               Dxmt9Semantics.Shader.ResolvedVaryingKind.locnFloat4 => "ResolvedVaryingKind::LocnFloat4",
               Dxmt9Semantics.Shader.ResolvedVaryingKind.locnScalarF32 => "ResolvedVaryingKind::LocnScalarF32",
               Dxmt9Semantics.Shader.ResolvedVaryingKind.fallbackOne => "ResolvedVaryingKind::FallbackOne",
               Dxmt9Semantics.Shader.ResolvedVaryingKind.fallbackZero => "ResolvedVaryingKind::FallbackZero",
               Dxmt9Semantics.Shader.ResolvedVaryingKind.fallbackTexDefault => "ResolvedVaryingKind::FallbackTexDefault",
               Dxmt9Semantics.Shader.Sm3ResolvedVarying.systemPosition => "Sm3SystemPosition{}",
               Dxmt9Semantics.Shader.Sm3ResolvedVarying.systemPointSize => "Sm3SystemPointSize{}",
               Dxmt9Semantics.Shader.Sm3ResolvedVarying.fallbackOne => "Sm3FallbackOne{}",
               Dxmt9Semantics.Shader.Sm3ResolvedVarying.fallbackZero => "Sm3FallbackZero{}",
               Dxmt9Semantics.Shader.Sm3ResolvedVarying.fallbackTexDefault => "Sm3FallbackTexDefault{}")
        structs (Dxmt9Semantics.Shader.Sm3ResolvedVarying.locnFloat4 => "Sm3LocnFloat4" ["std::uint32_t", "int"],
                 Dxmt9Semantics.Shader.Sm3ResolvedVarying.locnScalarF32 => "Sm3LocnScalarF32" ["std::uint32_t"])
        default "Sm3FallbackZero{}"
    , ""
    , "}  // namespace dxmt9::shaders::generated"
    ]

end Dxmt9Semantics.Codegen
