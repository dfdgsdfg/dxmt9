#pragma once

// Clean-room LGPL-2.1-or-later LLVM Bitstream / Bitcode v2 and Apple Metal
// `.metallib` (MTLB) container writer. Zero external LLVM, Metal, or Wine
// dependencies.

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace dxmt9::air {

using u8 = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;
using i64 = std::int64_t;

// Clean-room FIPS 180-4 SHA-256 digest.
std::array<u8, 32> sha256(std::span<const u8> data);

// Low-level LLVM bitstream serializer (little-endian 32-bit word stream).
class BitstreamWriter {
public:
  void emitFixed(u64 value, u32 width);
  void emitVbr(u64 value, u32 width);
  void emitVbrSigned(i64 value, u32 width);
  void emitChar6(char ch);
  void alignTo32();

  // Emits standard LLVM bitcode magic ('B', 'C', 0xC0, 0xDE).
  void emitLlvmMagic();

  void enterSubblock(u32 blockId, u32 newAbbrevLen);
  void exitBlock();

  // Defines an abbreviation in the active block and returns its abbrev ID (>= 4).
  struct AbbrevOp {
    bool isLiteral = false;
    u64 literalValue = 0;
    u32 encoding = 0;  // 1=Fixed, 2=VBR, 3=Array, 4=Char6, 5=Blob
    u64 width = 0;
  };
  u32 defineAbbrev(std::span<const AbbrevOp> ops);

  void emitUnabbrevRecord(u32 code, std::span<const u64> ops);
  void emitUnabbrevStringRecord(u32 code, std::string_view text);
  void emitBlobRecord(u32 abbrevId, std::span<const u8> blob);

  std::vector<u8> finish();

private:
  struct BlockScope {
    u32 prevAbbrevLen = 2;
    u32 nextAbbrevId = 4;
    size_t lengthWordIndex = 0;
  };

  void writeWord(u32 word);
  void patchWord(size_t wordIndex, u32 word);
  void flushIfFull();

  std::vector<u32> words_;
  std::vector<BlockScope> blockStack_;
  u64 bitBuf_ = 0;
  u32 bitCount_ = 0;
  u32 curAbbrevLen_ = 2;
};

enum class MetallibStage : u8 {
  Vertex = 0,
  Fragment = 1,
  Kernel = 2,
};

struct MetallibVertexAttribute {
  u8 location = 0;
  u8 typeCode = 0x06;  // 0x06 = float4, 0x24 = uint4, 0x20 = int4
  std::string name;
};

struct MetallibFunctionConstant {
  std::string name;
  u8 dataType = 0x21u;  // 0x21 = MTLDataTypeUInt (33)
  u16 index = 0u;
  u8 active = 1u;
};

struct MetallibFunctionDesc {
  std::string name;
  MetallibStage stage = MetallibStage::Vertex;
  u16 airMajor = 2;
  u16 airMinor = 6;
  u16 metalMajor = 3;
  u16 metalMinor = 1;
  std::vector<MetallibVertexAttribute> vertexAttributes;
  std::vector<MetallibFunctionConstant> functionConstants;
};

// Wraps an emitted LLVM bitcode payload and function descriptors into a
// complete macOS `.metallib` (`MTLB`) binary container.
std::vector<u8> buildMetallibContainer(std::span<const u8> bitcode,
                                       std::span<const MetallibFunctionDesc> functions);

}  // namespace dxmt9::air
