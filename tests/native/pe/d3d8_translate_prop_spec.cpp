// Cargo-free native property and adversarial regression spec for src/d3d8/d3d8_translate.hpp.
// Covers D3DVSD_* parsing, OffsetOverflow, D3DSIO_DCL synthesis, shader length bounds,
// format row/surface byte-size saturation, wrapper cache conservation, and StateBlock protocol.

#include "d3d8_translate.hpp"
#include "d3d8_wrapper_cache.hpp"

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <random>
#include <vector>

namespace {

using namespace dxmt9::d3d8;

[[noreturn]] void fail(const char* expr, int line) noexcept {
  std::fprintf(stderr, "d3d8_translate_prop_spec failed at line %d: %s\n", line, expr);
  std::abort();
}

#define CHECK(expr)         \
  do {                      \
    if (!(expr)) {          \
      fail(#expr, __LINE__); \
    }                       \
  } while (0)

constexpr uint32_t makeStream(uint32_t stream) noexcept {
  return (1u << 29u) | (stream & 0xFu);
}
constexpr uint32_t makeReg(uint32_t vsReg, uint32_t dt) noexcept {
  return (2u << 29u) | ((dt & 0xFu) << 16u) | (vsReg & 0x1Fu);
}
constexpr uint32_t makeSkip(uint32_t cnt) noexcept {
  return (2u << 29u) | (1u << 28u) | ((cnt & 0xFu) << 16u);
}
constexpr uint32_t makeConst(uint32_t addr, uint32_t cnt) noexcept {
  return (4u << 29u) | ((cnt & 0xFu) << 25u) | (addr & 0x7Fu);
}
constexpr uint32_t makeExt(uint32_t words) noexcept {
  return (5u << 29u) | ((words & 0x1Fu) << 24u);
}

void testDeclAdversarialFuzz() {
  // Deterministic targeted malformed cases.
  {
    const std::array<uint32_t, 1> missingEnd = {0u};
    const auto r = parseD3dvsd(missingEnd);
    CHECK(!r && r.error() == DeclError::MissingEnd);
  }
  {
    const std::array<uint32_t, 2> streamTess = {(1u << 29u) | (1u << 28u), kD3dvsdEndToken};
    const auto r = parseD3dvsd(streamTess);
    CHECK(!r && r.error() == DeclError::StreamTessUnsupported);
  }
  {
    const std::array<uint32_t, 2> tess = {(3u << 29u), kD3dvsdEndToken};
    const auto r = parseD3dvsd(tess);
    CHECK(!r && r.error() == DeclError::TessellatorUnsupported);
  }
  {
    const std::array<uint32_t, 2> reserved = {(6u << 29u), kD3dvsdEndToken};
    const auto r = parseD3dvsd(reserved);
    CHECK(!r && r.error() == DeclError::ReservedToken);
  }
  {
    const std::array<uint32_t, 2> badReg = {makeReg(17u, 0u), kD3dvsdEndToken};
    const auto r = parseD3dvsd(badReg);
    CHECK(!r && r.error() == DeclError::BadRegister);
  }
  {
    const std::array<uint32_t, 2> badDt = {makeReg(0u, 8u), kD3dvsdEndToken};
    const auto r = parseD3dvsd(badDt);
    CHECK(!r && r.error() == DeclError::BadDataType);
  }
  {
    const std::array<uint32_t, 4> truncConst = {makeConst(0u, 1u), 1u, 2u, 3u};
    const auto r = parseD3dvsd(truncConst);
    CHECK(!r && r.error() == DeclError::TruncatedConst);
  }
  {
    const std::array<uint32_t, 3> truncExt = {makeExt(3u), 1u, 2u};
    const auto r = parseD3dvsd(truncExt);
    CHECK(!r && r.error() == DeclError::TruncatedExt);
  }
  {
    // OffsetOverflow: 1093 * SKIP(15) = 65580 > 65535.
    std::vector<uint32_t> ov(1093u, makeSkip(15u));
    ov.push_back(kD3dvsdEndToken);
    const auto r = parseD3dvsd(ov);
    CHECK(!r && r.error() == DeclError::OffsetOverflow);
  }
  {
    // Embedded END token inside CONSTMEM payload must be skipped verbatim.
    const std::array<uint32_t, 6> embedded = {
        makeConst(5u, 1u), kD3dvsdEndToken, kD3dvsdEndToken,
        kD3dvsdEndToken,   kD3dvsdEndToken, kD3dvsdEndToken,
    };
    const auto r = parseD3dvsd(embedded);
    CHECK(r && r->consts.size() == 1u && r->consts[0].address == 5u && r->rawWordCount == 6u);
  }

  // 10,000 seeded random/malformed token streams must terminate without UB/crash.
  std::mt19937 rng(0xD3D81234u);
  for (int i = 0; i < 10000; ++i) {
    const size_t n = (rng() % 24u);
    std::vector<uint32_t> toks(n);
    for (uint32_t& w : toks) {
      w = rng();
    }
    const auto r = parseD3dvsd(toks);
    if (r) {
      CHECK(r->rawWordCount <= n);
      for (const ParsedVertexElement& el : r->elements) {
        CHECK(el.vsReg <= 16u);
        CHECK(el.dataType <= 7u);
      }
    }
  }
}

void testShaderMeasureAndDclSynthesis() {
  const std::array<uint32_t, 13> vs10 = {
      kVs10Version,
      kD3dsioComment | (1u << 16u),
      kD3dsioEnd,
      kD3dsioDef,
      0x800F0000u,
      0x3F800000u,
      0u,
      0u,
      kD3dsioEnd,
      0x00000001u,
      0xC00F0000u,
      0x90E40000u,
      kD3dsioEnd,
  };
  const auto len = measureD3d8ShaderDwords(vs10.data(), true, static_cast<uint32_t>(vs10.size()));
  CHECK(len && *len == vs10.size());

  const std::array<uint32_t, 4> declToks = {
      makeStream(0u),
      makeReg(0u, 2u),  // POSITION0
      makeReg(0u, 2u),  // duplicate vsReg=0 must deduplicate DCL
      kD3dvsdEndToken,
  };
  const auto parsed = parseD3dvsd(declToks);
  CHECK(parsed && parsed->elements.size() == 2u);
  const auto synth = synthesizeVs11Dcl(parsed->elements, vs10);
  CHECK(synth && (*synth)[0] == kVs11Version);
  CHECK(synth->size() == vs10.size() + 3u);

  for (uint32_t minor = 0u; minor <= 4u; ++minor) {
    const std::array<uint32_t, 3> ps = {0xFFFF0100u | minor, 0x000000F2u /* PHASE */, kD3dsioEnd};
    const auto psLen = measureD3d8ShaderDwords(ps.data(), false, 3u);
    CHECK(psLen && *psLen == 3u);
  }

  // Reject unsupported SM versions, truncated COMMENT/DEF, bogus end token, and param opcode.
  const std::array<uint32_t, 2> vs20 = {0xFFFE0200u, kD3dsioEnd};
  const std::array<uint32_t, 2> vs00 = {0xFFFE0000u, kD3dsioEnd};
  const std::array<uint32_t, 2> ps15 = {0xFFFF0105u, kD3dsioEnd};
  const std::array<uint32_t, 3> badComment = {kVs11Version, kD3dsioComment | (10u << 16u),
                                              kD3dsioEnd};
  const std::array<uint32_t, 3> badDef = {kVs11Version, kD3dsioDef, 0u};
  const std::array<uint32_t, 2> badEnd = {kVs11Version, 0x8001FFFFu};
  const std::array<uint32_t, 2> paramOp = {kVs11Version, 0x80000001u};
  CHECK(!measureD3d8ShaderDwords(vs20.data(), true, 2u));
  CHECK(!measureD3d8ShaderDwords(vs00.data(), true, 2u));
  CHECK(!measureD3d8ShaderDwords(ps15.data(), false, 2u));
  CHECK(!measureD3d8ShaderDwords(badComment.data(), true, 3u));
  CHECK(!measureD3d8ShaderDwords(badDef.data(), true, 3u));
  CHECK(!measureD3d8ShaderDwords(badEnd.data(), true, 2u));
  CHECK(!measureD3d8ShaderDwords(paramOp.data(), true, 2u));
}

void testFormatByteSizeOverflowSafety() {
  constexpr uint32_t kMax = std::numeric_limits<uint32_t>::max();
  const std::array<uint32_t, 10> kFormats = {
      makeFourCc('D', 'X', 'T', '1'),
      makeFourCc('D', 'X', 'T', '2'),
      makeFourCc('D', 'X', 'T', '5'),
      makeFourCc('U', 'Y', 'V', 'Y'),
      makeFourCc('Y', 'U', 'Y', '2'),
      41u,  // P8
      23u,  // R5G6B5
      20u,  // R8G8B8
      21u,  // A8R8G8B8
      75u,  // D24S8
  };
  for (uint32_t fmt : kFormats) {
    CHECK(computeFormatRowBytes(fmt, 0u) == 0u);
    CHECK(computeFormatRowBytes(fmt, 1u) > 0u);
    CHECK(computeFormatRowBytes(fmt, kMax - 3u) >= computeFormatRowBytes(fmt, 1u));
    CHECK(computeFormatRowBytes(fmt, kMax - 1u) >= computeFormatRowBytes(fmt, kMax - 3u));
    CHECK(computeFormatRowBytes(fmt, kMax) == 0xFFFFFFFFu);
    CHECK(computeSurfaceByteSize(fmt, 0u, 10u, 1u) == 0u);
    CHECK(computeSurfaceByteSize(fmt, 10u, 0u, 1u) == 0u);
    CHECK(computeSurfaceByteSize(fmt, kMax, 1u, 1u) == 0xFFFFFFFFu);
    CHECK(computeSurfaceByteSize(fmt, kMax, kMax, 2u) == 0xFFFFFFFFu);
  }
  CHECK(computeFormatRowBytes(21u, 1024u) == 4096u);
  CHECK(computeFormatRowBytes(20u, 1024u) == 3072u);
  CHECK(computeSurfaceByteSize(makeFourCc('D', 'X', 'T', '1'), 4u, 4u, 1u) == 8u);
  CHECK(computeSurfaceByteSize(makeFourCc('D', 'X', 'T', '5'), 4u, 4u, 2u) == 32u);
}

void testProtocolModelRegressions() {
  D3d8ProtocolModel p{};
  p.initSwvp = true;
  p.reset();
  CHECK(p.shadow.swvp && p.noDanglingBoundShader() && p.shadowMatchesInnerD3d9() &&
        p.recordingWellFormed());

  // D3DFVF_RESERVED0 disjointness across handles < 16 and FVFs >= 16.
  CHECK(isVertexShaderHandle(allocVsHandle(0u)) && allocVsHandle(0u) < 16u);
  CHECK(!isVertexShaderHandle(0x102u) && 0x102u >= 16u);
  // Dense StateBlock token bijection (`F-D3D8-1.5`).
  CHECK(!sbTokenToSlot(0u).has_value());
  for (uint32_t slot = 0u; slot < 64u; ++slot) {
    const uint32_t tok = allocSbToken(slot);
    CHECK(tok != 0u);
    CHECK(sbTokenToSlot(tok) == slot);
    if (slot > 0u) CHECK(tok != allocSbToken(slot - 1u));
  }
  CHECK(p.createVs(0u, 2u));
  uint32_t replays = 0u;
  CHECK(p.setVsHandle(0u, &replays) && replays == 2u);
  CHECK(p.shadow.activeVs == 1u);

  // Record VS + BaseVertexIndex + ZBIAS + SWVP + PATCHSEGMENTS + ShadowNoOp into StateBlock 0.
  CHECK(p.beginStateBlock());
  CHECK(p.setVsHandle(0u));
  p.setIndices(17u);
  p.setRenderState(47u, 5u);
  p.setRenderState(153u, 0u);
  p.setRenderState(164u, 0x40000000u);
  p.setRenderState(40u, 1u);
  CHECK(p.endStateBlock(0u));
  CHECK(p.recordingWellFormed());

  // Delete VS 0: active binding and StateBlock 0 snapshot must be scrubbed.
  CHECK(p.deleteVs(0u));
  CHECK(p.shadow.activeVs == 0u && p.noDanglingBoundShader());
  CHECK(p.applyStateBlock(0u));
  CHECK(p.shadow.activeVs == 0u && p.noDanglingBoundShader());
  CHECK(p.shadow.baseVertexIndex == 17u && p.shadow.zbias == 5u && !p.shadow.swvp &&
        p.shadow.patchSegments == 0x40000000u && p.shadow.edgeAntialias == 1u);
  CHECK(p.shadowMatchesInnerD3d9());

  // SetRenderTarget(NULL, ds) preserves active RT.
  p.setRenderTarget(true, 3u, 1u);
  p.setRenderTarget(false, 99u, 0u);
  CHECK(p.d8Rt == 3u && p.d9Rt == 3u && p.d8Ds == 0u && p.d9Ds == 0u);

  // Reset clears shadow and aborts active StateBlock recording.
  CHECK(p.beginStateBlock());
  p.setIndices(42u);
  p.reset();
  CHECK(!p.recording && p.shadow.baseVertexIndex == 0u && p.shadow.zbias == 0u &&
        p.shadow.swvp == p.initSwvp && p.recordingWellFormed() && p.shadowMatchesInnerD3d9());
}

void testWrapperCacheTableInvariants() {
  D3D8WrapperCache cache;
  CHECK(cache.sizeLocked() == 0u);
  CHECK(cache.findLocked(nullptr) == nullptr);

  // Tombstone-preserving probe chains and slot reuse.
  int a = 1, b = 2, c = 3, va = 10, vb = 20, vc = 30;
  CHECK(cache.insertLocked(&a, &va));
  CHECK(cache.insertLocked(&b, &vb));
  CHECK(cache.insertLocked(&c, &vc));
  CHECK(cache.sizeLocked() == 3u);
  CHECK(cache.findLocked(&a) == &va);
  CHECK(cache.findLocked(&b) == &vb);
  CHECK(cache.findLocked(&c) == &vc);
  CHECK(cache.eraseLocked(&a));
  CHECK(!cache.eraseLocked(&a));
  CHECK(cache.sizeLocked() == 2u);
  CHECK(cache.findLocked(&a) == nullptr);
  CHECK(cache.findLocked(&b) == &vb);
  CHECK(cache.findLocked(&c) == &vc);
  CHECK(cache.insertLocked(&a, &va));
  CHECK(cache.sizeLocked() == 3u);
  CHECK(cache.findLocked(&a) == &va);

  // Dense growth, rehash, and tombstone churn across 512+ distinct keys.
  constexpr std::size_t kCount = 600u;
  std::vector<std::uint64_t> keys(kCount);
  std::vector<std::uint64_t> vals(kCount);
  D3D8WrapperCache big;
  for (std::size_t i = 0u; i < kCount; ++i) {
    vals[i] = i + 1000u;
    CHECK(big.insertLocked(&keys[i], &vals[i]));
  }
  CHECK(big.sizeLocked() == kCount);
  for (std::size_t i = 0u; i < kCount; i += 2u) {
    CHECK(big.eraseLocked(&keys[i]));
  }
  CHECK(big.sizeLocked() == kCount / 2u);
  for (std::size_t i = 0u; i < kCount; ++i) {
    void* got = big.findLocked(&keys[i]);
    if ((i % 2u) == 0u) {
      CHECK(got == nullptr);
    } else {
      CHECK(got == &vals[i]);
    }
  }
  for (std::size_t i = 0u; i < kCount; i += 2u) {
    CHECK(big.insertLocked(&keys[i], &vals[i]));
  }
  CHECK(big.sizeLocked() == kCount);
  for (std::size_t i = 0u; i < kCount; ++i) {
    CHECK(big.findLocked(&keys[i]) == &vals[i]);
  }
  for (std::size_t i = 0u; i < kCount; ++i) {
    CHECK(big.eraseLocked(&keys[i]));
  }
  CHECK(big.sizeLocked() == 0u);
}

}  // namespace

int main() {
  testDeclAdversarialFuzz();
  testShaderMeasureAndDclSynthesis();
  testFormatByteSizeOverflowSafety();
  testProtocolModelRegressions();
  testWrapperCacheTableInvariants();
  std::printf("d3d8_translate_prop_spec: PASS\n");
  return 0;
}
