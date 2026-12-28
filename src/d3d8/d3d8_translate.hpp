#pragma once

// Pure-value, <windows.h>-free D3D8 -> D3D9 translation helpers shared between
// the 32-bit x86 PE d3d8.dll shim and native macOS Lean 4 differential specs.
//
// @formal-binding: domain=d3d8 lean=Dxmt9D3d8.DeclSemantics
// @formal-binding: domain=d3d8 lean=Dxmt9D3d8.StateTranslateSemantics
// @formal-binding: domain=d3d8 lean=Dxmt9D3d8.HandleStateBlockSemantics
// @formal-binding: domain=d3d8 lean=Dxmt9D3d8.WrapperCacheSemantics

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace dxmt9::d3d8 {

inline constexpr std::uint32_t kDebugInfoMask = 0x80000000u;
inline constexpr std::uint32_t kSdkVersion80 = 120u;
inline constexpr std::uint32_t kSdkVersion81 = 220u;
inline constexpr std::uint32_t kWhqlFlag = 0x2u;

inline constexpr std::uint32_t kD3dFvfReserved0 = 0x1u;

inline constexpr std::uint32_t kSwapEffectCopy = 3u;
inline constexpr std::uint32_t kSwapEffectCopyVsync = 4u;
inline constexpr std::uint32_t kPresentIntervalOne = 1u;

inline constexpr std::uint32_t kVs10Version = 0xFFFE0100u;
inline constexpr std::uint32_t kVs11Version = 0xFFFE0101u;
inline constexpr std::uint32_t kPs14Version = 0xFFFF0104u;
inline constexpr std::uint32_t kCaps2CanAutoGenMipMap = 0x40000000u;
inline constexpr std::uint32_t kMaxVsConstants8 = 256u;

inline constexpr std::uint32_t kD3dvsdEndToken = 0xFFFFFFFFu;
inline constexpr std::uint32_t kD3dsioDcl = 0x0000001Fu;
inline constexpr std::uint32_t kD3dsioDef = 0x00000051u;
inline constexpr std::uint32_t kD3dsioComment = 0x0000FFFEu;
inline constexpr std::uint32_t kD3dsioEnd = 0x0000FFFFu;

// ============================================================================
// SDK, WHQL, Present Parameters, Caps (`R-D3D8-1.1`, `2.1`, `2.3`, `10.1`)
// ============================================================================

[[nodiscard]] inline constexpr bool validateSdkVersion(std::uint32_t sdkVersion) noexcept {
  const std::uint32_t base = sdkVersion & (0xFFFFFFFFu ^ kDebugInfoMask);
  return base == kSdkVersion80 || base == kSdkVersion81;
}

[[nodiscard]] inline constexpr std::uint32_t translateWhqlFlags(std::uint32_t flags8) noexcept {
  return ((flags8 & kWhqlFlag) != 0u) ? 0u : kWhqlFlag;
}

struct PresentParams8Summary {
  std::uint32_t swapEffect = 0u;
  bool windowed = false;
  std::uint32_t flags = 0u;
  std::uint32_t fullscreenInterval = 0u;
};

struct PresentParams9Summary {
  std::uint32_t swapEffect = 0u;
  std::uint32_t multiSampleQuality = 0u;
  bool windowed = false;
  std::uint32_t flags = 0u;
  std::uint32_t presentationInterval = 0u;
};

[[nodiscard]] inline constexpr PresentParams9Summary translatePresentParams8To9(
    const PresentParams8Summary& pp) noexcept {
  const bool isCopyVsync = (pp.swapEffect == kSwapEffectCopyVsync);
  const std::uint32_t se9 = isCopyVsync ? kSwapEffectCopy : pp.swapEffect;
  const std::uint32_t pi9 =
      (!pp.windowed && isCopyVsync) ? kPresentIntervalOne : pp.fullscreenInterval;
  return PresentParams9Summary{
      .swapEffect = se9,
      .multiSampleQuality = 0u,
      .windowed = pp.windowed,
      .flags = pp.flags,
      .presentationInterval = pi9,
  };
}

struct Caps9Summary {
  std::uint32_t caps2 = 0u;
  std::uint32_t vsVersion = 0u;
  std::uint32_t psVersion = 0u;
  std::uint32_t maxVsConst = 0u;
};

struct Caps8Summary {
  std::uint32_t caps2 = 0u;
  std::uint32_t vsVersion = 0u;
  std::uint32_t psVersion = 0u;
  std::uint32_t maxVsConst = 0u;
};

[[nodiscard]] inline constexpr Caps8Summary clampCaps9To8(const Caps9Summary& c) noexcept {
  return Caps8Summary{
      .caps2 = c.caps2 & (0xFFFFFFFFu ^ kCaps2CanAutoGenMipMap),
      .vsVersion = std::min(c.vsVersion, kVs11Version),
      .psVersion = std::min(c.psVersion, kPs14Version),
      .maxVsConst = std::min(c.maxVsConst, kMaxVsConstants8),
  };
}

// ============================================================================
// TSS <-> Sampler & Render States (`R-D3D8-8.1`–`8.3`)
// ============================================================================

[[nodiscard]] inline constexpr std::optional<std::uint32_t> translateTssToSampler(
    std::uint32_t tss) noexcept {
  switch (tss) {
    case 13u:
      return 1u;  // ADDRESSU
    case 14u:
      return 2u;  // ADDRESSV
    case 15u:
      return 4u;  // BORDERCOLOR
    case 16u:
      return 5u;  // MAGFILTER
    case 17u:
      return 6u;  // MINFILTER
    case 18u:
      return 7u;  // MIPFILTER
    case 19u:
      return 8u;  // MIPMAPLODBIAS
    case 20u:
      return 9u;  // MAXMIPLEVEL
    case 21u:
      return 10u;  // MAXANISOTROPY
    case 25u:
      return 3u;  // ADDRESSW
    default:
      return std::nullopt;
  }
}

enum class D3d8RsAction : std::uint8_t {
  ForwardToD3d9,
  MapZBiasToDepthBias,
  RouteSwvpMethod,
  RouteNPatchMode,
  ShadowNoOp,
};

[[nodiscard]] inline constexpr D3d8RsAction classifyD3d8RenderState(std::uint32_t rs) noexcept {
  switch (rs) {
    case 47u:  // D3DRS_ZBIAS
      return D3d8RsAction::MapZBiasToDepthBias;
    case 153u:  // D3DRS_SOFTWAREVERTEXPROCESSING
      return D3d8RsAction::RouteSwvpMethod;
    case 164u:  // D3DRS_PATCHSEGMENTS
      return D3d8RsAction::RouteNPatchMode;
    case 10u:  // D3DRS_LINEPATTERN
    case 30u:  // D3DRS_ZVISIBLE
    case 40u:  // D3DRS_EDGEANTIALIAS
      return D3d8RsAction::ShadowNoOp;
    default:
      return D3d8RsAction::ForwardToD3d9;
  }
}

[[nodiscard]] inline constexpr std::uint32_t zbiasToDepthBiasBits(std::uint32_t zbias) noexcept {
  // D3D8 integer ZBIAS (0..16) maps to small negative D3D9 float depth bias.
  return std::bit_cast<std::uint32_t>(static_cast<float>(zbias) * -0.000005f);
}

// ============================================================================
// CopyRects, Render Target & Format Byte Size (`R-D3D8-6.1`, `7.4`, `7.5`)
// ============================================================================

enum class PoolKind : std::uint8_t {
  Default = 0u,
  Managed = 1u,
  SystemMem = 2u,
};

enum class CopyRectsPath : std::uint8_t {
  UpdateSurface,
  StretchRectNone,
  GetRenderTargetData,
  CpuLockRectCopy,
};

[[nodiscard]] inline constexpr CopyRectsPath dispatchCopyRectsPool(PoolKind src,
                                                                   PoolKind dst) noexcept {
  if (src == PoolKind::SystemMem && dst == PoolKind::Default) {
    return CopyRectsPath::UpdateSurface;
  }
  if (src == PoolKind::Default && dst == PoolKind::Default) {
    return CopyRectsPath::StretchRectNone;
  }
  if (src == PoolKind::Default && dst == PoolKind::SystemMem) {
    return CopyRectsPath::GetRenderTargetData;
  }
  return CopyRectsPath::CpuLockRectCopy;
}

[[nodiscard]] inline constexpr std::uint32_t planSetRenderTarget(std::uint32_t curRt,
                                                                 bool hasNewRt,
                                                                 std::uint32_t newRt) noexcept {
  return hasNewRt ? newRt : curRt;
}

[[nodiscard]] inline constexpr std::uint32_t makeFourCc(char a, char b, char c, char d) noexcept {
  return static_cast<std::uint32_t>(static_cast<std::uint8_t>(a)) |
         (static_cast<std::uint32_t>(static_cast<std::uint8_t>(b)) << 8u) |
         (static_cast<std::uint32_t>(static_cast<std::uint8_t>(c)) << 16u) |
         (static_cast<std::uint32_t>(static_cast<std::uint8_t>(d)) << 24u);
}

[[nodiscard]] inline constexpr std::uint32_t computeFormatBlockHeight(
    std::uint32_t d3dFormat) noexcept {
  switch (d3dFormat) {
    case makeFourCc('D', 'X', 'T', '1'):
    case makeFourCc('D', 'X', 'T', '2'):
    case makeFourCc('D', 'X', 'T', '3'):
    case makeFourCc('D', 'X', 'T', '4'):
    case makeFourCc('D', 'X', 'T', '5'):
      return 4u;
    default:
      return 1u;
  }
}

[[nodiscard]] inline constexpr std::uint64_t computeFormatRowBytes64(
    std::uint32_t d3dFormat, std::uint32_t widthPixels) noexcept {
  if (widthPixels == 0u) return 0ull;
  const std::uint64_t w = widthPixels;
  switch (d3dFormat) {
    case makeFourCc('D', 'X', 'T', '1'):
      return ((w + 3ull) / 4ull) * 8ull;
    case makeFourCc('D', 'X', 'T', '2'):
    case makeFourCc('D', 'X', 'T', '3'):
    case makeFourCc('D', 'X', 'T', '4'):
    case makeFourCc('D', 'X', 'T', '5'):
      return ((w + 3ull) / 4ull) * 16ull;
    case makeFourCc('U', 'Y', 'V', 'Y'):
    case makeFourCc('Y', 'U', 'Y', '2'):
      return ((w + 1ull) / 2ull) * 4ull;
    case 27u:  // R3G3B2
    case 28u:  // A8
    case 41u:  // P8
    case 50u:  // L8
    case 52u:  // A4L4
      return w;
    case 23u:  // R5G6B5
    case 24u:  // X1R5G5B5
    case 25u:  // A1R5G5B5
    case 26u:  // A4R4G4B4
    case 29u:  // A8R3G3B2
    case 30u:  // X4R4G4B4
    case 40u:  // A8P8
    case 51u:  // A8L8
    case 60u:  // V8U8
    case 61u:  // L6V5U5
    case 70u:  // D16_LOCKABLE
    case 73u:  // D15S1
    case 80u:  // D16
      return w * 2ull;
    case 20u:  // R8G8B8
      return w * 3ull;
    case 21u:  // A8R8G8B8
    case 22u:  // X8R8G8B8
    case 31u:  // A2B10G10R10
    case 34u:  // G16R16
    case 62u:  // X8L8V8U8
    case 63u:  // Q8W8V8U8
    case 64u:  // V16U16
    case 65u:  // W11V11U10
    case 67u:  // A2W10V10U10
    case 71u:  // D32
    case 75u:  // D24S8
    case 77u:  // D24X8
    case 79u:  // D24X4S4
      return w * 4ull;
    default:
      return 0ull;
  }
}

[[nodiscard]] inline constexpr std::uint32_t computeFormatRowBytes(
    std::uint32_t d3dFormat, std::uint32_t widthPixels) noexcept {
  const std::uint64_t rowBytes = computeFormatRowBytes64(d3dFormat, widthPixels);
  return (rowBytes > 0xFFFFFFFFull) ? 0xFFFFFFFFu : static_cast<std::uint32_t>(rowBytes);
}

[[nodiscard]] inline constexpr std::uint32_t computeSurfaceByteSize(std::uint32_t d3dFormat,
                                                                    std::uint32_t width,
                                                                    std::uint32_t height,
                                                                    std::uint32_t depth = 1u) noexcept {
  const std::uint64_t rowBytes = computeFormatRowBytes64(d3dFormat, width);
  if (rowBytes == 0ull || height == 0u) return 0u;
  const std::uint64_t blockH = computeFormatBlockHeight(d3dFormat);
  const std::uint64_t blockRows =
      (blockH == 1ull) ? static_cast<std::uint64_t>(height)
                       : ((static_cast<std::uint64_t>(height) + blockH - 1ull) / blockH);
  const std::uint64_t depth64 = std::max<std::uint64_t>(depth, 1ull);
  if (rowBytes > 0xFFFFFFFFull / blockRows) return 0xFFFFFFFFu;
  const std::uint64_t sliceBytes = rowBytes * blockRows;
  if (sliceBytes > 0xFFFFFFFFull / depth64) return 0xFFFFFFFFu;
  return static_cast<std::uint32_t>(sliceBytes * depth64);
}

// ============================================================================
// Shader Handles (`R-D3D8-3.1`–`3.3`)
// ============================================================================

[[nodiscard]] inline constexpr bool isVertexShaderHandle(std::uint32_t handle) noexcept {
  return (handle & kD3dFvfReserved0) != 0u;
}

[[nodiscard]] inline constexpr std::uint32_t allocVsHandle(std::uint32_t slot) noexcept {
  return slot * 2u + 1u;
}

[[nodiscard]] inline constexpr std::uint32_t allocSbToken(std::uint32_t slot) noexcept {
  return slot + 1u;
}

[[nodiscard]] inline constexpr std::optional<std::uint32_t> sbTokenToSlot(
    std::uint32_t token) noexcept {
  return token == 0u ? std::nullopt : std::optional<std::uint32_t>{token - 1u};
}

// ============================================================================
// D3DVSD_* Parser & vs_1_1 D3DSIO_DCL Synthesizer (`R-D3D8-3.11`, `4.1`–`4.7`)
// ============================================================================

[[nodiscard]] inline constexpr std::uint32_t tokenType(std::uint32_t tok) noexcept {
  return (tok >> 29u) & 0x7u;
}

[[nodiscard]] inline constexpr bool tokenFlag28(std::uint32_t tok) noexcept {
  return ((tok >> 28u) & 0x1u) != 0u;
}

[[nodiscard]] inline constexpr std::optional<std::uint32_t> vsdtByteSize(
    std::uint32_t dataType) noexcept {
  constexpr std::array<std::uint32_t, 8> kSizes = {4u, 8u, 12u, 16u, 4u, 4u, 4u, 8u};
  if (dataType >= kSizes.size()) return std::nullopt;
  return kSizes[dataType];
}

[[nodiscard]] inline constexpr std::optional<std::pair<std::uint8_t, std::uint8_t>>
d3dvsdeUsageIndex(std::uint32_t vsReg) noexcept {
  switch (vsReg) {
    case 0u:
      return std::pair<std::uint8_t, std::uint8_t>{0u, 0u};  // POSITION, 0
    case 1u:
      return std::pair<std::uint8_t, std::uint8_t>{1u, 0u};  // BLENDWEIGHT, 0
    case 2u:
      return std::pair<std::uint8_t, std::uint8_t>{2u, 0u};  // BLENDINDICES, 0
    case 3u:
      return std::pair<std::uint8_t, std::uint8_t>{3u, 0u};  // NORMAL, 0
    case 4u:
      return std::pair<std::uint8_t, std::uint8_t>{4u, 0u};  // PSIZE, 0
    case 5u:
      return std::pair<std::uint8_t, std::uint8_t>{10u, 0u};  // COLOR, 0
    case 6u:
      return std::pair<std::uint8_t, std::uint8_t>{10u, 1u};  // COLOR, 1
    case 7u:
      return std::pair<std::uint8_t, std::uint8_t>{5u, 0u};  // TEXCOORD, 0
    case 8u:
      return std::pair<std::uint8_t, std::uint8_t>{5u, 1u};  // TEXCOORD, 1
    case 9u:
      return std::pair<std::uint8_t, std::uint8_t>{5u, 2u};  // TEXCOORD, 2
    case 10u:
      return std::pair<std::uint8_t, std::uint8_t>{5u, 3u};  // TEXCOORD, 3
    case 11u:
      return std::pair<std::uint8_t, std::uint8_t>{5u, 4u};  // TEXCOORD, 4
    case 12u:
      return std::pair<std::uint8_t, std::uint8_t>{5u, 5u};  // TEXCOORD, 5
    case 13u:
      return std::pair<std::uint8_t, std::uint8_t>{5u, 6u};  // TEXCOORD, 6
    case 14u:
      return std::pair<std::uint8_t, std::uint8_t>{5u, 7u};  // TEXCOORD, 7
    case 15u:
      return std::pair<std::uint8_t, std::uint8_t>{0u, 1u};  // POSITION, 1
    case 16u:
      return std::pair<std::uint8_t, std::uint8_t>{3u, 1u};  // NORMAL, 1
    default:
      return std::nullopt;
  }
}

struct ParsedVertexElement {
  std::uint16_t stream = 0u;
  std::uint16_t offset = 0u;
  std::uint8_t dataType = 0u;
  std::uint8_t vsReg = 0u;
  std::uint8_t usage = 0u;
  std::uint8_t usageIndex = 0u;
};

struct ParsedConstPatch {
  std::uint32_t address = 0u;
  std::uint32_t count = 0u;
  std::vector<std::uint32_t> words;
};

enum class DeclError : std::uint8_t {
  MissingEnd,
  StreamTessUnsupported,
  TessellatorUnsupported,
  ReservedToken,
  BadRegister,
  BadDataType,
  TruncatedConst,
  TruncatedExt,
  OffsetOverflow,
};

struct ParsedDecl {
  std::vector<ParsedVertexElement> elements;
  std::vector<ParsedConstPatch> consts;
  std::size_t rawWordCount = 0u;
};

[[nodiscard]] inline std::expected<ParsedDecl, DeclError> parseD3dvsd(
    std::span<const std::uint32_t> tokens) {
  ParsedDecl out{};
  std::uint16_t stream = 0u;
  std::uint32_t offset = 0u;
  std::size_t cursor = 0u;

  while (cursor < tokens.size()) {
    const std::uint32_t tok = tokens[cursor++];
    switch (tokenType(tok)) {
      case 0u:  // D3DVSD_TOKEN_NOP
        break;
      case 1u:  // D3DVSD_TOKEN_STREAM
        if (tokenFlag28(tok)) {
          return std::unexpected(DeclError::StreamTessUnsupported);
        }
        stream = static_cast<std::uint16_t>(tok & 0xFu);
        offset = 0u;
        break;
      case 2u:  // D3DVSD_TOKEN_STREAMDATA
        if (tokenFlag28(tok)) {
          const std::uint32_t skipCount = (tok >> 16u) & 0xFu;
          const std::uint32_t delta = skipCount * 4u;
          if (offset + delta > 0xFFFFu) {
            return std::unexpected(DeclError::OffsetOverflow);
          }
          offset += delta;
        } else {
          const std::uint32_t vsReg = tok & 0x1Fu;
          const std::uint32_t dataType = (tok >> 16u) & 0xFu;
          const auto usageIdx = d3dvsdeUsageIndex(vsReg);
          if (!usageIdx) {
            return std::unexpected(DeclError::BadRegister);
          }
          const auto byteSize = vsdtByteSize(dataType);
          if (!byteSize) {
            return std::unexpected(DeclError::BadDataType);
          }
          if (offset + *byteSize > 0xFFFFu) {
            return std::unexpected(DeclError::OffsetOverflow);
          }
          out.elements.push_back(ParsedVertexElement{
              .stream = stream,
              .offset = static_cast<std::uint16_t>(offset),
              .dataType = static_cast<std::uint8_t>(dataType),
              .vsReg = static_cast<std::uint8_t>(vsReg),
              .usage = usageIdx->first,
              .usageIndex = usageIdx->second,
          });
          offset += *byteSize;
        }
        break;
      case 3u:  // D3DVSD_TOKEN_TESSELLATOR
        return std::unexpected(DeclError::TessellatorUnsupported);
      case 4u: {  // D3DVSD_TOKEN_CONSTMEM
        const std::uint32_t address = tok & 0x7Fu;
        const std::uint32_t count = (tok >> 25u) & 0xFu;
        const std::size_t need = static_cast<std::size_t>(count) * 4u;
        if (tokens.size() - cursor < need) {
          return std::unexpected(DeclError::TruncatedConst);
        }
        std::vector<std::uint32_t> words(tokens.begin() + static_cast<std::ptrdiff_t>(cursor),
                                         tokens.begin() + static_cast<std::ptrdiff_t>(cursor + need));
        cursor += need;
        out.consts.push_back(ParsedConstPatch{
            .address = address,
            .count = count,
            .words = std::move(words),
        });
        break;
      }
      case 5u: {  // D3DVSD_TOKEN_EXT
        const std::uint32_t need = (tok >> 24u) & 0x1Fu;
        if (tokens.size() - cursor < need) {
          return std::unexpected(DeclError::TruncatedExt);
        }
        cursor += need;
        break;
      }
      case 6u:  // Reserved
        return std::unexpected(DeclError::ReservedToken);
      case 7u:  // D3DVSD_TOKEN_END
        out.rawWordCount = cursor;
        return out;
      default:
        return std::unexpected(DeclError::ReservedToken);
    }
  }
  return std::unexpected(DeclError::MissingEnd);
}

[[nodiscard]] inline std::expected<ParsedDecl, DeclError> parseD3dvsdRaw(
    const std::uint32_t* tokens, std::size_t maxWords = 4096u) {
  if (!tokens) return std::unexpected(DeclError::MissingEnd);
  return parseD3dvsd(std::span<const std::uint32_t>(tokens, maxWords));
}

[[nodiscard]] inline constexpr std::uint32_t normalizeVsVersionToken(std::uint32_t ver) noexcept {
  return (ver == kVs10Version) ? kVs11Version : ver;
}

[[nodiscard]] inline std::optional<std::vector<std::uint32_t>> synthesizeVs11Dcl(
    std::span<const ParsedVertexElement> elements, std::span<const std::uint32_t> rawBytecode) {
  if (rawBytecode.empty()) return std::nullopt;

  // Deduplicate by vsReg while preserving declaration order.
  std::uint32_t seenMask = 0u;
  std::vector<std::uint32_t> out;
  out.reserve(rawBytecode.size() + elements.size() * 3u);
  out.push_back(normalizeVsVersionToken(rawBytecode[0]));
  for (const ParsedVertexElement& el : elements) {
    if (el.vsReg < 32u) {
      const std::uint32_t bit = 1u << el.vsReg;
      if ((seenMask & bit) != 0u) continue;
      seenMask |= bit;
    }
    out.push_back(kD3dsioDcl);
    out.push_back(0x80000000u | (static_cast<std::uint32_t>(el.usageIndex) << 16u) |
                  static_cast<std::uint32_t>(el.usage));
    out.push_back(0x900F0000u | static_cast<std::uint32_t>(el.vsReg));
  }
  out.insert(out.end(), rawBytecode.begin() + 1, rawBytecode.end());
  return out;
}

[[nodiscard]] inline std::optional<std::uint32_t> measureD3d8ShaderDwords(
    const std::uint32_t* bytecode, bool isVertex, std::uint32_t maxWords = 65536u) noexcept {
  if (!bytecode || maxWords < 2u) return std::nullopt;
  const std::uint32_t ver = bytecode[0];
  const std::uint32_t expectedPrefix = isVertex ? 0xFFFEu : 0xFFFFu;
  if ((ver >> 16u) != expectedPrefix) return std::nullopt;
  const std::uint32_t major = (ver >> 8u) & 0xFFu;
  const std::uint32_t minor = ver & 0xFFu;
  if (major != 1u || minor > (isVertex ? 1u : 4u)) return std::nullopt;

  std::uint32_t cursor = 1u;
  while (cursor < maxWords) {
    const std::uint32_t tok = bytecode[cursor++];
    if (tok == kD3dsioEnd) {
      return cursor;
    }
    if ((tok & 0x80000000u) != 0u) return std::nullopt;
    const std::uint32_t op = tok & 0xFFFFu;
    if (op == kD3dsioComment) {
      const std::uint32_t commentWords = (tok >> 16u) & 0x7FFFu;
      if (maxWords - cursor < commentWords) return std::nullopt;
      cursor += commentWords;
      continue;
    }
    if (op == kD3dsioDef) {
      if (maxWords - cursor < 5u) return std::nullopt;
      cursor += 5u;
      continue;
    }
    while (cursor < maxWords && (bytecode[cursor] & 0x80000000u) != 0u) {
      ++cursor;
    }
  }
  return std::nullopt;
}

// ============================================================================
// Pure-Value Shadow State & StateBlock Protocol Model (`F-D3D8-1.2`)
// ============================================================================

struct D3d8ShadowState {
  std::uint32_t activeVs = 0u;
  std::uint32_t activePs = 0u;
  std::uint32_t baseVertexIndex = 0u;
  std::uint32_t zbias = 0u;
  bool swvp = false;
  std::uint32_t patchSegments = 0u;
  std::uint32_t linePattern = 0u;
  std::uint32_t zVisible = 0u;
  std::uint32_t edgeAntialias = 0u;
};

struct D3d8StateBlockMask {
  bool vs = false;
  bool ps = false;
  bool baseVtx = false;
  bool zbias = false;
  bool swvp = false;
  bool patchSegs = false;
  bool linePattern = false;
  bool zVisible = false;
  bool edgeAntialias = false;

  [[nodiscard]] constexpr bool any() const noexcept {
    return vs || ps || baseVtx || zbias || swvp || patchSegs || linePattern || zVisible ||
           edgeAntialias;
  }
};

inline constexpr void resetD3d8ShadowState(D3d8ShadowState& st, bool initSwvp) noexcept {
  st = D3d8ShadowState{.swvp = initSwvp};
}

inline constexpr void captureD3d8ShadowDelta(const D3d8ShadowState& src,
                                             const D3d8StateBlockMask& mask,
                                             D3d8ShadowState& outSnap) noexcept {
  if (mask.vs) outSnap.activeVs = src.activeVs;
  if (mask.ps) outSnap.activePs = src.activePs;
  if (mask.baseVtx) outSnap.baseVertexIndex = src.baseVertexIndex;
  if (mask.zbias) outSnap.zbias = src.zbias;
  if (mask.swvp) outSnap.swvp = src.swvp;
  if (mask.patchSegs) outSnap.patchSegments = src.patchSegments;
  if (mask.linePattern) outSnap.linePattern = src.linePattern;
  if (mask.zVisible) outSnap.zVisible = src.zVisible;
  if (mask.edgeAntialias) outSnap.edgeAntialias = src.edgeAntialias;
}

inline constexpr void applyD3d8ShadowDelta(const D3d8StateBlockMask& mask,
                                           const D3d8ShadowState& snap,
                                           D3d8ShadowState& dst) noexcept {
  if (mask.vs) dst.activeVs = snap.activeVs;
  if (mask.ps) dst.activePs = snap.activePs;
  if (mask.baseVtx) dst.baseVertexIndex = snap.baseVertexIndex;
  if (mask.zbias) dst.zbias = snap.zbias;
  if (mask.swvp) dst.swvp = snap.swvp;
  if (mask.patchSegs) dst.patchSegments = snap.patchSegments;
  if (mask.linePattern) dst.linePattern = snap.linePattern;
  if (mask.zVisible) dst.zVisible = snap.zVisible;
  if (mask.edgeAntialias) dst.edgeAntialias = snap.edgeAntialias;
}

[[nodiscard]] inline constexpr D3d8StateBlockMask d3d8MaskForStateBlockType(
    std::uint32_t sbtType) noexcept {
  D3d8StateBlockMask m{};
  if (sbtType == 1u) {  // D3DSBT_ALL
    m.vs = m.ps = m.baseVtx = m.zbias = m.swvp = m.patchSegs = m.linePattern = m.zVisible =
        m.edgeAntialias = true;
  } else if (sbtType == 2u) {  // D3DSBT_PIXELSTATE
    m.ps = m.zbias = m.edgeAntialias = true;
  } else if (sbtType == 3u) {  // D3DSBT_VERTEXSTATE
    m.vs = m.baseVtx = m.swvp = m.patchSegs = m.linePattern = m.zVisible = true;
  }
  return m;
}

struct D3d8ProtocolModel {
  static constexpr std::size_t kMaxVsSlots = 16u;
  static constexpr std::size_t kMaxPsSlots = 16u;
  static constexpr std::size_t kMaxSbSlots = 16u;

  struct SbSlot {
    bool live = false;
    D3d8StateBlockMask mask{};
    D3d8ShadowState snap{};
  };

  std::array<bool, kMaxVsSlots> vsLive{};
  std::array<std::uint32_t, kMaxVsSlots> vsConstCount{};
  std::array<bool, kMaxPsSlots> psLive{};
  std::array<SbSlot, kMaxSbSlots> sb{};

  D3d8ShadowState shadow{};
  D3d8ShadowState inner{};
  std::uint32_t d8Rt = 1u;
  std::uint32_t d9Rt = 1u;
  std::uint32_t d8Ds = 0u;
  std::uint32_t d9Ds = 0u;
  bool initSwvp = false;

  bool recording = false;
  D3d8StateBlockMask recMask{};
  D3d8ShadowState recValues{};

  [[nodiscard]] constexpr bool isVsHandleLive(std::uint32_t handle) const noexcept {
    if (!isVertexShaderHandle(handle)) return false;
    const std::uint32_t slot = (handle - 1u) / 2u;
    return slot < kMaxVsSlots && vsLive[slot];
  }

  [[nodiscard]] constexpr bool isPsHandleLive(std::uint32_t handle) const noexcept {
    return handle >= 1u && handle <= kMaxPsSlots && psLive[handle - 1u];
  }

  constexpr bool createVs(std::size_t slot, std::uint32_t constCount = 0u) noexcept {
    if (slot >= kMaxVsSlots || vsLive[slot]) return false;
    vsLive[slot] = true;
    vsConstCount[slot] = constCount;
    return true;
  }

  constexpr bool deleteVs(std::size_t slot) noexcept {
    if (slot >= kMaxVsSlots || !vsLive[slot]) return false;
    const std::uint32_t handle = allocVsHandle(static_cast<std::uint32_t>(slot));
    vsLive[slot] = false;
    vsConstCount[slot] = 0u;
    if (shadow.activeVs == handle) {
      shadow.activeVs = 0u;
      inner.activeVs = 0u;
    }
    if (recording && recMask.vs && recValues.activeVs == handle) {
      recMask.vs = false;
      recValues.activeVs = 0u;
    }
    for (SbSlot& s : sb) {
      if (s.live && s.mask.vs && s.snap.activeVs == handle) {
        s.mask.vs = false;
        s.snap.activeVs = 0u;
      }
    }
    return true;
  }

  constexpr bool setVsHandle(std::size_t slot, std::uint32_t* outConstReplays = nullptr) noexcept {
    if (slot >= kMaxVsSlots || !vsLive[slot]) return false;
    const std::uint32_t handle = allocVsHandle(static_cast<std::uint32_t>(slot));
    if (recording) {
      recMask.vs = true;
      recValues.activeVs = handle;
    } else {
      shadow.activeVs = handle;
      inner.activeVs = handle;
      if (outConstReplays) *outConstReplays = vsConstCount[slot];
    }
    return true;
  }

  constexpr bool setFvf(std::uint32_t fvf) noexcept {
    if (isVertexShaderHandle(fvf)) return false;
    if (recording) {
      recMask.vs = true;
      recValues.activeVs = fvf;
    } else {
      shadow.activeVs = fvf;
      inner.activeVs = fvf;
    }
    return true;
  }

  constexpr bool createPs(std::size_t slot) noexcept {
    if (slot >= kMaxPsSlots || psLive[slot]) return false;
    psLive[slot] = true;
    return true;
  }

  constexpr bool deletePs(std::size_t slot) noexcept {
    if (slot >= kMaxPsSlots || !psLive[slot]) return false;
    const std::uint32_t handle = static_cast<std::uint32_t>(slot + 1u);
    psLive[slot] = false;
    if (shadow.activePs == handle) {
      shadow.activePs = 0u;
      inner.activePs = 0u;
    }
    if (recording && recMask.ps && recValues.activePs == handle) {
      recMask.ps = false;
      recValues.activePs = 0u;
    }
    for (SbSlot& s : sb) {
      if (s.live && s.mask.ps && s.snap.activePs == handle) {
        s.mask.ps = false;
        s.snap.activePs = 0u;
      }
    }
    return true;
  }

  constexpr bool setPs(std::uint32_t handle) noexcept {
    if (handle != 0u && !isPsHandleLive(handle)) return false;
    if (recording) {
      recMask.ps = true;
      recValues.activePs = handle;
    } else {
      shadow.activePs = handle;
      inner.activePs = handle;
    }
    return true;
  }

  constexpr void setIndices(std::uint32_t baseVtx) noexcept {
    if (recording) {
      recMask.baseVtx = true;
      recValues.baseVertexIndex = baseVtx;
    } else {
      shadow.baseVertexIndex = baseVtx;
      inner.baseVertexIndex = baseVtx;
    }
  }

  constexpr void setRenderTarget(bool hasNewRt, std::uint32_t newRt, std::uint32_t newDs) noexcept {
    const std::uint32_t nextRt = planSetRenderTarget(d8Rt, hasNewRt, newRt);
    d8Rt = nextRt;
    d9Rt = nextRt;
    d8Ds = newDs;
    d9Ds = newDs;
  }

  constexpr void setRenderState(std::uint32_t rs, std::uint32_t value) noexcept {
    switch (classifyD3d8RenderState(rs)) {
      case D3d8RsAction::MapZBiasToDepthBias:
        if (recording) {
          recMask.zbias = true;
          recValues.zbias = value;
        } else {
          shadow.zbias = value;
          inner.zbias = value;
        }
        break;
      case D3d8RsAction::RouteSwvpMethod: {
        const bool en = (value != 0u);
        if (recording) {
          recMask.swvp = true;
          recValues.swvp = en;
        } else {
          shadow.swvp = en;
          inner.swvp = en;
        }
        break;
      }
      case D3d8RsAction::RouteNPatchMode:
        if (recording) {
          recMask.patchSegs = true;
          recValues.patchSegments = value;
        } else {
          shadow.patchSegments = value;
          inner.patchSegments = value;
        }
        break;
      case D3d8RsAction::ShadowNoOp:
        if (rs == 10u) {
          if (recording) {
            recMask.linePattern = true;
            recValues.linePattern = value;
          } else {
            shadow.linePattern = value;
            inner.linePattern = value;
          }
        } else if (rs == 30u) {
          if (recording) {
            recMask.zVisible = true;
            recValues.zVisible = value;
          } else {
            shadow.zVisible = value;
            inner.zVisible = value;
          }
        } else if (rs == 40u) {
          if (recording) {
            recMask.edgeAntialias = true;
            recValues.edgeAntialias = value;
          } else {
            shadow.edgeAntialias = value;
            inner.edgeAntialias = value;
          }
        }
        break;
      case D3d8RsAction::ForwardToD3d9:
        break;
    }
  }

  constexpr bool beginStateBlock() noexcept {
    if (recording) return false;
    recording = true;
    recMask = {};
    recValues = {};
    return true;
  }

  constexpr bool endStateBlock(std::size_t slot) noexcept {
    if (!recording || slot >= kMaxSbSlots) return false;
    recording = false;
    sb[slot] = SbSlot{.live = true, .mask = recMask, .snap = recValues};
    recMask = {};
    recValues = {};
    return true;
  }

  constexpr bool createStateBlock(std::uint32_t sbtType, std::size_t slot) noexcept {
    if (recording || slot >= kMaxSbSlots) return false;
    const D3d8StateBlockMask mask = d3d8MaskForStateBlockType(sbtType);
    D3d8ShadowState snap{};
    captureD3d8ShadowDelta(shadow, mask, snap);
    sb[slot] = SbSlot{.live = true, .mask = mask, .snap = snap};
    return true;
  }

  constexpr bool applyStateBlock(std::size_t slot) noexcept {
    if (recording || slot >= kMaxSbSlots || !sb[slot].live) return false;
    D3d8StateBlockMask safeMask = sb[slot].mask;
    if (safeMask.vs && isVertexShaderHandle(sb[slot].snap.activeVs) &&
        !isVsHandleLive(sb[slot].snap.activeVs)) {
      safeMask.vs = false;
    }
    if (safeMask.ps && sb[slot].snap.activePs != 0u && !isPsHandleLive(sb[slot].snap.activePs)) {
      safeMask.ps = false;
    }
    applyD3d8ShadowDelta(safeMask, sb[slot].snap, shadow);
    applyD3d8ShadowDelta(safeMask, sb[slot].snap, inner);
    return true;
  }

  constexpr bool captureStateBlock(std::size_t slot) noexcept {
    if (recording || slot >= kMaxSbSlots || !sb[slot].live) return false;
    captureD3d8ShadowDelta(shadow, sb[slot].mask, sb[slot].snap);
    return true;
  }

  constexpr bool deleteStateBlock(std::size_t slot) noexcept {
    if (recording || slot >= kMaxSbSlots || !sb[slot].live) return false;
    sb[slot] = SbSlot{};
    return true;
  }

  constexpr void reset() noexcept {
    resetD3d8ShadowState(shadow, initSwvp);
    resetD3d8ShadowState(inner, initSwvp);
    recording = false;
    recMask = {};
    recValues = {};
  }

  [[nodiscard]] constexpr bool noDanglingBoundShader() const noexcept {
    const bool vsOk = !isVertexShaderHandle(shadow.activeVs) || isVsHandleLive(shadow.activeVs);
    const bool psOk = (shadow.activePs == 0u) || isPsHandleLive(shadow.activePs);
    return vsOk && psOk;
  }

  [[nodiscard]] constexpr bool shadowMatchesInnerD3d9() const noexcept {
    return shadow.activeVs == inner.activeVs && shadow.activePs == inner.activePs &&
           shadow.baseVertexIndex == inner.baseVertexIndex && shadow.zbias == inner.zbias &&
           shadow.swvp == inner.swvp && shadow.patchSegments == inner.patchSegments &&
           shadow.linePattern == inner.linePattern && shadow.zVisible == inner.zVisible &&
           shadow.edgeAntialias == inner.edgeAntialias && d8Rt == d9Rt && d8Ds == d9Ds;
  }

  [[nodiscard]] constexpr bool recordingWellFormed() const noexcept {
    if (!recording && recMask.any()) return false;
    for (const SbSlot& s : sb) {
      if (!s.live && s.mask.any()) return false;
    }
    return true;
  }
};

// ============================================================================
// Wrapper Identity Cache Pure Model (`F-D3D8-1.4`)
// ============================================================================

struct WrapperCacheModelState {
  std::uint32_t innerBaseRefs = 0u;
  std::uint32_t innerRefs = 0u;
  std::uint32_t extRefs = 0u;
  bool wrapperAlive = false;
  bool cached = false;
};

[[nodiscard]] inline constexpr WrapperCacheModelState wrapModelGet(
    const WrapperCacheModelState& st) noexcept {
  if (st.cached && st.wrapperAlive) {
    return WrapperCacheModelState{
        .innerBaseRefs = st.innerBaseRefs,
        .innerRefs = st.innerRefs,
        .extRefs = st.extRefs + 1u,
        .wrapperAlive = true,
        .cached = true,
    };
  }
  return WrapperCacheModelState{
      .innerBaseRefs = st.innerBaseRefs,
      .innerRefs = st.innerRefs + 1u,
      .extRefs = 1u,
      .wrapperAlive = true,
      .cached = true,
  };
}

[[nodiscard]] inline constexpr std::optional<WrapperCacheModelState> wrapModelAddRef(
    const WrapperCacheModelState& st) noexcept {
  if (!st.wrapperAlive || st.extRefs == 0u) return std::nullopt;
  return WrapperCacheModelState{
      .innerBaseRefs = st.innerBaseRefs,
      .innerRefs = st.innerRefs,
      .extRefs = st.extRefs + 1u,
      .wrapperAlive = true,
      .cached = st.cached,
  };
}

[[nodiscard]] inline constexpr std::optional<WrapperCacheModelState> wrapModelRelease(
    const WrapperCacheModelState& st) noexcept {
  if (!st.wrapperAlive || st.extRefs == 0u) return std::nullopt;
  if (st.extRefs == 1u) {
    return WrapperCacheModelState{
        .innerBaseRefs = st.innerBaseRefs,
        .innerRefs = st.innerRefs - 1u,
        .extRefs = 0u,
        .wrapperAlive = false,
        .cached = false,
    };
  }
  return WrapperCacheModelState{
      .innerBaseRefs = st.innerBaseRefs,
      .innerRefs = st.innerRefs,
      .extRefs = st.extRefs - 1u,
      .wrapperAlive = true,
      .cached = st.cached,
  };
}

}  // namespace dxmt9::d3d8
