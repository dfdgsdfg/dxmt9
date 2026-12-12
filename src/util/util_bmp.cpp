#include "util_bmp.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <vector>

namespace dxmt9::util {

namespace {

struct BmpRgba {
  float r = 0.0f;
  float g = 0.0f;
  float b = 0.0f;
  float a = 0.0f;
};

std::uint32_t clampToByte(float value) {
  value = std::clamp(value, 0.0f, 1.0f);
  return static_cast<std::uint32_t>(std::lround(value * 255.0f)) & 0xffu;
}

std::uint32_t bmpBytesPerPixel(BmpPixelFormat format) {
  switch (format) {
    case BmpPixelFormat::A8R8G8B8:
    case BmpPixelFormat::X8R8G8B8:
    case BmpPixelFormat::A8B8G8R8:
    case BmpPixelFormat::X8B8G8R8:
    case BmpPixelFormat::A2R10G10B10:
    case BmpPixelFormat::A2B10G10R10:
      return 4;
    case BmpPixelFormat::R5G6B5:
    case BmpPixelFormat::A1R5G5B5:
    case BmpPixelFormat::X1R5G5B5:
    case BmpPixelFormat::A4R4G4B4:
    case BmpPixelFormat::A8L8:
      return 2;
    case BmpPixelFormat::A8:
    case BmpPixelFormat::L8:
      return 1;
    case BmpPixelFormat::Unknown:
      return 0;
  }
  return 0;
}

BmpRgba decodeBmpColor(BmpPixelFormat format, const std::uint8_t* src) {
  switch (format) {
    case BmpPixelFormat::A8R8G8B8:
    case BmpPixelFormat::X8R8G8B8:
      return {src[2] / 255.0f, src[1] / 255.0f, src[0] / 255.0f,
              format == BmpPixelFormat::X8R8G8B8 ? 1.0f : src[3] / 255.0f};
    case BmpPixelFormat::A8B8G8R8:
    case BmpPixelFormat::X8B8G8R8:
      return {src[0] / 255.0f, src[1] / 255.0f, src[2] / 255.0f,
              format == BmpPixelFormat::X8B8G8R8 ? 1.0f : src[3] / 255.0f};
    case BmpPixelFormat::R5G6B5: {
      const auto v = std::bit_cast<std::uint16_t>(std::array<std::uint8_t, 2>{src[0], src[1]});
      return {((v >> 11) & 0x1f) / 31.0f, ((v >> 5) & 0x3f) / 63.0f, (v & 0x1f) / 31.0f, 1.0f};
    }
    case BmpPixelFormat::A1R5G5B5:
    case BmpPixelFormat::X1R5G5B5: {
      const auto v = std::bit_cast<std::uint16_t>(std::array<std::uint8_t, 2>{src[0], src[1]});
      return {((v >> 10) & 0x1f) / 31.0f, ((v >> 5) & 0x1f) / 31.0f, (v & 0x1f) / 31.0f,
              format == BmpPixelFormat::X1R5G5B5 ? 1.0f
              : ((v >> 15) & 1u)                 ? 1.0f
                                                 : 0.0f};
    }
    case BmpPixelFormat::A4R4G4B4: {
      const auto v = std::bit_cast<std::uint16_t>(std::array<std::uint8_t, 2>{src[0], src[1]});
      return {((v >> 8) & 0xf) / 15.0f, ((v >> 4) & 0xf) / 15.0f, (v & 0xf) / 15.0f,
              ((v >> 12) & 0xf) / 15.0f};
    }
    case BmpPixelFormat::A8:
      return {0.0f, 0.0f, 0.0f, src[0] / 255.0f};
    case BmpPixelFormat::L8: {
      const float l = src[0] / 255.0f;
      return {l, l, l, 1.0f};
    }
    case BmpPixelFormat::A8L8:
      return {src[0] / 255.0f, src[0] / 255.0f, src[0] / 255.0f, src[1] / 255.0f};
    case BmpPixelFormat::A2R10G10B10: {
      const auto v = std::bit_cast<std::uint32_t>(
          std::array<std::uint8_t, 4>{src[0], src[1], src[2], src[3]});
      return {((v >> 20) & 0x3ff) / 1023.0f, ((v >> 10) & 0x3ff) / 1023.0f, (v & 0x3ff) / 1023.0f,
              ((v >> 30) & 0x3) / 3.0f};
    }
    case BmpPixelFormat::A2B10G10R10: {
      const auto v = std::bit_cast<std::uint32_t>(
          std::array<std::uint8_t, 4>{src[0], src[1], src[2], src[3]});
      return {(v & 0x3ff) / 1023.0f, ((v >> 10) & 0x3ff) / 1023.0f, ((v >> 20) & 0x3ff) / 1023.0f,
              ((v >> 30) & 0x3) / 3.0f};
    }
    case BmpPixelFormat::Unknown:
      return {};
  }
  return {};
}

}  // namespace

bool writeBmp(const std::string& path, BmpPixelFormat format, std::uint32_t width,
              std::uint32_t height, std::uint32_t pitch, std::span<const std::uint8_t> bytes) {
  if (path.empty() || width == 0 || height == 0 || pitch == 0) {
    return false;
  }
  const std::uint32_t srcBytesPerPixel = bmpBytesPerPixel(format);
  if (srcBytesPerPixel == 0 || bytes.size() < static_cast<std::size_t>(pitch) * height) {
    return false;
  }

  const std::uint32_t bytesPerRow = width * 4;
  const std::uint32_t imageSize = bytesPerRow * height;
  const std::uint32_t fileSize = 14 + 40 + imageSize;
  std::vector<std::uint8_t> out(fileSize, 0);

  auto writeU16 = [&](std::size_t offset, std::uint16_t value) {
    out[offset + 0] = static_cast<std::uint8_t>(value & 0xffu);
    out[offset + 1] = static_cast<std::uint8_t>((value >> 8) & 0xffu);
  };
  auto writeU32 = [&](std::size_t offset, std::uint32_t value) {
    out[offset + 0] = static_cast<std::uint8_t>(value & 0xffu);
    out[offset + 1] = static_cast<std::uint8_t>((value >> 8) & 0xffu);
    out[offset + 2] = static_cast<std::uint8_t>((value >> 16) & 0xffu);
    out[offset + 3] = static_cast<std::uint8_t>((value >> 24) & 0xffu);
  };
  auto writeI32 = [&](std::size_t offset, std::int32_t value) {
    writeU32(offset, static_cast<std::uint32_t>(value));
  };

  out[0] = 'B';
  out[1] = 'M';
  writeU32(2, fileSize);
  writeU32(10, 14 + 40);
  writeU32(14, 40);
  writeI32(18, static_cast<std::int32_t>(width));
  writeI32(22, -static_cast<std::int32_t>(height));
  writeU16(26, 1);
  writeU16(28, 32);
  writeU32(30, 0);
  writeU32(34, imageSize);
  writeI32(38, 2835);
  writeI32(42, 2835);

  std::size_t dstOffset = 14 + 40;
  for (std::uint32_t y = 0; y < height; ++y) {
    const std::uint8_t* srcRow = bytes.data() + static_cast<std::size_t>(y) * pitch;
    for (std::uint32_t x = 0; x < width; ++x) {
      const auto color = decodeBmpColor(format, srcRow + x * srcBytesPerPixel);
      out[dstOffset++] = static_cast<std::uint8_t>(clampToByte(color.b));
      out[dstOffset++] = static_cast<std::uint8_t>(clampToByte(color.g));
      out[dstOffset++] = static_cast<std::uint8_t>(clampToByte(color.r));
      out[dstOffset++] = static_cast<std::uint8_t>(clampToByte(color.a));
    }
  }

  std::error_code ec;
  std::filesystem::create_directories(std::filesystem::path(path).parent_path(), ec);
  std::ofstream stream(path, std::ios::binary);
  if (!stream) {
    return false;
  }
  stream.write(reinterpret_cast<const char*>(out.data()), static_cast<std::streamsize>(out.size()));
  return stream.good();
}

}  // namespace dxmt9::util
