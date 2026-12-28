// @formal-binding: domain=shader lean=Dxmt9AirValidator.BitcodeVerify
#include "shader/air/dxmt9_air_bitcode_writer.hpp"

#include <algorithm>
#include <cstring>

namespace dxmt9::air {
namespace {

constexpr u32 kSha256K[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u,
    0xab1c5ed5u, 0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu,
    0x9bdc06a7u, 0xc19bf174u, 0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu,
    0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau, 0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u,
    0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u, 0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu,
    0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u, 0xa2bfe8a1u, 0xa81a664bu,
    0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u, 0x19a4c116u,
    0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u,
    0xc67178f2u,
};

constexpr u32 rotr32(u32 x, u32 n) noexcept {
  return (x >> n) | (x << (32u - n));
}

void appendU8(std::vector<u8>& out, u8 v) {
  out.push_back(v);
}

void appendU16Le(std::vector<u8>& out, u16 v) {
  out.push_back(static_cast<u8>(v & 0xffu));
  out.push_back(static_cast<u8>((v >> 8) & 0xffu));
}

void appendU32Le(std::vector<u8>& out, u32 v) {
  out.push_back(static_cast<u8>(v & 0xffu));
  out.push_back(static_cast<u8>((v >> 8) & 0xffu));
  out.push_back(static_cast<u8>((v >> 16) & 0xffu));
  out.push_back(static_cast<u8>((v >> 24) & 0xffu));
}

void appendU64Le(std::vector<u8>& out, u64 v) {
  for (u32 i = 0; i < 8u; ++i) {
    out.push_back(static_cast<u8>((v >> (i * 8u)) & 0xffu));
  }
}

void appendFourCC(std::vector<u8>& out, const char tag[4]) {
  out.push_back(static_cast<u8>(tag[0]));
  out.push_back(static_cast<u8>(tag[1]));
  out.push_back(static_cast<u8>(tag[2]));
  out.push_back(static_cast<u8>(tag[3]));
}

void appendBytes(std::vector<u8>& out, std::span<const u8> bytes) {
  out.insert(out.end(), bytes.begin(), bytes.end());
}

void appendCString(std::vector<u8>& out, std::string_view str) {
  out.insert(out.end(), str.begin(), str.end());
  out.push_back(0u);
}

}  // namespace

std::array<u8, 32> sha256(std::span<const u8> data) {
  u32 h[8] = {
      0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
      0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u,
  };

  const u64 bitLen = static_cast<u64>(data.size()) * 8ull;
  std::vector<u8> padded(data.begin(), data.end());
  padded.push_back(0x80u);
  while ((padded.size() % 64u) != 56u) {
    padded.push_back(0x00u);
  }
  for (int i = 7; i >= 0; --i) {
    padded.push_back(static_cast<u8>((bitLen >> (i * 8)) & 0xffu));
  }

  for (size_t offset = 0; offset < padded.size(); offset += 64u) {
    u32 w[64]{};
    for (size_t i = 0; i < 16u; ++i) {
      const size_t idx = offset + i * 4u;
      w[i] = (static_cast<u32>(padded[idx]) << 24) | (static_cast<u32>(padded[idx + 1]) << 16) |
             (static_cast<u32>(padded[idx + 2]) << 8) | static_cast<u32>(padded[idx + 3]);
    }
    for (size_t i = 16; i < 64u; ++i) {
      const u32 s0 = rotr32(w[i - 15], 7u) ^ rotr32(w[i - 15], 18u) ^ (w[i - 15] >> 3);
      const u32 s1 = rotr32(w[i - 2], 17u) ^ rotr32(w[i - 2], 19u) ^ (w[i - 2] >> 10);
      w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }

    u32 a = h[0], b = h[1], c = h[2], d = h[3];
    u32 e = h[4], f = h[5], g = h[6], hh = h[7];
    for (size_t i = 0; i < 64u; ++i) {
      const u32 S1 = rotr32(e, 6u) ^ rotr32(e, 11u) ^ rotr32(e, 25u);
      const u32 ch = (e & f) ^ ((~e) & g);
      const u32 temp1 = hh + S1 + ch + kSha256K[i] + w[i];
      const u32 S0 = rotr32(a, 2u) ^ rotr32(a, 13u) ^ rotr32(a, 22u);
      const u32 maj = (a & b) ^ (a & c) ^ (b & c);
      const u32 temp2 = S0 + maj;

      hh = g;
      g = f;
      f = e;
      e = d + temp1;
      d = c;
      c = b;
      b = a;
      a = temp1 + temp2;
    }
    h[0] += a;
    h[1] += b;
    h[2] += c;
    h[3] += d;
    h[4] += e;
    h[5] += f;
    h[6] += g;
    h[7] += hh;
  }

  std::array<u8, 32> digest{};
  for (size_t i = 0; i < 8u; ++i) {
    digest[i * 4 + 0] = static_cast<u8>((h[i] >> 24) & 0xffu);
    digest[i * 4 + 1] = static_cast<u8>((h[i] >> 16) & 0xffu);
    digest[i * 4 + 2] = static_cast<u8>((h[i] >> 8) & 0xffu);
    digest[i * 4 + 3] = static_cast<u8>(h[i] & 0xffu);
  }
  return digest;
}

void BitstreamWriter::writeWord(u32 word) {
  words_.push_back(word);
}

void BitstreamWriter::patchWord(size_t wordIndex, u32 word) {
  words_[wordIndex] = word;
}

void BitstreamWriter::flushIfFull() {
  while (bitCount_ >= 32u) {
    writeWord(static_cast<u32>(bitBuf_ & 0xffffffffull));
    bitBuf_ >>= 32u;
    bitCount_ -= 32u;
  }
}

void BitstreamWriter::emitFixed(u64 value, u32 width) {
  if (width == 0u) {
    return;
  }
  const u64 mask = (width == 64u) ? ~0ull : ((1ull << width) - 1ull);
  const u64 masked = value & mask;
  if (bitCount_ + width <= 64u) {
    bitBuf_ |= (masked << bitCount_);
    bitCount_ += width;
    flushIfFull();
    return;
  }
  const u32 lowBits = 64u - bitCount_;
  bitBuf_ |= (masked << bitCount_);
  bitCount_ = 64u;
  flushIfFull();
  const u32 remBits = width - lowBits;
  bitBuf_ |= ((masked >> lowBits) << bitCount_);
  bitCount_ += remBits;
  flushIfFull();
}

void BitstreamWriter::emitVbr(u64 value, u32 width) {
  const u64 threshold = 1ull << (width - 1u);
  while (true) {
    if (value < threshold) {
      emitFixed(value, width);
      return;
    }
    emitFixed((value & (threshold - 1ull)) | threshold, width);
    value >>= (width - 1u);
  }
}

void BitstreamWriter::emitVbrSigned(i64 value, u32 width) {
  const u64 encoded = (value >= 0) ? (static_cast<u64>(value) << 1u)
                                   : (((0ull - static_cast<u64>(value)) << 1u) | 1ull);
  emitVbr(encoded, width);
}

void BitstreamWriter::emitChar6(char ch) {
  u32 v = 63u;
  if (ch >= 'a' && ch <= 'z')
    v = static_cast<u32>(ch - 'a');
  else if (ch >= 'A' && ch <= 'Z')
    v = static_cast<u32>(ch - 'A') + 26u;
  else if (ch >= '0' && ch <= '9')
    v = static_cast<u32>(ch - '0') + 52u;
  else if (ch == '.')
    v = 62u;
  else if (ch == '_')
    v = 63u;
  emitFixed(v, 6u);
}

void BitstreamWriter::alignTo32() {
  if (bitCount_ > 0u) {
    writeWord(static_cast<u32>(bitBuf_ & 0xffffffffull));
    bitBuf_ = 0;
    bitCount_ = 0;
  }
}

void BitstreamWriter::emitLlvmMagic() {
  emitFixed(0x42u, 8u);
  emitFixed(0x43u, 8u);
  emitFixed(0xc0u, 8u);
  emitFixed(0xdeu, 8u);
}

void BitstreamWriter::enterSubblock(u32 blockId, u32 newAbbrevLen) {
  emitFixed(1u, curAbbrevLen_);  // ENTER_SUBBLOCK = 1
  emitVbr(blockId, 8u);
  emitVbr(newAbbrevLen, 4u);
  alignTo32();

  BlockScope scope;
  scope.prevAbbrevLen = curAbbrevLen_;
  scope.nextAbbrevId = 4u;
  scope.lengthWordIndex = words_.size();
  writeWord(0u);  // placeholder patched in exitBlock()
  blockStack_.push_back(scope);
  curAbbrevLen_ = newAbbrevLen;
}

void BitstreamWriter::exitBlock() {
  emitFixed(0u, curAbbrevLen_);  // END_BLOCK = 0
  alignTo32();
  const BlockScope scope = blockStack_.back();
  blockStack_.pop_back();
  const u32 blockWords = static_cast<u32>(words_.size() - (scope.lengthWordIndex + 1u));
  patchWord(scope.lengthWordIndex, blockWords);
  curAbbrevLen_ = scope.prevAbbrevLen;
}

u32 BitstreamWriter::defineAbbrev(std::span<const AbbrevOp> ops) {
  emitFixed(2u, curAbbrevLen_);  // DEFINE_ABBREV = 2
  emitVbr(ops.size(), 5u);
  for (const auto& op : ops) {
    if (op.isLiteral) {
      emitFixed(1u, 1u);
      emitVbr(op.literalValue, 8u);
    } else {
      emitFixed(0u, 1u);
      emitFixed(op.encoding, 3u);
      if (op.encoding == 1u || op.encoding == 2u) {
        emitVbr(op.width, 5u);
      }
    }
  }
  return blockStack_.back().nextAbbrevId++;
}

void BitstreamWriter::emitUnabbrevRecord(u32 code, std::span<const u64> ops) {
  emitFixed(3u, curAbbrevLen_);  // UNABBREV_RECORD = 3
  emitVbr(code, 6u);
  emitVbr(ops.size(), 6u);
  for (u64 op : ops) {
    emitVbr(op, 6u);
  }
}

void BitstreamWriter::emitUnabbrevStringRecord(u32 code, std::string_view text) {
  std::vector<u64> ops;
  ops.reserve(text.size());
  for (unsigned char ch : text) {
    ops.push_back(static_cast<u64>(ch));
  }
  emitUnabbrevRecord(code, ops);
}

void BitstreamWriter::emitBlobRecord(u32 abbrevId, std::span<const u8> blob) {
  emitFixed(abbrevId, curAbbrevLen_);
  emitVbr(blob.size(), 6u);
  alignTo32();
  for (size_t i = 0; i < blob.size(); i += 4u) {
    u32 w = 0;
    for (size_t b = 0; b < 4u && (i + b) < blob.size(); ++b) {
      w |= static_cast<u32>(blob[i + b]) << (b * 8u);
    }
    writeWord(w);
  }
}

std::vector<u8> BitstreamWriter::finish() {
  alignTo32();
  std::vector<u8> bytes(words_.size() * sizeof(u32));
  std::memcpy(bytes.data(), words_.data(), bytes.size());
  return bytes;
}

std::vector<u8> buildMetallibContainer(std::span<const u8> bitcode,
                                       std::span<const MetallibFunctionDesc> functions) {
  std::vector<u8> paddedBitcode(bitcode.begin(), bitcode.end());
  while ((paddedBitcode.size() & 15u) != 0u) {
    paddedBitcode.push_back(0u);
  }
  const auto bitcodeHash = sha256(paddedBitcode);

  std::vector<u8> functionDef;
  std::vector<u8> publicMeta;
  std::vector<u8> privateMeta;

  for (const auto& fn : functions) {
    const u64 pubOff = publicMeta.size();
    const u64 privOff = privateMeta.size();

    appendFourCC(functionDef, "NAME");
    appendU16Le(functionDef, static_cast<u16>(fn.name.size() + 1u));
    appendCString(functionDef, fn.name);

    appendFourCC(functionDef, "TYPE");
    appendU16Le(functionDef, 1u);
    appendU8(functionDef, static_cast<u8>(fn.stage));

    appendFourCC(functionDef, "HASH");
    appendU16Le(functionDef, 0x20u);
    appendBytes(functionDef, bitcodeHash);

    appendFourCC(functionDef, "MDSZ");
    appendU16Le(functionDef, 8u);
    appendU64Le(functionDef, paddedBitcode.size());

    appendFourCC(functionDef, "OFFT");
    appendU16Le(functionDef, 24u);
    appendU64Le(functionDef, pubOff);
    appendU64Le(functionDef, privOff);
    appendU64Le(functionDef, 0ull);

    appendFourCC(functionDef, "VERS");
    appendU16Le(functionDef, 8u);
    appendU16Le(functionDef, fn.airMajor);
    appendU16Le(functionDef, fn.airMinor);
    appendU16Le(functionDef, fn.metalMajor);
    appendU16Le(functionDef, fn.metalMinor);

    appendFourCC(functionDef, "ENDT");

    // Per-function public metadata section: size(u32) + tags + ENDT.
    std::vector<u8> fnPub;
    if (fn.stage == MetallibStage::Vertex && !fn.vertexAttributes.empty()) {
      appendFourCC(fnPub, "VATT");
      const size_t vattSizeOffset = fnPub.size();
      appendU16Le(fnPub, 0u);  // placeholder
      appendU16Le(fnPub, static_cast<u16>(fn.vertexAttributes.size()));
      for (const auto& attr : fn.vertexAttributes) {
        appendCString(fnPub, attr.name);
        const u16 packed = static_cast<u16>(attr.location) | (1u << 15);
        appendU16Le(fnPub, packed);
      }
      const u16 vattPayloadBytes = static_cast<u16>(fnPub.size() - vattSizeOffset - 2u);
      fnPub[vattSizeOffset + 0] = static_cast<u8>(vattPayloadBytes & 0xffu);
      fnPub[vattSizeOffset + 1] = static_cast<u8>((vattPayloadBytes >> 8) & 0xffu);

      appendFourCC(fnPub, "VATY");
      appendU16Le(fnPub, static_cast<u16>(2u + fn.vertexAttributes.size()));
      appendU16Le(fnPub, static_cast<u16>(fn.vertexAttributes.size()));
      for (const auto& attr : fn.vertexAttributes) {
        appendU8(fnPub, attr.typeCode);
      }
    }
    if (!fn.functionConstants.empty()) {
      appendFourCC(fnPub, "CNST");
      const size_t cnstSizeOffset = fnPub.size();
      appendU16Le(fnPub, 0u);  // placeholder
      appendU16Le(fnPub, static_cast<u16>(fn.functionConstants.size()));
      for (const auto& fc : fn.functionConstants) {
        appendCString(fnPub, fc.name);
        appendU8(fnPub, fc.dataType);
        appendU16Le(fnPub, fc.index);
        appendU8(fnPub, fc.active);
      }
      const u16 cnstPayloadBytes = static_cast<u16>(fnPub.size() - cnstSizeOffset - 2u);
      fnPub[cnstSizeOffset + 0] = static_cast<u8>(cnstPayloadBytes & 0xffu);
      fnPub[cnstSizeOffset + 1] = static_cast<u8>((cnstPayloadBytes >> 8) & 0xffu);
    }
    appendFourCC(fnPub, "ENDT");
    // Size prefix in MTLB public/private metadata sections includes the 4-byte size field itself.
    appendU32Le(publicMeta, static_cast<u32>(fnPub.size() + 4u));
    appendBytes(publicMeta, fnPub);

    // Per-function private metadata section: size(u32) + ENDT.
    appendU32Le(privateMeta, 8u);
    appendFourCC(privateMeta, "ENDT");
  }

  constexpr u64 kHeaderSize = 88ull;
  const u64 funcListOff = kHeaderSize;
  const u64 funcListSize = 4ull + functionDef.size();
  const u64 pubMetaOff = funcListOff + funcListSize + 4ull /* fnCount */ + 4ull /* ENDT */;
  const u64 privMetaOff = pubMetaOff + publicMeta.size();
  const u64 rawBitcodeOff = privMetaOff + privateMeta.size();
  const u64 bitcodePad = (16ull - (rawBitcodeOff & 15ull)) & 15ull;
  const u64 bitcodeOff = rawBitcodeOff + bitcodePad;
  const u64 fileSize = bitcodeOff + paddedBitcode.size();

  std::vector<u8> out;
  out.reserve(static_cast<size_t>(fileSize));

  // 88-byte MTLB header.
  appendFourCC(out, "MTLB");
  appendU16Le(out, 0x8001u);  // macOS platform
  appendU16Le(out, 2u);       // version major
  appendU16Le(out, 7u);       // version minor
  appendU8(out, 0u);          // executable library
  appendU8(out, 0x81u);       // macOS OS
  appendU16Le(out, 14u);      // OS major
  appendU16Le(out, 4u);       // OS minor
  appendU64Le(out, fileSize);
  appendU64Le(out, funcListOff);
  appendU64Le(out, funcListSize);
  appendU64Le(out, pubMetaOff);
  appendU64Le(out, publicMeta.size());
  appendU64Le(out, privMetaOff);
  appendU64Le(out, privateMeta.size());
  appendU64Le(out, bitcodeOff);
  appendU64Le(out, paddedBitcode.size());

  appendU32Le(out, static_cast<u32>(functions.size()));
  appendU32Le(out, static_cast<u32>(funcListSize));
  appendBytes(out, functionDef);
  appendFourCC(out, "ENDT");
  appendBytes(out, publicMeta);
  appendBytes(out, privateMeta);
  for (u64 i = 0; i < bitcodePad; ++i) {
    out.push_back(0u);
  }
  appendBytes(out, paddedBitcode);
  return out;
}

}  // namespace dxmt9::air
