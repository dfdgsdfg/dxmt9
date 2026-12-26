#pragma once

#include "dxmt9/generated/dxmt9_api_constants.generated.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace dxmt9 {
class Device;     // forward decl — defined in src/dxmt9/metal/dxmt9_device.hpp
class Presenter;  // forward decl — defined in src/dxmt9/present/dxmt9_presenter.hpp
}  // namespace dxmt9

namespace dxmt9::core {

using u8 = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;
using i32 = std::int32_t;
using f32 = float;
using HRESULT = i32;
using HResult = HRESULT;

constexpr HRESULT S_OK = 0;
constexpr HRESULT S_FALSE = 1;
constexpr HRESULT D3D_OK = 0;
constexpr HRESULT E_NOTIMPL = static_cast<HRESULT>(0x80004001);
constexpr HRESULT E_OUTOFMEMORY = static_cast<HRESULT>(0x8007000e);
constexpr HRESULT D3DERR_INVALIDCALL = static_cast<HRESULT>(0x8876086c);
constexpr HRESULT D3DERR_NOTAVAILABLE = static_cast<HRESULT>(0x8876086a);
constexpr HRESULT D3DERR_DEVICELOST = static_cast<HRESULT>(0x88760868);
constexpr HRESULT D3DERR_DEVICENOTRESET = static_cast<HRESULT>(0x88760869);
constexpr HRESULT D3DERR_NOTFOUND = static_cast<HRESULT>(0x88760866);
constexpr HRESULT S_PRESENT_OCCLUDED = static_cast<HRESULT>(0x08760878);
constexpr HRESULT D3DOK_NOAUTOGEN = static_cast<HRESULT>(0x0876086f);

inline constexpr u32 kMaxAdapters = 4;
inline constexpr u32 kMaxRenderTargets = 4;
inline constexpr u32 kDefaultFrameLatency = 4;
inline constexpr u32 kMaxFrameLatency = 30;
inline constexpr u32 kMaxStreams = 16;
inline constexpr u32 kStreamSourceIndexedData = 0x40000000u;
inline constexpr u32 kStreamSourceInstanceData = 0x80000000u;
inline constexpr u32 kStreamSourceFrequencyMask = 0x3fffffffu;
inline constexpr u32 kMaxFragmentSamplers = 16;
inline constexpr u32 kMaxVertexTextureSamplers = 4;
inline constexpr u32 kVertexTextureSampler0 = kMaxFragmentSamplers;
inline constexpr u32 kMaxTextures = kMaxFragmentSamplers + kMaxVertexTextureSamplers;
inline constexpr u32 kMaxSamplers = kMaxTextures;
inline constexpr u32 kMaxTextureStages = 8;
inline constexpr u32 kMaxLights = 8;
inline constexpr u32 kMaxClipPlanes = 6;
inline constexpr u32 kMaxVertexConstants = 256;
inline constexpr u32 kMaxPixelConstants = 224;
inline constexpr u32 kMaxIntegerConstants = 16;
inline constexpr u32 kMaxBoolConstants = 16;
inline constexpr u32 kMaxStateSlots = 256;
// D3DRS_* uses a sparse 0..255 id space. DeviceState keeps that whole table
// for Set/GetRenderState, but FlatDrawStateRecord only needs a prioritized
// active-entry payload for backend consumers and diagnostics.
inline constexpr u32 kMaxFlatRenderStates = 128;
inline constexpr u32 kMaxTextureStageStates = 64;
// Active public D3DTSS entries occupy 18 ids, plus dxmt9's internal
// TSS_TEXTURE_TYPE key. Keep the DeviceState id space at 64 while storing a
// smaller sorted active-entry set in FlatDrawStateRecord.
inline constexpr u32 kMaxFlatTextureStageStates = 32;
// D3DSAMP_* ordinals occupy 1..13. Keep the identity-mapped state table
// compact while leaving slot 0 and two spare slots inside one bitset word.
inline constexpr u32 kMaxSamplerStates = 16;
// D3DGAMMARAMP carries 256 WORD entries per channel (red/green/blue).
// Pinned here so SwapDesc::gammaRamp and the unix-side present-pass apply
// agree on the entry count without #include-ing <d3d9types.h>.
inline constexpr u32 kMaxGammaRampEntries = 256;
// D3D9 MAXD3DDECLLENGTH is 64 (including the end-marker). Snapshot capacity
// kept fixed at 32 — production fixed-function and shader pipelines emit far
// fewer vertex elements per declaration; the capacity bounds the worst case.
inline constexpr u32 kMaxVertexElements = 32;

struct Handle {
  u64 value = 0;

  constexpr explicit operator bool() const noexcept { return value != 0; }
  friend constexpr bool operator==(const Handle&, const Handle&) = default;
};

struct PsoHandle {
  static constexpr u16 kInvalidSlot = std::numeric_limits<u16>::max();

  u16 slot = kInvalidSlot;
  u16 generation = 0;

  constexpr bool valid() const noexcept { return slot != kInvalidSlot && generation != 0; }

  friend constexpr bool operator==(const PsoHandle&, const PsoHandle&) = default;
};
static_assert(sizeof(PsoHandle) == sizeof(u32),
              "PsoHandle must stay packed for draw-run SoA cache density");

struct DepthStencilHandle {
  static constexpr u16 kInvalidSlot = std::numeric_limits<u16>::max();

  u16 slot = kInvalidSlot;
  u16 generation = 0;

  constexpr bool valid() const noexcept { return slot != kInvalidSlot && generation != 0; }

  friend constexpr bool operator==(const DepthStencilHandle&, const DepthStencilHandle&) = default;
};
static_assert(sizeof(DepthStencilHandle) == sizeof(u32),
              "DepthStencilHandle must stay packed for draw-run SoA cache density");

using BufferHandle = Handle;
using TextureHandle = Handle;
using SurfaceHandle = Handle;
using SwapChainHandle = Handle;

// Queue-local opaque identifier for the per-swapchain Presenter binding.
// CommandQueue encodes the value as (generation << 32) | (slot + 1) so a
// zero value is always the invalid sentinel — never collides with a real
// binding. Callers treat the value as opaque.
//
// PE/unix wire records (`SwapDesc` crossing the bridge) carry only this
// POD identifier; the unix-side queue resolves it back to a Presenter
// pointer + pending drawable token. Keeping the wire pointer-free is the
// codebase convention (`agents/rules/codebase_conventions.rules.md`,
// "Cross-boundary records must be POD, … pointer-free").
struct PresentId {
  u64 value = 0;

  constexpr explicit operator bool() const noexcept { return value != 0; }
  friend constexpr bool operator==(const PresentId&, const PresentId&) = default;
};

enum class Pool : u32 {
  Default,
  Managed,
  SystemMem,
  Scratch,
};

enum class DeviceType : u32 {
  Hal,
  Ref,
  NullRef,
};

enum class PrimitiveType : u32 {
  PointList,
  LineList,
  LineStrip,
  TriangleList,
  TriangleStrip,
  TriangleFan,
};

enum class IndexType : u32 {
  UInt16,
  UInt32,
};

enum class TextureType : u32 {
  TwoD,
  Cube,
  Volume,
  Array2D,
};

enum class TextureOp : u32 {
  Disable = 1,
  SelectArg1 = 2,
  SelectArg2 = 3,
  Modulate = 4,
  Modulate2x = 5,
  Modulate4x = 6,
  Add = 7,
  AddSigned = 8,
  AddSigned2x = 9,
  Subtract = 10,
  AddSmooth = 11,
  DotProduct3 = 24,
  MultiplyAdd = 25,
  Lerp = 26,
  BumpEnvMap = 22,
  BumpEnvMapLuminance = 23,
};

enum class CompareFunc : u32 {
  Never = 1,
  Less = 2,
  Equal = 3,
  LessEqual = 4,
  Greater = 5,
  NotEqual = 6,
  GreaterEqual = 7,
  Always = 8,
};

enum class BlendOp : u32 {
  Add = 1,
  Subtract = 2,
  RevSubtract = 3,
  Min = 4,
  Max = 5,
};

enum class StencilOp : u32 {
  Keep = 1,
  Zero = 2,
  Replace = 3,
  IncrSat = 4,
  DecrSat = 5,
  Invert = 6,
  Incr = 7,
  Decr = 8,
};

enum class BlendFactor : u32 {
  Zero = 1,
  One = 2,
  SrcColor = 3,
  InvSrcColor = 4,
  SrcAlpha = 5,
  InvSrcAlpha = 6,
  DestAlpha = 7,
  InvDestAlpha = 8,
  DestColor = 9,
  InvDestColor = 10,
  SrcAlphaSat = 11,
  BothSrcAlpha = 12,
  BothInvSrcAlpha = 13,
  BlendFactor = 14,
  InvBlendFactor = 15,
};

enum class CullMode : u32 {
  None = 1,
  Cw = 2,
  Ccw = 3,
};

// Exact D3D9 D3DFOGMODE ordinals (FfpLightingSemantics.lean, R-VERIF-32.1).
enum class FogMode : u32 {
  None = 0,
  Exp = 1,
  Exp2 = 2,
  Linear = 3,
};

// Exact D3D9 D3DLIGHTTYPE ordinals (FfpLightingSemantics.lean, R-VERIF-32.1).
enum class LightType : u32 {
  Point = 1,
  Spot = 2,
  Directional = 3,
};

enum class PresentInterval : u32 {
  Immediate = 0,
  Default = 1,
  Two = 2,
};

enum class MultiSampleType : u32 {
  None = 1,
  Two = 2,
  Four = 4,
  Eight = 8,
};

enum class QueryType : u32 {
  Event,
  Occlusion,
  Timestamp,
  TimestampDisjoint,
  TimestampFreq,
  VCache,
};

struct VCacheQueryData {
  u32 pattern = 0x48434143u;  // FOURCC 'CACH'
  u32 optMethod = 1u;         // Longest strips / vertex cache optimization
  u32 cacheSize = 24u;        // Post-transform vertex cache entries
  u32 magicNumber = 20u;      // Strip restart threshold
};

inline constexpr VCacheQueryData kDefaultVCacheQueryData{};

enum class StateBlockType : u32 {
  Recorded = 0,
  All = 1,
  PixelState = 2,
  VertexState = 3,
};

enum class Format : u32 {
  Unknown,
  A8R8G8B8,
  X8R8G8B8,
  A8B8G8R8,
  X8B8G8R8,
  R5G6B5,
  A1R5G5B5,
  X1R5G5B5,
  A4R4G4B4,
  A8,
  R8G8B8,
  A16B16G16R16F,
  A32B32G32R32F,
  G16R16F,
  R16F,
  G32R32F,
  R32F,
  A16B16G16R16,
  // 4x16-bit SIGNED normalized bump/color format. D3DFMT_Q16W16V16U16
  // (code 110). Mirrors the unsigned A16B16G16R16 but is backed by the
  // signed Metal pixel format MTLPixelFormatRGBA16Snorm. See
  // specs/d3d9/gap_d3d9.md §C.12 #7.
  Q16W16V16U16,
  G16R16,
  A2R10G10B10,
  A2B10G10R10,
  L8,
  L16,
  A8L8,
  // Palettized D3D9 formats. Runtime D3D9 texture sampling is implemented
  // by the PE/C palettized shadow path, which expands indices into an
  // A8R8G8B8 backing texture. These enum values exist so D3DFMT_A8P8/P8 are
  // no longer collapsed to Unknown in generic format mapping; direct core
  // storage remains classified unsupported.
  A8P8,
  P8,
  V8U8,
  Q8W8V8U8,
  V16U16,
  CxV8U8,
  DXT1,
  DXT2,
  DXT3,
  DXT4,
  DXT5,
  ATI1,
  BC4,
  ATI2,
  BC5,
  D24S8,
  D24X8,
  D16,
  D32,
  D32F_LOCKABLE,
  // Lockable 32-bit depth. D3DFMT_D32_LOCKABLE (code 84). Metal has no
  // 32-bit-int depth pixel format, so this mirrors D32F_LOCKABLE onto
  // MTLPixelFormatDepth32Float. See specs/d3d9/gap_d3d9.md §C.12 #7.
  D32_LOCKABLE,
  D16_LOCKABLE,
  D15S1,
  D24X4S4,
  D24FS8,
  S8_LOCKABLE,
  // Vendor pseudo-format. FOURCC 'INTZ' (0x5A544E49). A depth-stencil
  // texture that is also sampleable as a single-channel R32F-equivalent
  // shader resource. UE3/UE4-era titles depend on it for SSAO / DoF.
  // Backed by MTLPixelFormatDepth32Float; sampled returns depth in .r.
  // See specs/d3d9/gap_d3d9.md §C.5.
  INTZ,
  // Vendor depth-as-texture pseudo-formats. FOURCC 'DF16' (0x36314644)
  // and 'DF24' (0x34324644). Like INTZ, these expose a depth-stencil
  // texture that is also sampleable as a single-channel shader resource;
  // shadow-mapping titles depend on them. DF16 is 16-bit depth (backed by
  // MTLPixelFormatDepth16Unorm); DF24 is 24-bit depth which has no direct
  // Metal equivalent, so it mirrors INTZ onto MTLPixelFormatDepth32Float.
  // See specs/d3d9/gap_d3d9.md §C.5.
  DF16,
  DF24,
  // Vendor FOURCC pseudo-formats — classification only (the runtime
  // behaviour is wired by separate follow-up agents). Enumerator names
  // avoid the `NULL` macro. See specs/d3d9/formats/requirements.md
  // R-FORMAT-11..14.
  //
  // RESZ (FOURCC 'RESZ', 0x5A534552) — R-FORMAT-11. Optional *command*
  // pseudo-format that triggers an MSAA depth resolve into a bound INTZ
  // texture. Carries no storage; classified RT-incapable so it is only a
  // command surface. The resolve trigger is a follow-up agent.
  Resz,
  // NULL (FOURCC 'NULL', 0x4C4C554E) — R-FORMAT-12. Null render-target
  // pseudo-format with no color storage, used for depth/stencil-only
  // passes. Classified render-target capable so CheckDeviceFormat with
  // D3DUSAGE_RENDERTARGET succeeds; the colorless render-pass behaviour
  // (no color writes / Lock -> INVALIDCALL) is a follow-up agent.
  NullRt,
  // ATOC (FOURCC 'ATOC', 0x434F5441) — R-FORMAT-13. Alpha-to-coverage
  // is a cross-vendor render-state hack, not a creatable format; this
  // enumerator only lets CheckDeviceFormat report support consistently.
  // The render-state alpha-to-coverage behaviour is a follow-up agent.
  Atoc,
  // NVDB (FOURCC 'NVDB', 0x4244564E) — R-FORMAT-14. Probes the NVIDIA
  // depth-bounds-test cap. Metal has no depth-bounds test, so this is
  // classified Unsupported -> CheckDeviceFormat returns NOTAVAILABLE.
  // No Metal pixel format. Classified explicitly so it cannot slip
  // through as an ordinary color format (R-FORMAT-7).
  Nvdb,
  // RAWZ (FOURCC 'RAWZ', 0x5A574152). Vendor depth-readback probe with no
  // Metal equivalent; classified Unsupported -> NOTAVAILABLE, explicitly
  // so it cannot slip through as an ordinary color format (R-FORMAT-7).
  Rawz,
  // Standard D3D9 YUV offscreen-plain video formats decoded via BT.601
  // limited-range StretchRect fragment shaders.
  YV12,
  NV12,
  YUY2,
  UYVY,
  INDEX16,
  INDEX32,
  X4R4G4B4,
  A4L4,
  L6V5U5,
  X8L8V8U8,
};

[[nodiscard]] inline constexpr bool isPlanarYuvFormat(Format format) noexcept {
  return format == Format::YV12 || format == Format::NV12;
}

[[nodiscard]] inline constexpr bool isPackedYuvFormat(Format format) noexcept {
  return format == Format::YUY2 || format == Format::UYVY;
}

[[nodiscard]] inline constexpr bool isYuvFormat(Format format) noexcept {
  return isPlanarYuvFormat(format) || isPackedYuvFormat(format);
}

enum class BackendPixelFormat : u32 {
  Unknown,
  BGRA8Unorm,
  RGBA8Unorm,
  B5G6R5Unorm,
  BGR5A1Unorm,
  ABGR4Unorm,
  A8Unorm,
  RGBA16Float,
  RGBA32Float,
  RG16Float,
  R16Float,
  RG32Float,
  R32Float,
  RGBA16Unorm,
  RGBA16Snorm,
  RG16Unorm,
  RGB10A2Unorm,
  BGR10A2Unorm,
  R8Unorm,
  R16Unorm,
  RG8Unorm,
  RG8Snorm,
  RGBA8Snorm,
  RG16Snorm,
  BC1_RGBA,
  BC2_RGBA,
  BC3_RGBA,
  BC4_RUnorm,
  BC5_RGUnorm,
  Depth24Unorm_Stencil8,
  Depth32Float,
  Depth32Float_Stencil8,
  Depth16Unorm,
};

enum class FormatClass {
  Required,
  Optional,
  Unsupported,
};

inline constexpr u32 UsageTexture = 1u << 0;
inline constexpr u32 UsageRenderTarget = 1u << 1;
inline constexpr u32 UsageDepthStencil = 1u << 2;
inline constexpr u32 UsageDynamic = 1u << 3;
inline constexpr u32 UsageAutoGenMipmap = 1u << 4;
inline constexpr u32 UsageVertexBuffer = 1u << 5;
inline constexpr u32 UsageIndexBuffer = 1u << 6;
inline constexpr u32 UsageWriteOnly = 1u << 7;
inline constexpr u32 UsageDiscard = 1u << 8;
inline constexpr u32 UsageNoOverwrite = 1u << 9;
inline constexpr u32 UsageQueryPostPixelShaderBlending = 1u << 10;
inline constexpr u32 UsageReadOnly = 1u << 11;

inline constexpr u32 RS_DITHER_ENABLE = 26;
inline constexpr u32 RS_CLIPPING = 136;
inline constexpr u32 RS_TWEEN_FACTOR = 170;
inline constexpr u32 RS_SHADE_MODE = 9;
inline constexpr u32 RS_LIGHTING = 137;

enum class ShadeMode : u32 {
  Flat = 1,
  Gouraud = 2,
  Phong = 3,
};
inline constexpr u32 RS_SPECULAR_ENABLE = 29;
inline constexpr u32 RS_NORMALIZE_NORMALS = 143;
inline constexpr u32 RS_FOG_TABLE_MODE = 35;
inline constexpr u32 RS_FOG_FROM_VERTEX = 140;
inline constexpr u32 RS_RANGE_FOG = 48;
inline constexpr u32 RS_ALPHA_TEST_ENABLE = 15;
inline constexpr u32 RS_ALPHA_FUNC = 25;
inline constexpr u32 RS_ALPHA_REF = 24;
inline constexpr u32 RS_MULTISAMPLE_MASK = 162;
inline constexpr u32 RS_FOG_ENABLE = 28;
inline constexpr u32 RS_FOG_COLOR = 34;
inline constexpr u32 RS_FOG_START = 36;
inline constexpr u32 RS_FOG_END = 37;
inline constexpr u32 RS_FOG_DENSITY = 38;
inline constexpr u32 RS_AMBIENT = 139;
inline constexpr u32 RS_LOCAL_VIEWER = 142;
inline constexpr u32 RS_DIFFUSE_MATERIAL_SOURCE = 145;
inline constexpr u32 RS_SPECULAR_MATERIAL_SOURCE = 146;
inline constexpr u32 RS_AMBIENT_MATERIAL_SOURCE = 147;
inline constexpr u32 RS_EMISSIVE_MATERIAL_SOURCE = 148;
inline constexpr u32 RS_VERTEX_BLEND = 151;
inline constexpr u32 RS_CLIP_PLANE_ENABLE = 152;
inline constexpr u32 RS_POINTSIZE = 154;
inline constexpr u32 RS_POINTSIZE_MIN = 155;
inline constexpr u32 RS_POINT_SPRITE_ENABLE = 156;
inline constexpr u32 RS_POINT_SCALE_ENABLE = 157;
inline constexpr u32 RS_POINTSCALE_A = 158;
inline constexpr u32 RS_POINTSCALE_B = 159;
inline constexpr u32 RS_POINTSCALE_C = 160;
inline constexpr u32 RS_POINTSIZE_MAX = 166;

// R-FORMAT-11 — RESZ MSAA depth-resolve trigger. RESZ is a *command*, not
// storage: an app requests a multisample depth resolve into the bound INTZ
// depth texture by writing this exact sentinel to D3DRS_POINTSIZE
// (D3D9 code 154) while the multisampled depth surface is bound as a
// texture. Any non-sentinel D3DRS_POINTSIZE write keeps its ordinary
// point-size meaning. See specs/d3d9/formats/{requirements,spec}.md.
inline constexpr u32 kReszDepthResolveSentinel = 0x7FA05000u;

// Pure value transform: true iff this SetRenderState(key, value) write is the
// RESZ depth-resolve trigger and must NOT be treated as a point size. Both the
// key (RS_POINTSIZE) and the exact sentinel value must match.
inline constexpr bool isReszDepthResolveSentinel(u32 key, u32 value) {
  return key == RS_POINTSIZE && value == kReszDepthResolveSentinel;
}

inline constexpr u32 RS_INDEXED_VERTEX_BLEND_ENABLE = 167;
inline constexpr u32 RS_CULL_MODE = 22;
inline constexpr u32 RS_FILL_MODE = 8;
inline constexpr u32 RS_Z_WRITE_ENABLE = 14;
inline constexpr u32 RS_Z_FUNC = 23;
inline constexpr u32 RS_SRC_BLEND = 19;
inline constexpr u32 RS_DEST_BLEND = 20;
inline constexpr u32 RS_BLEND_OP = 171;
inline constexpr u32 RS_SCISSOR_TEST_ENABLE = 174;
inline constexpr u32 RS_COLOR_WRITE_ENABLE = 168;
inline constexpr u32 RS_COLOR_WRITE_ENABLE1 = 190;
inline constexpr u32 RS_COLOR_WRITE_ENABLE2 = 191;
inline constexpr u32 RS_COLOR_WRITE_ENABLE3 = 192;
inline constexpr u32 RS_Z_ENABLE = 7;
inline constexpr u32 RS_ALPHABLEND_ENABLE = 27;
inline constexpr u32 RS_BLEND_FACTOR = 193;
inline constexpr u32 RS_SRGB_WRITE_ENABLE = 194;
inline constexpr u32 RS_SEPARATE_ALPHA_BLEND_ENABLE = 206;
inline constexpr u32 RS_SRC_BLEND_ALPHA = 207;
inline constexpr u32 RS_DEST_BLEND_ALPHA = 208;
inline constexpr u32 RS_BLEND_OP_ALPHA = 209;
inline constexpr u32 RS_STENCIL_ENABLE = 52;
inline constexpr u32 RS_STENCIL_FUNC = 56;
inline constexpr u32 RS_STENCIL_FAIL = 53;
inline constexpr u32 RS_STENCIL_ZFAIL = 54;
inline constexpr u32 RS_STENCIL_PASS = 55;
inline constexpr u32 RS_STENCIL_REF = 57;
inline constexpr u32 RS_STENCIL_MASK = 58;
inline constexpr u32 RS_STENCIL_WRITEMASK = 59;
// D3DRS_TWOSIDEDSTENCILMODE = 185. When non-zero, BACK faces use the CCW
// stencil ops/func (slots 186-189) instead of mirroring the front-face
// ops (slots 53-56). D3D9 has no per-face stencil reference or read/write
// mask, so those stay shared across both faces.
inline constexpr u32 RS_TWO_SIDED_STENCIL_MODE = 185;
inline constexpr u32 RS_STENCIL_CCW_FUNC = 189;
inline constexpr u32 RS_STENCIL_CCW_FAIL = 186;
inline constexpr u32 RS_STENCIL_CCW_ZFAIL = 187;
inline constexpr u32 RS_STENCIL_CCW_PASS = 188;
inline constexpr u32 RS_STENCIL_CCW_REF = RS_STENCIL_REF;
inline constexpr u32 RS_STENCIL_CCW_MASK = RS_STENCIL_MASK;
inline constexpr u32 RS_STENCIL_CCW_WRITEMASK = RS_STENCIL_WRITEMASK;
inline constexpr u32 RS_TEXTURE_FACTOR = 60;
inline constexpr u32 RS_DEPTH_BIAS = 195;
inline constexpr u32 RS_SLOPE_SCALE_DEPTH_BIAS = 175;

// D3DRS_WRAP0..15 (texture-coordinate cylindrical wrap enable, R-CORE-3.9).
// Enabled wrap has no Metal equivalent and is an accepted no-op: dxmt9 does
// NOT implement wrapping. These values are shadowed only so SetRenderState /
// GetRenderState round-trips them like any other render state (default 0 =
// disabled is correct). Do not wire a backend consumer to these.
// D3D9 splits the range: WRAP0..7 = 128..135, WRAP8..15 = 198..205
// (see ~/workspaces/wine/include/d3d9types.h).
inline constexpr u32 RS_WRAP0 = 128;
inline constexpr u32 RS_WRAP1 = 129;
inline constexpr u32 RS_WRAP2 = 130;
inline constexpr u32 RS_WRAP3 = 131;
inline constexpr u32 RS_WRAP4 = 132;
inline constexpr u32 RS_WRAP5 = 133;
inline constexpr u32 RS_WRAP6 = 134;
inline constexpr u32 RS_WRAP7 = 135;
inline constexpr u32 RS_WRAP8 = 198;
inline constexpr u32 RS_WRAP9 = 199;
inline constexpr u32 RS_WRAP10 = 200;
inline constexpr u32 RS_WRAP11 = 201;
inline constexpr u32 RS_WRAP12 = 202;
inline constexpr u32 RS_WRAP13 = 203;
inline constexpr u32 RS_WRAP14 = 204;
inline constexpr u32 RS_WRAP15 = 205;

// Alpha-to-coverage render-state hack (R-FORMAT-13). D3D9 has no creatable
// A2C state; titles enable it by writing the cross-vendor FOURCC token
// MAKEFOURCC('A','T','O','C') to D3DRS_ADAPTIVETESS_Y (code 181, see
// ~/workspaces/wine/include/d3d9types.h) and disable it by writing 0. The
// ATI A2M1 / A2M0 tokens are accepted as enable / disable aliases. Any other
// value reverts D3DRS_ADAPTIVETESS_Y to its ordinary (no-op) meaning. The
// detected enable/disable folds into the PSO key (`alphaToCoverage`) and the
// backend sets Metal `alphaToCoverageEnabled` accordingly.
inline constexpr u32 RS_ADAPTIVETESS_Y = 181;
inline constexpr u32 kFourCcAtoc = 0x434F5441u;  // 'ATOC' (little-endian byte order)
inline constexpr u32 kFourCcA2M1 = 0x314D3241u;  // 'A2M1' enable token (ATI D3DRS_POINTSIZE)
inline constexpr u32 kFourCcA2M0 = 0x304D3241u;  // 'A2M0' disable token (ATI D3DRS_POINTSIZE)
inline constexpr u32 kFourCcInst = 0x54534E49u;  // 'INST' SM2.0 instancing token (D3DRS_POINTSIZE)
inline constexpr u32 kFourCcCent = 0x544E4543u;  // 'CENT' centroid sampling token (D3DRS_POINTSIZE)
inline constexpr u32 kFourCcReszTrigger =
    0x7fa05000u;  // 'RESZ' depth resolve trigger (D3DRS_POINTSIZE)

inline constexpr bool isAlphaToCoverageEnabled(u32 adaptiveTessY, u32 pointSize) noexcept {
  return adaptiveTessY == kFourCcAtoc || adaptiveTessY == kFourCcA2M1 || pointSize == kFourCcA2M1;
}

inline constexpr bool isPointSizeSpecialToken(u32 pointSize) noexcept {
  return pointSize == kFourCcA2M1 || pointSize == kFourCcA2M0 || pointSize == kFourCcInst ||
         pointSize == kFourCcCent || pointSize == kFourCcReszTrigger;
}
// ATI FETCH4 uses the sampler's MIPMAPLODBIAS DWORD as an out-of-band
// selector. Keep these values separate from numeric LOD-bias handling.
inline constexpr u32 kFourCcGet4 = 0x34544547u;  // 'GET4'
inline constexpr u32 kFourCcGet1 = 0x31544547u;  // 'GET1'
inline constexpr u32 kFourCcYv12 = 0x32315659u;  // 'YV12'
inline constexpr u32 kFourCcNv12 = 0x3231564Eu;  // 'NV12'
inline constexpr u32 kFourCcYuy2 = 0x32595559u;  // 'YUY2'
inline constexpr u32 kFourCcUyvy = 0x59565955u;  // 'UYVY'

inline constexpr u32 TSS_COLOR_OP = 1;
inline constexpr u32 TSS_COLOR_ARG1 = 2;
inline constexpr u32 TSS_COLOR_ARG2 = 3;
inline constexpr u32 TSS_ALPHA_OP = 4;
inline constexpr u32 TSS_ALPHA_ARG1 = 5;
inline constexpr u32 TSS_ALPHA_ARG2 = 6;
inline constexpr u32 TSS_BUMPENVMAT00 = 7;
inline constexpr u32 TSS_BUMPENVMAT01 = 8;
inline constexpr u32 TSS_BUMPENVMAT10 = 9;
inline constexpr u32 TSS_BUMPENVMAT11 = 10;
// Triadic third-argument slots — D3DTSS_COLORARG0 (26) / D3DTSS_ALPHAARG0
// (27), read by the triadic ops D3DTOP_MULTIPLYADD (25) and D3DTOP_LERP
// (26). gap_d3d9 §B.10#10 / §B.2.
inline constexpr u32 TSS_COLOR_ARG0 = 26;
inline constexpr u32 TSS_ALPHA_ARG0 = 27;
inline constexpr u32 TSS_RESULT_ARG = 28;
inline constexpr u32 TSS_TEXCOORD_INDEX = 11;
inline constexpr u32 TSS_BUMPENVLSCALE = 22;
inline constexpr u32 TSS_BUMPENVLOFFSET = 23;
inline constexpr u32 TSS_TEXTURE_TRANSFORM_FLAGS = 24;
inline constexpr u32 TSS_CONSTANT = 32;      // D3DTSS_CONSTANT.
inline constexpr u32 TSS_TEXTURE_TYPE = 63;  // Internal shader-source texture kind key.

inline constexpr u32 SAMP_ADDRESS_U = 1;
inline constexpr u32 SAMP_ADDRESS_V = 2;
inline constexpr u32 SAMP_ADDRESS_W = 3;
inline constexpr u32 SAMP_BORDER_COLOR = 4;  // D3DSAMP_BORDERCOLOR — must match
                                             // d3d9types.h identity mapping;
                                             // PE shadow `samplerStateSlot`
                                             // routes by D3DSAMPLERSTATETYPE
                                             // numeric value directly.
inline constexpr u32 SAMP_MAG_FILTER = 5;
inline constexpr u32 SAMP_MIN_FILTER = 6;
inline constexpr u32 SAMP_MIP_FILTER = 7;
inline constexpr u32 SAMP_MIPMAP_LOD_BIAS = 8;
inline constexpr u32 SAMP_MAX_MIP_LEVEL = 9;  // D3DSAMP_MAXMIPLEVEL — clamps
                                              // the sampled mip from above
                                              // (most-detailed level); combined
                                              // with IDirect3DBaseTexture9::SetLOD
                                              // as max(SetLOD, MAXMIPLEVEL) when
                                              // building the Metal sampler
                                              // `lod_min_clamp`.
inline constexpr u32 SAMP_MAX_ANISOTROPY = 10;
inline constexpr u32 SAMP_SRGB_TEXTURE = 11;
inline constexpr u32 SAMP_ELEMENT_INDEX = 12;
inline constexpr u32 SAMP_DMAP_OFFSET = 13;

// `samplerStateSlot` in `d3d9_pe_state_shadow.hpp` identity-maps
// `D3DSAMPLERSTATETYPE` to the canonical record's slot index, so each
// `SAMP_*` constant above must equal the public `D3DSAMP_*` ordinal. The
// asserts below lock that contract — a silent off-by-one (regression seen
// for `SAMP_BORDER_COLOR = 15` instead of 4) made every border-color
// sampler read slot 15 (never written) so border sampling effectively
// rendered black regardless of the app's chosen color.
static_assert(SAMP_ADDRESS_U == 1, "D3DSAMP_ADDRESSU = 1");
static_assert(SAMP_ADDRESS_V == 2, "D3DSAMP_ADDRESSV = 2");
static_assert(SAMP_ADDRESS_W == 3, "D3DSAMP_ADDRESSW = 3");
static_assert(SAMP_BORDER_COLOR == 4, "D3DSAMP_BORDERCOLOR = 4");
static_assert(SAMP_MAG_FILTER == 5, "D3DSAMP_MAGFILTER = 5");
static_assert(SAMP_MIN_FILTER == 6, "D3DSAMP_MINFILTER = 6");
static_assert(SAMP_MIP_FILTER == 7, "D3DSAMP_MIPFILTER = 7");
static_assert(SAMP_MIPMAP_LOD_BIAS == 8, "D3DSAMP_MIPMAPLODBIAS = 8");
static_assert(SAMP_MAX_MIP_LEVEL == 9, "D3DSAMP_MAXMIPLEVEL = 9");
static_assert(SAMP_MAX_ANISOTROPY == 10, "D3DSAMP_MAXANISOTROPY = 10");
static_assert(SAMP_SRGB_TEXTURE == 11, "D3DSAMP_SRGBTEXTURE = 11");
static_assert(SAMP_ELEMENT_INDEX == 12, "D3DSAMP_ELEMENTINDEX = 12");
static_assert(SAMP_DMAP_OFFSET == 13, "D3DSAMP_DMAPOFFSET = 13");
static_assert(SAMP_DMAP_OFFSET < kMaxSamplerStates,
              "SamplerStateTable must contain every D3DSAMP_* ordinal");

// Compile-time pins locking core constants against the SSOT generated from
// formal/specs/d3d9_api_constants.toml (shared with Lean 4 and PE SDK asserts).
static_assert(UsageTexture == ::dxmt9::api_constants::kCoreUsageTexture);
static_assert(UsageRenderTarget == ::dxmt9::api_constants::kCoreUsageRenderTarget);
static_assert(UsageDepthStencil == ::dxmt9::api_constants::kCoreUsageDepthStencil);
static_assert(UsageDynamic == ::dxmt9::api_constants::kCoreUsageDynamic);
static_assert(UsageAutoGenMipmap == ::dxmt9::api_constants::kCoreUsageAutoGenMipmap);
static_assert(UsageVertexBuffer == ::dxmt9::api_constants::kCoreUsageVertexBuffer);
static_assert(UsageIndexBuffer == ::dxmt9::api_constants::kCoreUsageIndexBuffer);
static_assert(UsageWriteOnly == ::dxmt9::api_constants::kCoreUsageWriteOnly);
static_assert(UsageDiscard == ::dxmt9::api_constants::kCoreUsageDiscard);
static_assert(UsageNoOverwrite == ::dxmt9::api_constants::kCoreUsageNoOverwrite);
static_assert(UsageQueryPostPixelShaderBlending ==
              ::dxmt9::api_constants::kCoreUsageQueryPostPixelShaderBlending);
static_assert(UsageReadOnly == ::dxmt9::api_constants::kCoreUsageReadOnly);
static_assert(RS_Z_ENABLE == ::dxmt9::api_constants::kD3DRS_ZENABLE);
static_assert(RS_FILL_MODE == ::dxmt9::api_constants::kD3DRS_FILLMODE);
static_assert(RS_SHADE_MODE == ::dxmt9::api_constants::kD3DRS_SHADEMODE);
static_assert(RS_Z_WRITE_ENABLE == ::dxmt9::api_constants::kD3DRS_ZWRITEENABLE);
static_assert(RS_ALPHA_TEST_ENABLE == ::dxmt9::api_constants::kD3DRS_ALPHATESTENABLE);
static_assert(RS_SRC_BLEND == ::dxmt9::api_constants::kD3DRS_SRCBLEND);
static_assert(RS_DEST_BLEND == ::dxmt9::api_constants::kD3DRS_DESTBLEND);
static_assert(RS_CULL_MODE == ::dxmt9::api_constants::kD3DRS_CULLMODE);
static_assert(RS_Z_FUNC == ::dxmt9::api_constants::kD3DRS_ZFUNC);
static_assert(RS_ALPHA_REF == ::dxmt9::api_constants::kD3DRS_ALPHAREF);
static_assert(RS_ALPHA_FUNC == ::dxmt9::api_constants::kD3DRS_ALPHAFUNC);
static_assert(RS_ALPHABLEND_ENABLE == ::dxmt9::api_constants::kD3DRS_ALPHABLENDENABLE);
static_assert(RS_STENCIL_ENABLE == ::dxmt9::api_constants::kD3DRS_STENCILENABLE);
static_assert(RS_STENCIL_FAIL == ::dxmt9::api_constants::kD3DRS_STENCILFAIL);
static_assert(RS_STENCIL_ZFAIL == ::dxmt9::api_constants::kD3DRS_STENCILZFAIL);
static_assert(RS_STENCIL_PASS == ::dxmt9::api_constants::kD3DRS_STENCILPASS);
static_assert(RS_STENCIL_FUNC == ::dxmt9::api_constants::kD3DRS_STENCILFUNC);
static_assert(RS_STENCIL_REF == ::dxmt9::api_constants::kD3DRS_STENCILREF);
static_assert(RS_STENCIL_MASK == ::dxmt9::api_constants::kD3DRS_STENCILMASK);
static_assert(RS_STENCIL_WRITEMASK == ::dxmt9::api_constants::kD3DRS_STENCILWRITEMASK);
static_assert(RS_TEXTURE_FACTOR == ::dxmt9::api_constants::kD3DRS_TEXTUREFACTOR);
static_assert(RS_COLOR_WRITE_ENABLE == ::dxmt9::api_constants::kD3DRS_COLORWRITEENABLE);
static_assert(RS_COLOR_WRITE_ENABLE1 == ::dxmt9::api_constants::kD3DRS_COLORWRITEENABLE1);
static_assert(RS_COLOR_WRITE_ENABLE2 == ::dxmt9::api_constants::kD3DRS_COLORWRITEENABLE2);
static_assert(RS_COLOR_WRITE_ENABLE3 == ::dxmt9::api_constants::kD3DRS_COLORWRITEENABLE3);
static_assert(RS_BLEND_OP == ::dxmt9::api_constants::kD3DRS_BLENDOP);
static_assert(RS_SCISSOR_TEST_ENABLE == ::dxmt9::api_constants::kD3DRS_SCISSORTESTENABLE);
static_assert(RS_SLOPE_SCALE_DEPTH_BIAS == ::dxmt9::api_constants::kD3DRS_SLOPESCALEDEPTHBIAS);
static_assert(RS_TWO_SIDED_STENCIL_MODE == ::dxmt9::api_constants::kD3DRS_TWOSIDEDSTENCILMODE);
static_assert(RS_STENCIL_CCW_FAIL == ::dxmt9::api_constants::kD3DRS_CCW_STENCILFAIL);
static_assert(RS_STENCIL_CCW_ZFAIL == ::dxmt9::api_constants::kD3DRS_CCW_STENCILZFAIL);
static_assert(RS_STENCIL_CCW_PASS == ::dxmt9::api_constants::kD3DRS_CCW_STENCILPASS);
static_assert(RS_STENCIL_CCW_FUNC == ::dxmt9::api_constants::kD3DRS_CCW_STENCILFUNC);
static_assert(RS_BLEND_FACTOR == ::dxmt9::api_constants::kD3DRS_BLENDFACTOR);
static_assert(RS_SRGB_WRITE_ENABLE == ::dxmt9::api_constants::kD3DRS_SRGBWRITEENABLE);
static_assert(RS_DEPTH_BIAS == ::dxmt9::api_constants::kD3DRS_DEPTHBIAS);
static_assert(RS_SEPARATE_ALPHA_BLEND_ENABLE ==
              ::dxmt9::api_constants::kD3DRS_SEPARATEALPHABLENDENABLE);
static_assert(RS_SRC_BLEND_ALPHA == ::dxmt9::api_constants::kD3DRS_SRCBLENDALPHA);
static_assert(RS_DEST_BLEND_ALPHA == ::dxmt9::api_constants::kD3DRS_DESTBLENDALPHA);
static_assert(RS_BLEND_OP_ALPHA == ::dxmt9::api_constants::kD3DRS_BLENDOPALPHA);
static_assert(TSS_COLOR_OP == ::dxmt9::api_constants::kD3DTSS_COLOROP);
static_assert(TSS_COLOR_ARG1 == ::dxmt9::api_constants::kD3DTSS_COLORARG1);
static_assert(TSS_COLOR_ARG2 == ::dxmt9::api_constants::kD3DTSS_COLORARG2);
static_assert(TSS_ALPHA_OP == ::dxmt9::api_constants::kD3DTSS_ALPHAOP);
static_assert(TSS_ALPHA_ARG1 == ::dxmt9::api_constants::kD3DTSS_ALPHAARG1);
static_assert(TSS_ALPHA_ARG2 == ::dxmt9::api_constants::kD3DTSS_ALPHAARG2);
static_assert(TSS_TEXCOORD_INDEX == ::dxmt9::api_constants::kD3DTSS_TEXCOORDINDEX);
static_assert(TSS_TEXTURE_TRANSFORM_FLAGS == ::dxmt9::api_constants::kD3DTSS_TEXTURETRANSFORMFLAGS);
static_assert(TSS_COLOR_ARG0 == ::dxmt9::api_constants::kD3DTSS_COLORARG0);
static_assert(TSS_ALPHA_ARG0 == ::dxmt9::api_constants::kD3DTSS_ALPHAARG0);
static_assert(TSS_RESULT_ARG == ::dxmt9::api_constants::kD3DTSS_RESULTARG);
static_assert(TSS_CONSTANT == ::dxmt9::api_constants::kD3DTSS_CONSTANT);
static_assert(SAMP_ADDRESS_U == ::dxmt9::api_constants::kD3DSAMP_ADDRESSU);
static_assert(SAMP_ADDRESS_V == ::dxmt9::api_constants::kD3DSAMP_ADDRESSV);
static_assert(SAMP_ADDRESS_W == ::dxmt9::api_constants::kD3DSAMP_ADDRESSW);
static_assert(SAMP_BORDER_COLOR == ::dxmt9::api_constants::kD3DSAMP_BORDERCOLOR);
static_assert(SAMP_MAG_FILTER == ::dxmt9::api_constants::kD3DSAMP_MAGFILTER);
static_assert(SAMP_MIN_FILTER == ::dxmt9::api_constants::kD3DSAMP_MINFILTER);
static_assert(SAMP_MIP_FILTER == ::dxmt9::api_constants::kD3DSAMP_MIPFILTER);
static_assert(SAMP_MIPMAP_LOD_BIAS == ::dxmt9::api_constants::kD3DSAMP_MIPMAPLODBIAS);
static_assert(SAMP_MAX_MIP_LEVEL == ::dxmt9::api_constants::kD3DSAMP_MAXMIPLEVEL);
static_assert(SAMP_MAX_ANISOTROPY == ::dxmt9::api_constants::kD3DSAMP_MAXANISOTROPY);
static_assert(SAMP_SRGB_TEXTURE == ::dxmt9::api_constants::kD3DSAMP_SRGBTEXTURE);
static_assert(SAMP_ELEMENT_INDEX == ::dxmt9::api_constants::kD3DSAMP_ELEMENTINDEX);
static_assert(SAMP_DMAP_OFFSET == ::dxmt9::api_constants::kD3DSAMP_DMAPOFFSET);
static_assert(static_cast<u32>(TextureOp::Disable) == ::dxmt9::api_constants::kD3DTOP_DISABLE);
static_assert(static_cast<u32>(TextureOp::Modulate) == ::dxmt9::api_constants::kD3DTOP_MODULATE);
static_assert(static_cast<u32>(TextureOp::BumpEnvMap) ==
              ::dxmt9::api_constants::kD3DTOP_BUMPENVMAP);
static_assert(static_cast<u32>(TextureOp::BumpEnvMapLuminance) ==
              ::dxmt9::api_constants::kD3DTOP_BUMPENVMAPLUMINANCE);
static_assert(static_cast<u32>(CompareFunc::Never) == ::dxmt9::api_constants::kD3DCMP_NEVER);
static_assert(static_cast<u32>(CompareFunc::LessEqual) ==
              ::dxmt9::api_constants::kD3DCMP_LESSEQUAL);
static_assert(static_cast<u32>(CompareFunc::Always) == ::dxmt9::api_constants::kD3DCMP_ALWAYS);
static_assert(static_cast<u32>(BlendFactor::Zero) == ::dxmt9::api_constants::kD3DBLEND_ZERO);
static_assert(static_cast<u32>(BlendFactor::One) == ::dxmt9::api_constants::kD3DBLEND_ONE);
static_assert(static_cast<u32>(BlendOp::Add) == ::dxmt9::api_constants::kD3DBLENDOP_ADD);
static_assert(static_cast<u32>(CullMode::None) == ::dxmt9::api_constants::kD3DCULL_NONE);
static_assert(static_cast<u32>(CullMode::Cw) == ::dxmt9::api_constants::kD3DCULL_CW);
static_assert(static_cast<u32>(CullMode::Ccw) == ::dxmt9::api_constants::kD3DCULL_CCW);
static_assert(static_cast<u32>(ShadeMode::Flat) == ::dxmt9::api_constants::kD3DSHADE_FLAT);
static_assert(static_cast<u32>(ShadeMode::Gouraud) == ::dxmt9::api_constants::kD3DSHADE_GOURAUD);
static_assert(static_cast<u32>(ShadeMode::Phong) == ::dxmt9::api_constants::kD3DSHADE_PHONG);

inline constexpr u32 QUERY_GETDATA_FLUSH = 1u << 0;

// Canonical transform-slot layout. World matrices occupy a contiguous block
// of `kMaxWorldMatrices` (256) entries starting at XFORM_WORLD_BASE so the
// D3D9 `D3DTS_WORLDMATRIX(i)` range (i ∈ [0, 255]) round-trips through
// `SetTransform`/`GetTransform` without truncation. Wine caps the HW indexed
// vertex-blend matrix index at `MAX_VERTEX_BLEND_MATRIX_INDEX = 255`; the
// FFP path is separately capped at `MAX_VERTEX_BLEND_MATRICES = 4`, so the
// FFP shader-source generator in `src/dxmt9/shader/dxmt9_ffp_shaders.cpp` only
// reads the first four entries even though storage spans the full block.
// Memory cost: 256 * sizeof(Matrix4x4) = 16 KB in the transform-storage
// array per DeviceState — acceptable for a single per-device record.
inline constexpr u32 XFORM_WORLD_BASE = 1;
inline constexpr u32 kMaxWorldMatrices = 256;
inline constexpr u32 XFORM_VIEW = XFORM_WORLD_BASE + kMaxWorldMatrices;
inline constexpr u32 XFORM_PROJECTION = XFORM_VIEW + 1;
inline constexpr u32 XFORM_TEXTURE_BASE = XFORM_PROJECTION + 1;
inline constexpr u32 kMaxTransformSlots = XFORM_TEXTURE_BASE + kMaxTextureStages;

inline constexpr u32 MAX_TEXTURE_STAGE_INDEX = 7;

struct Rect {
  i32 left = 0;
  i32 top = 0;
  i32 right = 0;
  i32 bottom = 0;

  friend constexpr bool operator==(const Rect&, const Rect&) = default;
};

struct Viewport {
  u32 x = 0;
  u32 y = 0;
  u32 width = 0;
  u32 height = 0;
  f32 minZ = 0.0f;
  f32 maxZ = 1.0f;

  friend constexpr bool operator==(const Viewport&, const Viewport&) = default;
};

struct ColorRGBA {
  f32 r = 0.0f;
  f32 g = 0.0f;
  f32 b = 0.0f;
  f32 a = 1.0f;

  friend constexpr bool operator==(const ColorRGBA&, const ColorRGBA&) = default;
};

using ClipPlane = std::array<f32, 4>;

struct Matrix4x4 {
  std::array<f32, 16> m{};

  friend constexpr bool operator==(const Matrix4x4&, const Matrix4x4&) = default;
};

struct Material {
  ColorRGBA emissive{};
  ColorRGBA ambient{};
  ColorRGBA diffuse{1.0f, 1.0f, 1.0f, 1.0f};
  ColorRGBA specular{};
  f32 power = 0.0f;

  friend constexpr bool operator==(const Material&, const Material&) = default;
};

struct Light {
  LightType type = LightType::Directional;
  bool enabled = false;
  ColorRGBA diffuse{1.0f, 1.0f, 1.0f, 1.0f};
  ColorRGBA specular{1.0f, 1.0f, 1.0f, 1.0f};
  ColorRGBA ambient{};
  std::array<f32, 3> position{};
  std::array<f32, 3> direction{0.0f, 0.0f, 1.0f};
  f32 range = 1000.0f;
  f32 falloff = 1.0f;
  f32 attenuation0 = 1.0f;
  f32 attenuation1 = 0.0f;
  f32 attenuation2 = 0.0f;
  f32 theta = 0.5f;
  f32 phi = 1.0f;

  friend constexpr bool operator==(const Light&, const Light&) = default;
};

struct VertexElement {
  u16 stream = 0;
  u16 offset = 0;
  u32 type = 0;
  u32 method = 0;
  u32 usage = 0;
  u32 usageIndex = 0;

  friend constexpr bool operator==(const VertexElement&, const VertexElement&) = default;
};

struct StreamBinding {
  std::shared_ptr<class Buffer> buffer;
  u32 offset = 0;
  u32 stride = 0;

  friend bool operator==(const StreamBinding&, const StreamBinding&) = default;
};

class ShaderBytecodeBytes {
public:
  ShaderBytecodeBytes() = default;
  ShaderBytecodeBytes(const ShaderBytecodeBytes&) noexcept = default;
  ShaderBytecodeBytes(ShaderBytecodeBytes&&) noexcept = default;
  ShaderBytecodeBytes& operator=(const ShaderBytecodeBytes&) noexcept = default;
  ShaderBytecodeBytes& operator=(ShaderBytecodeBytes&&) noexcept = default;

  ShaderBytecodeBytes& operator=(const std::vector<u8>& bytes) {
    assign(bytes.begin(), bytes.end());
    return *this;
  }

  ShaderBytecodeBytes& operator=(std::vector<u8>&& bytes) {
    storage_ = std::make_shared<const std::vector<u8>>(std::move(bytes));
    return *this;
  }

  template <typename It>
  void assign(It first, It last) {
    storage_ = std::make_shared<const std::vector<u8>>(first, last);
  }

  bool empty() const noexcept { return size() == 0; }
  std::size_t size() const noexcept { return storage_ ? storage_->size() : 0u; }
  const u8* data() const noexcept {
    return storage_ && !storage_->empty() ? storage_->data() : nullptr;
  }
  const u8* begin() const noexcept { return data(); }
  const u8* end() const noexcept {
    const auto* first = data();
    return first ? first + size() : nullptr;
  }

  friend bool operator==(const ShaderBytecodeBytes& a, const ShaderBytecodeBytes& b) noexcept {
    if (a.storage_ == b.storage_) {
      return true;
    }
    if (a.size() != b.size()) {
      return false;
    }
    return a.empty() || std::equal(a.begin(), a.end(), b.begin());
  }

private:
  std::shared_ptr<const std::vector<u8>> storage_;
};

struct ShaderBytecode {
  ShaderBytecodeBytes bytes;
  u64 hash = 0;

  friend bool operator==(const ShaderBytecode&, const ShaderBytecode&) = default;
};

struct ShaderConstantUsageBounds {
  std::uint16_t floatCount = 0;
  std::uint16_t intCount = 0;
  std::uint16_t boolCount = 0;
  bool indexedFloat = false;
  bool indexedInt = false;
  bool indexedBool = false;
  bool unknown = true;

  friend constexpr bool operator==(const ShaderConstantUsageBounds&,
                                   const ShaderConstantUsageBounds&) = default;
};

// Normalized FFP vertex-pipeline variant key. POD by design — owns no
// pointers, no heap-backed containers. Two D3D9 `DeviceState`s that affect
// the FFP vertex shader text identically MUST produce the same key (same
// member bytes and same `hash`). This is the deterministic contract that
// keeps the PSO cache and shader-source cache from thrashing.
//
// Lifecycle:
//   - Sole canonical builder: `dxmt9::core::makeFfpVertexKey(const
//     DeviceState&)` (declared in `core_state_fixture.hpp`, implemented in
//     `tests/native/support/core_ffp_keys.cpp`). The builder reads each render state with
//     D3D9 defaults when absent so missing entries do not perturb the key.
//   - Hashed by `hashFfpVertexKey()` in `tests/native/support/core_ffp_keys.cpp`; the
//     result is stored in `hash` and is also consumed via
//     `hashShaderRef()` when this key is wrapped in a `ShaderRef`.
//   - Tests in `tests/native/core/core_ffp_state_key_spec.cpp` and
//     `tests/native/backend/ffp_key_determinism_spec.cpp` guard the
//     "same state -> same key" and "1-bit perturbation -> different key"
//     invariants; both must pass before any change to the builder.
//   - Test fixtures may brace-init this struct directly to inject a
//     specific variant without going through `DeviceState`; callers that
//     do so are responsible for also assigning `hash = hashFfpVertexKey(*this)`
//     if they intend the key to participate in caching.
struct FfpVertexKey {
  bool lightingEnabled = false;
  bool specularEnabled = false;
  bool normalizeNormals = false;
  bool localViewer = true;
  bool colorVertexEnabled = true;
  std::array<bool, kMaxLights> lightEnabled{};
  std::array<u32, kMaxLights> lightType{};
  std::array<u32, 4> colorMaterialMode{};
  FogMode fogMode = FogMode::None;
  bool fogFromVertex = false;
  bool rangeFog = false;
  std::array<u32, kMaxTextureStages> texCoordGen{};
  std::array<u32, kMaxTextureStages> texTransformFlags{};
  u32 vertexBlend = 0;
  bool indexedVertexBlend = false;
  u32 clipPlaneMask = 0;
  bool pointSpriteEnable = false;
  bool pointScaleEnable = false;
  u64 hash = 0;

  friend constexpr bool operator==(const FfpVertexKey&, const FfpVertexKey&) = default;
};

struct FfpPixelStage {
  u32 colorOp = 0;
  u32 colorArg1 = 0;
  u32 colorArg2 = 0;
  // Triadic third argument (D3DTSS_COLORARG0 / D3DTSS_ALPHAARG0), read by
  // D3DTOP_MULTIPLYADD / D3DTOP_LERP. gap_d3d9 §B.10#10.
  u32 colorArg0 = 0;
  u32 alphaOp = 0;
  u32 alphaArg1 = 0;
  u32 alphaArg2 = 0;
  u32 alphaArg0 = 0;
  u32 resultArg = 0;
  u32 texType = 0;
  u32 texCoordIndex = 0;
  u32 texTransformFlags = 0;

  friend constexpr bool operator==(const FfpPixelStage&, const FfpPixelStage&) = default;
};

// Normalized FFP pixel-pipeline variant key. Same determinism contract as
// `FfpVertexKey` — same `DeviceState` (texture stage states + fog + alpha
// test) MUST produce the same byte-identical key and the same `hash`.
//
// Lifecycle:
//   - Sole canonical builder: `dxmt9::core::makeFfpPixelKey(const
//     DeviceState&)` (declared in `core_state_fixture.hpp`, implemented in
//     `tests/native/support/core_ffp_keys.cpp`).
//   - Hashed by `hashFfpPixelKey()` in `tests/native/support/core_ffp_keys.cpp`.
//   - One-bit perturbations in any `FfpPixelStage` field (e.g. flipping
//     `TSS_COLOR_OP` from `SelectArg1` to `Modulate`) MUST produce a key
//     that compares unequal — the shader source generator branches on
//     these and a hash collision would silently miscompile.
//   - Guard tests: `tests/native/core/core_ffp_state_key_spec.cpp` plus
//     `tests/native/backend/ffp_key_determinism_spec.cpp`.
struct FfpPixelKey {
  std::array<FfpPixelStage, kMaxTextureStages> stages{};
  FogMode fogMode = FogMode::None;
  bool alphaTestEnable = false;
  u32 alphaTestFunc = 0;
  bool pointSpriteEnable = false;
  bool specularEnabled = false;
  bool flatShading = false;
  bool programmableVertexShader = false;
  u64 hash = 0;

  friend constexpr bool operator==(const FfpPixelKey&, const FfpPixelKey&) = default;
};

struct ShaderRef {
  enum class Kind {
    None,
    Bytecode,
    FixedFunctionVertex,
    FixedFunctionPixel,
  };

  struct Empty {
    friend bool operator==(const Empty&, const Empty&) = default;
  };
  struct BytecodePayload {
    ShaderBytecode bytecode;
    friend bool operator==(const BytecodePayload&, const BytecodePayload&) = default;
  };
  struct FfpVertexPayload {
    FfpVertexKey key;
    friend bool operator==(const FfpVertexPayload&, const FfpVertexPayload&) = default;
  };
  struct FfpPixelPayload {
    FfpPixelKey key;
    friend bool operator==(const FfpPixelPayload&, const FfpPixelPayload&) = default;
  };

  using Payload = std::variant<Empty, BytecodePayload, FfpVertexPayload, FfpPixelPayload>;

  u64 hash = 0;
  Payload payload{};

  static ShaderRef makeBytecode(u64 hashValue, ShaderBytecode code) {
    return ShaderRef{hashValue, BytecodePayload{std::move(code)}};
  }
  static ShaderRef makeFfpVertex(u64 hashValue, FfpVertexKey key) {
    return ShaderRef{hashValue, FfpVertexPayload{std::move(key)}};
  }
  static ShaderRef makeFfpPixel(u64 hashValue, FfpPixelKey key) {
    return ShaderRef{hashValue, FfpPixelPayload{std::move(key)}};
  }

  Kind kind() const noexcept { return static_cast<Kind>(payload.index()); }
  bool isBytecode() const noexcept { return std::holds_alternative<BytecodePayload>(payload); }
  bool isFfpVertex() const noexcept { return std::holds_alternative<FfpVertexPayload>(payload); }
  bool isFfpPixel() const noexcept { return std::holds_alternative<FfpPixelPayload>(payload); }

  const ShaderBytecode* bytecode() const noexcept {
    if (const auto* p = std::get_if<BytecodePayload>(&payload)) return &p->bytecode;
    return nullptr;
  }
  ShaderBytecode* bytecode() noexcept {
    if (auto* p = std::get_if<BytecodePayload>(&payload)) return &p->bytecode;
    return nullptr;
  }
  const FfpVertexKey* vertexKey() const noexcept {
    if (const auto* p = std::get_if<FfpVertexPayload>(&payload)) return &p->key;
    return nullptr;
  }
  const FfpPixelKey* pixelKey() const noexcept {
    if (const auto* p = std::get_if<FfpPixelPayload>(&payload)) return &p->key;
    return nullptr;
  }

  friend bool operator==(const ShaderRef&, const ShaderRef&) = default;
};

struct RenderTargetAttachment {
  Handle handle{};
  u32 level = 0;
  u32 sampleCount = 1;

  friend constexpr bool operator==(const RenderTargetAttachment&,
                                   const RenderTargetAttachment&) = default;
};

struct ViewportScissor {
  Viewport viewport{};
  Rect scissor{};
  bool scissorEnabled = false;

  friend constexpr bool operator==(const ViewportScissor&, const ViewportScissor&) = default;
};

struct DrawCallArgs {
  PrimitiveType primitiveType = PrimitiveType::TriangleList;
  u32 primitiveCount = 0;
  u32 startVertex = 0;
  i32 baseVertexIndex = 0;
  u32 startIndex = 0;
  IndexType indexType = IndexType::UInt16;
};

// Per-chunk resource retention entry. Mirrors the wire-format D9CChunk
// HandleEntry but lives in dxmt9::core so the runtime can mark
// resources without depending on the d3d9/device_c.h header. Kind tag
// dispatches to the right pool table at bulk-mark time.
enum class ChunkHandleKind : u32 {
  Texture = 0,
  Surface = 1,
  Buffer = 2,
  Shader = 3,
  VertexDecl = 4,
};

struct ChunkHandleEntry {
  ChunkHandleKind kind = ChunkHandleKind::Texture;
  Handle handle{};
};

struct ClearDesc {
  std::array<RenderTargetAttachment, kMaxRenderTargets> colorAttachments{};
  RenderTargetAttachment depthStencil{};
  bool clearColor = false;
  bool clearDepth = false;
  bool clearStencil = false;
  ColorRGBA color{};
  f32 depth = 1.0f;
  u32 stencil = 0;
  std::vector<Rect> rects;
};

// IDirect3DDevice9::Set/GetGammaRamp shape — three independent 256-entry
// per-channel WORD LUTs. POD (3 * 256 * u16 = 1536 bytes) so the ramp can
// embed directly in SwapDesc and ride the present-time wire to the
// unix-side Presenter without a separate ABI entry.
//
// Identity ramp convention: entry[i] = i << 8 per channel (matches
// wined3d's "orig_gamma" baseline + D3D9's documented identity table).
// Presenter::encodeCommands skips the gamma-apply pass when the ramp is
// identity; the equality test runs lazily on SetGammaRamp and the result
// is cached in SwapDesc::gammaRampIsIdentity.
struct GammaRamp {
  std::array<u16, kMaxGammaRampEntries> red{};
  std::array<u16, kMaxGammaRampEntries> green{};
  std::array<u16, kMaxGammaRampEntries> blue{};
};
static_assert(sizeof(GammaRamp) == 3u * kMaxGammaRampEntries * sizeof(u16),
              "core::GammaRamp must layout-match D3DGAMMARAMP (3 * 256 * WORD)");
static_assert(sizeof(GammaRamp) == 1536u, "core::GammaRamp absolute byte size pin");

struct SwapDesc {
  Handle window{};
  // D3D9 present source is the swapchain backbuffer. The queue keeps a
  // fallback heuristic for old test paths, but normal device/swapchain
  // presents must fill this explicitly.
  Handle sourceSurface{};
  u32 width = 0;
  u32 height = 0;
  Format format = Format::A8R8G8B8;
  PresentInterval interval = PresentInterval::Default;
  bool windowed = true;
  u32 backBufferCount = 1;
  bool displaySyncEnabled = true;
  MultiSampleType multiSampleType = MultiSampleType::None;
  // Per-present gamma LUT snapshot — populated by Device::snapshotSwapDesc
  // from core::Device::gammaRamp_. The unix-side Presenter consumes this
  // via setFragmentBytes into the gamma-apply fragment shader. When
  // gammaRampIsIdentity is true (default / wined3d's orig_gamma baseline)
  // Presenter::encodeCommands routes through the identity fast-path PSO
  // and never reads the ramp payload.
  GammaRamp gammaRamp{};
  bool gammaRampIsIdentity = true;
  // Queue-local handle for the per-window Presenter binding registered by
  // the owning core::SwapChain. The unix-side CommandQueue resolves this
  // back to a Presenter*. A zero value means no presenter is associated
  // with this packet — typical for the test / no-Metal path.
  PresentId presentId{};
  // Per-present back-channels — DeviceImpl::present() fills these from its
  // own observers + maxFrameLatency_ before forwarding to the queue. Frame
  // latency is the app-facing pacing limit, not the Metal drawable count.
  u32 maxFrameLatency = kDefaultFrameLatency;
  std::optional<Rect> sourceRect{};
  std::optional<Rect> destRect{};
  u32 presentFlags = 0u;
  std::function<void(bool)> notifyPresentationStatus{};
};

inline constexpr u32 kPresentFlagLockableBackBuffer = 0x00000001u;
inline constexpr u32 kPresentFlagDiscardDepthStencil = 0x00000002u;

struct PresentParameters {
  u32 backBufferWidth = 0;
  u32 backBufferHeight = 0;
  Format backBufferFormat = Format::A8R8G8B8;
  u32 backBufferCount = 1;
  bool windowed = true;
  PresentInterval presentationInterval = PresentInterval::Default;
  u32 presentationIntervalRaw = 0;
  Handle deviceWindow{};
  bool enableAutoDepthStencil = false;
  Format autoDepthStencilFormat = Format::D24S8;
  u32 swapEffect = 1;
  bool discardSwapEffect = true;
  MultiSampleType multiSampleType = MultiSampleType::None;
  u32 multiSampleQuality = 0;
  u32 flags = 0;
  u32 fullScreenRefreshRateInHz = 0;
};

struct BufferDesc {
  u64 size = 0;
  Pool pool = Pool::Default;
  u32 usage = 0;
};

struct TextureDesc {
  u32 width = 0;
  u32 height = 0;
  u32 depth = 1;
  u32 levels = 1;
  Format format = Format::A8R8G8B8;
  TextureType type = TextureType::TwoD;
  Pool pool = Pool::Default;
  u32 usage = 0;
  bool shared = false;
};

struct SurfaceDesc {
  u32 width = 0;
  u32 height = 0;
  Format format = Format::A8R8G8B8;
  Pool pool = Pool::Default;
  u32 usage = 0;
  bool renderTarget = false;
  bool depthStencil = false;
  MultiSampleType multiSampleType = MultiSampleType::None;
  bool discardable = false;
  bool lockable = false;
  bool shared = false;
};

constexpr bool isLockableDepthFormat(Format format) noexcept {
  return format == Format::D16_LOCKABLE || format == Format::D32_LOCKABLE ||
         format == Format::D32F_LOCKABLE;
}

struct BackendLimits {
  u32 maxTextureSize = 16384;
  u32 maxColorAttachments = kMaxRenderTargets;
  u32 maxAnisotropy = 16;
  bool supportsDepth24Stencil8 = true;
  bool supportsBgr10A2 = true;
  bool supportsTimestampQueries = false;
  bool supportsOcclusionQueries = true;
  bool supportsDepth32FloatStencil8 = true;
  bool supportsSampleCount2 = true;
  bool supportsSampleCount4 = true;
  bool supportsSampleCount8 = false;
};

struct DisplayMode {
  u32 width = 0;
  u32 height = 0;
  u32 refreshRate = 60;
  Format format = Format::A8R8G8B8;
};

enum class DisplayScanLineOrdering : u32 {
  Unknown = 0,
  Progressive = 1,
  Interlaced = 2,
};

enum class DisplayRotation : u32 {
  Identity = 1,
  Rotate90 = 2,
  Rotate180 = 3,
  Rotate270 = 4,
};

struct DisplayModeEx {
  u32 width = 0;
  u32 height = 0;
  u32 refreshRate = 60;
  Format format = Format::A8R8G8B8;
  DisplayScanLineOrdering scanLineOrdering = DisplayScanLineOrdering::Progressive;
};

struct DisplayModeFilter {
  Format format = Format::Unknown;
};

struct Luid {
  u32 lowPart = 0;
  i32 highPart = 0;
};

struct AdapterInfo {
  u32 ordinal = 0;
  std::string name = "Adapter 0";
  u64 registryId = 0;
  u32 displayId = 0;
  DisplayMode displayMode{};
};

struct AdapterIdentifier {
  std::string description;
  std::string deviceName;
  std::string driver;
  u64 driverVersion = 0;
  u32 vendorId = 0;
  u32 deviceId = 0;
  u32 subSysId = 0;
  u32 revision = 0;
  u32 monitor = 0;
  // R-CAPS / C.9 (gap.md): byte-stable per-adapter GUID derived from
  // (vendorId, deviceId, description). Several legacy D3D9 titles refuse to
  // launch when D3DADAPTER_IDENTIFIER9::DeviceIdentifier is the zero GUID
  // (they use it as an installation fingerprint). WHQL stays 0 — Apple
  // Silicon GPUs are not WHQL-certified, which the D3D9 spec allows.
  std::array<u8, 16> deviceIdentifier{};
  u32 whqlLevel = 0;
};

struct DeviceCaps {
  DeviceType deviceType = DeviceType::Hal;
  u32 caps = 0;
  u32 caps2 = 0;
  u32 caps3 = 0;
  u32 presentationIntervals = 0;
  u32 cursorCaps = 0;
  u32 primitiveMiscCaps = 0;
  u32 rasterCaps = 0;
  u32 zCmpCaps = 0;
  u32 alphaCmpCaps = 0;
  u32 shadeCaps = 0;
  u32 textureCaps = 0;
  u32 textureFilterCaps = 0;
  u32 cubetextureFilterCaps = 0;
  u32 volumeTextureFilterCaps = 0;
  u32 linePatternCaps = 0;
  u32 maxAnisotropy = 16;
  u32 maxUserClipPlanes = 6;
  f32 maxVertexW = 1.0e10f;
  f32 guardBandLeft = -8192.0f;
  f32 guardBandRight = 8192.0f;
  f32 guardBandTop = -8192.0f;
  f32 guardBandBottom = 8192.0f;
  f32 extentsAdjust = 0.0f;
  u32 stencilCaps = 0;
  u32 srcBlendCaps = 0;
  u32 destBlendCaps = 0;
  u32 alphaBlendCaps = 0;
  u32 textureBlendCaps = 0;
  u32 textureAddressCaps = 0;
  u32 volumeTextureAddressCaps = 0;
  u32 lineCaps = 0;
  u32 vertexShaderVersion = 0xfffe0300;
  u32 pixelShaderVersion = 0xffff0300;
  u32 maxVertexShaderConst = kMaxVertexConstants;
  f32 pixelShader1xMaxValue = 1024.0f;
  u32 ps20Caps = 0x0000001f;
  u32 ps20DynamicFlowControlDepth = 24;
  u32 ps20NumTemps = 32;
  u32 ps20StaticFlowControlDepth = 4;
  u32 ps20NumInstructionSlots = 512;
  u32 vs20Caps = 0x00000001;
  u32 vs20DynamicFlowControlDepth = 24;
  u32 vs20NumTemps = 32;
  u32 vs20StaticFlowControlDepth = 4;
  u32 maxTextureWidth = 16384;
  u32 maxTextureHeight = 16384;
  u32 maxVolumeExtent = 2048;
  u32 maxTextureRepeat = 32768;
  u32 maxTextureAspectRatio = 16384;
  f32 maxTextureLODBias = 16.0f;
  u32 maxSimultaneousTextures = 8;
  u32 maxActiveLights = kMaxLights;
  u32 numSimultaneousRTs = kMaxRenderTargets;
  u32 maxRenderTargetWidth = 16384;
  u32 maxRenderTargetHeight = 16384;
  u32 maxStreams = kMaxStreams;
  u32 maxStreamStride = 1024;
  u32 maxPrimitiveCount = 5592405;
  u32 maxVertexIndex = 16777215;
  u32 maxVertexBlendMatrices = 4;
  u32 maxVertexBlendMatrixIndex = 0;
  u32 fvfCaps = 0x00100008;
  u32 vertexProcessingCaps = 0x0000013b;
  u32 devCaps = 0;
  u32 devCaps2 = 0;
  u32 declTypes = 0x000003ff;
  u32 stretchRectFilterCaps = 0;
  f32 maxPointSize = 64.0f;
  u32 masterAdapterOrdinal = 0;
  u32 adapterOrdinalInGroup = 0;
  u32 numberOfAdaptersInGroup = 1;
  u32 vertexTextureFilterCaps = 0x01000100;
  u32 maxVShaderInstructionsExecuted = 65535;
  u32 maxPShaderInstructionsExecuted = 65535;
  u32 maxVertexShader30InstructionSlots = 512;
  u32 maxPixelShader30InstructionSlots = 512;
};

struct FormatInfo {
  Format format = Format::Unknown;
  BackendPixelFormat backendFormat = BackendPixelFormat::Unknown;
  FormatClass support = FormatClass::Unsupported;
  u32 bytesPerPixel = 0;
  bool renderTarget = false;
  bool depthStencil = false;
  bool compressed = false;
  bool lockable = true;
};

struct LockedRegion {
  void* data = nullptr;
  u32 pitch = 0;
};

struct SurfaceCopyDesc {
  Handle source{};
  Handle destination{};
  Rect sourceRect{};
  Rect destinationRect{};
  u32 sourceLevel = 0;
  u32 destinationLevel = 0;
  bool linear = false;
  u32 sourceSampleCount = 1;
  u32 destinationSampleCount = 1;
};

struct StretchRectDesc {
  Handle source{};
  Handle destination{};
  Rect sourceRect{};
  Rect destinationRect{};
  bool linear = false;
  u32 sourceSampleCount = 1;
  u32 destinationSampleCount = 1;
  Format sourceFormat = Format::Unknown;
};

struct ReadbackDesc {
  Handle source{};
  Handle destination{};
  Rect sourceRect{};
  u32 sourceLevel = 0;
  u32 sourceSampleCount = 1;
  u32 destinationSampleCount = 1;
};

struct ReadbackPixels {
  std::vector<u8> bytes;
  u32 pitch = 0;
};

struct ColorFillDesc {
  Handle destination{};
  Rect rect{};
  bool hasRect = false;
  ColorRGBA color{};
};

// R-FORMAT-11 — RESZ multisample depth resolve. `msaaDepth` is the bound
// multisampled depth-stencil surface; `intzDest` is the INTZ destination
// (the stage-0 INTZ texture's level-0 surface handle). Both resolve through
// the resource pool's surface table — the encoder binds `msaaDepth` as the
// render-pass depth `texture` and `intzDest` as its `resolve_texture`.
struct DepthResolveDesc {
  Handle msaaDepth{};
  Handle intzDest{};
};

// Ordered automatic-mipmap generation for a texture whose public D3D9
// topology exposes only level 0 while the backend owns a hidden pyramid.
struct GenerateMipmapsDesc {
  TextureHandle texture{};
};

const std::vector<FormatInfo>& formatTable();
const FormatInfo* findFormatInfo(Format format);
FormatClass classifyFormat(Format format);
BackendPixelFormat backendPixelFormat(Format format);
bool formatSupportsUsage(Format format, u32 usage, const BackendLimits& limits);
bool isCompressedFormat(Format format);
u64 hashBytes(std::span<const std::byte> bytes);
u64 hashString(std::string_view text);

DeviceCaps makeDefaultCaps(const BackendLimits& limits);
std::array<f32, 2> halfPixelFixup(const Viewport& viewport);

constexpr u32 sampleCount(MultiSampleType type) noexcept {
  switch (type) {
    case MultiSampleType::None:
      return 1;
    case MultiSampleType::Two:
      return 2;
    case MultiSampleType::Four:
      return 4;
    case MultiSampleType::Eight:
      return 8;
  }
  return 1;
}

std::vector<u8> convertTextureUpload(Format format, u32 width, u32 height,
                                     std::span<const u8> input);
u32 bytesPerPixel(Format format);
u32 formatBlockWidth(Format format);
u32 formatBlockHeight(Format format);
u32 formatBlockBytes(Format format);
u32 formatRowPitch(Format format, u32 width);
u32 formatRowCount(Format format, u32 height);
std::size_t formatByteSize(Format format, u32 width, u32 height);
std::string formatName(Format format);
// makeBackendDevice and makeSimBackendDevice have been retired. The upper
// runtime creation path is dxmt9::CreateDXMT9Device() (see
// src/dxmt9/metal/dxmt9_device.hpp). Downstream consumers receive the
// std::shared_ptr<BackendDevice> via dxmt9::Device::backend().

}  // namespace dxmt9::core
