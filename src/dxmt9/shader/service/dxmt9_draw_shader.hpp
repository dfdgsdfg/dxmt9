#pragma once

// Dispatches a ShaderSourceContext to the appropriate MSL source generator:
//   - Translated D3D bytecode → dxmt9::translator
//   - Fixed-function D3D9 pipeline → dxmt9::ffp
//   - Minimal passthrough (no user shader) → dxmt9::shaders
//
// Extracted from backend_metal.mm. Callers are the draw pipeline builder
// in dxmt9::pipeline::Cache + the WinemetalShaderCompileRequest service.

#include "shader/abi/dxmt9_shader_source_context.hpp"

#include <expected>
#include <string>

namespace dxmt9::drawshader {

ShaderSourceContext makeShaderSourceContext(const core::DrawShaderLayoutContext& layout,
                                            const core::FlatDrawStateRecord& hot);

// Fragment texture slots that the current pixel shader can actually read.
// For programmable shaders this is the bound fragment mask; for FFP we trim
// disabled texture stages so stale D3D texture bindings are not materialized as
// Metal shader params or encoder bindings.
std::uint32_t activeFragmentTextureMaskForShader(const core::ShaderRef& pixelShader,
                                                 std::uint32_t textureMask);

// Returns the VSOut layout that the current VS/FS pair must share. With
// DXMT9_TRIM_UNUSED_VARYINGS=0 this is the full legacy layout. By default,
// the layout keeps only fields that the emitted fragment MSL can read
// (plus texcoord0 as the helper fallback lane and fogFactor when fogActive).
shaders::VSOutLayout resolveVSOutLayoutForShaderPair(const ShaderSourceContext& context);
shaders::VSOutLayout resolveFfpPixelVaryingLiveness(const core::FfpPixelKey& key,
                                                    std::uint32_t textureMask, bool fogActive,
                                                    bool stripFogForDebug = false);
bool vsoutTrimAllowlistMatches(std::uint64_t vsHash, std::uint64_t psHash);

// Stable opaque shader attribution keys (R-CORE-SHADER-7.3) paired with emitted
// MSL source: `irHash` identifies the canonical IR/bytecode or FFP shader key,
// while `sourceHash` disambiguates distinct emitted plan combinations sharing
// the same `irHash` (R-CORE-SHADER-7.2).
struct DrawShaderArtifact {
  std::string source;
  std::uint64_t irHash = 0;
  std::uint64_t sourceHash = 0;
};

std::expected<DrawShaderArtifact, std::string> makeDrawShaderArtifact(
    const ShaderSourceContext& context, bool vertex);

// Returns a complete MSL translation unit for either the vertex or pixel
// shader corresponding to `context`. Also writes the source to
// $DXMT9_DUMP_SHADER_DIR/<label>-shader-<shaderHash>-source-<sourceHash>.metal
// if the env var is set.
std::expected<std::string, std::string> makeDrawShaderSource(const ShaderSourceContext& context,
                                                             bool vertex);

}  // namespace dxmt9::drawshader
