import Dxmt9Semantics
import Dxmt9Semantics.Codegen.Common
import Dxmt9Semantics.Codegen.CppExtract

open Dxmt9Semantics.ResourceCopy

namespace Dxmt9Semantics.Codegen

-- ============================================================================
-- Target 4: `src/d3d9/wire/generated/d3d9_resource_copy_tables.generated.hpp`
-- ============================================================================

def emitResourceCopyHeader : String :=
  let ops : List CopyOp := [.updateTexture, .updateSurface, .stretchRect, .getRenderTargetData]
  let pools : List D3dPool := [.default, .managed, .systemMem, .scratch]
  let opBlocks : List String :=
    ops.map fun op =>
      let srcRows : List String :=
        pools.map fun sp =>
          let cols := pools.map fun dp => boolCpp (copyOpPoolsValid op sp dp)
          s!"        \{\{{String.intercalate ", " cols}}},"
      String.intercalate "\n" (["    {{"] ++ srcRows ++ ["    }},"])
  let copyOpPoolValidTable : String :=
    String.intercalate "\n" <|
      [ ""
      , "// Exhaustive 4x4x4 [CopyOpKind][srcPool][dstPool] compatibility matrix"
      , "// proved in ResourceCopySemantics.lean (pool ordinals: 0=DEFAULT, 1=MANAGED,"
      , "// 2=SYSTEMMEM, 3=SCRATCH)."
      , "inline constexpr std::array<std::array<std::array<bool, 4>, 4>, 4> kCopyOpPoolValidTable = {{"
      ] ++ opBlocks ++
      [ "}};" ]
  dxmt9_cpp_header%
    namespace "dxmt9::d3d9::generated"
    source "formal/lean/Dxmt9Semantics/ResourceCopySemantics.lean (R-VERIF-25)"
    includes ("<array>")
    {
      export_enum Dxmt9Semantics.ResourceCopy.CopyOp as "CopyOpKind"
      raw_expr copyOpPoolValidTable

      export_fn Dxmt9Semantics.ResourceCopy.isCopyOpPoolPairValidOrd
        as "isCopyOpPoolPairValid"
        (op : "CopyOpKind", srcPool : "std::uint32_t", dstPool : "std::uint32_t") -> "bool"

      export_struct Dxmt9Semantics.ResourceCopy.UpdateTextureMipPlan as "UpdateTextureMipPlan"

      export_fn Dxmt9Semantics.ResourceCopy.mipDimClamped
        as "mipDimClamped"
        (base : "std::uint32_t", level : "std::uint32_t") -> "std::uint32_t"

      verbatim "// Proved UpdateTexture mip-chain sub-level alignment (R-VERIF-25.3).\n// Returns std::nullopt when no valid matching sub-level exists.\n[[nodiscard]] inline constexpr std::optional<UpdateTextureMipPlan> resolveUpdateTextureMipPlan(\n    std::uint32_t srcW, std::uint32_t srcH, std::uint32_t srcD, std::uint32_t srcLevels,\n    std::uint32_t dstW, std::uint32_t dstH, std::uint32_t dstD,\n    std::uint32_t dstLevels) noexcept {\n  if (srcW == 0u || srcH == 0u || srcD == 0u || dstW == 0u || dstH == 0u || dstD == 0u ||\n      srcLevels == 0u || dstLevels == 0u) {\n    return std::nullopt;\n  }\n  if (srcW == dstW && srcH == dstH && srcD == dstD) {\n    return UpdateTextureMipPlan{0u, 0u, std::min(srcLevels, dstLevels)};\n  }\n  if (srcW <= dstW && srcH <= dstH && srcD <= dstD) {\n    for (std::uint32_t lvl = 0u; lvl < dstLevels; ++lvl) {\n      if (mipDimClamped(dstW, lvl) == srcW && mipDimClamped(dstH, lvl) == srcH &&\n          mipDimClamped(dstD, lvl) == srcD) {\n        const std::uint32_t count = std::min(srcLevels, dstLevels - lvl);\n        if (count > 0u) return UpdateTextureMipPlan{0u, lvl, count};\n        return std::nullopt;\n      }\n    }\n    return std::nullopt;\n  }\n  if (dstW <= srcW && dstH <= srcH && dstD <= srcD) {\n    for (std::uint32_t lvl = 0u; lvl < srcLevels; ++lvl) {\n      if (mipDimClamped(srcW, lvl) == dstW && mipDimClamped(srcH, lvl) == dstH &&\n          mipDimClamped(srcD, lvl) == dstD) {\n        const std::uint32_t count = std::min(srcLevels - lvl, dstLevels);\n        if (count > 0u) return UpdateTextureMipPlan{lvl, 0u, count};\n        return std::nullopt;\n      }\n    }\n    return std::nullopt;\n  }\n  return std::nullopt;\n}"

      heading "F-CORE-1.1..1.4: D3D9 / D3D9Ex Resource Creation Pool, Usage, Mip & SharedHandle"

      export_enum Dxmt9Semantics.ResourceCreate.ResourceKind as "ResourceKind"
      export_enum Dxmt9Semantics.ResourceCreate.ResourceCreateStatus as "ResourceCreateStatus"

      verbatim "[[nodiscard]] inline constexpr std::uint32_t fullMipLevelCount(\n    std::uint32_t maxDim) noexcept {\n  std::uint32_t dim = maxDim;\n  std::uint32_t levels = 1u;\n  while (dim > 1u) {\n    dim >>= 1u;\n    ++levels;\n  }\n  return levels;\n}"

      export_fn Dxmt9Semantics.ResourceCreate.seedTextureLevelCount
        as "seedTextureLevelCount"
        (levels : "std::uint32_t", usage : "std::uint32_t", w : "std::uint32_t",
         h : "std::uint32_t", d : "std::uint32_t") -> "std::uint32_t"
        using (Dxmt9Semantics.ResourceCreate.fullMipLevelCount => "fullMipLevelCount")

      export_fn Dxmt9Semantics.ResourceCreate.validateTextureLevels
        as "validateTextureLevels"
        (minDim : "std::uint32_t", maxDim : "std::uint32_t", levels : "std::uint32_t") -> "bool"
        using (Dxmt9Semantics.ResourceCreate.fullMipLevelCount => "fullMipLevelCount")

      export_fn Dxmt9Semantics.ResourceCreate.validateAutogenTexture
        as "validateAutogenTexture"
        (usage : "std::uint32_t", pool : "std::uint32_t", levels : "std::uint32_t",
         isVolume : "bool") -> "bool"

      export_fn Dxmt9Semantics.ResourceCreate.validateResourcePoolAndUsage
        as "validateResourcePoolAndUsage"
        (kind : "ResourceKind", extended : "bool", pool : "std::uint32_t",
         usage : "std::uint32_t") -> "bool"

      verbatim "// Proved RT/DS bind-time validation (F-CORE-1.5): intentionally independent\n// of the opposite attachment's MultiSampleType so MSAA <-> non-MSAA target\n// switches never deadlock."
      export_fn Dxmt9Semantics.ResourceCreate.validateRenderTargetBind
        as "validateRenderTargetBind"
        (idx : "std::uint32_t", hasSurf : "bool", pool : "std::uint32_t",
         usage : "std::uint32_t") -> "bool"

      export_fn Dxmt9Semantics.ResourceCreate.validateDepthStencilBind
        as "validateDepthStencilBind"
        (hasSurf : "bool", pool : "std::uint32_t", usage : "std::uint32_t") -> "bool"

      export_fn Dxmt9Semantics.ResourceCreate.validateSharedHandle
        as "validateSharedHandle"
        (kind : "ResourceKind", extended : "bool", hasHandle : "bool",
         pool : "std::uint32_t", levels : "std::uint32_t") -> "ResourceCreateStatus"
        default "ResourceCreateStatus::InvalidCall"

      verbatim "// Track 3a: Raw D3D9 buffer versioned-backing predicate (0823c701)."
      export_fn Dxmt9Semantics.ResourceCreate.d3d9BufferMayHaveVersionedBacking
        as "d3d9BufferMayHaveVersionedBacking"
        (rawPool : "std::uint32_t", rawUsage : "std::uint32_t") -> "bool"

      verbatim "// Track 3a: MANAGED texture CPU mirror release eligibility (30a7042d)."
      export_fn Dxmt9Semantics.ComOwnershipVram.canReleaseManagedCpuMirror
        as "canReleaseManagedCpuMirror"
        (isManaged : "bool", formatEligible : "bool", isShared : "bool",
         backendSupports : "bool", locked : "bool", lockCount : "std::uint32_t",
         isLow4GBPromoted : "bool", byteSize : "std::uint64_t") -> "bool"
    }

end Dxmt9Semantics.Codegen
