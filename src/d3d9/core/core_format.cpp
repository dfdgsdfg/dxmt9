#include "core_private.hpp"
#include "dxmt9/core.hpp"
#include "config/runtime_config.hpp"
#include "log/log.hpp"
#include "wire/generated/d3d9_format_layout_tables.generated.hpp"
#include "wire/generated/d3d9_present_params_tables.generated.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <string>
#include <vector>

namespace dxmt9::core {

namespace {

constexpr u32 makeFourCc(char a, char b, char c, char d) noexcept {
  return static_cast<u32>(static_cast<u8>(a)) | (static_cast<u32>(static_cast<u8>(b)) << 8u) |
         (static_cast<u32>(static_cast<u8>(c)) << 16u) |
         (static_cast<u32>(static_cast<u8>(d)) << 24u);
}

// Maps core::Format to the canonical D3DFORMAT / FOURCC code consumed by
// Lean-generated `lookupD3d9FormatLayout`. BC4/BC5 alias ATI1/ATI2.
constexpr u32 toLayoutD3d9Format(Format format) noexcept {
  switch (format) {
    case Format::R8G8B8:
      return 20u;
    case Format::A8R8G8B8:
      return 21u;
    case Format::X8R8G8B8:
      return 22u;
    case Format::R5G6B5:
      return 23u;
    case Format::X1R5G5B5:
      return 24u;
    case Format::A1R5G5B5:
      return 25u;
    case Format::A4R4G4B4:
      return 26u;
    case Format::X4R4G4B4:
      return 30u;
    case Format::A8:
      return 28u;
    case Format::A2B10G10R10:
      return 31u;
    case Format::A8B8G8R8:
      return 32u;
    case Format::X8B8G8R8:
      return 33u;
    case Format::G16R16:
      return 34u;
    case Format::A2R10G10B10:
      return 35u;
    case Format::A16B16G16R16:
      return 36u;
    case Format::A8P8:
      return 40u;
    case Format::P8:
      return 41u;
    case Format::L8:
      return 50u;
    case Format::A8L8:
      return 51u;
    case Format::A4L4:
      return 52u;
    case Format::V8U8:
      return 60u;
    case Format::L6V5U5:
      return 61u;
    case Format::X8L8V8U8:
      return 62u;
    case Format::Q8W8V8U8:
      return 63u;
    case Format::V16U16:
      return 64u;
    case Format::CxV8U8:
      return 117u;
    case Format::D16_LOCKABLE:
      return 70u;
    case Format::D32:
      return 71u;
    case Format::D15S1:
      return 73u;
    case Format::D24S8:
      return 75u;
    case Format::D24X8:
      return 77u;
    case Format::D24X4S4:
      return 79u;
    case Format::D16:
      return 80u;
    case Format::L16:
      return 81u;
    case Format::D32F_LOCKABLE:
    case Format::D32_LOCKABLE:
      return 82u;
    case Format::D24FS8:
      return 83u;
    case Format::S8_LOCKABLE:
      return 85u;
    case Format::INDEX16:
      return 101u;
    case Format::INDEX32:
      return 102u;
    case Format::Q16W16V16U16:
      return 110u;
    case Format::R16F:
      return 111u;
    case Format::G16R16F:
      return 112u;
    case Format::A16B16G16R16F:
      return 113u;
    case Format::R32F:
      return 114u;
    case Format::G32R32F:
      return 115u;
    case Format::A32B32G32R32F:
      return 116u;
    case Format::DXT1:
      return makeFourCc('D', 'X', 'T', '1');
    case Format::DXT2:
      return makeFourCc('D', 'X', 'T', '2');
    case Format::DXT3:
      return makeFourCc('D', 'X', 'T', '3');
    case Format::DXT4:
      return makeFourCc('D', 'X', 'T', '4');
    case Format::DXT5:
      return makeFourCc('D', 'X', 'T', '5');
    case Format::ATI1:
    case Format::BC4:
      return makeFourCc('A', 'T', 'I', '1');
    case Format::ATI2:
    case Format::BC5:
      return makeFourCc('A', 'T', 'I', '2');
    case Format::YV12:
      return makeFourCc('Y', 'V', '1', '2');
    case Format::NV12:
      return makeFourCc('N', 'V', '1', '2');
    case Format::YUY2:
      return makeFourCc('Y', 'U', 'Y', '2');
    case Format::UYVY:
      return makeFourCc('U', 'Y', 'V', 'Y');
    case Format::DF16:
      return makeFourCc('D', 'F', '1', '6');
    case Format::DF24:
      return makeFourCc('D', 'F', '2', '4');
    case Format::INTZ:
      return makeFourCc('I', 'N', 'T', 'Z');
    default:
      return 0u;
  }
}

std::optional<dxmt9::d3d9::generated::FormatLayoutInfo> lookupCoreFormatLayout(
    Format format) noexcept {
  auto info = dxmt9::d3d9::generated::lookupD3d9FormatLayout(toLayoutD3d9Format(format));
  // Explicit backend CPU-storage override: INTZ is backed by Depth32Float_Stencil8
  // (8 bpp, matching clearCpuDepthStencil and resource_format_boundary_spec).
  if (info && format == Format::INTZ) {
    info->blockBytes = 8u;
  }
  return info;
}

bool isCompressedFormatImpl(Format format) {
  const auto layout = lookupCoreFormatLayout(format);
  return layout && layout->compressed;
}

struct FormatEntry {
  FormatInfo info;
};

const std::vector<FormatEntry>& formatEntries() {
  static const std::vector<FormatEntry> entries = {
      {{Format::A8R8G8B8, BackendPixelFormat::BGRA8Unorm, FormatClass::Required, 4, true, false,
        false, true}},
      {{Format::X8R8G8B8, BackendPixelFormat::BGRA8Unorm, FormatClass::Required, 4, true, false,
        false, true}},
      {{Format::A8B8G8R8, BackendPixelFormat::RGBA8Unorm, FormatClass::Required, 4, true, false,
        false, true}},
      {{Format::X8B8G8R8, BackendPixelFormat::RGBA8Unorm, FormatClass::Required, 4, true, false,
        false, true}},
      {{Format::R5G6B5, BackendPixelFormat::B5G6R5Unorm, FormatClass::Required, 2, true, false,
        false, true}},
      {{Format::A1R5G5B5, BackendPixelFormat::BGR5A1Unorm, FormatClass::Required, 2, true, false,
        false, true}},
      {{Format::X1R5G5B5, BackendPixelFormat::BGR5A1Unorm, FormatClass::Required, 2, true, false,
        false, true}},
      {{Format::A4R4G4B4, BackendPixelFormat::ABGR4Unorm, FormatClass::Required, 2, false, false,
        false, true}},
      {{Format::X4R4G4B4, BackendPixelFormat::ABGR4Unorm, FormatClass::Optional, 2, false, false,
        false, true}},
      {{Format::A8, BackendPixelFormat::A8Unorm, FormatClass::Required, 1, false, false, false,
        true}},
      {{Format::R8G8B8, BackendPixelFormat::Unknown, FormatClass::Unsupported, 3, false, false,
        false, true}},
      {{Format::A16B16G16R16F, BackendPixelFormat::RGBA16Float, FormatClass::Required, 8, true,
        false, false, true}},
      {{Format::A32B32G32R32F, BackendPixelFormat::RGBA32Float, FormatClass::Required, 16, true,
        false, false, true}},
      {{Format::G16R16F, BackendPixelFormat::RG16Float, FormatClass::Required, 4, true, false,
        false, true}},
      {{Format::R16F, BackendPixelFormat::R16Float, FormatClass::Required, 2, true, false, false,
        true}},
      {{Format::G32R32F, BackendPixelFormat::RG32Float, FormatClass::Required, 8, true, false,
        false, true}},
      {{Format::R32F, BackendPixelFormat::R32Float, FormatClass::Required, 4, true, false, false,
        true}},
      {{Format::A16B16G16R16, BackendPixelFormat::RGBA16Unorm, FormatClass::Required, 8, true,
        false, false, true}},
      // Q16W16V16U16 — 4x16-bit signed normalized bump/color format, the
      // signed twin of A16B16G16R16. Backed by RGBA16Snorm on Metal. Same
      // table shape as A16B16G16R16 (8 bpp, color render target, lockable),
      // only the backend pixel format differs. See specs/d3d9/gap_d3d9.md §C.12 #7.
      {{Format::Q16W16V16U16, BackendPixelFormat::RGBA16Snorm, FormatClass::Required, 8, true,
        false, false, true}},
      {{Format::G16R16, BackendPixelFormat::RG16Unorm, FormatClass::Required, 4, true, false, false,
        true}},
      // D3D9 MSB->LSB bit packing:
      //   A2R10G10B10 = [31:30]=A [29:20]=R [19:10]=G [9:0]=B -> Metal BGR10A2Unorm
      //   A2B10G10R10 = [31:30]=A [29:20]=B [19:10]=G [9:0]=R -> Metal RGB10A2Unorm
      {{Format::A2R10G10B10, BackendPixelFormat::BGR10A2Unorm, FormatClass::Optional, 4, true,
        false, false, true}},
      {{Format::A2B10G10R10, BackendPixelFormat::RGB10A2Unorm, FormatClass::Required, 4, true,
        false, false, true}},
      {{Format::L8, BackendPixelFormat::R8Unorm, FormatClass::Required, 1, false, false, false,
        true}},
      {{Format::L16, BackendPixelFormat::R16Unorm, FormatClass::Required, 2, false, false, false,
        true}},
      {{Format::A8L8, BackendPixelFormat::RG8Unorm, FormatClass::Required, 2, false, false, false,
        true}},
      {{Format::A4L4, BackendPixelFormat::RG8Unorm, FormatClass::Required, 1, false, false, false,
        true}},
      // A8P8/P8 are explicit core enum values so D3DFMT mapping and byte
      // layout helpers do not collapse them to Unknown. Direct core storage is
      // unsupported: D3D9 runtime sampling uses a PE/C palette-index shadow
      // that expands into an A8R8G8B8 backing texture.
      {{Format::A8P8, BackendPixelFormat::Unknown, FormatClass::Unsupported, 2, false, false, false,
        true}},
      {{Format::P8, BackendPixelFormat::Unknown, FormatClass::Unsupported, 1, false, false, false,
        true}},
      {{Format::V8U8, BackendPixelFormat::RG8Snorm, FormatClass::Required, 2, true, false, false,
        true}},
      {{Format::L6V5U5, BackendPixelFormat::RGBA16Float, FormatClass::Required, 2, false, false,
        false, true}},
      {{Format::X8L8V8U8, BackendPixelFormat::RGBA16Float, FormatClass::Required, 4, false, false,
        false, true}},
      {{Format::Q8W8V8U8, BackendPixelFormat::RGBA8Snorm, FormatClass::Required, 4, true, false,
        false, true}},
      {{Format::V16U16, BackendPixelFormat::RG16Snorm, FormatClass::Required, 4, true, false, false,
        true}},
      {{Format::CxV8U8, BackendPixelFormat::RGBA16Float, FormatClass::Required, 2, false, false,
        false, true}},
      {{Format::DXT1, BackendPixelFormat::BC1_RGBA, FormatClass::Required, 0, false, false, true,
        true}},
      {{Format::DXT2, BackendPixelFormat::BC2_RGBA, FormatClass::Required, 0, false, false, true,
        true}},
      {{Format::DXT3, BackendPixelFormat::BC2_RGBA, FormatClass::Required, 0, false, false, true,
        true}},
      {{Format::DXT4, BackendPixelFormat::BC3_RGBA, FormatClass::Required, 0, false, false, true,
        true}},
      {{Format::DXT5, BackendPixelFormat::BC3_RGBA, FormatClass::Required, 0, false, false, true,
        true}},
      {{Format::ATI1, BackendPixelFormat::BC4_RUnorm, FormatClass::Required, 0, false, false, true,
        true}},
      {{Format::BC4, BackendPixelFormat::BC4_RUnorm, FormatClass::Required, 0, false, false, true,
        true}},
      {{Format::ATI2, BackendPixelFormat::BC5_RGUnorm, FormatClass::Required, 0, false, false, true,
        true}},
      {{Format::BC5, BackendPixelFormat::BC5_RGUnorm, FormatClass::Required, 0, false, false, true,
        true}},
      {{Format::D24S8, BackendPixelFormat::Depth24Unorm_Stencil8, FormatClass::Required, 4, false,
        true, false, true}},
      {{Format::D24X8, BackendPixelFormat::Depth24Unorm_Stencil8, FormatClass::Required, 4, false,
        true, false, true}},
      {{Format::D16, BackendPixelFormat::Depth16Unorm, FormatClass::Required, 2, false, true, false,
        true}},
      {{Format::D32, BackendPixelFormat::Depth32Float, FormatClass::Required, 4, false, true, false,
        true}},
      {{Format::D32F_LOCKABLE, BackendPixelFormat::Depth32Float, FormatClass::Required, 4, false,
        true, false, true}},
      // D32_LOCKABLE — lockable 32-bit depth. Metal has no 32-bit-int depth
      // pixel format, so it mirrors D32F_LOCKABLE onto Depth32Float (4 bpp,
      // depth-stencil, not a color render target, lockable). See
      // specs/d3d9/gap_d3d9.md §C.12 #7.
      {{Format::D32_LOCKABLE, BackendPixelFormat::Depth32Float, FormatClass::Required, 4, false,
        true, false, true}},
      {{Format::D16_LOCKABLE, BackendPixelFormat::Depth16Unorm, FormatClass::Required, 2, false,
        true, false, true}},
      {{Format::D15S1, BackendPixelFormat::Unknown, FormatClass::Unsupported, 0, false, false,
        false, true}},
      {{Format::D24X4S4, BackendPixelFormat::Unknown, FormatClass::Unsupported, 0, false, false,
        false, true}},
      {{Format::D24FS8, BackendPixelFormat::Depth32Float_Stencil8, FormatClass::Optional, 8, false,
        true, false, true}},
      {{Format::S8_LOCKABLE, BackendPixelFormat::Unknown, FormatClass::Unsupported, 1, false, false,
        false, true}},
      // INTZ — vendor FOURCC depth-as-color sampler trick. Backed by
      // Depth32Float_Stencil8 on Metal so depth sampling and stencil aspect
      // match Wine/DXVK and the PE layout table (R16). The format advertises
      // depthStencil=true so CheckDeviceFormat with D3DUSAGE_DEPTHSTENCIL
      // succeeds; renderTarget stays false because INTZ is not a color RT.
      {{Format::INTZ, BackendPixelFormat::Depth32Float_Stencil8, FormatClass::Optional, 8, false,
        true, false, true}},
      // DF16 / DF24 — vendor depth-as-texture pseudo-formats (sampleable
      // depth-stencil, not a color render target). DF16 is 16-bit depth
      // (Depth16Unorm, 2 bpp). DF24 is 24-bit depth, mapped to Depth32Float
      // (4 bpp) because Metal has no native depth-only 24-bit format.
      // See specs/d3d9/gap_d3d9.md §C.5.
      {{Format::DF16, BackendPixelFormat::Depth16Unorm, FormatClass::Optional, 2, false, true,
        false, false}},
      {{Format::DF24, BackendPixelFormat::Depth32Float, FormatClass::Optional, 4, false, true,
        false, false}},
      // Vendor FOURCC pseudo-formats — classification only; runtime
      // behaviour deferred to follow-up agents. See
      // specs/d3d9/formats/requirements.md R-FORMAT-11..14.
      //
      // RESZ (R-FORMAT-11) — MSAA depth-resolve *command* token, NOT a
      // creatable/queryable surface. CheckDeviceFormat(RESZ) must report
      // D3DERR_NOTAVAILABLE (Wine vendor_policy_resz_caps): RESZ is a
      // write-only trigger (D3DRS_POINTSIZE sentinel → depth resolve), so it
      // is classified Unsupported like NVDB/RAWZ below. The resolve trigger
      // path does not consult CheckDeviceFormat and is unaffected. Benign
      // Unknown backend placeholder: RESZ never allocates a Metal texture.
      {{Format::Resz, BackendPixelFormat::Unknown, FormatClass::Unsupported, 0, false, false, false,
        false}},
      // NULL (R-FORMAT-12) — null render target with no color storage.
      // renderTarget=true so CheckDeviceFormat(NULL, RENDERTARGET) -> D3D_OK.
      // The benign BGRA8Unorm backend placeholder is a classification
      // stand-in only; the colorless-pass behaviour (no color backing, no
      // color writes, Lock -> INVALIDCALL) is deferred to a follow-up agent.
      {{Format::NullRt, BackendPixelFormat::BGRA8Unorm, FormatClass::Optional, 4, true, false,
        false, false}},
      // ATOC (R-FORMAT-13) — alpha-to-coverage render-state token surfaced
      // as a FOURCC. Classified supported (Optional, no usage requirement)
      // so CheckDeviceFormat(ATOC) reports support consistently; the
      // render-state behaviour is a follow-up agent. Benign Unknown
      // placeholder: ATOC never allocates a Metal texture.
      {{Format::Atoc, BackendPixelFormat::Unknown, FormatClass::Optional, 0, false, false, false,
        false}},
      // NVDB (R-FORMAT-14) + RAWZ — vendor probes with no Metal equivalent.
      // Classified Unsupported so CheckDeviceFormat returns NOTAVAILABLE and
      // they cannot slip through as ordinary color formats (R-FORMAT-7).
      {{Format::Nvdb, BackendPixelFormat::Unknown, FormatClass::Unsupported, 0, false, false, false,
        false}},
      {{Format::Rawz, BackendPixelFormat::Unknown, FormatClass::Unsupported, 0, false, false, false,
        false}},
      {{Format::YV12, BackendPixelFormat::R8Unorm, FormatClass::Required, 1, false, false, false,
        true}},
      {{Format::NV12, BackendPixelFormat::R8Unorm, FormatClass::Required, 1, false, false, false,
        true}},
      {{Format::YUY2, BackendPixelFormat::RGBA8Unorm, FormatClass::Required, 2, false, false, false,
        true}},
      {{Format::UYVY, BackendPixelFormat::RGBA8Unorm, FormatClass::Required, 2, false, false, false,
        true}},
      {{Format::INDEX16, BackendPixelFormat::Unknown, FormatClass::Required, 2, false, false, false,
        true}},
      {{Format::INDEX32, BackendPixelFormat::Unknown, FormatClass::Required, 4, false, false, false,
        true}},
  };
  return entries;
}

}  // namespace

const std::vector<FormatInfo>& formatTable() {
  static const std::vector<FormatInfo> table = [] {
    std::vector<FormatInfo> out;
    out.reserve(formatEntries().size());
    for (const auto& entry : formatEntries()) {
      out.push_back(entry.info);
    }
    return out;
  }();
  return table;
}

const FormatInfo* findFormatInfo(Format format) {
  for (const auto& entry : formatTable()) {
    if (entry.format == format) {
      return &entry;
    }
  }
  return nullptr;
}

FormatClass classifyFormat(Format format) {
  if (const auto* info = findFormatInfo(format)) {
    return info->support;
  }
  return FormatClass::Unsupported;
}

BackendPixelFormat backendPixelFormat(Format format) {
  if (const auto* info = findFormatInfo(format)) {
    return info->backendFormat;
  }
  return BackendPixelFormat::Unknown;
}

u32 bytesPerPixel(Format format) {
  if (const auto* info = findFormatInfo(format)) {
    return info->bytesPerPixel;
  }
  return 0;
}

bool isCompressedFormat(Format format) {
  return isCompressedFormatImpl(format);
}

u32 formatBlockWidth(Format format) {
  if (const auto layout = lookupCoreFormatLayout(format)) {
    return layout->blockWidth;
  }
  return isPackedYuvFormat(format) ? 2u : 1u;
}

u32 formatBlockHeight(Format format) {
  if (const auto layout = lookupCoreFormatLayout(format)) {
    return layout->blockHeight;
  }
  return 1u;
}

u32 formatBlockBytes(Format format) {
  if (const auto layout = lookupCoreFormatLayout(format)) {
    return layout->blockBytes;
  }
  return bytesPerPixel(format);
}

u32 formatRowPitch(Format format, u32 width) {
  if (width == 0) {
    return 0;
  }
  if (isPlanarYuvFormat(format)) {
    return (width + 3u) & ~3u;
  }
  if (const auto layout = lookupCoreFormatLayout(format)) {
    return static_cast<u32>(dxmt9::d3d9::generated::formatRowPitch64(*layout, width));
  }
  if (isPackedYuvFormat(format)) {
    return ((width + 1u) / 2u) * 4u;
  }
  const u32 blockBytes = formatBlockBytes(format);
  if (blockBytes == 0) {
    return 0;
  }
  const u32 blockWidth = formatBlockWidth(format);
  const u32 blockColumns = (width + blockWidth - 1u) / blockWidth;
  return blockColumns * blockBytes;
}

u32 formatRowCount(Format format, u32 height) {
  if (height == 0) {
    return 0;
  }
  if (const auto layout = lookupCoreFormatLayout(format)) {
    return static_cast<u32>(dxmt9::d3d9::generated::formatRowCount64(*layout, height));
  }
  if (formatBlockBytes(format) == 0) {
    return 0;
  }
  const u32 blockHeight = formatBlockHeight(format);
  return (height + blockHeight - 1u) / blockHeight;
}

std::size_t formatByteSize(Format format, u32 width, u32 height) {
  if (width == 0 || height == 0) {
    return 0;
  }
  if (format == Format::YV12) {
    const std::size_t yPitch = formatRowPitch(format, width);
    const std::size_t cPitch = yPitch / 2u;
    const std::size_t cHeight = (static_cast<std::size_t>(height) + 1u) / 2u;
    return yPitch * height + 2u * cPitch * cHeight;
  }
  if (format == Format::NV12) {
    const std::size_t yPitch = formatRowPitch(format, width);
    const std::size_t cHeight = (static_cast<std::size_t>(height) + 1u) / 2u;
    return yPitch * height + yPitch * cHeight;
  }
  return static_cast<std::size_t>(formatRowPitch(format, width)) * formatRowCount(format, height);
}

std::string formatName(Format format) {
  switch (format) {
    case Format::Unknown:
      return "Unknown";
    case Format::A8R8G8B8:
      return "A8R8G8B8";
    case Format::X8R8G8B8:
      return "X8R8G8B8";
    case Format::A8B8G8R8:
      return "A8B8G8R8";
    case Format::X8B8G8R8:
      return "X8B8G8R8";
    case Format::R5G6B5:
      return "R5G6B5";
    case Format::A1R5G5B5:
      return "A1R5G5B5";
    case Format::X1R5G5B5:
      return "X1R5G5B5";
    case Format::A4R4G4B4:
      return "A4R4G4B4";
    case Format::X4R4G4B4:
      return "X4R4G4B4";
    case Format::A8:
      return "A8";
    case Format::R8G8B8:
      return "R8G8B8";
    case Format::A16B16G16R16F:
      return "A16B16G16R16F";
    case Format::A32B32G32R32F:
      return "A32B32G32R32F";
    case Format::G16R16F:
      return "G16R16F";
    case Format::R16F:
      return "R16F";
    case Format::G32R32F:
      return "G32R32F";
    case Format::R32F:
      return "R32F";
    case Format::A16B16G16R16:
      return "A16B16G16R16";
    case Format::Q16W16V16U16:
      return "Q16W16V16U16";
    case Format::G16R16:
      return "G16R16";
    case Format::A2R10G10B10:
      return "A2R10G10B10";
    case Format::A2B10G10R10:
      return "A2B10G10R10";
    case Format::L8:
      return "L8";
    case Format::L16:
      return "L16";
    case Format::A8L8:
      return "A8L8";
    case Format::A4L4:
      return "A4L4";
    case Format::A8P8:
      return "A8P8";
    case Format::P8:
      return "P8";
    case Format::V8U8:
      return "V8U8";
    case Format::L6V5U5:
      return "L6V5U5";
    case Format::X8L8V8U8:
      return "X8L8V8U8";
    case Format::Q8W8V8U8:
      return "Q8W8V8U8";
    case Format::V16U16:
      return "V16U16";
    case Format::CxV8U8:
      return "CxV8U8";
    case Format::DXT1:
      return "DXT1";
    case Format::DXT2:
      return "DXT2";
    case Format::DXT3:
      return "DXT3";
    case Format::DXT4:
      return "DXT4";
    case Format::DXT5:
      return "DXT5";
    case Format::ATI1:
      return "ATI1";
    case Format::BC4:
      return "BC4";
    case Format::ATI2:
      return "ATI2";
    case Format::BC5:
      return "BC5";
    case Format::D24S8:
      return "D24S8";
    case Format::D24X8:
      return "D24X8";
    case Format::D16:
      return "D16";
    case Format::D32:
      return "D32";
    case Format::D32F_LOCKABLE:
      return "D32F_LOCKABLE";
    case Format::D32_LOCKABLE:
      return "D32_LOCKABLE";
    case Format::D16_LOCKABLE:
      return "D16_LOCKABLE";
    case Format::D15S1:
      return "D15S1";
    case Format::D24X4S4:
      return "D24X4S4";
    case Format::D24FS8:
      return "D24FS8";
    case Format::S8_LOCKABLE:
      return "S8_LOCKABLE";
    case Format::INTZ:
      return "INTZ";
    case Format::DF16:
      return "DF16";
    case Format::DF24:
      return "DF24";
    case Format::Resz:
      return "RESZ";
    case Format::NullRt:
      return "NULL";
    case Format::Atoc:
      return "ATOC";
    case Format::Nvdb:
      return "NVDB";
    case Format::Rawz:
      return "RAWZ";
    case Format::YV12:
      return "YV12";
    case Format::NV12:
      return "NV12";
    case Format::YUY2:
      return "YUY2";
    case Format::UYVY:
      return "UYVY";
    case Format::INDEX16:
      return "INDEX16";
    case Format::INDEX32:
      return "INDEX32";
  }
  return "Unknown";
}

bool formatSupportsUsage(Format format, u32 usage, const BackendLimits& limits) {
  const auto* info = findFormatInfo(format);
  if (!info || info->support == FormatClass::Unsupported) {
    return false;
  }

  if ((usage & UsageAutoGenMipmap) != 0u) {
    // The promoted path is a real Metal blit mip generator, not an
    // informational capability bit. Reject formats for which a generated,
    // filterable color pyramid is not a valid backend representation.
    if (info->backendFormat == BackendPixelFormat::Unknown || info->depthStencil ||
        info->compressed || format == Format::NullRt) {
      return false;
    }
    switch (format) {
      case Format::A8:
      case Format::R32F:
      case Format::G32R32F:
      case Format::A32B32G32R32F:
        return false;
      default:
        break;
    }
  }

  if (format == Format::A2R10G10B10 && !limits.supportsBgr10A2) {
    return false;
  }

  if ((usage & UsageRenderTarget) != 0) {
    if (!info->renderTarget || info->depthStencil || info->compressed) {
      return false;
    }
  }

  if ((usage & UsageDepthStencil) != 0) {
    if (!info->depthStencil) {
      return false;
    }
    if (format == Format::D24FS8 && !limits.supportsDepth32FloatStencil8) {
      return false;
    }
  }

  if ((usage & UsageQueryPostPixelShaderBlending) != 0) {
    if (!info->renderTarget || info->depthStencil || info->compressed || format == Format::NullRt) {
      return false;
    }
    switch (format) {
      case Format::G32R32F:
      case Format::A32B32G32R32F:
        return false;
      default:
        break;
    }
  }

  if (info->support == FormatClass::Optional) {
    if (format == Format::A2R10G10B10) {
      return limits.supportsBgr10A2;
    }
    if (format == Format::D24FS8) {
      return limits.supportsDepth32FloatStencil8;
    }
  }

  if (isCompressedFormat(format) &&
      ((usage & UsageRenderTarget) != 0 || (usage & UsageDepthStencil) != 0)) {
    return false;
  }

  if (isYuvFormat(format) && usage != 0u) {
    return false;
  }

  if (format == Format::R8G8B8 && usage != 0) {
    return false;
  }

  return true;
}

bool isDisplayModeFormat(Format format) {
  return dxmt9::d3d9::generated::isFactoryDisplayModeFormat(toLayoutD3d9Format(format));
}

std::vector<DisplayMode> makeAdapterModes(Format format, const BackendLimits& limits) {
  if (!isDisplayModeFormat(format) || !formatSupportsUsage(format, UsageRenderTarget, limits)) {
    return {};
  }

  constexpr std::array<std::pair<u32, u32>, 6> kCommonModes = {
      std::pair{640u, 480u},  std::pair{800u, 600u},  std::pair{1024u, 768u},
      std::pair{1280u, 720u}, std::pair{1366u, 768u}, std::pair{1920u, 1080u},
  };

  std::vector<DisplayMode> modes;
  for (const auto& [width, height] : kCommonModes) {
    if (width > limits.maxTextureSize || height > limits.maxTextureSize) {
      continue;
    }
    modes.push_back({width, height, 60, format});
  }
  return modes;
}

std::vector<DisplayMode> filterModesByAspectRatio(const std::vector<DisplayMode>& modes,
                                                  std::string_view ratioSpec,
                                                  const DisplayMode& desktopFallback) {
  if (ratioSpec.empty() || modes.empty()) {
    return modes;
  }
  const auto ratio = util::parseAspectRatio(ratioSpec);
  if (!ratio || !ratio->valid()) {
    util::logf(util::LogLevel::Warn, "dxmt9-factory",
               "ignoring invalid d3d9.forceAspectRatio '%.*s'", static_cast<int>(ratioSpec.size()),
               ratioSpec.data());
    return modes;
  }
  const double target = static_cast<double>(ratio->width) / static_cast<double>(ratio->height);
  std::vector<DisplayMode> filtered;
  filtered.reserve(modes.size());
  for (const auto& mode : modes) {
    if (mode.height == 0u) {
      continue;
    }
    const double actual = static_cast<double>(mode.width) / static_cast<double>(mode.height);
    if (std::abs(actual - target) <= 0.025) {
      filtered.push_back(mode);
    }
  }
  if (filtered.empty()) {
    return {desktopFallback};
  }
  return filtered;
}

void applyShaderModelCap(DeviceCaps& caps, std::uint8_t shaderModel) noexcept {
  // F-CAPS-1.2: Lean-reflected d3d9.shaderModel cap projection.
  const auto sm = dxmt9::d3d9::generated::resolveShaderModelCaps(shaderModel);
  if (shaderModel < 3u) {
    caps.vertexShaderVersion = sm.vsVersion;
    caps.pixelShaderVersion = sm.psVersion;
    caps.maxVertexShaderConst = sm.maxVsConst;
    if (!sm.supportsVs20) caps.vs20Caps = 0u;
    if (!sm.supportsPs20) caps.ps20Caps = 0u;
    caps.maxVertexShader30InstructionSlots = 0u;
    caps.maxPixelShader30InstructionSlots = 0u;
  }
}

// hashBytes / hashString moved to src/util/util_hash.cpp so the ELF
// winemetal_dxmt9.so unix module can link them without pulling d3d9 in.

DeviceCaps makeDefaultCaps(const BackendLimits& limits) {
  constexpr u32 kCaps = 0x00000000u;
  constexpr u32 kCaps2 = 0x20000u | 0x40000000u | 0x20000000u;
  constexpr u32 kCaps3 = 0x00000020u | 0x00000100u | 0x00000200u;
  // R-CAPS-9: PE cursor methods create and toggle a Win32 color HCURSOR via
  // CreateIconIndirect / SetCursor / SetCursorPos (D3DCURSORCAPS_COLOR).
  // D3DCURSORCAPS_LOWRES remains clear.
  constexpr u32 kCursorCaps = 0x00000001u;
  constexpr u32 kPrimitiveMiscCaps = 0x002ecff2u;
  // D3DPRASTERCAPS_DITHER (0x01) is backed by ordered 4x4 Bayer dithering on
  // 16-bit color render targets (B5G6R5, BGR5A1, ABGR4).
  constexpr u32 kRasterCaps = 0x07332191u;
  constexpr u32 kCmpCaps = 0x000000ffu;
  constexpr u32 kShadeCaps = 0x00000008u | 0x00000200u | 0x00004000u | 0x00080000u;
  constexpr u32 kTextureCaps = 0x0001ec85u;
  constexpr u32 kFilterCaps = 0x07030700u;
  constexpr u32 kCubeFilterCaps = 0x07030700u;
  constexpr u32 kVolumeFilterCaps = 0x03030300u;
  constexpr u32 kStretchRectFilterCaps = 0x03000300u;
  // Includes D3DPTADDRESSCAPS_MIRRORONCE (0x20), mapped to
  // MTLSamplerAddressModeMirrorClampToEdge.
  constexpr u32 kAddressCaps = 0x0000003fu;
  constexpr u32 kStencilCaps = 0x00000001u | 0x00000002u | 0x00000004u | 0x00000008u | 0x00000010u |
                               0x00000020u | 0x00000040u | 0x00000080u | 0x00000100u;
  constexpr u32 kSrcBlendCaps = 0x00003fffu;
  constexpr u32 kDestBlendCaps = 0x000027ffu;
  constexpr u32 kTextureOpCaps = 0x03feffffu;
  constexpr u32 kVertexProcessingCaps = 0x0000013bu;
  constexpr u32 kDeclTypes = 0x000003ffu;
  constexpr u32 kFvfCaps = 0x00100008u;
  constexpr u32 kLineCaps = 0x0000001fu;
  constexpr u32 kDevCaps = 0x0019aff0u;
  constexpr u32 kDevCaps2 = 0x00000001u | 0x00000010u | 0x00000040u;

  DeviceCaps caps;
  caps.maxTextureWidth = std::min(16384u, limits.maxTextureSize);
  caps.maxTextureHeight = std::min(16384u, limits.maxTextureSize);
  caps.maxRenderTargetWidth = caps.maxTextureWidth;
  caps.maxRenderTargetHeight = caps.maxTextureHeight;
  caps.maxAnisotropy = limits.maxAnisotropy;
  caps.numSimultaneousRTs = std::min(kMaxRenderTargets, limits.maxColorAttachments);
  caps.maxVertexShaderConst = kMaxVertexConstants;
  caps.maxSimultaneousTextures = 8;
  caps.maxActiveLights = kMaxLights;
  caps.maxStreams = kMaxStreams;
  caps.vertexShaderVersion = 0xfffe0300u;
  caps.pixelShaderVersion = 0xffff0300u;
  caps.caps = kCaps;
  caps.caps2 = kCaps2;
  caps.caps3 = kCaps3;
  caps.presentationIntervals = 0x80000000u | 0x00000001u | 0x00000002u;
  caps.cursorCaps = kCursorCaps;
  caps.primitiveMiscCaps = kPrimitiveMiscCaps;
  caps.textureCaps = kTextureCaps;
  caps.textureFilterCaps = kFilterCaps;
  caps.cubetextureFilterCaps = kCubeFilterCaps;
  caps.volumeTextureFilterCaps = kVolumeFilterCaps;
  caps.rasterCaps = kRasterCaps;
  caps.zCmpCaps = kCmpCaps;
  caps.alphaCmpCaps = kCmpCaps;
  caps.shadeCaps = kShadeCaps;
  caps.stencilCaps = kStencilCaps;
  caps.srcBlendCaps = kSrcBlendCaps;
  caps.destBlendCaps = kDestBlendCaps;
  caps.alphaBlendCaps = kCmpCaps;
  caps.textureBlendCaps = kTextureOpCaps;
  caps.textureAddressCaps = kAddressCaps;
  caps.volumeTextureAddressCaps = kAddressCaps;
  caps.lineCaps = kLineCaps;
  caps.fvfCaps = kFvfCaps;
  caps.vertexProcessingCaps = kVertexProcessingCaps;
  caps.devCaps = kDevCaps;
  caps.devCaps2 = kDevCaps2;
  caps.declTypes = kDeclTypes;
  caps.stretchRectFilterCaps = kStretchRectFilterCaps;
  caps.vs20Caps = 0x00000001u;
  caps.ps20Caps = 0x0000001fu;
  caps.maxTextureRepeat = 32768;
  caps.maxTextureAspectRatio = 16384;
  caps.maxUserClipPlanes = kMaxClipPlanes;
  caps.maxPointSize = 64.0f;
  caps.maxPrimitiveCount = 5592405;
  caps.maxStreamStride = 1024;
  caps.maxVertexBlendMatrixIndex = 0;
  caps.pixelShader1xMaxValue = 1024.0f;
  caps.vertexTextureFilterCaps = 0x01000100u;
  caps.maxVShaderInstructionsExecuted = 65535;
  caps.maxPShaderInstructionsExecuted = 65535;
  caps.maxVertexShader30InstructionSlots = 512;
  caps.maxPixelShader30InstructionSlots = 512;
  applyShaderModelCap(caps, util::runtimeConfig().shaderModel);
  return caps;
}

std::array<f32, 2> halfPixelFixup(const Viewport& viewport) {
  if (viewport.width == 0 || viewport.height == 0) {
    return {0.0f, 0.0f};
  }
  return {1.0f / static_cast<f32>(viewport.width), -1.0f / static_cast<f32>(viewport.height)};
}

}  // namespace dxmt9::core
