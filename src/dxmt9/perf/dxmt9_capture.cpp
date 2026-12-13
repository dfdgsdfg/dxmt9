#include "dxmt9_capture.hpp"

#include "config/config.hpp"
#include "util_bmp.hpp"

#include <cstdlib>

namespace dxmt9::core::metalcapture {

u64 gpuDumpTextureHandle() {
  static const u64 handle = util::getenvU64Auto("DXMT9_DUMP_GPU_TEXTURE_HANDLE").value_or(0ull);
  return handle;
}

const char* gpuDumpTexturePath() {
  static const std::string path = util::getenvString("DXMT9_DUMP_GPU_TEXTURE_PATH");
  return path.empty() ? nullptr : path.c_str();
}

namespace {

dxmt9::util::BmpPixelFormat toBmpPixelFormat(Format format) noexcept {
  using dxmt9::util::BmpPixelFormat;
  switch (format) {
    case Format::A8R8G8B8:
      return BmpPixelFormat::A8R8G8B8;
    case Format::X8R8G8B8:
      return BmpPixelFormat::X8R8G8B8;
    case Format::A8B8G8R8:
      return BmpPixelFormat::A8B8G8R8;
    case Format::X8B8G8R8:
      return BmpPixelFormat::X8B8G8R8;
    case Format::R5G6B5:
      return BmpPixelFormat::R5G6B5;
    case Format::A1R5G5B5:
      return BmpPixelFormat::A1R5G5B5;
    case Format::X1R5G5B5:
      return BmpPixelFormat::X1R5G5B5;
    case Format::A4R4G4B4:
      return BmpPixelFormat::A4R4G4B4;
    case Format::A8:
      return BmpPixelFormat::A8;
    case Format::L8:
      return BmpPixelFormat::L8;
    case Format::A8L8:
      return BmpPixelFormat::A8L8;
    case Format::A2R10G10B10:
      return BmpPixelFormat::A2R10G10B10;
    case Format::A2B10G10R10:
      return BmpPixelFormat::A2B10G10R10;
    default:
      return BmpPixelFormat::Unknown;
  }
}

}  // namespace

bool writeTextureBmp(const std::string& path, Format format, u32 width, u32 height, u32 pitch,
                     std::span<const u8> bytes) {
  return dxmt9::util::writeBmp(path, toBmpPixelFormat(format), width, height, pitch, bytes);
}

}  // namespace dxmt9::core::metalcapture
