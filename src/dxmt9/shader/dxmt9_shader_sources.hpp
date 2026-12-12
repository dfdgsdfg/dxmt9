#pragma once

// Metal shader-source helpers shared across pipeline builders. Lifted out of
// backend_metal.mm's anonymous namespace so PipelineCache + Presenter + any
// other consumer can call them without pulling in the full backend TU.

#include "../metal/dxmt9_metal_handle.hpp"

#include <cstdint>
#include <span>
#include <string>

namespace dxmt9::core {
struct ColorRGBA;  // forward — defined in core.hpp
}

namespace dxmt9::shaders {

using u64 = std::uint64_t;

// FNV-1a hash of a shader source string, used for variant keying.
u64 makeHash(const std::string& source);

// Generic fullscreen-triangle vertex shader (no attributes). Used by
// clear/fill pipelines that render a solid color across the target.
std::string makeGenericVertexSource(u64 variantHash);

// Generic solid-color fragment shader. Color is baked into the source.
std::string makeGenericFragmentSource(const core::ColorRGBA& color, u64 variantHash);

// Uniform-color fullscreen clear/fill fragment shader reading constant float4& fillColor [[buffer(0)]].
std::string makeFillFragmentSource(u64 variantHash);

// Fragment shader used by clipped depth/stencil clears. When writeDepth is true,
// the depth value is read from constant float& clearDepth [[buffer(0)]].
std::string makeDepthStencilClearFragmentSource(bool writeDepth, u64 variantHash);

// Textured fullscreen-triangle vertex shader — generates UVs for a present
// or stretch blit.
std::string makeTexturedVertexSource(u64 variantHash);

// Textured sampling fragment shader. forceOpaqueAlpha=true clamps alpha to
// 1.0 (used for X8R8G8B8 / X8B8G8R8 present paths).
std::string makeTexturedFragmentSource(u64 variantHash, bool forceOpaqueAlpha = false);

// Gamma-ramp-apply fragment shader. Same VS as makeTexturedVertexSource —
// shares the fullscreen-triangle UV emitter. The FS samples the source
// texture and quantizes each channel to a 0..255 index into a 256-entry
// ushort LUT bound at buffer(0). forceOpaqueAlpha=true clamps alpha to
// 1.0 to match the existing X8R8G8B8 / X8B8G8R8 present path. The 1.5 KB
// LUT payload rides as setFragmentBytes (well under Metal's 4 KB inline
// limit) so no MTLBuffer allocation is needed per frame.
std::string makeGammaApplyFragmentSource(u64 variantHash, bool forceOpaqueAlpha = false);

// Compile a source string into a WMT::Library (Metal Shading Language).
// Returns an empty reference on failure.
WMT::Reference<WMT::Library> makeLibrary(WMT::Device& device, const std::string& source);

// Load a prebuilt .metallib byte buffer (clean-room AIR backend) into a WMT::Library.
// Returns an empty reference on failure.
WMT::Reference<WMT::Library> makeLibraryFromData(WMT::Device& device,
                                                 std::span<const std::uint8_t> metallibData);

// Returns true when DXMT9_SHADER_AIR_BACKEND=1 opt-in is active (default false).
bool useAirShaderBackend();

// Returns true if the system default Metal device successfully loads metallibData.
// Used by pure-C++ corpus/verification harnesses without importing Objective-C++.
bool validateMetallibLoadOnSystemDevice(std::span<const std::uint8_t> metallibData);

// Open the on-disk shader binary archive; archiveOut is assigned the result
// (possibly empty on failure).
void initShaderArchive(WMT::Device& device, const std::string& path,
                       WMT::Reference<WMT::BinaryArchive>& archiveOut);

// Value-returning overload for in-place member initialization.
WMT::Reference<WMT::BinaryArchive> initShaderArchive(WMT::Device device, const std::string& path);

// Serialize the archive to disk. No-op if archive is empty or path is empty.
void persistShaderArchive(WMT::BinaryArchive& archive, const std::string& path);

// Shared MSL prelude used by the draw / FFP shader generators: defines
// the per-category uniform structs (VsConsts, PsConsts, FfpVsConsts,
// FfpPsConsts, DrawVolatile), VSOut, and a library of helper inline
// functions (dxmt9_load_*, dxmt9_apply_texture_*, dxmt9_select_*, etc).
// When withClipDistances is true, VSOut gets one clipDistance0
// [[clip_distance]] scalar. Enabled D3D9 clip planes are min-folded into that
// single Apple-supported slot.
struct ShaderPreludeOptions {
  bool withClipDistances = false;
  bool centroidColor = false;
  bool centroidSecondaryColor = false;
  std::uint32_t centroidTexcoordMask = 0;
  bool centroidFogFactor = false;
  struct VSOutLayout {
    std::uint32_t texcoordMask = 0xffu;
    std::array<std::uint8_t, 8> texcoordWidth{4u, 4u, 4u, 4u, 4u, 4u, 4u, 4u};
    bool color = true;
    bool secondaryColor = true;
    bool fogFactor = true;
    bool pointSize = true;
  } vsOutLayout{};
};

std::string makeShaderPrelude(const ShaderPreludeOptions& options);
std::string makeShaderPrelude(bool withClipDistances);

using VSOutLayout = ShaderPreludeOptions::VSOutLayout;

// DXMT9_TRIM_UNUSED_VARYINGS — opt-in pair-local VSOut trimming. The env
// flag only enables the optimization; the actual layout must come from the
// VS/FS pair's fragment-input liveness. This prevents SFIV-style global
// trimming from deleting GT1 inputs such as texcoord5..7 or fogFactor.
bool vsoutTrimEnabled();
constexpr VSOutLayout fullVSOutLayout() {
  return VSOutLayout{};
}
VSOutLayout minimalVSOutLayout();
VSOutLayout positionOnlyVSOutLayout();
std::uint32_t vsoutLayoutKey(const VSOutLayout& layout);
bool vsoutEmitTexcoord(const VSOutLayout& layout, std::size_t index);
std::uint8_t vsoutTexcoordWidth(const VSOutLayout& layout, std::size_t index);
const char* vsoutTexcoordMslType(std::uint8_t width);
const char* vsoutTexcoordSwizzle(std::uint8_t width);
std::string vsoutWidenTexcoordExpr(const std::string& fieldExpr, std::uint8_t width);
bool vsoutEmitColor(const VSOutLayout& layout);
bool vsoutEmitSecondaryColor(const VSOutLayout& layout);
bool vsoutEmitFogFactor(const VSOutLayout& layout);
bool vsoutEmitPointSize(const VSOutLayout& layout);

// R-BACK-12.22..12.26 — Stage 2 argument-buffer hybrid prelude. Emits
// the same per-category uniform struct definitions as makeShaderPrelude,
// then declares an `ArgbufLayout` MSL struct that wraps the four
// per-frequency constant-buffer pointers at the layout offsets
// described in spec.md §11.2:
//
//   struct ArgbufLayout {
//     constant VsConsts*    vsConsts [[id(0)]];
//     constant FfpVsConsts* ffpVs    [[id(1)]];
//     constant PsConsts*    psConsts [[id(2)]];
//     constant FfpPsConsts* ffpPs    [[id(3)]];
//   };
//
// Shaders compiled with this prelude bind a single argument buffer at
// MTL slot 30 (vertex + fragment) and dereference each constant pointer
// instead of reading dedicated slot-0/3 buffers. Texture/sampler
// resources stay on direct `[[texture(N)]]` / `[[sampler(N)]]`
// binding — the validated Stage 1 lane is retained for resource binds.
// `DrawVolatile` (slot 5, setVertexBytes) and the vertex stream (slot 1)
// also stay direct. See R-BACK-12.23 / spec.md §11.2.
std::string makeShaderPreludeArgbufHybrid(bool withClipDistances);
std::string makeShaderPreludeArgbufHybrid(const ShaderPreludeOptions& options);

// R-BACK-12.22..12.26 (resource-array sub-mode) — extended ArgbufLayout
// prelude. Same five per-category uniform structs + the four
// constant-buffer pointers at [[id(0..3)]] as makeShaderPreludeArgbufHybrid,
// PLUS a per-stage texture/sampler resource array:
//
//   struct ArgbufLayout {
//     constant VsConsts*    vsConsts [[id(0)]];
//     constant FfpVsConsts* ffpVs    [[id(1)]];
//     constant PsConsts*    psConsts [[id(2)]];
//     constant FfpPsConsts* ffpPs    [[id(3)]];
//     texture2d<float> textures[8] [[id(4)]];
//     sampler          samplers[8] [[id(12)]];
//   };
//
// The texture array is homogeneously typed `texture2d<float>` — cube /
// volume sampling reinterprets the same `[[id]]` slot in the shader via
// an `as_type`-free typed alias emitted by the per-shader emitter (the
// gpuResourceID written by MTLArgumentEncoder_setTexture is type-agnostic
// at the ABI level). The host descriptor table mirrors these [[id]]
// positions (see argbuf_hybrid::buildResourceArrayArgumentDescriptors).
//
// Texture/sampler array sizes are kArgbufResourceArrayStageCount (8 — the
// fixed-function texture-stage count; matches the DXBC s0..s7 fragment
// sampler range the FFP/IR emitters bind).
std::string makeShaderPreludeArgbufResourceArray(bool withClipDistances);
std::string makeShaderPreludeArgbufResourceArray(const ShaderPreludeOptions& options);

// Stage 1 / Stage 2b direct constant-buffer slots. Pinned next to the
// Stage 2 argbuf slot so host binding and emitted MSL stay in lockstep.
inline constexpr std::uint32_t kDirectVsConstsBindSlot = 0u;
inline constexpr std::uint32_t kDirectPsConstsBindSlot = 0u;
inline constexpr std::uint32_t kDirectFfpVsConstsBindSlot = 3u;
inline constexpr std::uint32_t kDirectFfpPsConstsBindSlot = 3u;
inline constexpr std::uint32_t kDirectVertexStreamBindSlot = 1u;
inline constexpr std::uint32_t kDirectDrawVolatileBindSlot = 5u;

// R-BACK-12.22 — argbuf bind slot. Mirrors DXMT's slot-30 convention so
// frame captures and existing tooling stay consistent.
inline constexpr std::uint32_t kArgbufHybridBindSlot = 30u;

// R-BACK-12.23 — argbuf descriptor field counts. The ArgbufLayout
// struct holds exactly four constant-buffer pointers; texture and
// sampler resources are bound directly on the render encoder, not
// through this argument buffer.
inline constexpr std::uint32_t kArgbufVsBankCount = 8u;
inline constexpr std::uint32_t kArgbufVsBankRegs = 32u;
inline constexpr std::uint32_t kArgbufVsBankBaseId = 4u;
inline constexpr std::uint32_t kArgbufHybridConstantBufferCount =
    4u + kArgbufVsBankCount;  // 4 + 8 = 12
inline constexpr std::uint32_t kArgbufHybridDescriptorCount = kArgbufHybridConstantBufferCount;

// R-BACK-12.22..12.26 (resource-array sub-mode) — argbuf texture/sampler
// array layout. The four constant-buffer pointers + 8 VS float banks occupy
// [[id(0..11)]]; the texture array occupies the next
// kArgbufResourceArrayStageCount ids and the sampler array the ids after that.
inline constexpr std::uint32_t kArgbufResourceArrayStageCount = 8u;
inline constexpr std::uint32_t kArgbufResourceArrayTextureBaseId =
    kArgbufHybridConstantBufferCount;  // id 12
inline constexpr std::uint32_t kArgbufResourceArraySamplerBaseId =
    kArgbufResourceArrayTextureBaseId + kArgbufResourceArrayStageCount;  // id 20
inline constexpr std::uint32_t kArgbufResourceArrayDescriptorCount =
    kArgbufHybridConstantBufferCount + 2u * kArgbufResourceArrayStageCount;  // 12 + 8 + 8 = 28

}  // namespace dxmt9::shaders
