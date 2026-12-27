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

[[nodiscard]] inline constexpr std::uint32_t computeFormatRowBytes(
    std::uint32_t d3dFormat, std::uint32_t widthPixels) noexcept {
  if (widthPixels == 0u) return 0u;
  switch (d3dFormat) {
    case makeFourCc('D', 'X', 'T', '1'):
      return ((widthPixels + 3u) / 4u) * 8u;
    case makeFourCc('D', 'X', 'T', '2'):
    case makeFourCc('D', 'X', 'T', '3'):
    case makeFourCc('D', 'X', 'T', '4'):
    case makeFourCc('D', 'X', 'T', '5'):
      return ((widthPixels + 3u) / 4u) * 16u;
    case makeFourCc('U', 'Y', 'V', 'Y'):
    case makeFourCc('Y', 'U', 'Y', '2'):
      return ((widthPixels + 1u) / 2u) * 4u;
    case 27u:  // R3G3B2
    case 28u:  // A8
    case 41u:  // P8
    case 50u:  // L8
    case 52u:  // A4L4
      return widthPixels;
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
      return widthPixels * 2u;
    case 20u:  // R8G8B8
      return widthPixels * 3u;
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
      return widthPixels * 4u;
    default:
      return 0u;
  }
}

[[nodiscard]] inline constexpr std::uint32_t computeSurfaceByteSize(std::uint32_t d3dFormat,
                                                                    std::uint32_t width,
                                                                    std::uint32_t height,
                                                                    std::uint32_t depth = 1u) noexcept {
  const std::uint32_t rowBytes = computeFormatRowBytes(d3dFormat, width);
  const std::uint32_t blockH = computeFormatBlockHeight(d3dFormat);
  const std::uint32_t blockRows = (blockH == 1u) ? height : ((height + blockH - 1u) / blockH);
  const std::uint64_t total =
      static_cast<std::uint64_t>(rowBytes) * static_cast<std::uint64_t>(blockRows) *
      static_cast<std::uint64_t>(std::max(depth, 1u));
  return (total > 0xFFFFFFFFull) ? 0xFFFFFFFFu : static_cast<std::uint32_t>(total);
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
  std::uint16_t offset = 0u;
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
          offset = static_cast<std::uint16_t>(offset + skipCount * 4u);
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
          out.elements.push_back(ParsedVertexElement{
              .stream = stream,
              .offset = offset,
              .dataType = static_cast<std::uint8_t>(dataType),
              .vsReg = static_cast<std::uint8_t>(vsReg),
              .usage = usageIdx->first,
              .usageIndex = usageIdx->second,
          });
          offset = static_cast<std::uint16_t>(offset + *byteSize);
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

  std::uint32_t cursor = 1u;
  while (cursor < maxWords) {
    const std::uint32_t tok = bytecode[cursor++];
    const std::uint32_t op = tok & 0xFFFFu;
    if (op == kD3dsioEnd) {
      return cursor;
    }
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
