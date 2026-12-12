#pragma once

#include <cstdint>
#include <span>
#include <string>

namespace dxmt9::util {

enum class BmpPixelFormat : std::uint32_t {
  Unknown = 0,
  A8R8G8B8,
  X8R8G8B8,
  A8B8G8R8,
  X8B8G8R8,
  R5G6B5,
  A1R5G5B5,
  X1R5G5B5,
  A4R4G4B4,
  A8,
  L8,
  A8L8,
  A2R10G10B10,
  A2B10G10R10,
};

bool writeBmp(const std::string& path, BmpPixelFormat format, std::uint32_t width,
              std::uint32_t height, std::uint32_t pitch, std::span<const std::uint8_t> bytes);

}  // namespace dxmt9::util
