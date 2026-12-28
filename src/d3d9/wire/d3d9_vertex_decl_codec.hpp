// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once

// Portable D3D9 vertex declaration vector encode/decode helpers shared between
// PE ProcessVertices (Windows i686/x86_64) and native host fuzzing/tests.
// Guards NaN/Inf and LLP64 32-bit `long` overflow in float-to-integer rounding
// and enforces explicit source/destination byte bounds on every format.

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>

namespace dxmt9::d3d9 {

inline constexpr std::uint32_t kDeclTypeFloat1 = 0u;
inline constexpr std::uint32_t kDeclTypeFloat2 = 1u;
inline constexpr std::uint32_t kDeclTypeFloat3 = 2u;
inline constexpr std::uint32_t kDeclTypeFloat4 = 3u;
inline constexpr std::uint32_t kDeclTypeD3dColor = 4u;
inline constexpr std::uint32_t kDeclTypeUByte4 = 5u;
inline constexpr std::uint32_t kDeclTypeShort2 = 6u;
inline constexpr std::uint32_t kDeclTypeShort4 = 7u;
inline constexpr std::uint32_t kDeclTypeUByte4N = 8u;
inline constexpr std::uint32_t kDeclTypeShort2N = 9u;
inline constexpr std::uint32_t kDeclTypeShort4N = 10u;
inline constexpr std::uint32_t kDeclTypeUShort2N = 11u;
inline constexpr std::uint32_t kDeclTypeUShort4N = 12u;
inline constexpr std::uint32_t kDeclTypeUDec3 = 13u;
inline constexpr std::uint32_t kDeclTypeDec3N = 14u;
inline constexpr std::uint32_t kDeclTypeFloat16_2 = 15u;
inline constexpr std::uint32_t kDeclTypeFloat16_4 = 16u;

[[nodiscard]] inline constexpr std::uint32_t vertexDeclTypeByteSize(std::uint32_t type) noexcept {
  switch (type) {
    case kDeclTypeFloat1:
    case kDeclTypeD3dColor:
    case kDeclTypeUByte4:
    case kDeclTypeShort2:
    case kDeclTypeUByte4N:
    case kDeclTypeShort2N:
    case kDeclTypeUShort2N:
    case kDeclTypeUDec3:
    case kDeclTypeDec3N:
    case kDeclTypeFloat16_2:
      return 4u;
    case kDeclTypeFloat2:
    case kDeclTypeShort4:
    case kDeclTypeShort4N:
    case kDeclTypeUShort4N:
    case kDeclTypeFloat16_4:
      return 8u;
    case kDeclTypeFloat3:
      return 12u;
    case kDeclTypeFloat4:
      return 16u;
    default:
      return 0u;
  }
}

[[nodiscard]] inline float vertexClamp01(float value) noexcept {
  if (!(value > 0.0f)) return 0.0f;
  if (value >= 1.0f) return 1.0f;
  return value;
}

[[nodiscard]] inline std::uint8_t vertexFloatColorByte(float value) noexcept {
  return static_cast<std::uint8_t>(vertexClamp01(value) * 255.0f + 0.5f);
}

inline void vertexUnpackD3DColor(std::uint32_t color, float out[4]) noexcept {
  out[0] = static_cast<float>((color >> 16u) & 0xffu) / 255.0f;
  out[1] = static_cast<float>((color >> 8u) & 0xffu) / 255.0f;
  out[2] = static_cast<float>(color & 0xffu) / 255.0f;
  out[3] = static_cast<float>((color >> 24u) & 0xffu) / 255.0f;
}

[[nodiscard]] inline std::uint32_t vertexPackD3DColor(const float in[4]) noexcept {
  return (static_cast<std::uint32_t>(vertexFloatColorByte(in[3])) << 24u) |
         (static_cast<std::uint32_t>(vertexFloatColorByte(in[0])) << 16u) |
         (static_cast<std::uint32_t>(vertexFloatColorByte(in[1])) << 8u) |
         static_cast<std::uint32_t>(vertexFloatColorByte(in[2]));
}

[[nodiscard]] inline float vertexSnorm16ToFloat(std::int16_t value) noexcept {
  if (value <= -32768) return -1.0f;
  return static_cast<float>(value) / 32767.0f;
}

[[nodiscard]] inline float vertexUnorm16ToFloat(std::uint16_t value) noexcept {
  return static_cast<float>(value) / 65535.0f;
}

[[nodiscard]] inline float vertexSnorm10ToFloat(std::uint32_t value) noexcept {
  std::int32_t signedValue = static_cast<std::int32_t>(value & 0x3ffu);
  if (signedValue & 0x200) signedValue |= ~0x3ff;
  if (signedValue <= -512) return -1.0f;
  return static_cast<float>(signedValue) / 511.0f;
}

[[nodiscard]] inline float vertexHalfToFloat(std::uint16_t value) noexcept {
  const std::uint32_t sign = (static_cast<std::uint32_t>(value) & 0x8000u) << 16u;
  const std::uint32_t exp5 = (static_cast<std::uint32_t>(value) >> 10u) & 0x1fu;
  const std::uint32_t mant10 = static_cast<std::uint32_t>(value) & 0x3ffu;
  std::uint32_t bits = sign;
  if (exp5 == 0u) {
    if (mant10 != 0u) {
      const std::uint32_t shift = static_cast<std::uint32_t>(std::countl_zero(mant10)) - 21u;
      const std::uint32_t normMant = (mant10 << shift) & 0x3ffu;
      const std::uint32_t exp32 = 113u - shift;
      bits |= (exp32 << 23u) | (normMant << 13u);
    }
  } else if (exp5 == 0x1fu) {
    bits |= 0x7f800000u | (mant10 == 0u ? 0u : 0x00400000u);
  } else {
    bits |= ((exp5 + 112u) << 23u) | (mant10 << 13u);
  }
  float result = 0.0f;
  std::memcpy(&result, &bits, sizeof(result));
  return result;
}

[[nodiscard]] inline std::uint16_t vertexFloatToHalf(float value) noexcept {
  std::uint32_t bits = 0u;
  std::memcpy(&bits, &value, sizeof(bits));
  const std::uint32_t sign = (bits >> 16u) & 0x8000u;
  std::int32_t exponent = static_cast<std::int32_t>((bits >> 23u) & 0xffu) - 127 + 15;
  std::uint32_t mantissa = bits & 0x7fffffu;

  if (((bits >> 23u) & 0xffu) == 0xffu) {
    if (mantissa == 0u) return static_cast<std::uint16_t>(sign | 0x7c00u);
    return static_cast<std::uint16_t>(sign | 0x7e00u);
  }
  if (exponent >= 31) return static_cast<std::uint16_t>(sign | 0x7c00u);
  if (exponent <= 0) {
    if (exponent < -10) return static_cast<std::uint16_t>(sign);
    mantissa |= 0x800000u;
    const std::uint32_t shift = static_cast<std::uint32_t>(14 - exponent);
    std::uint32_t halfMantissa = mantissa >> shift;
    if ((mantissa >> (shift - 1u)) & 1u) ++halfMantissa;
    return static_cast<std::uint16_t>(sign | halfMantissa);
  }

  std::uint32_t halfMantissa = mantissa >> 13u;
  if (mantissa & 0x1000u) {
    ++halfMantissa;
    if (halfMantissa == 0x400u) {
      halfMantissa = 0u;
      ++exponent;
      if (exponent >= 31) return static_cast<std::uint16_t>(sign | 0x7c00u);
    }
  }
  return static_cast<std::uint16_t>(sign | (static_cast<std::uint32_t>(exponent) << 10u) |
                                    halfMantissa);
}

[[nodiscard]] inline std::int32_t vertexFloatToIntClamped(float value, std::int32_t lo,
                                                          std::int32_t hi) noexcept {
  if (std::isnan(value)) return (lo <= 0 && 0 <= hi) ? 0 : lo;
  if (value <= static_cast<float>(lo)) return lo;
  if (value >= static_cast<float>(hi)) return hi;
  return static_cast<std::int32_t>(std::lround(value));
}

[[nodiscard]] inline std::int16_t vertexFloatToSnorm16(float value) noexcept {
  if (std::isnan(value)) return 0;
  if (value <= -1.0f) return static_cast<std::int16_t>(-32768);
  if (value >= 1.0f) return static_cast<std::int16_t>(32767);
  return static_cast<std::int16_t>(std::lround(value * 32767.0f));
}

[[nodiscard]] inline std::uint16_t vertexFloatToUnorm16(float value) noexcept {
  return static_cast<std::uint16_t>(std::lround(vertexClamp01(value) * 65535.0f));
}

[[nodiscard]] inline std::int32_t vertexFloatToSnorm10Bits(float value) noexcept {
  if (std::isnan(value)) return 0;
  if (value <= -1.0f) return 0x200;
  if (value >= 1.0f) return 0x1ff;
  return static_cast<std::int32_t>(std::lround(value * 511.0f)) & 0x3ff;
}

[[nodiscard]] inline bool encodeVertexDeclVector(const float in[4], std::uint32_t type,
                                                 std::uint8_t* destination,
                                                 std::size_t dstBytes = 16u) noexcept {
  if (!in || !destination) return false;
  const std::uint32_t req = vertexDeclTypeByteSize(type);
  if (req == 0u || dstBytes < req) return false;
  switch (type) {
    case kDeclTypeFloat1:
    case kDeclTypeFloat2:
    case kDeclTypeFloat3:
    case kDeclTypeFloat4:
      std::memcpy(destination, in, req);
      return true;
    case kDeclTypeD3dColor: {
      const std::uint32_t color = vertexPackD3DColor(in);
      std::memcpy(destination, &color, sizeof(color));
      return true;
    }
    case kDeclTypeShort2: {
      std::int16_t out[2] = {
          static_cast<std::int16_t>(vertexFloatToIntClamped(in[0], -32768, 32767)),
          static_cast<std::int16_t>(vertexFloatToIntClamped(in[1], -32768, 32767)),
      };
      std::memcpy(destination, out, sizeof(out));
      return true;
    }
    case kDeclTypeShort4: {
      std::int16_t out[4]{};
      for (std::uint32_t c = 0u; c < 4u; ++c) {
        out[c] = static_cast<std::int16_t>(vertexFloatToIntClamped(in[c], -32768, 32767));
      }
      std::memcpy(destination, out, sizeof(out));
      return true;
    }
    case kDeclTypeUByte4: {
      std::uint8_t out[4]{};
      for (std::uint32_t c = 0u; c < 4u; ++c) {
        out[c] = static_cast<std::uint8_t>(vertexFloatToIntClamped(in[c], 0, 255));
      }
      std::memcpy(destination, out, sizeof(out));
      return true;
    }
    case kDeclTypeShort2N: {
      std::int16_t out[2] = {vertexFloatToSnorm16(in[0]), vertexFloatToSnorm16(in[1])};
      std::memcpy(destination, out, sizeof(out));
      return true;
    }
    case kDeclTypeShort4N: {
      std::int16_t out[4]{};
      for (std::uint32_t c = 0u; c < 4u; ++c)
        out[c] = vertexFloatToSnorm16(in[c]);
      std::memcpy(destination, out, sizeof(out));
      return true;
    }
    case kDeclTypeUShort2N: {
      std::uint16_t out[2] = {vertexFloatToUnorm16(in[0]), vertexFloatToUnorm16(in[1])};
      std::memcpy(destination, out, sizeof(out));
      return true;
    }
    case kDeclTypeUShort4N: {
      std::uint16_t out[4]{};
      for (std::uint32_t c = 0u; c < 4u; ++c)
        out[c] = vertexFloatToUnorm16(in[c]);
      std::memcpy(destination, out, sizeof(out));
      return true;
    }
    case kDeclTypeUByte4N: {
      std::uint8_t out[4]{};
      for (std::uint32_t c = 0u; c < 4u; ++c)
        out[c] = vertexFloatColorByte(in[c]);
      std::memcpy(destination, out, sizeof(out));
      return true;
    }
    case kDeclTypeUDec3: {
      const std::uint32_t packed =
          (static_cast<std::uint32_t>(vertexFloatToIntClamped(in[0], 0, 1023)) & 0x3ffu) |
          ((static_cast<std::uint32_t>(vertexFloatToIntClamped(in[1], 0, 1023)) & 0x3ffu) << 10u) |
          ((static_cast<std::uint32_t>(vertexFloatToIntClamped(in[2], 0, 1023)) & 0x3ffu) << 20u);
      std::memcpy(destination, &packed, sizeof(packed));
      return true;
    }
    case kDeclTypeDec3N: {
      const std::uint32_t packed =
          (static_cast<std::uint32_t>(vertexFloatToSnorm10Bits(in[0])) & 0x3ffu) |
          ((static_cast<std::uint32_t>(vertexFloatToSnorm10Bits(in[1])) & 0x3ffu) << 10u) |
          ((static_cast<std::uint32_t>(vertexFloatToSnorm10Bits(in[2])) & 0x3ffu) << 20u);
      std::memcpy(destination, &packed, sizeof(packed));
      return true;
    }
    case kDeclTypeFloat16_2: {
      std::uint16_t out[2] = {vertexFloatToHalf(in[0]), vertexFloatToHalf(in[1])};
      std::memcpy(destination, out, sizeof(out));
      return true;
    }
    case kDeclTypeFloat16_4: {
      std::uint16_t out[4]{};
      for (std::uint32_t c = 0u; c < 4u; ++c)
        out[c] = vertexFloatToHalf(in[c]);
      std::memcpy(destination, out, sizeof(out));
      return true;
    }
    default:
      return false;
  }
}

[[nodiscard]] inline bool decodeVertexDeclVector(const std::uint8_t* source, std::uint32_t type,
                                                 std::uint32_t bytes,
                                                 std::array<float, 4>& out) noexcept {
  out = {0.0f, 0.0f, 0.0f, 1.0f};
  if (!source) return false;
  const std::uint32_t req = vertexDeclTypeByteSize(type);
  if (req == 0u || bytes < req) return false;
  switch (type) {
    case kDeclTypeFloat1:
    case kDeclTypeFloat2:
    case kDeclTypeFloat3:
    case kDeclTypeFloat4: {
      if (bytes > sizeof(float) * 4u || (bytes % sizeof(float)) != 0u) {
        return false;
      }
      const std::uint32_t components = bytes / sizeof(float);
      std::memcpy(out.data(), source, std::min<std::uint32_t>(components, 4u) * sizeof(float));
      return true;
    }
    case kDeclTypeD3dColor: {
      std::uint32_t color = 0u;
      std::memcpy(&color, source, sizeof(color));
      vertexUnpackD3DColor(color, out.data());
      return true;
    }
    case kDeclTypeShort4: {
      std::int16_t in[4]{};
      std::memcpy(in, source, sizeof(in));
      for (std::uint32_t c = 0u; c < 4u; ++c)
        out[c] = static_cast<float>(in[c]);
      return true;
    }
    case kDeclTypeShort2: {
      std::int16_t in[2]{};
      std::memcpy(in, source, sizeof(in));
      out[0] = static_cast<float>(in[0]);
      out[1] = static_cast<float>(in[1]);
      return true;
    }
    case kDeclTypeUByte4: {
      std::uint8_t in[4]{};
      std::memcpy(in, source, sizeof(in));
      for (std::uint32_t c = 0u; c < 4u; ++c)
        out[c] = static_cast<float>(in[c]);
      return true;
    }
    case kDeclTypeShort2N: {
      std::int16_t in[2]{};
      std::memcpy(in, source, sizeof(in));
      out[0] = vertexSnorm16ToFloat(in[0]);
      out[1] = vertexSnorm16ToFloat(in[1]);
      return true;
    }
    case kDeclTypeShort4N: {
      std::int16_t in[4]{};
      std::memcpy(in, source, sizeof(in));
      for (std::uint32_t c = 0u; c < 4u; ++c)
        out[c] = vertexSnorm16ToFloat(in[c]);
      return true;
    }
    case kDeclTypeUShort2N: {
      std::uint16_t in[2]{};
      std::memcpy(in, source, sizeof(in));
      out[0] = vertexUnorm16ToFloat(in[0]);
      out[1] = vertexUnorm16ToFloat(in[1]);
      return true;
    }
    case kDeclTypeUShort4N: {
      std::uint16_t in[4]{};
      std::memcpy(in, source, sizeof(in));
      for (std::uint32_t c = 0u; c < 4u; ++c)
        out[c] = vertexUnorm16ToFloat(in[c]);
      return true;
    }
    case kDeclTypeUByte4N: {
      std::uint8_t in[4]{};
      std::memcpy(in, source, sizeof(in));
      for (std::uint32_t c = 0u; c < 4u; ++c)
        out[c] = static_cast<float>(in[c]) / 255.0f;
      return true;
    }
    case kDeclTypeDec3N: {
      std::uint32_t packed = 0u;
      std::memcpy(&packed, source, sizeof(packed));
      out[0] = vertexSnorm10ToFloat(packed);
      out[1] = vertexSnorm10ToFloat(packed >> 10u);
      out[2] = vertexSnorm10ToFloat(packed >> 20u);
      return true;
    }
    case kDeclTypeUDec3: {
      std::uint32_t packed = 0u;
      std::memcpy(&packed, source, sizeof(packed));
      out[0] = static_cast<float>(packed & 0x3ffu);
      out[1] = static_cast<float>((packed >> 10u) & 0x3ffu);
      out[2] = static_cast<float>((packed >> 20u) & 0x3ffu);
      return true;
    }
    case kDeclTypeFloat16_2: {
      std::uint16_t in[2]{};
      std::memcpy(in, source, sizeof(in));
      out[0] = vertexHalfToFloat(in[0]);
      out[1] = vertexHalfToFloat(in[1]);
      return true;
    }
    case kDeclTypeFloat16_4: {
      std::uint16_t in[4]{};
      std::memcpy(in, source, sizeof(in));
      for (std::uint32_t c = 0u; c < 4u; ++c)
        out[c] = vertexHalfToFloat(in[c]);
      return true;
    }
    default:
      return false;
  }
}

}  // namespace dxmt9::d3d9
