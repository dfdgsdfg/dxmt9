#pragma once

// dxmt9-native Metal value types, enums, and host bridge entry points.
// Pure C++23 header replacing the legacy WMT* C types header.

#include <cstdint>
#include <type_traits>
#include <utility>

#ifdef __APPLE__
#include <mach/port.h>
#else
using mach_port_t = std::uint32_t;
#endif

extern "C" {

using obj_handle_t = std::uint64_t;
inline constexpr obj_handle_t kNullObjHandle = 0;

void NSObject_retain(obj_handle_t obj);
void NSObject_release(obj_handle_t obj);
obj_handle_t dxmt9CopyDefaultMetalDevice(void);
obj_handle_t MacdrvMetalDevice_create(void);
void MacdrvMetalDevice_release(obj_handle_t device);
obj_handle_t CreateMetalViewFromHWND(std::intptr_t hwnd, obj_handle_t device, obj_handle_t* layer);
void ReleaseMetalView(obj_handle_t view);

}  // extern "C"

namespace dxmt9::metal_base {

template <typename Enum>
struct EnableBitmaskOperators : std::false_type {};

template <typename Enum>
concept BitFlagEnum = EnableBitmaskOperators<Enum>::value;

template <BitFlagEnum Enum>
constexpr Enum operator|(Enum a, Enum b) noexcept {
  using U = std::underlying_type_t<Enum>;
  return static_cast<Enum>(static_cast<U>(a) | static_cast<U>(b));
}

template <BitFlagEnum Enum>
constexpr Enum operator&(Enum a, Enum b) noexcept {
  using U = std::underlying_type_t<Enum>;
  return static_cast<Enum>(static_cast<U>(a) & static_cast<U>(b));
}

template <BitFlagEnum Enum>
constexpr Enum operator~(Enum a) noexcept {
  using U = std::underlying_type_t<Enum>;
  return static_cast<Enum>(~static_cast<U>(a));
}

template <BitFlagEnum Enum>
constexpr Enum& operator|=(Enum& a, Enum b) noexcept {
  a = a | b;
  return a;
}

template <BitFlagEnum Enum>
constexpr Enum& operator&=(Enum& a, Enum b) noexcept {
  a = a & b;
  return a;
}

template <BitFlagEnum Enum>
constexpr bool hasFlag(Enum value, Enum flag) noexcept {
  using U = std::underlying_type_t<Enum>;
  return (static_cast<U>(value) & static_cast<U>(flag)) != 0;
}

enum class ResourceOptions : std::uint64_t {
  CpuCacheModeDefaultCache = 0,
  CpuCacheModeWriteCombined = 1,
  StorageModeShared = 0,
  StorageModePrivate = 32,
  StorageModeMemoryless = 48,
  HazardTrackingModeDefault = 0,
  HazardTrackingModeUntracked = 256,
  HazardTrackingModeTracked = 512,
};

template <>
struct EnableBitmaskOperators<ResourceOptions> : std::true_type {};

enum class StorageMode : std::uint32_t {
  Shared = 0,
  Private = 2,
  Memoryless = 3,
};

enum class SamplerBorderColor : std::uint8_t {
  TransparentBlack = 0,
  OpaqueBlack = 1,
  OpaqueWhite = 2,
};

enum class SamplerAddressMode : std::uint8_t {
  ClampToEdge = 0,
  MirrorClampToEdge = 1,
  Repeat = 2,
  MirrorRepeat = 3,
  ClampToZero = 4,
  ClampToBorderColor = 5,
};

enum class SamplerMipFilter : std::uint8_t {
  NotMipmapped = 0,
  Nearest = 1,
  Linear = 2,
};

enum class SamplerMinMagFilter : std::uint8_t {
  Nearest = 0,
  Linear = 1,
};

enum class CompareFunction : std::uint8_t {
  Never = 0,
  Less = 1,
  Equal = 2,
  LessEqual = 3,
  Greater = 4,
  NotEqual = 5,
  GreaterEqual = 6,
  Always = 7,
};

struct SamplerDesc {
  SamplerMinMagFilter min_filter = SamplerMinMagFilter::Nearest;
  SamplerMinMagFilter mag_filter = SamplerMinMagFilter::Nearest;
  SamplerMipFilter mip_filter = SamplerMipFilter::NotMipmapped;
  SamplerAddressMode r_address_mode = SamplerAddressMode::ClampToEdge;
  SamplerAddressMode s_address_mode = SamplerAddressMode::ClampToEdge;
  SamplerAddressMode t_address_mode = SamplerAddressMode::ClampToEdge;
  SamplerBorderColor border_color = SamplerBorderColor::TransparentBlack;
  CompareFunction compare_function = CompareFunction::Never;
  float lod_min_clamp = 0.0f;
  float lod_max_clamp = 0.0f;
  std::uint32_t max_anisotroy = 1;
  bool normalized_coords = true;
  bool lod_average = false;
  bool support_argument_buffers = false;
  std::uint64_t gpu_resource_id = 0;
};

enum class StencilOperation : std::uint8_t {
  Keep = 0,
  Zero = 1,
  Replace = 2,
  IncrementClamp = 3,
  DecrementClamp = 4,
  Invert = 5,
  IncrementWrap = 6,
  DecrementWrap = 7,
};

struct StencilDesc {
  bool enabled = false;
  StencilOperation depth_stencil_pass_op = StencilOperation::Keep;
  StencilOperation stencil_fail_op = StencilOperation::Keep;
  StencilOperation depth_fail_op = StencilOperation::Keep;
  CompareFunction stencil_compare_function = CompareFunction::Always;
  std::uint8_t write_mask = 0xffu;
  std::uint8_t read_mask = 0xffu;
};

struct DepthStencilDesc {
  CompareFunction depth_compare_function = CompareFunction::Always;
  bool depth_write_enabled = false;
  StencilDesc front_stencil{};
  StencilDesc back_stencil{};
};

enum class PixelFormat : std::uint32_t {
  Invalid = 0,
  A8Unorm = 1,
  R8Unorm = 10,
  R8Unorm_sRGB = 11,
  R8Snorm = 12,
  R8Uint = 13,
  R8Sint = 14,
  R16Unorm = 20,
  R16Snorm = 22,
  R16Uint = 23,
  R16Sint = 24,
  R16Float = 25,
  RG8Unorm = 30,
  RG8Unorm_sRGB = 31,
  RG8Snorm = 32,
  RG8Uint = 33,
  RG8Sint = 34,
  B5G6R5Unorm = 40,
  A1BGR5Unorm = 41,
  ABGR4Unorm = 42,
  BGR5A1Unorm = 43,
  R32Uint = 53,
  R32Sint = 54,
  R32Float = 55,
  RG16Unorm = 60,
  RG16Snorm = 62,
  RG16Uint = 63,
  RG16Sint = 64,
  RG16Float = 65,
  RGBA8Unorm = 70,
  RGBA8Unorm_sRGB = 71,
  RGBA8Snorm = 72,
  RGBA8Uint = 73,
  RGBA8Sint = 74,
  BGRA8Unorm = 80,
  BGRA8Unorm_sRGB = 81,
  RGB10A2Unorm = 90,
  RGB10A2Uint = 91,
  RG11B10Float = 92,
  RGB9E5Float = 93,
  BGR10A2Unorm = 94,
  BGR10_XR = 554,
  BGR10_XR_sRGB = 555,
  RG32Uint = 103,
  RG32Sint = 104,
  RG32Float = 105,
  RGBA16Unorm = 110,
  RGBA16Snorm = 112,
  RGBA16Uint = 113,
  RGBA16Sint = 114,
  RGBA16Float = 115,
  BGRA10_XR = 552,
  BGRA10_XR_sRGB = 553,
  RGBA32Uint = 123,
  RGBA32Sint = 124,
  RGBA32Float = 125,
  BC1_RGBA = 130,
  BC1_RGBA_sRGB = 131,
  BC2_RGBA = 132,
  BC2_RGBA_sRGB = 133,
  BC3_RGBA = 134,
  BC3_RGBA_sRGB = 135,
  BC4_RUnorm = 140,
  BC4_RSnorm = 141,
  BC5_RGUnorm = 142,
  BC5_RGSnorm = 143,
  BC6H_RGBFloat = 150,
  BC6H_RGBUfloat = 151,
  BC7_RGBAUnorm = 152,
  BC7_RGBAUnorm_sRGB = 153,
  PVRTC_RGB_2BPP = 160,
  PVRTC_RGB_2BPP_sRGB = 161,
  PVRTC_RGB_4BPP = 162,
  PVRTC_RGB_4BPP_sRGB = 163,
  PVRTC_RGBA_2BPP = 164,
  PVRTC_RGBA_2BPP_sRGB = 165,
  PVRTC_RGBA_4BPP = 166,
  PVRTC_RGBA_4BPP_sRGB = 167,
  EAC_R11Unorm = 170,
  EAC_R11Snorm = 172,
  EAC_RG11Unorm = 174,
  EAC_RG11Snorm = 176,
  EAC_RGBA8 = 178,
  EAC_RGBA8_sRGB = 179,
  ETC2_RGB8 = 180,
  ETC2_RGB8_sRGB = 181,
  ETC2_RGB8A1 = 182,
  ETC2_RGB8A1_sRGB = 183,
  ASTC_4x4_sRGB = 186,
  ASTC_5x4_sRGB = 187,
  ASTC_5x5_sRGB = 188,
  ASTC_6x5_sRGB = 189,
  ASTC_6x6_sRGB = 190,
  ASTC_8x5_sRGB = 192,
  ASTC_8x6_sRGB = 193,
  ASTC_8x8_sRGB = 194,
  ASTC_10x5_sRGB = 195,
  ASTC_10x6_sRGB = 196,
  ASTC_10x8_sRGB = 197,
  ASTC_10x10_sRGB = 198,
  ASTC_12x10_sRGB = 199,
  ASTC_12x12_sRGB = 200,
  ASTC_4x4_LDR = 204,
  ASTC_5x4_LDR = 205,
  ASTC_5x5_LDR = 206,
  ASTC_6x5_LDR = 207,
  ASTC_6x6_LDR = 208,
  ASTC_8x5_LDR = 210,
  ASTC_8x6_LDR = 211,
  ASTC_8x8_LDR = 212,
  ASTC_10x5_LDR = 213,
  ASTC_10x6_LDR = 214,
  ASTC_10x8_LDR = 215,
  ASTC_10x10_LDR = 216,
  ASTC_12x10_LDR = 217,
  ASTC_12x12_LDR = 218,
  ASTC_4x4_HDR = 222,
  ASTC_5x4_HDR = 223,
  ASTC_5x5_HDR = 224,
  ASTC_6x5_HDR = 225,
  ASTC_6x6_HDR = 226,
  ASTC_8x5_HDR = 228,
  ASTC_8x6_HDR = 229,
  ASTC_8x8_HDR = 230,
  ASTC_10x5_HDR = 231,
  ASTC_10x6_HDR = 232,
  ASTC_10x8_HDR = 233,
  ASTC_10x10_HDR = 234,
  ASTC_12x10_HDR = 235,
  ASTC_12x12_HDR = 236,
  GBGR422 = 240,
  BGRG422 = 241,
  Depth16Unorm = 250,
  Depth32Float = 252,
  Stencil8 = 253,
  Depth24Unorm_Stencil8 = 255,
  Depth32Float_Stencil8 = 260,
  X32_Stencil8 = 261,
  X24_Stencil8 = 262,

  AlphaIsOne = 0x00800000u,
  BGRX8Unorm = AlphaIsOne | BGRA8Unorm,
  BGRX8Unorm_sRGB = AlphaIsOne | BGRA8Unorm_sRGB,

  RGB1Swizzle = AlphaIsOne,
  R001Swizzle = 0x00400000u,
  Swizzle0R01 = 0x00200000u,

  R32X8X32 = R001Swizzle | Depth32Float_Stencil8,
  X32G8X32 = Swizzle0R01 | X32_Stencil8,

  GBARSwizzle = 0x00100000u,
  BGRA4Unorm = GBARSwizzle | ABGR4Unorm,

  CustomSwizzle = RGB1Swizzle | R001Swizzle | Swizzle0R01 | GBARSwizzle,
};

template <>
struct EnableBitmaskOperators<PixelFormat> : std::true_type {};

enum class TextureType : std::uint8_t {
  Type1D = 0,
  Type1DArray = 1,
  Type2D = 2,
  Type2DArray = 3,
  Type2DMultisample = 4,
  TypeCube = 5,
  TypeCubeArray = 6,
  Type3D = 7,
  Type2DMultisampleArray = 8,
  TypeTextureBuffer = 9,
};

enum class TextureUsage : std::uint8_t {
  Unknown = 0,
  ShaderRead = 1,
  ShaderWrite = 2,
  RenderTarget = 4,
  PixelFormatView = 16,
  ShaderAtomic = 32,
};

template <>
struct EnableBitmaskOperators<TextureUsage> : std::true_type {};

enum class TextureSwizzle : std::uint8_t {
  Zero = 0,
  One = 1,
  Red = 2,
  Green = 3,
  Blue = 4,
  Alpha = 5,
};

struct TextureSwizzleChannels {
  TextureSwizzle r = TextureSwizzle::Red;
  TextureSwizzle g = TextureSwizzle::Green;
  TextureSwizzle b = TextureSwizzle::Blue;
  TextureSwizzle a = TextureSwizzle::Alpha;
};

struct TextureDesc {
  PixelFormat pixel_format = PixelFormat::Invalid;
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  std::uint32_t depth = 1;
  std::uint32_t array_length = 1;
  TextureType type = TextureType::Type2D;
  std::uint8_t mipmap_level_count = 1;
  std::uint8_t sample_count = 1;
  TextureUsage usage = TextureUsage::Unknown;
  ResourceOptions options = ResourceOptions::CpuCacheModeDefaultCache;
  std::uint32_t reserved = 0;
  mach_port_t mach_port = 0;
  std::uint64_t gpu_resource_id = 0;
};

enum class LoadAction : std::uint8_t {
  DontCare = 0,
  Load = 1,
  Clear = 2,
};

enum class StoreAction : std::uint8_t {
  DontCare = 0,
  Store = 1,
  MultisampleResolve = 2,
  StoreAndMultisampleResolve = 3,
  Unknown = 4,
  CustomSampleDepthStore = 5,
};

enum class Winding : std::uint8_t {
  Clockwise = 0,
  CounterClockwise = 1,
};

enum class BlendOperation : std::uint8_t {
  Add = 0,
  Subtract = 1,
  ReverseSubtract = 2,
  Min = 3,
  Max = 4,
};

enum class BlendFactor : std::uint8_t {
  Zero = 0,
  One = 1,
  SourceColor = 2,
  OneMinusSourceColor = 3,
  SourceAlpha = 4,
  OneMinusSourceAlpha = 5,
  DestinationColor = 6,
  OneMinusDestinationColor = 7,
  DestinationAlpha = 8,
  OneMinusDestinationAlpha = 9,
  SourceAlphaSaturated = 10,
  BlendColor = 11,
  OneMinusBlendColor = 12,
  BlendAlpha = 13,
  OneMinusBlendAlpha = 14,
  Source1Color = 15,
  OneMinusSource1Color = 16,
  Source1Alpha = 17,
  OneMinusSource1Alpha = 18,
};

enum class ColorWriteMask : std::uint8_t {
  None = 0,
  Red = 8,
  Green = 4,
  Blue = 2,
  Alpha = 1,
  All = 15,
};

template <>
struct EnableBitmaskOperators<ColorWriteMask> : std::true_type {};

struct ColorAttachmentBlendDesc {
  PixelFormat pixel_format = PixelFormat::Invalid;
  BlendOperation rgb_blend_operation = BlendOperation::Add;
  BlendOperation alpha_blend_operation = BlendOperation::Add;
  BlendFactor src_rgb_blend_factor = BlendFactor::One;
  BlendFactor dst_rgb_blend_factor = BlendFactor::Zero;
  BlendFactor src_alpha_blend_factor = BlendFactor::One;
  BlendFactor dst_alpha_blend_factor = BlendFactor::Zero;
  std::uint8_t write_mask = 0;
  bool blending_enabled = false;
};

enum class PrimitiveTopologyClass : std::uint8_t {
  Unspecified = 0,
  Point = 1,
  Line = 2,
  Triangle = 3,
};

struct RenderPipelineDesc {
  ColorAttachmentBlendDesc colors[8]{};
  bool alpha_to_coverage_enabled = false;
  bool rasterization_enabled = true;
  std::uint8_t raster_sample_count = 1;
  PixelFormat depth_pixel_format = PixelFormat::Invalid;
  PixelFormat stencil_pixel_format = PixelFormat::Invalid;
  obj_handle_t vertex_function = kNullObjHandle;
  obj_handle_t fragment_function = kNullObjHandle;
  PrimitiveTopologyClass input_primitive_topology = PrimitiveTopologyClass::Unspecified;
};

enum class TriangleFillMode : std::uint8_t {
  Fill = 0,
  Lines = 1,
};

enum class CullMode : std::uint8_t {
  None = 0,
  Front = 1,
  Back = 2,
};

enum class DepthClipMode : std::uint8_t {
  Clip = 0,
  Clamp = 1,
};

enum class IndexType : std::uint8_t {
  UInt16 = 0,
  UInt32 = 1,
};

enum class PrimitiveType : std::uint8_t {
  Point = 0,
  Line = 1,
  LineStrip = 2,
  Triangle = 3,
  TriangleStrip = 4,
};

struct Viewport {
  double originX = 0.0;
  double originY = 0.0;
  double width = 0.0;
  double height = 0.0;
  double znear = 0.0;
  double zfar = 1.0;
};

struct ScissorRect {
  std::uint64_t x = 0;
  std::uint64_t y = 0;
  std::uint64_t width = 0;
  std::uint64_t height = 0;
};

struct LayerProps {
  obj_handle_t device = kNullObjHandle;
  double contents_scale = 1.0;
  double drawable_width = 0.0;
  double drawable_height = 0.0;
  bool opaque = true;
  bool display_sync_enabled = true;
  bool framebuffer_only = true;
  PixelFormat pixel_format = PixelFormat::BGRA8Unorm;
  bool hdr_enabled = false;
  float hdr_paper_white_nits = 200.0f;
  float hdr_max_nits = 1000.0f;
};

}  // namespace dxmt9::metal_base
