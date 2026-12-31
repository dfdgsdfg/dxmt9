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
  joinLines <|
    banner "formal/lean/Dxmt9Semantics/ResourceCopySemantics.lean (R-VERIF-25)" ++
    [ ""
    , "#include <algorithm>"
    , "#include <array>"
    , "#include <cstdint>"
    , "#include <optional>"
    , ""
    , "namespace dxmt9::d3d9::generated {"
    , ""
    , "enum class CopyOpKind : std::uint8_t {"
    , "  UpdateTexture = 0u,"
    , "  UpdateSurface = 1u,"
    , "  StretchRect = 2u,"
    , "  GetRenderTargetData = 3u,"
    , "};"
    , ""
    , "// Exhaustive 4x4x4 [CopyOpKind][srcPool][dstPool] compatibility matrix"
    , "// proved in ResourceCopySemantics.lean (pool ordinals: 0=DEFAULT, 1=MANAGED,"
    , "// 2=SYSTEMMEM, 3=SCRATCH)."
    , "inline constexpr std::array<std::array<std::array<bool, 4>, 4>, 4> kCopyOpPoolValidTable = {{"
    ] ++ opBlocks ++
    [ "}};"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.ResourceCopy.isCopyOpPoolPairValidOrd
        as "isCopyOpPoolPairValid"
        (op : "CopyOpKind", srcPool : "std::uint32_t", dstPool : "std::uint32_t") -> "bool"
        ctors (Dxmt9Semantics.ResourceCopy.CopyOp.updateTexture => "CopyOpKind::UpdateTexture",
               Dxmt9Semantics.ResourceCopy.CopyOp.updateSurface => "CopyOpKind::UpdateSurface",
               Dxmt9Semantics.ResourceCopy.CopyOp.stretchRect => "CopyOpKind::StretchRect",
               Dxmt9Semantics.ResourceCopy.CopyOp.getRenderTargetData => "CopyOpKind::GetRenderTargetData")
    , ""
    , "struct UpdateTextureMipPlan {"
    , "  std::uint32_t srcBase = 0u;"
    , "  std::uint32_t dstBase = 0u;"
    , "  std::uint32_t copyLevels = 0u;"
    , "};"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.ResourceCopy.mipDimClamped
        as "mipDimClamped"
        (base : "std::uint32_t", level : "std::uint32_t") -> "std::uint32_t"
    , ""
    , "// Proved UpdateTexture mip-chain sub-level alignment (R-VERIF-25.3)."
    , "// Returns std::nullopt when no valid matching sub-level exists."
    , "[[nodiscard]] inline constexpr std::optional<UpdateTextureMipPlan> resolveUpdateTextureMipPlan("
    , "    std::uint32_t srcW, std::uint32_t srcH, std::uint32_t srcD, std::uint32_t srcLevels,"
    , "    std::uint32_t dstW, std::uint32_t dstH, std::uint32_t dstD,"
    , "    std::uint32_t dstLevels) noexcept {"
    , "  if (srcW == 0u || srcH == 0u || srcD == 0u || dstW == 0u || dstH == 0u || dstD == 0u ||"
    , "      srcLevels == 0u || dstLevels == 0u) {"
    , "    return std::nullopt;"
    , "  }"
    , "  if (srcW == dstW && srcH == dstH && srcD == dstD) {"
    , "    return UpdateTextureMipPlan{0u, 0u, std::min(srcLevels, dstLevels)};"
    , "  }"
    , "  if (srcW <= dstW && srcH <= dstH && srcD <= dstD) {"
    , "    for (std::uint32_t lvl = 0u; lvl < dstLevels; ++lvl) {"
    , "      if (mipDimClamped(dstW, lvl) == srcW && mipDimClamped(dstH, lvl) == srcH &&"
    , "          mipDimClamped(dstD, lvl) == srcD) {"
    , "        const std::uint32_t count = std::min(srcLevels, dstLevels - lvl);"
    , "        if (count > 0u) return UpdateTextureMipPlan{0u, lvl, count};"
    , "        return std::nullopt;"
    , "      }"
    , "    }"
    , "    return std::nullopt;"
    , "  }"
    , "  if (dstW <= srcW && dstH <= srcH && dstD <= srcD) {"
    , "    for (std::uint32_t lvl = 0u; lvl < srcLevels; ++lvl) {"
    , "      if (mipDimClamped(srcW, lvl) == dstW && mipDimClamped(srcH, lvl) == dstH &&"
    , "          mipDimClamped(srcD, lvl) == dstD) {"
    , "        const std::uint32_t count = std::min(srcLevels - lvl, dstLevels);"
    , "        if (count > 0u) return UpdateTextureMipPlan{lvl, 0u, count};"
    , "        return std::nullopt;"
    , "      }"
    , "    }"
    , "    return std::nullopt;"
    , "  }"
    , "  return std::nullopt;"
    , "}"
    , ""
    , "// ============================================================================"
    , "// F-CORE-1.1..1.4: D3D9 / D3D9Ex Resource Creation Pool, Usage, Mip & SharedHandle"
    , "// ============================================================================"
    , ""
    , "enum class ResourceKind : std::uint8_t {"
    , "  Texture2D = 0u,"
    , "  VolumeTexture = 1u,"
    , "  CubeTexture = 2u,"
    , "  VertexBuffer = 3u,"
    , "  IndexBuffer = 4u,"
    , "  OffscreenPlainSurface = 5u,"
    , "  RenderTargetSurface = 6u,"
    , "  DepthStencilSurface = 7u,"
    , "};"
    , ""
    , "enum class ResourceCreateStatus : std::uint8_t {"
    , "  Ok = 0u,"
    , "  InvalidCall = 1u,"
    , "  NotImpl = 2u,"
    , "  NotAvailable = 3u,"
    , "};"
    , ""
    , "[[nodiscard]] inline constexpr std::uint32_t fullMipLevelCount("
    , "    std::uint32_t maxDim) noexcept {"
    , "  std::uint32_t dim = maxDim;"
    , "  std::uint32_t levels = 1u;"
    , "  while (dim > 1u) {"
    , "    dim >>= 1u;"
    , "    ++levels;"
    , "  }"
    , "  return levels;"
    , "}"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.ResourceCreate.seedTextureLevelCount
        as "seedTextureLevelCount"
        (levels : "std::uint32_t", usage : "std::uint32_t", w : "std::uint32_t",
         h : "std::uint32_t", d : "std::uint32_t") -> "std::uint32_t"
        using (Dxmt9Semantics.ResourceCreate.fullMipLevelCount => "fullMipLevelCount")
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.ResourceCreate.validateTextureLevels
        as "validateTextureLevels"
        (minDim : "std::uint32_t", maxDim : "std::uint32_t", levels : "std::uint32_t") -> "bool"
        using (Dxmt9Semantics.ResourceCreate.fullMipLevelCount => "fullMipLevelCount")
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.ResourceCreate.validateAutogenTexture
        as "validateAutogenTexture"
        (usage : "std::uint32_t", pool : "std::uint32_t", levels : "std::uint32_t",
         isVolume : "bool") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.ResourceCreate.validateResourcePoolAndUsage
        as "validateResourcePoolAndUsage"
        (kind : "ResourceKind", extended : "bool", pool : "std::uint32_t",
         usage : "std::uint32_t") -> "bool"
        ctors (Dxmt9Semantics.ResourceCreate.ResourceKind.texture2D => "ResourceKind::Texture2D",
               Dxmt9Semantics.ResourceCreate.ResourceKind.volumeTexture => "ResourceKind::VolumeTexture",
               Dxmt9Semantics.ResourceCreate.ResourceKind.cubeTexture => "ResourceKind::CubeTexture",
               Dxmt9Semantics.ResourceCreate.ResourceKind.vertexBuffer => "ResourceKind::VertexBuffer",
               Dxmt9Semantics.ResourceCreate.ResourceKind.indexBuffer => "ResourceKind::IndexBuffer",
               Dxmt9Semantics.ResourceCreate.ResourceKind.offscreenPlainSurface => "ResourceKind::OffscreenPlainSurface",
               Dxmt9Semantics.ResourceCreate.ResourceKind.renderTargetSurface => "ResourceKind::RenderTargetSurface",
               Dxmt9Semantics.ResourceCreate.ResourceKind.depthStencilSurface => "ResourceKind::DepthStencilSurface")
    , ""
    , "// Proved RT/DS bind-time validation (F-CORE-1.5): intentionally independent"
    , "// of the opposite attachment's MultiSampleType so MSAA <-> non-MSAA target"
    , "// switches never deadlock."
    , dxmt9_cpp_fn% Dxmt9Semantics.ResourceCreate.validateRenderTargetBind
        as "validateRenderTargetBind"
        (idx : "std::uint32_t", hasSurf : "bool", pool : "std::uint32_t",
         usage : "std::uint32_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.ResourceCreate.validateDepthStencilBind
        as "validateDepthStencilBind"
        (hasSurf : "bool", pool : "std::uint32_t", usage : "std::uint32_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.ResourceCreate.validateSharedHandle
        as "validateSharedHandle"
        (kind : "ResourceKind", extended : "bool", hasHandle : "bool",
         pool : "std::uint32_t", levels : "std::uint32_t") -> "ResourceCreateStatus"
        ctors (Dxmt9Semantics.ResourceCreate.ResourceKind.texture2D => "ResourceKind::Texture2D",
               Dxmt9Semantics.ResourceCreate.ResourceKind.volumeTexture => "ResourceKind::VolumeTexture",
               Dxmt9Semantics.ResourceCreate.ResourceKind.cubeTexture => "ResourceKind::CubeTexture",
               Dxmt9Semantics.ResourceCreate.ResourceKind.vertexBuffer => "ResourceKind::VertexBuffer",
               Dxmt9Semantics.ResourceCreate.ResourceKind.indexBuffer => "ResourceKind::IndexBuffer",
               Dxmt9Semantics.ResourceCreate.ResourceKind.offscreenPlainSurface => "ResourceKind::OffscreenPlainSurface",
               Dxmt9Semantics.ResourceCreate.ResourceKind.renderTargetSurface => "ResourceKind::RenderTargetSurface",
               Dxmt9Semantics.ResourceCreate.ResourceKind.depthStencilSurface => "ResourceKind::DepthStencilSurface",
               Dxmt9Semantics.ResourceCreate.ResourceCreateStatus.ok => "ResourceCreateStatus::Ok",
               Dxmt9Semantics.ResourceCreate.ResourceCreateStatus.invalidCall => "ResourceCreateStatus::InvalidCall",
               Dxmt9Semantics.ResourceCreate.ResourceCreateStatus.notImpl => "ResourceCreateStatus::NotImpl",
               Dxmt9Semantics.ResourceCreate.ResourceCreateStatus.notAvailable => "ResourceCreateStatus::NotAvailable")
        default "ResourceCreateStatus::InvalidCall"
    , ""
    , "// Track 3a: Raw D3D9 buffer versioned-backing predicate (0823c701)."
    , dxmt9_cpp_fn% Dxmt9Semantics.ResourceCreate.d3d9BufferMayHaveVersionedBacking
        as "d3d9BufferMayHaveVersionedBacking"
        (rawPool : "std::uint32_t", rawUsage : "std::uint32_t") -> "bool"
    , ""
    , "// Track 3a: MANAGED texture CPU mirror release eligibility (30a7042d)."
    , dxmt9_cpp_fn% Dxmt9Semantics.ComOwnershipVram.canReleaseManagedCpuMirror
        as "canReleaseManagedCpuMirror"
        (isManaged : "bool", formatEligible : "bool", isShared : "bool",
         backendSupports : "bool", locked : "bool", lockCount : "std::uint32_t",
         isLow4GBPromoted : "bool", byteSize : "std::uint64_t") -> "bool"
    , ""
    , "}  // namespace dxmt9::d3d9::generated"
    ]

end Dxmt9Semantics.Codegen
