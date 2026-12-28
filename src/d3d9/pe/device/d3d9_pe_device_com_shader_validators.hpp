#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "pe/abi/d3d9_pe.hpp"
#include "pe/abi/d3d9_pe_shader_bytecode_scan.hpp"
#include "pe/swvp/d3d9_pe_process_vertices.hpp"
#include "wire/generated/d3d9_fvf_topology_tables.generated.hpp"
#include "wire/generated/d3d9_shader_validate_tables.generated.hpp"

namespace dxmt9::d3d9::pe::device_cold {

/* =========================================================================
 * Shader bytecode + vertex declaration validators.
 *
 * Wine semantics (dlls/d3d9/tests/device.c::test_unsupported_shaders,
 * test_unused_declaration_type, test_vertex_declaration):
 *
 *   - CreateVertexShader / CreatePixelShader reject NULL bytecode and any
 *     header whose top 16 bits do not match the expected stage (0xFFFE for
 *     VS, 0xFFFF for PS), or whose major version exceeds 3 (the highest
 *     real D3D9 shader model). Both Device9 and Device9Ex apply identical
 *     validation.
 *   - CreateVertexDeclaration rejects misaligned offsets (must be a
 *     multiple of 4 for FLOAT/COLOR/UBYTE4 etc.) and any in-band element
 *     with D3DDECLTYPE_UNUSED — only the explicit D3DDECL_END() sentinel
 *     ({stream=0xFF, type=UNUSED}) is allowed to carry UNUSED. Wine
 *     returns E_FAIL for in-band UNUSED (not D3DERR_INVALIDCALL).
 * ========================================================================= */

/// D3D9 shader-version token form: ((stageHi << 16) | (major << 8) | minor).
/// stageHi == 0xFFFE for vertex shaders, 0xFFFF for pixel shaders.
inline constexpr std::uint32_t kShaderHeaderVS = 0xFFFEu;
inline constexpr std::uint32_t kShaderHeaderPS = 0xFFFFu;
inline constexpr std::uint32_t kShaderMaxMajor = 3u; /* vs_3_0 / ps_3_0 are the cap */
inline constexpr std::uint32_t kShaderEndToken = 0x0000FFFFu;
inline constexpr std::size_t kShaderBoundedScan = 1u << 16;

/// Convert a small set of FVF combinations to a Wine-compatible
/// D3DVERTEXELEMENT9 array. Only the subset exercised by Wine's
/// test_fvf_decl_management is required to be lossless; unsupported
/// combinations fall through with an "XYZ FLOAT3 + END" minimum so the
/// resulting decl is still a valid object (which is what Wine produces
/// for arbitrary user FVFs).
inline void fvfToVertexElements(DWORD fvf, std::vector<D3DVERTEXELEMENT9>& out) {
  out.clear();
  uint16_t offset = 0;
  // Proved FVF position & texcoord decoders (FvfTopologySemantics.lean, R-VERIF-30.1).
  if (const auto posInfo = dxmt9::d3d9::generated::lookupFvfPosition(fvf)) {
    out.push_back({0, offset, posInfo->declType, D3DDECLMETHOD_DEFAULT, posInfo->usage, 0});
    offset += posInfo->byteSize;
    if (posInfo->betaCount > 0u) {
      const uint32_t blend = posInfo->betaCount;
      const bool lastBetaUbyte4 = (fvf & D3DFVF_LASTBETA_UBYTE4) != 0;
      const bool lastBetaD3dcolor = (fvf & D3DFVF_LASTBETA_D3DCOLOR) != 0;
      const bool hasBlendIdx = (blend == 5u) || lastBetaUbyte4 || lastBetaD3dcolor;
      const uint32_t weightCount = hasBlendIdx ? blend - 1u : blend;
      if (weightCount >= 1u) {
        const uint8_t blendType =
            weightCount == 1u
                ? D3DDECLTYPE_FLOAT1
                : (weightCount == 2u
                       ? D3DDECLTYPE_FLOAT2
                       : (weightCount == 3u ? D3DDECLTYPE_FLOAT3 : D3DDECLTYPE_FLOAT4));
        out.push_back({0, offset, blendType, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_BLENDWEIGHT, 0});
        offset += dxmt9::d3d9::pe::process_vertices::vertexElementTypeSize(blendType);
      }
      if (hasBlendIdx) {
        const uint8_t idxType =
            lastBetaUbyte4 ? D3DDECLTYPE_UBYTE4
                           : (lastBetaD3dcolor ? D3DDECLTYPE_D3DCOLOR : D3DDECLTYPE_FLOAT1);
        out.push_back({0, offset, idxType, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_BLENDINDICES, 0});
        offset += 4;
      }
    }
  }
  if (fvf & D3DFVF_NORMAL) {
    out.push_back({0, offset, D3DDECLTYPE_FLOAT3, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_NORMAL, 0});
    offset += 12;
  }
  if (fvf & D3DFVF_PSIZE) {
    out.push_back({0, offset, D3DDECLTYPE_FLOAT1, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_PSIZE, 0});
    offset += 4;
  }
  if (fvf & D3DFVF_DIFFUSE) {
    out.push_back({0, offset, D3DDECLTYPE_D3DCOLOR, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_COLOR, 0});
    offset += 4;
  }
  if (fvf & D3DFVF_SPECULAR) {
    out.push_back({0, offset, D3DDECLTYPE_D3DCOLOR, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_COLOR, 1});
    offset += 4;
  }
  const uint32_t texCount = (fvf & D3DFVF_TEXCOUNT_MASK) >> D3DFVF_TEXCOUNT_SHIFT;
  for (uint32_t i = 0; i < texCount && i < 8; ++i) {
    const auto tcFmt = dxmt9::d3d9::generated::lookupFvfTexcoordFormat(fvf, i);
    out.push_back({0, offset, tcFmt.declType, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD,
                   static_cast<uint8_t>(i)});
    offset += tcFmt.byteSize;
  }
  /* If no recognized position bit was set, emit a minimum (no-op) decl
   * so the resulting object is still well-formed. */
  if (out.empty()) {
    out.push_back({0, 0, D3DDECLTYPE_FLOAT3, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION, 0});
  }
  out.push_back({0xFF, 0, D3DDECLTYPE_UNUSED, 0, 0, 0});
}

[[nodiscard]] inline HRESULT validateShaderBytecodeForStage(const DWORD* code, bool vertexStage) {
  if (!code) return D3DERR_INVALIDCALL;
  if (!dxmt9::d3d9::generated::validateD3dbcVersionHeader(static_cast<uint32_t>(code[0]),
                                                          vertexStage)) {
    return D3DERR_INVALIDCALL;
  }
  /* Minimal "is there an END token within a sane window?" check. The
   * full token walker lives in computeShaderBytecodeWordCount on the C
   * side; we only need to reject truncated bytecode where the END
   * marker is absent in the first few words the test harness can
   * supply. The comment-skipping scan itself lives in
   * d3d9_pe_shader_bytecode_scan.hpp (host-testable; see its header
   * comment for the S.T.A.L.K.E.R. CoP debug-info incident). */
  if (dxmt9::d3d9::scanShaderBytecodeForEnd(reinterpret_cast<const uint32_t*>(code),
                                            kShaderBoundedScan) !=
      dxmt9::d3d9::ShaderBytecodeScanResult::EndFound) {
    return D3DERR_INVALIDCALL;
  }
  return S_OK;
}

[[nodiscard]] inline std::uint64_t hashValidatedShaderBytecode(const DWORD* code) {
  /* Comment blocks are skipped exactly as in validateShaderBytecodeForStage:
   * their payload may contain 0x0000FFFF, and a raw scan would truncate the
   * hashed range there, disagreeing with the unix-side full token walk. */
  size_t wordCount = 0;
  (void)dxmt9::d3d9::scanShaderBytecodeForEnd(reinterpret_cast<const uint32_t*>(code),
                                              kShaderBoundedScan, &wordCount);
  // Match dxmt9::core::hashBytes. This is intentionally not
  // dxmt9::util::fnv1a64; the core shader hash uses the historical
  // truncated FNV offset basis.
  constexpr std::uint64_t kFnvOffsetCore = 1469598103934665603ull;
  constexpr std::uint64_t kFnvPrimeCore = 1099511628211ull;
  std::uint64_t hash = kFnvOffsetCore;
  const auto* bytes = reinterpret_cast<const std::uint8_t*>(code);
  const size_t byteCount = wordCount * sizeof(uint32_t);
  for (size_t i = 0; i < byteCount; ++i) {
    hash ^= static_cast<std::uint64_t>(bytes[i]);
    hash *= kFnvPrimeCore;
  }
  return hash;
}

/// Returns S_OK if a user-supplied D3DVERTEXELEMENT9 array is well-formed:
///   - bounded length (<= MAXD3DDECLLENGTH)
///   - terminated by D3DDECL_END (stream=0xFF, type=UNUSED)
///   - no in-band UNUSED elements (Wine returns E_FAIL for those)
///   - each offset is naturally aligned to the element's word size when the
///     type is FLOAT-like / 32-bit-aligned (multiples of 4). Misaligned
///     offsets are surfaced as E_FAIL per Wine, not D3DERR_INVALIDCALL.
[[nodiscard]] inline HRESULT validateVertexElements(const D3DVERTEXELEMENT9* elems) {
  if (!elems) return D3DERR_INVALIDCALL;
  constexpr size_t kMaxLen = MAXD3DDECLLENGTH + 1; /* +END */
  for (size_t i = 0; i < kMaxLen; ++i) {
    const D3DVERTEXELEMENT9& e = elems[i];
    if (e.Stream == 0xFF) {
      /* Anything with stream==0xFF must be the END sentinel. */
      if (e.Type != D3DDECLTYPE_UNUSED) return D3DERR_INVALIDCALL;
      return S_OK;
    }
    if (e.Stream >= D9C_DRAW_PACKET_MAX_STREAMS) {
      return D3DERR_INVALIDCALL;
    }
    if (e.Type == D3DDECLTYPE_UNUSED) {
      /* In-band UNUSED — Wine surfaces this as E_FAIL. */
      return E_FAIL;
    }
    if (dxmt9::d3d9::pe::process_vertices::vertexElementTypeSize(e.Type) == 0 ||
        e.Method > D3DDECLMETHOD_LOOKUPPRESAMPLED || e.Usage > D3DDECLUSAGE_SAMPLE) {
      /* Unknown type/method/usage (non-UNUSED, non-recognized). */
      return D3DERR_INVALIDCALL;
    }
    /* All D3D9 element types are 32-bit word aligned.
     * Wine's CreateVertexDeclaration surfaces misaligned offsets as
     * E_FAIL (dlls/d3d9/tests/device.c test_vertex_declaration_alignment),
     * not D3DERR_INVALIDCALL — mirror that here for parity. */
    if ((e.Offset & 0x3u) != 0u) return E_FAIL;
  }
  /* Ran off the end without seeing an END marker. */
  return D3DERR_INVALIDCALL;
}

}  // namespace dxmt9::d3d9::pe::device_cold
