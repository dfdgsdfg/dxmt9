#pragma once

#include "pe/abi/d3d9_pe_shader_bytecode_scan.hpp"
#include "wire/d3d9_uma_const_ring.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>

namespace dxmt9::d3d9::pe {

enum class PeFloatTransport : std::uint8_t { Subbanks, Flat, Inline };

struct PeShaderConstMeta {
  std::uint16_t maxConstF = 256u;
  bool indexedFloat = true;
  using Word = std::uintptr_t;
  static constexpr std::uint32_t kWordBits = sizeof(Word) * 8u;
  std::array<Word, 256u / kWordBits> liveFloat{};

  // IndexedConstTransport.Indexed. The complete pending interval includes
  // writes filtered by a previous shader. Only the wire representation changes.
  [[nodiscard]] constexpr PeFloatTransport transport(std::uint32_t start,
                                                     std::uint32_t end) const noexcept {
    if (!indexedFloat) return PeFloatTransport::Subbanks;
    return start < end && end <= maxConstF && end - start <= kUmaInlineFloatRegisters
               ? PeFloatTransport::Inline
               : PeFloatTransport::Flat;
  }

  // UMA banks are aligned to their 8- or 32-register width. Each one fits
  // in one native dirty word, including on the WoW64 producer.
  [[nodiscard]] constexpr bool readsDirtyBank(const decltype(liveFloat)& dirty, std::uint32_t start,
                                              std::uint32_t count) const noexcept {
    if (indexedFloat || start >= 256u || count == 0u || count > kWordBits - start % kWordBits)
      return true;
    const Word mask = (~Word{0} >> (kWordBits - count)) << (start % kWordBits);
    const auto word = start / kWordBits;
    return (liveFloat[word] & dirty[word] & mask) != 0u;
  }

  static constexpr PeShaderConstMeta conservative(bool isVertex) noexcept {
    return PeShaderConstMeta{
        .maxConstF = isVertex ? std::uint16_t{256u} : std::uint16_t{224u},
        .indexedFloat = true,
    };
  }

  static constexpr PeShaderConstMeta unused() noexcept {
    return PeShaderConstMeta{
        .maxConstF = 0u,
        .indexedFloat = false,
    };
  }
};

// Analyze a validated D3D9 shader bytecode stream to compute a provably sound
// upper bound on the float constant registers (c[0 .. maxConstF-1]) that the
// shader can read at runtime.
//
// Soundness guarantees:
// - Never under-estimates maxConstF for any valid SM2/SM3 shader.
// - Matrix opcodes (M4x4/M3x4 -> 4 regs, M4x3/M3x3 -> 3 regs, M3x2 -> 2 regs)
//   account for their full multi-register row span.
// - Relative addressing on a float constant register (c[N + a0/aL]), CONST2..4
//   register files, SM1 shaders, or any unrecognized/malformed instruction
//   conservatively returns {256|224, indexedFloat=true}.
[[nodiscard]] inline PeShaderConstMeta analyzeD3dbcConstMeta(
    const std::uint32_t* words, bool isVertex, std::size_t boundWords = 65536u) noexcept {
  const std::uint16_t fullLimit = isVertex ? std::uint16_t{256u} : std::uint16_t{224u};
  const auto fallback = PeShaderConstMeta::conservative(isVertex);
  if (!words || boundWords < 2u) return fallback;

  std::size_t wordCount = 0u;
  if (scanShaderBytecodeForEnd(words, boundWords, &wordCount) !=
          ShaderBytecodeScanResult::EndFound ||
      wordCount < 2u) {
    return fallback;
  }

  const std::uint32_t versionToken = words[0];
  const std::uint32_t stageHi = versionToken >> 16u;
  const std::uint32_t expectedStage = isVertex ? 0xFFFEu : 0xFFFFu;
  if (stageHi != expectedStage) return fallback;

  const std::uint32_t major = (versionToken >> 8u) & 0xFFu;
  if (major < 2u || major > 3u) {
    // SM 1.x does not consistently populate D3DSI_INSTLENGTH in bits 24..27.
    return fallback;
  }

  constexpr std::uint32_t kOpNop = 0u;
  constexpr std::uint32_t kOpM4x4 = 20u;
  constexpr std::uint32_t kOpM4x3 = 21u;
  constexpr std::uint32_t kOpM3x4 = 22u;
  constexpr std::uint32_t kOpM3x3 = 23u;
  constexpr std::uint32_t kOpM3x2 = 24u;
  constexpr std::uint32_t kOpCall = 25u;
  constexpr std::uint32_t kOpCallNz = 26u;
  constexpr std::uint32_t kOpEndLoop = 29u;
  constexpr std::uint32_t kOpElse = 42u;
  constexpr std::uint32_t kOpEndIf = 43u;
  constexpr std::uint32_t kOpDcl = 31u;
  constexpr std::uint32_t kOpEndRep = 39u;
  constexpr std::uint32_t kOpLabel = 30u;
  constexpr std::uint32_t kOpRet = 28u;
  constexpr std::uint32_t kOpBreak = 44u;
  constexpr std::uint32_t kOpDefB = 47u;
  constexpr std::uint32_t kOpDefI = 48u;
  constexpr std::uint32_t kOpDef = 81u;
  constexpr std::uint32_t kOpPhase = 0x00FFu;
  constexpr std::uint32_t kOpComment = 0xFFFEu;
  constexpr std::uint32_t kOpEnd = 0xFFFFu;

  constexpr std::uint32_t kRegConst = 2u;
  constexpr std::uint32_t kRegConst2 = 11u;
  constexpr std::uint32_t kRegConst3 = 12u;
  constexpr std::uint32_t kRegConst4 = 13u;

  auto meta = PeShaderConstMeta::unused();
  std::size_t pos = 1u;
  while (pos < wordCount) {
    const std::uint32_t token = words[pos];
    const std::uint32_t opcode = token & 0xFFFFu;
    if (opcode == kOpEnd) {
      break;
    }
    if (opcode == kOpComment) {
      const std::uint32_t commentWords = (token >> 16u) & 0x7FFFu;
      if (pos + 1u + commentWords > wordCount) return fallback;
      pos += 1u + commentWords;
      continue;
    }
    if ((opcode >= 49u && opcode < 64u) || opcode == 75u || (opcode > 96u && opcode != kOpPhase))
      return fallback;
    if (opcode == kOpNop || opcode == kOpPhase) {
      pos += 1u;
      continue;
    }

    const std::uint32_t instLen = (token >> 24u) & 0xFu;
    if (opcode == kOpDef || opcode == kOpDefI) {
      const std::uint32_t skip = instLen != 0u ? instLen : 5u;
      if (skip != 5u || pos + 1u + skip > wordCount) return fallback;
      pos += 1u + skip;
      continue;
    }
    if (opcode == kOpDefB) {
      const std::uint32_t skip = instLen != 0u ? instLen : 2u;
      if (skip != 2u || pos + 1u + skip > wordCount) return fallback;
      pos += 1u + skip;
      continue;
    }
    if (opcode == kOpDcl) {
      const std::uint32_t skip = instLen != 0u ? instLen : 2u;
      if (skip != 2u || pos + 1u + skip > wordCount) return fallback;
      pos += 1u + skip;
      continue;
    }

    if (instLen == 0u) {
      switch (opcode) {
        case kOpElse:
        case kOpEndIf:
        case kOpEndLoop:
        case kOpEndRep:
        case kOpRet:
        case kOpBreak:
          pos += 1u;
          continue;
        default:
          // Missing D3DSI_INSTLENGTH on an instruction with operands.
          return fallback;
      }
    }

    if (pos + 1u + instLen > wordCount) return fallback;

    std::uint32_t matrixSpan = 1u;
    switch (opcode) {
      case kOpM4x4:
      case kOpM3x4:
        matrixSpan = 4u;
        break;
      case kOpM4x3:
      case kOpM3x3:
        matrixSpan = 3u;
        break;
      case kOpM3x2:
        matrixSpan = 2u;
        break;
      default:
        break;
    }

    for (std::uint32_t i = 0u; i < instLen; ++i) {
      const std::uint32_t param = words[pos + 1u + i];
      if ((opcode == kOpLabel || opcode == kOpCall || opcode == kOpCallNz) && i == 0u) {
        continue;
      }
      if ((param & 0x80000000u) == 0u) {
        // Unexpected non-parameter token; fail safe.
        return fallback;
      }
      const std::uint32_t regType = ((param >> 28u) & 0x7u) | (((param >> 11u) & 0x3u) << 3u);
      const bool hasRelAddr = ((param >> 13u) & 0x1u) != 0u;
      const bool isFloatConst = regType == kRegConst || regType == kRegConst2 ||
                                regType == kRegConst3 || regType == kRegConst4;
      if (isFloatConst) {
        if (hasRelAddr || regType != kRegConst) {
          return fallback;
        }
        const std::uint32_t regNum = param & 0x7FFu;
        const std::uint32_t endReg = regNum + matrixSpan;
        if (endReg > fullLimit) return fallback;
        meta.maxConstF = std::max(meta.maxConstF, static_cast<std::uint16_t>(endReg));
        for (auto reg = regNum; reg < endReg; ++reg) {
          meta.liveFloat[reg / meta.kWordBits] |= PeShaderConstMeta::Word{1}
                                                  << (reg % meta.kWordBits);
        }
      }
      if (hasRelAddr) {
        if (i + 1u >= instLen) return fallback;
        // Skip the relative-address token (a0/aL) that immediately follows.
        ++i;
      }
    }

    pos += 1u + instLen;
  }

  return meta;
}

}  // namespace dxmt9::d3d9::pe
