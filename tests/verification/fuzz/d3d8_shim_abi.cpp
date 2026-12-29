// SPDX-License-Identifier: LGPL-2.1-or-later
#include "d3d8_shim_abi.h"
#include "d3d8_translate.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <new>
#include <vector>

namespace {
thread_local bool gMeasuring = false;
thread_local uint64_t gAllocations = 0;

struct MeasureNoAlloc {
  bool prev;
  MeasureNoAlloc() noexcept : prev(gMeasuring) { gMeasuring = true; }
  ~MeasureNoAlloc() { gMeasuring = prev; }
};
}  // namespace

void* operator new(size_t n) {
  if (gMeasuring) ++gAllocations;
  if (void* p = std::malloc(n ? n : 1)) return p;
  throw std::bad_alloc{};
}
void* operator new[](size_t n) {
  return ::operator new(n);
}
void operator delete(void* p) noexcept {
  std::free(p);
}
void operator delete[](void* p) noexcept {
  std::free(p);
}
void* operator new(size_t n, std::align_val_t a) {
  if (gMeasuring) ++gAllocations;
  void* p = nullptr;
  if (!posix_memalign(&p, static_cast<size_t>(a), n ? n : 1)) return p;
  throw std::bad_alloc{};
}
void* operator new[](size_t n, std::align_val_t a) {
  return ::operator new(n, a);
}
void operator delete(void* p, std::align_val_t) noexcept {
  std::free(p);
}
void operator delete[](void* p, std::align_val_t) noexcept {
  std::free(p);
}

namespace {
using namespace dxmt9::d3d8;

constexpr uint32_t nextRng(uint32_t& s) noexcept {
  if (s == 0u) s = 0x9E3779B9u;
  s ^= s << 13u;
  s ^= s >> 17u;
  s ^= s << 5u;
  return s;
}

constexpr uint32_t makeStreamTok(uint32_t stream) noexcept {
  return (1u << 29u) | (stream & 0xFu);
}

constexpr uint32_t makeRegTok(uint32_t vsReg, uint32_t dataType) noexcept {
  return (2u << 29u) | ((dataType & 0xFu) << 16u) | (vsReg & 0x1Fu);
}

constexpr uint32_t makeSkipTok(uint32_t count) noexcept {
  return (2u << 29u) | (1u << 28u) | ((count & 0xFu) << 16u);
}

constexpr uint32_t makeConstTok(uint32_t addr, uint32_t count) noexcept {
  return (4u << 29u) | ((count & 0xFu) << 25u) | (addr & 0x7Fu);
}

constexpr uint32_t makeExtTok(uint32_t words) noexcept {
  return (5u << 29u) | ((words & 0x1Fu) << 24u);
}

bool checkWrapperInvariant(const WrapperCacheModelState& st) noexcept {
  const uint32_t expectedInner = st.innerBaseRefs + (st.wrapperAlive ? 1u : 0u);
  if (st.innerRefs != expectedInner) return false;
  if (st.cached != st.wrapperAlive) return false;
  if (st.wrapperAlive && st.extRefs == 0u) return false;
  if (!st.wrapperAlive && st.extRefs != 0u) return false;
  return true;
}

bool runValidDeclAndShader(const Dxmt9D3d8ShimCommand& cmd, Dxmt9D3d8ShimResult& res) {
  uint32_t rng = cmd.seed ? cmd.seed : 0xA5A5A5A5u;
  const uint32_t elemTarget = (cmd.a % 8u) + 1u;
  const uint32_t includeConst = (cmd.b & 1u);
  const uint32_t includeExt = (cmd.c & 1u);

  std::vector<uint32_t> tokens;
  std::vector<ParsedVertexElement> expected;
  std::vector<uint32_t> uniqueRegs;
  uint32_t expectedOffset = 0u;
  uint16_t curStream = 0u;
  uint32_t expectedConsts = 0u;

  tokens.push_back(0u);  // NOP
  tokens.push_back(makeStreamTok(curStream));

  for (uint32_t i = 0u; i < elemTarget; ++i) {
    const uint32_t r = nextRng(rng);
    if ((r & 7u) == 0u && i > 0u) {
      curStream = static_cast<uint16_t>(r % 4u);
      expectedOffset = 0u;
      tokens.push_back(makeStreamTok(curStream));
    }
    if ((r & 3u) == 1u) {
      const uint32_t skip = (r >> 4u) % 4u;
      tokens.push_back(makeSkipTok(skip));
      expectedOffset += skip * 4u;
    }
    const uint32_t vsReg = (r >> 8u) % 17u;
    const uint32_t dt = (r >> 16u) % 8u;
    const auto usage = d3dvsdeUsageIndex(vsReg);
    const auto sz = vsdtByteSize(dt);
    if (!usage || !sz) return false;
    tokens.push_back(makeRegTok(vsReg, dt));
    expected.push_back(ParsedVertexElement{
        .stream = curStream,
        .offset = static_cast<uint16_t>(expectedOffset),
        .dataType = static_cast<uint8_t>(dt),
        .vsReg = static_cast<uint8_t>(vsReg),
        .usage = usage->first,
        .usageIndex = usage->second,
    });
    expectedOffset += *sz;
    bool seen = false;
    for (uint32_t u : uniqueRegs) {
      if (u == vsReg) seen = true;
    }
    if (!seen) uniqueRegs.push_back(vsReg);
  }

  if (includeConst) {
    const uint32_t cnt = (nextRng(rng) % 2u) + 1u;
    const uint32_t addr = nextRng(rng) % 96u;
    tokens.push_back(makeConstTok(addr, cnt));
    for (uint32_t w = 0u; w < cnt * 4u; ++w) {
      // Embed END token value inside const payload to verify parser skips verbatim.
      tokens.push_back((w & 1u) ? kD3dvsdEndToken : 0x3F800000u);
    }
    ++expectedConsts;
  }

  if (includeExt) {
    const uint32_t extWords = (nextRng(rng) % 4u) + 1u;
    tokens.push_back(makeExtTok(extWords));
    for (uint32_t w = 0u; w < extWords; ++w) {
      tokens.push_back(kD3dvsdEndToken);
    }
  }

  tokens.push_back(kD3dvsdEndToken);
  const size_t expectedWords = tokens.size();
  tokens.push_back(0xDEADBEEFu);  // trailing garbage past END must be ignored

  const auto parsed = parseD3dvsd(tokens);
  if (!parsed) return false;
  if (parsed->rawWordCount != expectedWords) return false;
  if (parsed->elements.size() != expected.size()) return false;
  if (parsed->consts.size() != expectedConsts) return false;
  for (size_t i = 0u; i < expected.size(); ++i) {
    const auto& got = parsed->elements[i];
    const auto& exp = expected[i];
    if (got.stream != exp.stream || got.offset != exp.offset || got.dataType != exp.dataType ||
        got.vsReg != exp.vsReg || got.usage != exp.usage || got.usageIndex != exp.usageIndex) {
      return false;
    }
  }
  ++res.decl_valid;

  // Build valid vs_1_0 or vs_1_1 bytecode with COMMENT + DEF + MOV + END.
  const bool useVs10 = (cmd.b & 2u) != 0u;
  const std::array<uint32_t, 14> vsCode = {
      useVs10 ? kVs10Version : kVs11Version,
      kD3dsioComment | (2u << 16u),
      kD3dsioEnd,
      0x12345678u,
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
  {
    MeasureNoAlloc guard;
    const auto len =
        measureD3d8ShaderDwords(vsCode.data(), true, static_cast<uint32_t>(vsCode.size()));
    if (!len || *len != vsCode.size()) return false;
  }
  ++res.shader_valid;

  const auto synth = synthesizeVs11Dcl(parsed->elements, vsCode);
  if (!synth) return false;
  if ((*synth)[0] != kVs11Version) return false;
  const size_t expectedSynthLen = vsCode.size() + uniqueRegs.size() * 3u;
  if (synth->size() != expectedSynthLen) return false;
  for (size_t i = 1u; i < vsCode.size(); ++i) {
    if ((*synth)[uniqueRegs.size() * 3u + i] != vsCode[i]) return false;
  }
  ++res.dcl_synthesized;

  // Also check ps_1_0..ps_1_4 valid length measurement.
  const uint32_t psMinor = cmd.c % 5u;
  const std::array<uint32_t, 5> psCode = {
      0xFFFF0100u | psMinor, 0x00000001u, 0x800F0000u, 0x90E40000u, kD3dsioEnd,
  };
  {
    MeasureNoAlloc guard;
    const auto len =
        measureD3d8ShaderDwords(psCode.data(), false, static_cast<uint32_t>(psCode.size()));
    if (!len || *len != psCode.size()) return false;
  }
  ++res.shader_valid;
  return true;
}

bool runMalformedFuzz(const Dxmt9D3d8ShimCommand& cmd, Dxmt9D3d8ShimResult& res) {
  uint32_t rng = cmd.seed ? cmd.seed : 0xCAFEBABEu;
  const uint32_t kind = cmd.a % 12u;

  std::vector<uint32_t> bad;
  DeclError expectedErr = DeclError::MissingEnd;
  bool checkDecl = true;

  switch (kind) {
    case 0u:
      bad = {0u, makeStreamTok(0u)};
      expectedErr = DeclError::MissingEnd;
      break;
    case 1u:
      bad = {(1u << 29u) | (1u << 28u), kD3dvsdEndToken};
      expectedErr = DeclError::StreamTessUnsupported;
      break;
    case 2u:
      bad = {(3u << 29u) | (cmd.b & 0x1FFFFFFFu), kD3dvsdEndToken};
      expectedErr = DeclError::TessellatorUnsupported;
      break;
    case 3u:
      bad = {(6u << 29u) | (cmd.b & 0x1FFFFFFFu), kD3dvsdEndToken};
      expectedErr = DeclError::ReservedToken;
      break;
    case 4u:
      bad = {makeRegTok(17u + (cmd.b % 15u), 0u), kD3dvsdEndToken};
      expectedErr = DeclError::BadRegister;
      break;
    case 5u:
      bad = {makeRegTok(0u, 8u + (cmd.b % 8u)), kD3dvsdEndToken};
      expectedErr = DeclError::BadDataType;
      break;
    case 6u:
      bad = {makeConstTok(0u, 2u), 1u, 2u, 3u, kD3dvsdEndToken};
      expectedErr = DeclError::TruncatedConst;
      break;
    case 7u:
      bad = {makeExtTok(5u), 1u, 2u, kD3dvsdEndToken};
      expectedErr = DeclError::TruncatedExt;
      break;
    case 8u:
      bad.assign(1093u, makeSkipTok(15u));
      bad.push_back(kD3dvsdEndToken);
      expectedErr = DeclError::OffsetOverflow;
      break;
    case 9u: {
      checkDecl = false;
      const std::array<uint32_t, 5> badVers = {
          0xFFFE0200u, 0xFFFE0102u, 0xFFFE0000u, 0xFFFF0105u, 0xFFFF0200u,
      };
      const std::array<uint32_t, 2> code = {badVers[cmd.b % badVers.size()], kD3dsioEnd};
      MeasureNoAlloc guard;
      const bool isVs = (cmd.b % badVers.size()) < 3u;
      if (measureD3d8ShaderDwords(code.data(), isVs, 2u).has_value()) return false;
      ++res.shader_rejected;
      break;
    }
    case 10u: {
      checkDecl = false;
      std::array<uint32_t, 4> code{};
      const uint32_t sub = cmd.b % 4u;
      if (sub == 0u) {
        code = {kVs11Version, kD3dsioComment | (100u << 16u), 0u, kD3dsioEnd};
      } else if (sub == 1u) {
        code = {kVs11Version, kD3dsioDef, 1u, 2u};
      } else if (sub == 2u) {
        code = {kVs11Version, 0x8001FFFFu, kD3dsioEnd, 0u};
      } else {
        code = {kVs11Version, 0x80000001u, kD3dsioEnd, 0u};
      }
      MeasureNoAlloc guard;
      if (measureD3d8ShaderDwords(code.data(), true, static_cast<uint32_t>(code.size()))
              .has_value()) {
        return false;
      }
      ++res.shader_rejected;
      break;
    }
    default: {
      checkDecl = false;
      const uint32_t n = (cmd.b % 16u) + 1u;
      bad.reserve(n);
      for (uint32_t i = 0u; i < n; ++i)
        bad.push_back(nextRng(rng));
      const auto r = parseD3dvsd(bad);
      if (r) {
        ++res.decl_valid;
      } else {
        ++res.decl_rejected;
      }
      MeasureNoAlloc guard;
      const auto s = measureD3d8ShaderDwords(bad.data(), (cmd.c & 1u) != 0u, n);
      if (s) {
        ++res.shader_valid;
      } else {
        ++res.shader_rejected;
      }
      break;
    }
  }

  if (checkDecl) {
    const auto parsed = parseD3dvsd(bad);
    if (parsed || parsed.error() != expectedErr) return false;
    ++res.decl_rejected;
  }
  return true;
}

bool runFormatAndStateChecks(const Dxmt9D3d8ShimCommand& cmd, Dxmt9D3d8ShimResult& res) {
  MeasureNoAlloc guard;
  const std::array<uint32_t, 9> kFormats = {
      makeFourCc('D', 'X', 'T', '1'),
      makeFourCc('D', 'X', 'T', '3'),
      makeFourCc('D', 'X', 'T', '5'),
      makeFourCc('U', 'Y', 'V', 'Y'),
      makeFourCc('Y', 'U', 'Y', '2'),
      41u,  // P8
      23u,  // R5G6B5
      20u,  // R8G8B8
      21u,  // A8R8G8B8
  };
  const std::array<uint32_t, 6> kWidths = {
      0u, 1u, 4u, 0xFFFFFFFCu, 0xFFFFFFFDu, std::numeric_limits<uint32_t>::max(),
  };

  for (uint32_t fmt : kFormats) {
    uint32_t prev = 0u;
    for (uint32_t w : kWidths) {
      const uint32_t rb = computeFormatRowBytes(fmt, w);
      if (rb < prev) return false;
      prev = rb;
      const uint32_t sz = computeSurfaceByteSize(fmt, w, w, (w == 0u) ? 0u : 2u);
      if (w == 0u && sz != 0u) return false;
      if (w == std::numeric_limits<uint32_t>::max() && sz != 0xFFFFFFFFu) return false;
    }
  }
  const uint32_t f = kFormats[cmd.a % kFormats.size()];
  const uint32_t w1 = cmd.b % 4096u;
  const uint32_t w2 = w1 + (cmd.c % 1024u);
  if (computeFormatRowBytes(f, w1) > computeFormatRowBytes(f, w2)) return false;

  // State translation invariants.
  if (!validateSdkVersion(kSdkVersion80) || !validateSdkVersion(kSdkVersion81) ||
      !validateSdkVersion(kSdkVersion81 | kDebugInfoMask) || validateSdkVersion(999u)) {
    return false;
  }
  if (translateWhqlFlags(kWhqlFlag) != 0u || translateWhqlFlags(0u) != kWhqlFlag) return false;
  const auto pp = translatePresentParams8To9({kSwapEffectCopyVsync, false, cmd.d, 0u});
  if (pp.swapEffect != kSwapEffectCopy || pp.multiSampleQuality != 0u ||
      pp.presentationInterval != kPresentIntervalOne || pp.flags != cmd.d) {
    return false;
  }
  const auto caps = clampCaps9To8({0xFFFFFFFFu, 0xFFFE0300u, 0xFFFF0300u, 512u});
  if ((caps.caps2 & kCaps2CanAutoGenMipMap) != 0u || caps.vsVersion != kVs11Version ||
      caps.psVersion != kPs14Version || caps.maxVsConst != kMaxVsConstants8) {
    return false;
  }
  if (classifyD3d8RenderState(47u) != D3d8RsAction::MapZBiasToDepthBias ||
      classifyD3d8RenderState(153u) != D3d8RsAction::RouteSwvpMethod ||
      classifyD3d8RenderState(164u) != D3d8RsAction::RouteNPatchMode ||
      classifyD3d8RenderState(40u) != D3d8RsAction::ShadowNoOp) {
    return false;
  }
  if (translateTssToSampler(13u) != 1u || translateTssToSampler(25u) != 3u ||
      translateTssToSampler(1u).has_value()) {
    return false;
  }
  if (dispatchCopyRectsPool(PoolKind::SystemMem, PoolKind::Default) !=
          CopyRectsPath::UpdateSurface ||
      dispatchCopyRectsPool(PoolKind::Default, PoolKind::Default) !=
          CopyRectsPath::StretchRectNone ||
      dispatchCopyRectsPool(PoolKind::Default, PoolKind::SystemMem) !=
          CopyRectsPath::GetRenderTargetData ||
      dispatchCopyRectsPool(PoolKind::Managed, PoolKind::Default) !=
          CopyRectsPath::CpuLockRectCopy) {
    return false;
  }
  if (planSetRenderTarget(cmd.a, false, cmd.b) != cmd.a ||
      planSetRenderTarget(cmd.a, true, cmd.b) != cmd.b) {
    return false;
  }
  (void)zbiasToDepthBiasBits(cmd.d & 0x1Fu);

  ++res.format_checked;
  return true;
}

bool checkProtoInvariants(const D3d8ProtocolModel& proto) noexcept {
  return proto.noDanglingBoundShader() && proto.shadowMatchesInnerD3d9() &&
         proto.recordingWellFormed();
}

}  // namespace

extern "C" Dxmt9D3d8ShimResult dxmt9_ephyra_d3d8_shim(const Dxmt9D3d8ShimCommand* commands,
                                                      size_t count) {
  Dxmt9D3d8ShimResult res{};
  if (count > 0u && commands == nullptr) {
    res.error = 1u;
    return res;
  }

  gAllocations = 0u;
  gMeasuring = false;

  std::array<WrapperCacheModelState, 4> wraps{};
  for (auto& w : wraps) {
    w.innerBaseRefs = 1u;
    w.innerRefs = 1u;
  }
  D3d8ProtocolModel proto{};

  auto fail = [&](uint32_t err, size_t step) {
    res.error = err;
    res.failed_step = static_cast<uint32_t>(step);
    res.warm_heap_allocs = gAllocations;
    return res;
  };

  for (size_t i = 0u; i < count; ++i) {
    const auto& cmd = commands[i];
    ++res.steps;
    switch (cmd.op) {
      case 0u:
        if (!runValidDeclAndShader(cmd, res)) return fail(2u, i);
        break;
      case 1u:
        if (!runMalformedFuzz(cmd, res)) return fail(3u, i);
        break;
      case 2u:
        if (!runFormatAndStateChecks(cmd, res)) return fail(4u, i);
        break;
      case 3u: {  // Wrapper WrapGet
        MeasureNoAlloc guard;
        auto& w = wraps[cmd.a % wraps.size()];
        const bool wasAlive = w.wrapperAlive;
        w = wrapModelGet(w);
        if (wasAlive) {
          ++res.wrap_hits;
        } else {
          ++res.wrap_misses;
        }
        if (!checkWrapperInvariant(w)) return fail(5u, i);
        break;
      }
      case 4u: {  // Wrapper AddRef
        MeasureNoAlloc guard;
        auto& w = wraps[cmd.a % wraps.size()];
        if (const auto next = wrapModelAddRef(w)) {
          w = *next;
        }
        if (!checkWrapperInvariant(w)) return fail(5u, i);
        break;
      }
      case 5u: {  // Wrapper Release
        MeasureNoAlloc guard;
        auto& w = wraps[cmd.a % wraps.size()];
        const bool wasAlive = w.wrapperAlive;
        if (const auto next = wrapModelRelease(w)) {
          w = *next;
          if (wasAlive && !w.wrapperAlive) {
            ++res.wrap_evictions;
          }
        }
        if (!checkWrapperInvariant(w)) return fail(5u, i);
        break;
      }
      case 6u: {  // CreateVs / DeleteVs
        MeasureNoAlloc guard;
        const size_t slot = cmd.a % 8u;
        if (!isVertexShaderHandle(allocVsHandle(static_cast<uint32_t>(slot)))) return fail(6u, i);
        if ((cmd.b & 1u) == 0u) {
          const uint32_t constCnt = (cmd.c <= 16u) ? cmd.c : (cmd.c % 4u);
          (void)proto.createVs(slot, constCnt);
        } else {
          (void)proto.deleteVs(slot);
        }
        if (!checkProtoInvariants(proto)) return fail(6u, i);
        break;
      }
      case 7u: {  // SetVertexShader (handle vs FVF)
        MeasureNoAlloc guard;
        if ((cmd.a & 1u) != 0u) {
          uint32_t replays = 0u;
          if (proto.setVsHandle(cmd.b % 8u, &replays)) {
            res.const_replays += replays;
          }
        } else {
          const uint32_t fvf = (cmd.b & 1u) ? 0x102u : 0x002u;  // >= 16 and < 16 even FVFs
          if (!proto.setFvf(fvf)) return fail(6u, i);
        }
        if (!checkProtoInvariants(proto)) return fail(6u, i);
        break;
      }
      case 8u: {  // SetIndices / SetRenderState / SetRenderTarget
        MeasureNoAlloc guard;
        const uint32_t sub = cmd.a % 3u;
        if (sub == 0u) {
          proto.setIndices(cmd.b % 64u);
        } else if (sub == 1u) {
          constexpr std::array<uint32_t, 7> kRs = {47u, 153u, 164u, 10u, 30u, 40u, 22u};
          proto.setRenderState(kRs[cmd.b % kRs.size()], cmd.c);
        } else {
          const bool hasNewRt = (cmd.b & 1u) != 0u;
          const uint32_t newRt = 1u + ((cmd.b >> 1u) % 3u);
          const uint32_t prevRt = proto.d8Rt;
          proto.setRenderTarget(hasNewRt, newRt, cmd.c % 2u);
          if (!hasNewRt && proto.d8Rt != prevRt) return fail(6u, i);
        }
        if (!checkProtoInvariants(proto)) return fail(6u, i);
        break;
      }
      case 9u: {  // Begin / End / Create StateBlock
        MeasureNoAlloc guard;
        const uint32_t sub = cmd.a % 3u;
        if (sub == 0u) {
          (void)proto.beginStateBlock();
        } else if (sub == 1u) {
          (void)proto.endStateBlock(cmd.b % 8u);
        } else {
          (void)proto.createStateBlock(1u + (cmd.c % 3u), cmd.b % 8u);
        }
        ++res.sb_transitions;
        if (!checkProtoInvariants(proto)) return fail(6u, i);
        break;
      }
      case 10u: {  // Apply / Capture / Delete StateBlock
        MeasureNoAlloc guard;
        const uint32_t sub = cmd.a % 3u;
        if (sub == 0u) {
          (void)proto.applyStateBlock(cmd.b % 8u);
        } else if (sub == 1u) {
          (void)proto.captureStateBlock(cmd.b % 8u);
        } else {
          (void)proto.deleteStateBlock(cmd.b % 8u);
        }
        ++res.sb_transitions;
        if (!checkProtoInvariants(proto)) return fail(6u, i);
        break;
      }
      case 11u: {  // Reset
        MeasureNoAlloc guard;
        proto.reset();
        ++res.sb_transitions;
        if (!checkProtoInvariants(proto)) return fail(6u, i);
        break;
      }
      default:
        return fail(1u, i);
    }
  }

  for (const auto& w : wraps) {
    if (!checkWrapperInvariant(w)) return fail(5u, count);
  }
  if (!checkProtoInvariants(proto)) return fail(6u, count);
  res.warm_heap_allocs = gAllocations;
  return res;
}
