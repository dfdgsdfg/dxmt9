#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#include "dxmt9/device_c.h"
#include "pe/state/d3d9_pe_const_shadow.hpp"
#include "pe/recorder/d3d9_pe_query_stall.hpp"
#include "pe/abi/d3d9_pe_shader_const_meta.hpp"
#include "wire/d3d9_uma_const_ring.hpp"
#include "provider/wire/device_c_chunk_validate.hpp"
#include "provider/wire/device_c_common.hpp"
#include "provider/ingress/device_c_direct_queue.hpp"
#include "provider/ingress/device_c_direct_wire_ingress.hpp"
#include "metal/state/dxmt9_direct_encode_state.hpp"
#include "metal/hal/dxmt9_command_queue.hpp"
#include "metal/runtime/dxmt9_device.hpp"
#include "perf/dxmt9_perf_counters.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace {

using namespace dxmt9::d3d9;
using namespace dxmt9::d3d9::pe;

void require(bool cond, const char* msg) {
  if (!cond) {
    std::fprintf(stderr, "FAIL: pe_const_cut_and_uma_ring_prop_spec: %s\n", msg);
    std::abort();
  }
}

constexpr std::uint32_t kOpMov = 1u;
constexpr std::uint32_t kOpAdd = 2u;
constexpr std::uint32_t kOpM4x4 = 20u;
constexpr std::uint32_t kOpM4x3 = 21u;
constexpr std::uint32_t kOpM3x4 = 22u;
constexpr std::uint32_t kOpM3x3 = 23u;
constexpr std::uint32_t kOpM3x2 = 24u;
constexpr std::uint32_t kOpDcl = 31u;
constexpr std::uint32_t kOpMova = 46u;
constexpr std::uint32_t kOpDef = 81u;
constexpr std::uint32_t kOpComment = 0xFFFEu;
constexpr std::uint32_t kOpEnd = 0x0000FFFFu;

constexpr std::uint32_t kRegTemp = 0u;
constexpr std::uint32_t kRegInput = 1u;
constexpr std::uint32_t kRegConst = 2u;
constexpr std::uint32_t kRegAddr = 3u;
constexpr std::uint32_t kRegColorOut = 8u;
constexpr std::uint32_t kRegOut = 6u;

std::uint32_t inst(std::uint32_t op, std::uint32_t len) {
  return (op & 0xFFFFu) | ((len & 0xFu) << 24u);
}

std::uint32_t regDst(std::uint32_t regType, std::uint32_t regNum, std::uint32_t mask = 0xFu) {
  return (1u << 31u) | (regNum & 0x7FFu) | ((mask & 0xFu) << 16u) | ((regType & 0x7u) << 28u) |
         (((regType >> 3u) & 0x3u) << 11u);
}

std::uint32_t regSrc(std::uint32_t regType, std::uint32_t regNum, bool rel = false,
                     std::uint32_t swiz = 0xE4u) {
  return (1u << 31u) | (regNum & 0x7FFu) | (rel ? (1u << 13u) : 0u) | ((swiz & 0xFFu) << 16u) |
         ((regType & 0x7u) << 28u) | (((regType >> 3u) & 0x3u) << 11u);
}

// ---------------------------------------------------------------------------
// 1. D3DBC Shader Constant Meta Analysis (SM2/SM3, Matrix Opcodes, RelAddr, DEF)
// ---------------------------------------------------------------------------
void testAnalyzeD3dbcConstMeta() {
  // Pure no-constant VS: vs_3_0; mov o0, v0; end
  {
    const std::uint32_t words[] = {
        0xFFFE0300u, inst(kOpMov, 2u), regDst(kRegOut, 0u), regSrc(kRegInput, 0u), kOpEnd,
    };
    const auto meta = analyzeD3dbcConstMeta(words, true);
    require(meta.maxConstF == 0u && !meta.indexedFloat, "no-const VS must report maxConstF=0");
  }

  // Direct VS reading c0 and c11 -> maxConstF = 12
  {
    const std::uint32_t words[] = {
        0xFFFE0300u,           inst(kOpAdd, 3u),       regDst(kRegTemp, 0u),
        regSrc(kRegConst, 0u), regSrc(kRegConst, 11u), inst(kOpMov, 2u),
        regDst(kRegOut, 0u),   regSrc(kRegTemp, 0u),   kOpEnd,
    };
    const auto meta = analyzeD3dbcConstMeta(words, true);
    require(meta.maxConstF == 12u && !meta.indexedFloat, "direct VS c0,c11 must report 12");
  }

  // Matrix opcodes: M4x4 (+4), M3x4 (+4), M4x3 (+3), M3x3 (+3), M3x2 (+2)
  struct MatrixCase {
    std::uint32_t op;
    std::uint32_t baseReg;
    std::uint16_t expectedMax;
  };
  const MatrixCase cases[] = {
      {kOpM4x4, 4u, 8u},   {kOpM3x4, 12u, 16u}, {kOpM4x3, 20u, 23u},
      {kOpM3x3, 28u, 31u}, {kOpM3x2, 40u, 42u},
  };
  for (const auto& mc : cases) {
    const std::uint32_t words[] = {
        0xFFFE0300u,
        inst(mc.op, 3u),
        regDst(kRegTemp, 0u),
        regSrc(kRegInput, 0u),
        regSrc(kRegConst, mc.baseReg),
        kOpEnd,
    };
    const auto meta = analyzeD3dbcConstMeta(words, true);
    require(meta.maxConstF == mc.expectedMax && !meta.indexedFloat,
            "matrix opcode must cover full multi-register row span");
  }

  // Relative addressing c4[a0.x] -> conservative {256, true}
  {
    const std::uint32_t words[] = {
        0xFFFE0300u,          inst(kOpMov, 3u),
        regDst(kRegOut, 0u),  regSrc(kRegConst, 4u, /*rel=*/true),
        regSrc(kRegAddr, 0u), kOpEnd,
    };
    const auto meta = analyzeD3dbcConstMeta(words, true);
    require(meta.maxConstF == 256u && meta.indexedFloat,
            "relative float const read must fall back conservatively");
  }

  // DEF literal + COMMENT payload containing 0x0000FFFF and fake CONST tokens must be skipped.
  {
    const std::uint32_t fakeConst = regSrc(kRegConst, 200u);
    const std::uint32_t words[] = {
        0xFFFF0300u,
        (kOpComment | (3u << 16u)),
        0x0000FFFFu,
        0xFFFFFFFFu,
        fakeConst,
        inst(kOpDef, 5u),
        regDst(kRegConst, 150u),
        fakeConst,
        fakeConst,
        fakeConst,
        fakeConst,
        inst(kOpMov, 2u),
        regDst(kRegColorOut, 0u),
        regSrc(kRegConst, 5u),
        kOpEnd,
    };
    const auto meta = analyzeD3dbcConstMeta(words, false);
    require(meta.maxConstF == 6u && !meta.indexedFloat,
            "COMMENT and DEF payload words must not inflate maxConstF");
  }

  // SM1 shader -> conservative fallback
  {
    const std::uint32_t words[] = {
        0xFFFE0101u, inst(kOpMov, 2u), regDst(kRegOut, 0u), regSrc(kRegConst, 0u), kOpEnd,
    };
    const auto meta = analyzeD3dbcConstMeta(words, true);
    require(meta.maxConstF == 256u && meta.indexedFloat, "SM1 must stay conservative");
  }

  // Null / truncated -> conservative fallback
  {
    const auto metaNull = analyzeD3dbcConstMeta(nullptr, false);
    require(metaNull.maxConstF == 224u && metaNull.indexedFloat, "null must stay conservative");
    const std::uint32_t trunc[] = {0xFFFE0300u, inst(kOpMov, 2u)};
    const auto metaTrunc = analyzeD3dbcConstMeta(trunc, true, 2u);
    require(metaTrunc.maxConstF == 256u && metaTrunc.indexedFloat, "truncated must stay safe");
  }
}

// ---------------------------------------------------------------------------
// 2. ConstShadow Partial-Range Differential Property Test (2,000 steps)
// ---------------------------------------------------------------------------
void testConstShadowPartialRangeDifferentialProperty() {
  ConstShadow shadow{};
  shadow.reserveCapacity(256u * 16u, 256u);

  std::array<std::array<float, 4>, 256> peLive{};
  std::array<std::array<float, 4>, 256> unixServer{};
  const std::uint32_t limits[] = {0u, 1u, 4u, 8u, 16u, 32u, 64u, 128u, 224u, 256u};

  std::uint64_t rng = 0x9E3779B97F4A7C15ull;
  auto nextU32 = [&]() noexcept -> std::uint32_t {
    rng ^= rng >> 12u;
    rng ^= rng << 25u;
    rng ^= rng >> 27u;
    return static_cast<std::uint32_t>((rng * 2685821657736338717ull) >> 32u);
  };

  auto checkInvariants = [&]() {
    std::uint32_t firstBit = 256u;
    std::uint32_t lastBit = 0u;
    for (std::uint32_t r = 0u; r < 256u; ++r) {
      if (peLive[r] != unixServer[r]) {
        require(shadow.isDirty(r), "DirtyCoversDiff violated: peLive != unixServer but not dirty");
      }
      if (shadow.isDirty(r)) {
        if (firstBit == 256u) firstBit = r;
        lastBit = r + 1u;
      }
    }
    if (firstBit < lastBit) {
      require(shadow.dirty() && shadow.dirtyStart == firstBit && shadow.dirtyEnd == lastBit,
              "ConstShadow dirtyStart/dirtyEnd bounds must remain tight");
    } else {
      require(!shadow.dirty() && shadow.dirtyStart == 0u && shadow.dirtyEnd == 0u,
              "Clean ConstShadow must have dirtyStart==dirtyEnd==0");
    }
  };

  for (int step = 0; step < 2000; ++step) {
    const std::uint32_t action = nextU32() % 10u;
    if (action < 5u) {
      // SetConstantF
      const std::uint32_t start = nextU32() % 256u;
      const std::uint32_t count = std::min<std::uint32_t>(1u + (nextU32() % 12u), 256u - start);
      std::array<std::array<float, 4>, 12> vals{};
      for (std::uint32_t i = 0u; i < count; ++i) {
        const float v = static_cast<float>(nextU32() % 5u);
        vals[i] = {v, v + 0.25f, v + 0.5f, v + 0.75f};
        peLive[start + i] = vals[i];
      }
      applyConstShadowLiveFixedWidth<16u>(shadow, start, count, vals.data());
    } else if (action < 9u) {
      // Draw with maxConstF cut
      const std::uint32_t lim = limits[nextU32() % (sizeof(limits) / sizeof(limits[0]))];
      std::uint32_t emitStart = 0u;
      std::uint32_t emitEnd = 0u;
      if (shadow.dirtyRangeBelow(lim, emitStart, emitEnd)) {
        require(emitStart < emitEnd && emitEnd <= lim, "dirtyRangeBelow must be strictly < limit");
        for (std::uint32_t r = emitStart; r < emitEnd; ++r) {
          std::memcpy(unixServer[r].data(),
                      shadow.values.data() + static_cast<std::size_t>(r) * 16u, 16u);
        }
        shadow.clearDirtyRange(emitStart, emitEnd);
      }
      for (std::uint32_t r = 0u; r < lim; ++r) {
        require(unixServer[r] == peLive[r],
                "After draw with maxConstF limit, all regs < limit must match PE live");
      }
    } else {
      // Barrier flush (full 256)
      if (shadow.dirty()) {
        for (std::uint32_t r = shadow.dirtyStart; r < shadow.dirtyEnd; ++r) {
          std::memcpy(unixServer[r].data(),
                      shadow.values.data() + static_cast<std::size_t>(r) * 16u, 16u);
        }
        shadow.clear();
      }
      for (std::uint32_t r = 0u; r < 256u; ++r) {
        require(unixServer[r] == peLive[r], "Barrier flush must sync all 256 registers");
      }
    }
    checkInvariants();
  }
}

// ---------------------------------------------------------------------------
// 3. Adaptive EVENT qualification, dormancy and epoch reset.
// ---------------------------------------------------------------------------
void testEventStallTrackerHysteresis() {
  PeQueryStallTracker adaptive(PeQueryStallPolicy::EventAdaptive);
  for (unsigned issue = 0; issue < 16; ++issue) {
    require(!adaptive.onEnd(false), "16 prior stalls are required");
    for (unsigned poll = 0; poll < 3; ++poll) {
      adaptive.notePending(true, true);
    }
  }
  for (unsigned awake = 0; awake < 64; ++awake) {
    require(adaptive.onEnd(false), "adaptive policy remains awake while a stall is recent");
    adaptive.notePending(false, true);
  }
  for (unsigned dormant = 0; dormant < 64; ++dormant) {
    require(!adaptive.onEnd(false), "adaptive policy sleeps after a clean 64-issue window");
    adaptive.notePending(true, false);
  }
  adaptive.notePending(true, true);
  require(adaptive.onEnd(false), "a new stall wakes a qualified policy");
  require(!adaptive.onEnd(true), "new epoch must clear EVENT history");
}

// ---------------------------------------------------------------------------
// 4. UmaConstRingAllocator & Static-Bank Promotion Property Test
// ---------------------------------------------------------------------------
void testUmaConstRingAllocatorAndPromotion() {
  UmaConstRingAllocator alloc{};
  alloc.capacity = 4096u;
  std::uint64_t completed = 0u;

  // Fill to 4096 - 256 = 3840 using 256B slices (15 slices).
  for (int i = 0; i < 15; ++i) {
    const auto r = alloc.tryAllocate(256u, completed);
    require(r.ok && r.cursor == static_cast<std::uint64_t>(i) * 256u &&
                r.physOffset == static_cast<std::uint32_t>(i) * 256u,
            "256B slice allocation mismatch");
  }

  // Next 512B slice at phys=3840 would straddle 4096 -> must skip to cursor 4096 (phys 0),
  // which requires completed >= 512! With completed=0 it must fail safely without mutating cursor.
  const auto savedCursor = alloc.writeCursor;
  const auto failStraddle = alloc.tryAllocate(512u, completed);
  require(!failStraddle.ok && alloc.writeCursor == savedCursor,
          "full ring on wrap-skip must reject without mutating writeCursor");

  // Advance completed to 512 -> now 512B slice succeeds at cursor=4096, physOffset=0 (no straddle!).
  completed = 512u;
  const auto okWrap = alloc.tryAllocate(512u, completed);
  require(okWrap.ok && okWrap.cursor == 4096u && okWrap.physOffset == 0u,
          "wrap-skip must land cleanly at physical offset 0");

  // Static-bank promotion threshold = capacity / 4.
  require(!shouldPromoteStaticUmaBank(1023u, 0u, 4096u), "below capacity/4 must not promote");
  require(shouldPromoteStaticUmaBank(1024u, 0u, 4096u), "at capacity/4 must promote");

  // Indexed-float flat slice metadata (kUmaFlatBank = 0xFFFF).
  require(umaIsFlatBank(kUmaFlatBank) && !umaIsFlatBank(0u), "umaIsFlatBank predicate");
  require(umaBankValid(0u, kUmaFlatBank, 256u) && !umaBankValid(0u, kUmaFlatBank, 32u),
          "VS flat bank must require 256 regs");
  require(umaBankValid(1u, kUmaFlatBank, 224u) && !umaBankValid(1u, kUmaFlatBank, 256u),
          "PS flat bank must require 224 regs");
  require(umaBankStartReg(0u, kUmaFlatBank) == 0u && umaBankAlignedSpan(0u, kUmaFlatBank) == 4096u,
          "VS flat bank span must be 4096B aligned");
  require(umaBankStartReg(1u, kUmaFlatBank) == 0u && umaBankAlignedSpan(1u, kUmaFlatBank) == 3584u,
          "PS flat bank span must be 3584B aligned");
}

// ---------------------------------------------------------------------------
// 5. Live Apple Silicon Metal 4 GPU Oracle: 1-Hop UMA Const Ring + Partial
//    Inline Override + Static-Bank Promotion & Waterline Advance
// ---------------------------------------------------------------------------
struct WireBuilder {
  std::vector<D9CCommandChunkWireRecordHeader> records;
  std::vector<D9CCommandChunkWireHandleEntry> handles;
  std::vector<std::byte> payload;

  unsigned addHandle(const D9CWireObjectIdentity& id) {
    handles.push_back({id.kind, id.generation, id.objectId});
    return static_cast<unsigned>(handles.size() - 1u);
  }

  void addRecord(unsigned type, const std::vector<std::byte>& bytes) {
    payload.resize((payload.size() + 3u) & ~std::size_t{3u});
    const unsigned first =
        records.empty() ? 0u : records.back().firstHandle + records.back().handleCount;
    records.push_back({type, 0u, static_cast<unsigned>(payload.size()),
                       static_cast<unsigned>(bytes.size()), first,
                       static_cast<unsigned>(handles.size()) - first, 0u, 0u});
    payload.insert(payload.end(), bytes.begin(), bytes.end());
  }

  std::vector<std::byte> finalize() const {
    const D9CCommandChunkWireHeader h{
        D9C_COMMAND_CHUNK_VERSION,
        static_cast<std::uint32_t>(sizeof(D9CCommandChunkWireHeader)),
        static_cast<std::uint32_t>(sizeof(D9CCommandChunkWireRecordHeader)),
        static_cast<std::uint32_t>(sizeof(D9CCommandChunkWireHandleEntry)),
        static_cast<std::uint32_t>(sizeof(D9CCommandChunkWireHeader)),
        static_cast<std::uint32_t>(records.size()),
        static_cast<std::uint32_t>(sizeof(D9CCommandChunkWireHeader) +
                                   records.size() * sizeof(D9CCommandChunkWireRecordHeader)),
        static_cast<std::uint32_t>(handles.size()),
        static_cast<std::uint32_t>(sizeof(D9CCommandChunkWireHeader) +
                                   records.size() * sizeof(D9CCommandChunkWireRecordHeader) +
                                   handles.size() * sizeof(D9CCommandChunkWireHandleEntry)),
        static_cast<std::uint32_t>(payload.size()),
        0u,
        0u,
    };
    std::vector<std::byte> out;
    auto pushRaw = [&](const void* p, std::size_t n) {
      const auto old = out.size();
      out.resize(old + n);
      std::memcpy(out.data() + old, p, n);
    };
    pushRaw(&h, sizeof(h));
    if (!records.empty()) {
      pushRaw(records.data(), records.size() * sizeof(D9CCommandChunkWireRecordHeader));
    }
    if (!handles.empty()) {
      pushRaw(handles.data(), handles.size() * sizeof(D9CCommandChunkWireHandleEntry));
    }
    if (!payload.empty()) {
      pushRaw(payload.data(), payload.size());
    }
    return out;
  }
};

struct SectionSpec {
  std::uint16_t kind;
  std::uint16_t elemSize;
  std::uint32_t count;
  std::vector<std::byte> bytes;
};

template <typename T>
SectionSpec makeSec(std::uint16_t kind, const T& val) {
  SectionSpec s{kind, static_cast<std::uint16_t>(sizeof(T)), 1u, std::vector<std::byte>(sizeof(T))};
  std::memcpy(s.bytes.data(), &val, sizeof(T));
  return s;
}

template <typename T>
SectionSpec makeArraySec(std::uint16_t kind, std::span<const T> vals) {
  SectionSpec s{kind, static_cast<std::uint16_t>(sizeof(T)),
                static_cast<std::uint32_t>(vals.size()),
                std::vector<std::byte>(vals.size() * sizeof(T))};
  std::memcpy(s.bytes.data(), vals.data(), vals.size() * sizeof(T));
  return s;
}

SectionSpec makeConstRangeSec(std::uint16_t kind, std::uint32_t startReg,
                              std::span<const std::array<float, 4>> regs) {
  SectionSpec s{kind, 16u, static_cast<std::uint32_t>(regs.size()),
                std::vector<std::byte>(sizeof(D9CCommandChunkWireConstantRange) +
                                       regs.size() * sizeof(std::array<float, 4>))};
  const D9CCommandChunkWireConstantRange range{startReg, static_cast<std::uint32_t>(regs.size())};
  std::memcpy(s.bytes.data(), &range, sizeof(range));
  if (!regs.empty()) {
    std::memcpy(s.bytes.data() + sizeof(range), regs.data(),
                regs.size() * sizeof(std::array<float, 4>));
  }
  return s;
}

std::vector<std::byte> packDrawRecord(D9CCommandChunkWireDrawHeader hdr,
                                      std::vector<SectionSpec> sections) {
  std::sort(sections.begin(), sections.end(),
            [](const SectionSpec& a, const SectionSpec& b) { return a.kind < b.kind; });
  hdr.sectionCount = static_cast<std::uint32_t>(sections.size());
  hdr.sectionTableOffset = sizeof(hdr);
  hdr.sectionPayloadOffset =
      sizeof(hdr) + hdr.sectionCount * sizeof(D9CCommandChunkWireSectionDesc);
  std::vector<std::byte> out(hdr.sectionPayloadOffset);
  std::memcpy(out.data(), &hdr, sizeof(hdr));
  for (std::size_t i = 0u; i < sections.size(); ++i) {
    const auto& s = sections[i];
    out.resize((out.size() + 3u) & ~std::size_t{3u});
    const D9CCommandChunkWireSectionDesc desc{s.kind, s.elemSize, s.count,
                                              static_cast<std::uint32_t>(out.size()),
                                              static_cast<std::uint32_t>(s.bytes.size())};
    std::memcpy(out.data() + sizeof(hdr) + i * sizeof(desc), &desc, sizeof(desc));
    out.insert(out.end(), s.bytes.begin(), s.bytes.end());
  }
  return out;
}

void testLiveMetal4UmaConstRingGpuOracle() {
  D9CFactory* fac = dxmt9c_factory_create();
  require(fac != nullptr, "factory creation succeeded");

  D9CPresentParams pp{};
  pp.backBufferWidth = 16u;
  pp.backBufferHeight = 16u;
  pp.backBufferFormat = 21u;  // D3DFMT_A8R8G8B8
  pp.backBufferCount = 1u;
  pp.swapEffect = 1u;
  pp.windowed = 1u;

  D9CDevice* dev = nullptr;
  require(
      dxmt9c_factory_create_device2(fac, 0u, &pp, 0x40u, nullptr, 1u, &dev) == 0 && dev != nullptr,
      "D9CDevice creation succeeded");
  require(dev->sharedConstRing != nullptr, "sharedConstRing must be allocated on Apple Silicon");
  require(
      dev->sharedConstRing->metalBufferHandle != 0u && dev->sharedConstRing->metalGpuAddress != 0u,
      "sharedConstRing must expose GPU-visible MTLBuffer handle and gpuAddress");
  require((dev->sharedQueueProgress->sharedFlags & D9C_SHARED_PROGRESS_FLAG_CONST_RING) != 0u,
          "D9C_SHARED_PROGRESS_FLAG_CONST_RING must be advertised");

  // Verify CPU write into sharedConstRing->data aliases GPU MTLBuffer zero-copy.
  {
    id<MTLBuffer> mtlBuf = (__bridge id<MTLBuffer>)(void*)static_cast<std::uintptr_t>(
        dev->sharedConstRing->metalBufferHandle);
    require(mtlBuf != nil, "sharedConstRing MTLBuffer valid");
    const std::uint32_t magic = 0xC0FFEE42u;
    std::memcpy(dev->sharedConstRing->data + 256u, &magic, sizeof(magic));
    std::uint32_t readback = 0u;
    std::memcpy(&readback,
                static_cast<const std::uint8_t*>([mtlBuf contents]) +
                    sizeof(D9CSharedConstRingHeader) + 256u,
                sizeof(readback));
    require(readback == magic, "sharedConstRing CPU write must alias GPU MTLBuffer zero-copy");
  }

  // Create offscreen RT (16x16 A8R8G8B8), fullscreen triangle VB, SM3 VS & PS.
  D9CSurface* rt =
      dxmt9c_device_create_render_target(dev, 16u, 16u, 21u, 0u, 0u, 1u, nullptr, nullptr);
  require(rt != nullptr, "RT created");

  struct Vertex {
    float x, y, z, w;
  };
  const Vertex tri[3] = {
      {-1.0f, -1.0f, 0.0f, 1.0f},
      {-1.0f, 3.0f, 0.0f, 1.0f},
      {3.0f, -1.0f, 0.0f, 1.0f},
  };
  D9CBuffer* vb =
      dxmt9c_device_create_vertex_buffer_shared(dev, sizeof(tri), 0u, 0u, 0u, nullptr, nullptr);
  require(vb != nullptr, "VB created");
  void* vbPtr = nullptr;
  require(dxmt9c_buffer_lock(vb, 0u, sizeof(tri), &vbPtr, 0u) == 0 && vbPtr != nullptr,
          "VB lock succeeded");
  std::memcpy(vbPtr, tri, sizeof(tri));
  require(dxmt9c_buffer_unlock(vb) == 0, "VB unlock succeeded");

  const D9CVertexElement elems[2] = {
      {0u, 0u, 3u /*FLOAT4*/, 0u, 0u /*POSITION*/, 0u},
      {0xFFu, 0u, 17u /*UNUSED*/, 0u, 0u, 0u},
  };
  D9CVertexDecl* vdecl = dxmt9c_device_create_vertex_declaration(dev, elems, nullptr);
  require(vdecl != nullptr, "vdecl created");

  // vs_3_0: dcl_position v0; dcl_position o0; add o0, v0, c0; end
  const std::uint32_t vsWords[] = {
      0xFFFE0300u,         inst(kOpDcl, 2u),      0x80000000u,           regDst(kRegInput, 0u),
      inst(kOpDcl, 2u),    0x80000000u,           regDst(kRegOut, 0u),   inst(kOpAdd, 3u),
      regDst(kRegOut, 0u), regSrc(kRegInput, 0u), regSrc(kRegConst, 0u), kOpEnd,
  };
  D9CShader* vs = dxmt9c_device_create_vertex_shader(dev, vsWords, nullptr);
  require(vs != nullptr, "VS created");

  // ps_3_0: add r0, c0, c1; add oC0, r0, c32; end
  // Reads PS bank 0 (c0, c1) AND PS bank 1 (c32)!
  const std::uint32_t psWords[] = {
      0xFFFF0300u,
      inst(kOpAdd, 3u),
      regDst(kRegTemp, 0u),
      regSrc(kRegConst, 0u),
      regSrc(kRegConst, 1u),
      inst(kOpAdd, 3u),
      regDst(kRegColorOut, 0u),
      regSrc(kRegTemp, 0u),
      regSrc(kRegConst, 32u),
      kOpEnd,
  };
  D9CShader* ps = dxmt9c_device_create_pixel_shader(dev, psWords, nullptr);
  require(ps != nullptr, "PS created");

  D9CWireObjectIdentity rtId{}, vbId{}, vdId{}, vsId{}, psId{};
  require(dxmt9c_surface_get_wire_identity(rt, &rtId) == 0, "rt id");
  require(dxmt9c_buffer_get_wire_identity(vb, &vbId) == 0, "vb id");
  require(dxmt9c_vdecl_get_wire_identity(vdecl, &vdId) == 0, "vd id");
  require(dxmt9c_shader_get_wire_identity(vs, &vsId) == 0, "vs id");
  require(dxmt9c_shader_get_wire_identity(ps, &psId) == 0, "ps id");

  auto* const constHdr = dev->sharedConstRing->header;
  auto* const constData = dev->sharedConstRing->data;
  UmaConstRingAllocator alloc{};
  alloc.capacity = dev->sharedConstRing->capacity;

  auto writeUmaBank =
      [&](std::uint16_t stage, std::uint16_t bank,
          const std::vector<std::array<float, 4>>& regs) -> D9CCommandChunkWireUmaConstBank {
    const std::uint32_t bRegs = umaBankRegCount(stage, bank);
    const std::uint32_t span = umaBankAlignedSpan(stage, bank);
    const auto r =
        alloc.tryAllocate(span, __atomic_load_n(&constHdr->gpuCompletedCursor, __ATOMIC_ACQUIRE));
    require(r.ok, "UMA const ring allocation must succeed");
    std::memset(constData + r.physOffset, 0, static_cast<std::size_t>(bRegs) * 16u);
    for (std::size_t i = 0u; i < std::min<std::size_t>(regs.size(), bRegs); ++i) {
      std::memcpy(constData + r.physOffset + i * 16u, regs[i].data(), 16u);
    }
    return D9CCommandChunkWireUmaConstBank{
        .ringCursor = r.cursor,
        .stage = stage,
        .bank = bank,
        .regCount = static_cast<std::uint16_t>(bRegs),
        .reserved = 0u,
    };
  };

  auto submitAndFlush = [&](const WireBuilder& wb) {
    const auto blob = wb.finalize();
    const auto valid = validateCommandChunk(blob, {D9C_COMMAND_CHUNK_VERSION,
                                                   static_cast<std::uint32_t>(wb.records.size()),
                                                   static_cast<std::uint32_t>(wb.handles.size()),
                                                   {}});
    require(valid.valid(), "wire chunk must pass validateCommandChunk");
    const auto addr = reinterpret_cast<std::uintptr_t>(blob.data());
    D9CCommandChunk chunk{};
    chunk.version = D9C_COMMAND_CHUNK_VERSION;
    chunk.recordCount = static_cast<std::uint32_t>(wb.records.size());
    chunk.recordBytes = static_cast<std::uint32_t>(blob.size());
    chunk.records = {static_cast<std::uint32_t>(addr), static_cast<std::uint32_t>(addr >> 32u)};
    chunk.handleCount = static_cast<std::uint32_t>(wb.handles.size());
    require(dxmt9c_device_commit_chunk(dev, &chunk) == 0, "commit_chunk must succeed");
    require(drainDirectQueue(dev, "uma-const-ring-oracle"), "drainDirectQueue must succeed");
    dev->coreDev->upperDevice()->flush();
  };

  auto readPixel00 = [&]() -> std::array<std::uint8_t, 4> {
    dxmt9::core::ReadbackPixels px{};
    require(dev->coreDev->upperDevice()->readbackSurface({.source = rt->obj->handle()}, px),
            "readbackSurface must succeed");
    require(px.bytes.size() >= 4u, "readback bytes valid");
    std::array<std::uint8_t, 4> bgra{};
    std::memcpy(bgra.data(), px.bytes.data(), 4u);
    return bgra;
  };

  // --- Subtest A: 1-Hop UMA Direct Bind for VS bank 0 + PS bank 0 + PS bank 1 ---
  // c0=(0.2,0,0,1), c1=(0,0.4,0,0), c32=(0,0,0.6,0) => RGBA=(0.2, 0.4, 0.6, 1.0)
  // In D3DFMT_A8R8G8B8 (BGRA bytes): B=153, G=102, R=51, A=255.
  {
    const auto vsB0 = writeUmaBank(0u, 0u, {{0.0f, 0.0f, 0.0f, 0.0f}});
    const auto psB0 = writeUmaBank(1u, 0u, {{0.2f, 0.0f, 0.0f, 1.0f}, {0.0f, 0.4f, 0.0f, 0.0f}});
    const auto psB1 = writeUmaBank(1u, 1u, {{0.0f, 0.0f, 0.6f, 0.0f}});
    const std::array<D9CCommandChunkWireUmaConstBank, 3> umaSec = {vsB0, psB0, psB1};

    WireBuilder wb;
    const unsigned hRt = wb.addHandle(rtId);
    const unsigned hVb = wb.addHandle(vbId);
    const unsigned hVd = wb.addHandle(vdId);
    const unsigned hVs = wb.addHandle(vsId);
    const unsigned hPs = wb.addHandle(psId);

    const std::array<D9CCommandChunkWireRenderState, 2> rs = {{
        {7u /*ZENABLE*/, 0u},
        {22u /*CULLMODE*/, 1u /*NONE*/},
    }};
    const std::array<D9CCommandChunkWireShaderBinding, 2> sh = {{
        {0u, 1u, hVs, 0u},
        {1u, 1u, hPs, 0u},
    }};
    D9CCommandChunkWireDrawHeader dh{};
    dh.primitiveType = 4u;  // TRIANGLELIST
    dh.primitiveCount = 1u;
    std::vector<SectionSpec> secs;
    secs.push_back(
        makeArraySec<D9CCommandChunkWireRenderState>(D9C_COMMAND_CHUNK_SECTION_RENDER_STATE, rs));
    secs.push_back(
        makeSec(D9C_COMMAND_CHUNK_SECTION_STREAM,
                D9CCommandChunkWireStreamBinding{0u, 1u, hVb, 0u, sizeof(Vertex), 1u, 0u}));
    secs.push_back(
        makeArraySec<D9CCommandChunkWireShaderBinding>(D9C_COMMAND_CHUNK_SECTION_SHADER, sh));
    secs.push_back(makeSec(D9C_COMMAND_CHUNK_SECTION_VERTEX_INPUT,
                           D9CCommandChunkWireVertexInput{1u, 1u, 0u, hVd}));
    secs.push_back(makeSec(D9C_COMMAND_CHUNK_SECTION_RENDER_TARGET,
                           D9CCommandChunkWireRenderTargetBinding{0u, 1u, hRt, 0u}));
    secs.push_back(
        makeSec(D9C_COMMAND_CHUNK_SECTION_VIEWPORT, D9CViewport{0u, 0u, 16u, 16u, 0.0f, 1.0f}));
    secs.push_back(makeArraySec<D9CCommandChunkWireUmaConstBank>(
        D9C_COMMAND_CHUNK_SECTION_UMA_CONST_BANK, umaSec));
    wb.addRecord(D9C_COMMAND_RECORD_DRAW_PRIMITIVE, packDrawRecord(dh, std::move(secs)));
    submitAndFlush(wb);

    const auto bgra = readPixel00();
    require(std::abs(int(bgra[0]) - 153) <= 1 && std::abs(int(bgra[1]) - 102) <= 1 &&
                std::abs(int(bgra[2]) - 51) <= 1 && bgra[3] == 255,
            "Subtest A: 1-hop UMA direct bank GPU readback mismatch");
  }

  // --- Subtest B: Partial inline constant overwrite of c1 while c0 was UmaLive ---
  // c0 MUST stay (0.2, 0, 0, 1) via UmaLive->ShadowSync sync before c1 becomes (0, 0.8, 0, 0)!
  // c32 stays (0, 0, 0.6, 0) via UmaLive bank 1!
  // Expected BGRA: B=153, G=204, R=51, A=255.
  {
    WireBuilder wb;
    struct InlinePsC1 {
      D9CCommandChunkWireConstantRange range;
      float val[4];
    };
    const InlinePsC1 c1{{1u, 1u}, {0.0f, 0.8f, 0.0f, 0.0f}};
    std::vector<std::byte> c1Bytes(sizeof(c1));
    std::memcpy(c1Bytes.data(), &c1, sizeof(c1));
    wb.addRecord(D9C_COMMAND_RECORD_SET_PS_CONST_F, c1Bytes);

    D9CCommandChunkWireDrawHeader dh{};
    dh.primitiveType = 4u;
    dh.primitiveCount = 1u;
    wb.addRecord(D9C_COMMAND_RECORD_DRAW_PRIMITIVE, packDrawRecord(dh, {}));
    submitAndFlush(wb);

    const auto bgra = readPixel00();
    require(std::abs(int(bgra[0]) - 153) <= 1 && std::abs(int(bgra[1]) - 204) <= 1 &&
                std::abs(int(bgra[2]) - 51) <= 1 && bgra[3] == 255,
            "Subtest B: partial inline overwrite after UmaLive lost untouched c0 or bank 1");
  }

  // --- Subtest C: Static-Bank Promotion & gpuCompletedCursor Waterline Advance ---
  // Keep PS bank 1 (c32 = (0, 0, 0.6, 0)) static at its original cursor while
  // pumping > capacity/4 (2 MiB + 16 KiB) of PS bank 0 slices across CBs.
  // Verify gpuCompletedCursor advances past capacity/4 (zero deadlock!) AND
  // bank 1 still renders exact B=153 after being promoted to ShadowSync!
  {
    const std::uint64_t targetCursor = (alloc.capacity / 4u) + 16384u;
    int batchDraws = 0;
    while (alloc.writeCursor < targetCursor) {
      WireBuilder wb;
      for (int i = 0; i < 64 && alloc.writeCursor < targetCursor; ++i) {
        const auto psB0 =
            writeUmaBank(1u, 0u, {{0.4f, 0.0f, 0.0f, 1.0f}, {0.0f, 0.2f, 0.0f, 0.0f}});
        const std::array<D9CCommandChunkWireUmaConstBank, 1> umaSec = {psB0};
        D9CCommandChunkWireDrawHeader dh{};
        dh.primitiveType = 4u;
        dh.primitiveCount = 1u;
        wb.addRecord(D9C_COMMAND_RECORD_DRAW_PRIMITIVE,
                     packDrawRecord(dh, {makeArraySec<D9CCommandChunkWireUmaConstBank>(
                                            D9C_COMMAND_CHUNK_SECTION_UMA_CONST_BANK, umaSec)}));
        ++batchDraws;
      }
      submitAndFlush(wb);
    }
    require(batchDraws > 0, "Subtest C pumped draws");
    const std::uint64_t completedAfter =
        __atomic_load_n(&constHdr->gpuCompletedCursor, __ATOMIC_ACQUIRE);
    require(completedAfter >= alloc.capacity / 4u,
            "Subtest C: static bank promotion must advance gpuCompletedCursor past capacity/4");

    // Draw one more time (reading promoted ShadowSync bank 1 c32 + latest bank 0 c0/c1).
    // Expected RGBA=(0.4, 0.2, 0.6, 1.0) -> BGRA=(153, 51, 102, 255).
    {
      WireBuilder wb;
      D9CCommandChunkWireDrawHeader dh{};
      dh.primitiveType = 4u;
      dh.primitiveCount = 1u;
      wb.addRecord(D9C_COMMAND_RECORD_DRAW_PRIMITIVE, packDrawRecord(dh, {}));
      submitAndFlush(wb);
    }
    const auto bgra = readPixel00();
    require(std::abs(int(bgra[0]) - 153) <= 1 && std::abs(int(bgra[1]) - 51) <= 1 &&
                std::abs(int(bgra[2]) - 102) <= 1 && bgra[3] == 255,
            "Subtest C: promoted static bank 1 must preserve exact GPU color");
  }

  // --- Subtest D: Indexed-Float VS (`c1[a0.x]`) 1-Hop UMA Flat Slice (`kUmaFlatBank`) ---
  // Tests:
  //   D1: Indexed VS reads c1[a0.x] via kUmaFlatBank (a0.x=5 -> c6, then a0.x=39 -> c40).
  //   D2: Switch from UmaFlat VS -> Direct-Bank VS writing ONLY bank 0 (c0) while reading
  //       c0 + c40 (bank 4) — proves UmaFlat materialized into shadow before bank 0 took UmaLive.
  //   D3: Switch back to UmaFlat VS, then partial inline SET_VS_CONST_F modifying ONLY c0
  //       (a0.x=39 -> c40) — checks the inline overlay preserves the untouched c40.
  //   D4: Keep UmaFlat VS live while pumping PS bank 0 past capacity/4 -> verifies static
  //       UmaFlat promotion advances gpuCompletedCursor AND keeps c40 bit-exact!
  {
    // vs_3_0: dcl_position v0; dcl_position o0; dcl_color0 o1;
    //         mov o0, v0; mova a0.x, c0.x; mov o1, c1[a0.x]; end
    const std::uint32_t vsIdxWords[] = {
        0xFFFE0300u,
        inst(kOpDcl, 2u),
        0x80000000u,
        regDst(kRegInput, 0u),
        inst(kOpDcl, 2u),
        0x80000000u,
        regDst(kRegOut, 0u),
        inst(kOpDcl, 2u),
        0x8000000Au,
        regDst(kRegOut, 1u),
        inst(kOpMov, 2u),
        regDst(kRegOut, 0u),
        regSrc(kRegInput, 0u),
        inst(kOpMova, 2u),
        regDst(kRegAddr, 0u, 1u),
        regSrc(kRegConst, 0u, false, 0x00u),
        inst(kOpMov, 3u),
        regDst(kRegOut, 1u),
        regSrc(kRegConst, 1u, true),
        regSrc(kRegAddr, 0u, false, 0x00u),
        kOpEnd,
    };
    D9CShader* vsIdx = dxmt9c_device_create_vertex_shader(dev, vsIdxWords, nullptr);
    require(vsIdx != nullptr, "vsIdx created");

    // vs_3_0: dcl_position v0; dcl_position o0; dcl_color0 o1;
    //         mov o0, v0; add o1, c0, c40; end
    const std::uint32_t vsDirWords[] = {
        0xFFFE0300u,           inst(kOpDcl, 2u),       0x80000000u,
        regDst(kRegInput, 0u), inst(kOpDcl, 2u),       0x80000000u,
        regDst(kRegOut, 0u),   inst(kOpDcl, 2u),       0x8000000Au,
        regDst(kRegOut, 1u),   inst(kOpMov, 2u),       regDst(kRegOut, 0u),
        regSrc(kRegInput, 0u), inst(kOpAdd, 3u),       regDst(kRegOut, 1u),
        regSrc(kRegConst, 0u), regSrc(kRegConst, 40u), kOpEnd,
    };
    D9CShader* vsDir = dxmt9c_device_create_vertex_shader(dev, vsDirWords, nullptr);
    require(vsDir != nullptr, "vsDir created");

    // ps_3_0: dcl_color0 v0; mov oC0, v0; end
    const std::uint32_t psColWords[] = {
        0xFFFF0300u,      inst(kOpDcl, 2u),         0x8000000Au,           regDst(kRegInput, 0u),
        inst(kOpMov, 2u), regDst(kRegColorOut, 0u), regSrc(kRegInput, 0u), kOpEnd,
    };
    D9CShader* psCol = dxmt9c_device_create_pixel_shader(dev, psColWords, nullptr);
    require(psCol != nullptr, "psCol created");

    D9CWireObjectIdentity vsIdxId{}, vsDirId{}, psColId{};
    require(dxmt9c_shader_get_wire_identity(vsIdx, &vsIdxId) == 0, "vsIdx id");
    require(dxmt9c_shader_get_wire_identity(vsDir, &vsDirId) == 0, "vsDir id");
    require(dxmt9c_shader_get_wire_identity(psCol, &psColId) == 0, "psCol id");

    // D1a: Bind vsIdx + psCol; write flat VS slice with c0.x=5 -> c1[5]=c6=(0.8, 0.2, 0.4, 1.0).
    // Expected BGRA: B=102, G=51, R=204, A=255.
    std::vector<std::array<float, 4>> vsRegs(256u, {0.0f, 0.0f, 0.0f, 0.0f});
    vsRegs[0] = {5.0f, 0.0f, 0.0f, 0.0f};
    vsRegs[6] = {0.8f, 0.2f, 0.4f, 1.0f};
    vsRegs[40] = {0.0f, 0.6f, 0.8f, 1.0f};
    {
      const auto vsFlat = writeUmaBank(0u, kUmaFlatBank, vsRegs);
      const std::array<D9CCommandChunkWireUmaConstBank, 1> umaSec = {vsFlat};
      WireBuilder wb;
      const unsigned hVsIdx = wb.addHandle(vsIdxId);
      const unsigned hPsCol = wb.addHandle(psColId);
      const std::array<D9CCommandChunkWireShaderBinding, 2> sh = {{
          {0u, 1u, hVsIdx, 0u},
          {1u, 1u, hPsCol, 0u},
      }};
      D9CCommandChunkWireDrawHeader dh{};
      dh.primitiveType = 4u;
      dh.primitiveCount = 1u;
      wb.addRecord(D9C_COMMAND_RECORD_DRAW_PRIMITIVE,
                   packDrawRecord(dh, {makeArraySec<D9CCommandChunkWireShaderBinding>(
                                           D9C_COMMAND_CHUNK_SECTION_SHADER, sh),
                                       makeArraySec<D9CCommandChunkWireUmaConstBank>(
                                           D9C_COMMAND_CHUNK_SECTION_UMA_CONST_BANK, umaSec)}));
      submitAndFlush(wb);
      const auto bgra = readPixel00();
      require(std::abs(int(bgra[0]) - 102) <= 1 && std::abs(int(bgra[1]) - 51) <= 1 &&
                  std::abs(int(bgra[2]) - 204) <= 1 && bgra[3] == 255,
              "Subtest D1a: indexed VS kUmaFlatBank read c6 mismatch");
    }

    // D1b: Update flat VS slice with c0.x=39 -> c1[39]=c40=(0.0, 0.6, 0.8, 1.0).
    // Expected BGRA: B=204, G=153, R=0, A=255.
    vsRegs[0] = {39.0f, 0.0f, 0.0f, 0.0f};
    {
      const auto vsFlat = writeUmaBank(0u, kUmaFlatBank, vsRegs);
      const std::array<D9CCommandChunkWireUmaConstBank, 1> umaSec = {vsFlat};
      WireBuilder wb;
      D9CCommandChunkWireDrawHeader dh{};
      dh.primitiveType = 4u;
      dh.primitiveCount = 1u;
      wb.addRecord(D9C_COMMAND_RECORD_DRAW_PRIMITIVE,
                   packDrawRecord(dh, {makeArraySec<D9CCommandChunkWireUmaConstBank>(
                                          D9C_COMMAND_CHUNK_SECTION_UMA_CONST_BANK, umaSec)}));
      submitAndFlush(wb);
      const auto bgra = readPixel00();
      require(std::abs(int(bgra[0]) - 204) <= 1 && std::abs(int(bgra[1]) - 153) <= 1 &&
                  bgra[2] <= 1 && bgra[3] == 255,
              "Subtest D1b: indexed VS kUmaFlatBank read c40 mismatch");
    }

    // D2: Switch to direct-bank VS (`add o1, c0, c40`), sending ONLY bank 0 `c0=(0.4, 0, 0, 0)`!
    // Bank 4 (`c40=(0.0, 0.6, 0.8, 1.0)`) MUST be preserved via UmaFlat->ShadowSync materialization!
    // Expected RGBA=(0.4, 0.6, 0.8, 1.0) -> BGRA=(204, 153, 102, 255).
    {
      const auto vsB0 = writeUmaBank(0u, 0u, {{0.4f, 0.0f, 0.0f, 0.0f}});
      const std::array<D9CCommandChunkWireUmaConstBank, 1> umaSec = {vsB0};
      WireBuilder wb;
      const unsigned hVsDir = wb.addHandle(vsDirId);
      const D9CCommandChunkWireShaderBinding sh{0u, 1u, hVsDir, 0u};
      D9CCommandChunkWireDrawHeader dh{};
      dh.primitiveType = 4u;
      dh.primitiveCount = 1u;
      wb.addRecord(D9C_COMMAND_RECORD_DRAW_PRIMITIVE,
                   packDrawRecord(dh, {makeSec(D9C_COMMAND_CHUNK_SECTION_SHADER, sh),
                                       makeArraySec<D9CCommandChunkWireUmaConstBank>(
                                           D9C_COMMAND_CHUNK_SECTION_UMA_CONST_BANK, umaSec)}));
      submitAndFlush(wb);
      const auto bgra = readPixel00();
      require(std::abs(int(bgra[0]) - 204) <= 1 && std::abs(int(bgra[1]) - 153) <= 1 &&
                  std::abs(int(bgra[2]) - 102) <= 1 && bgra[3] == 255,
              "Subtest D2: UmaFlat -> direct-bank switch lost untouched bank 4 c40");
    }

    // D3: Switch back to indexed VS with kUmaFlatBank (`c0.x=5`, `c40=(0.2, 0.8, 0.4, 1.0)`),
    // then apply partial inline SET_VS_CONST_F modifying ONLY c0.x=39 (not c40!).
    // Expected RGBA = c40 = (0.2, 0.8, 0.4, 1.0) -> BGRA=(102, 204, 51, 255).
    vsRegs[0] = {5.0f, 0.0f, 0.0f, 0.0f};
    vsRegs[40] = {0.2f, 0.8f, 0.4f, 1.0f};
    {
      const auto vsFlat = writeUmaBank(0u, kUmaFlatBank, vsRegs);
      const std::array<D9CCommandChunkWireUmaConstBank, 1> umaSec = {vsFlat};
      WireBuilder wb;
      const unsigned hVsIdx = wb.addHandle(vsIdxId);
      const D9CCommandChunkWireShaderBinding sh{0u, 1u, hVsIdx, 0u};
      D9CCommandChunkWireDrawHeader dh{};
      dh.primitiveType = 4u;
      dh.primitiveCount = 1u;
      wb.addRecord(D9C_COMMAND_RECORD_DRAW_PRIMITIVE,
                   packDrawRecord(dh, {makeSec(D9C_COMMAND_CHUNK_SECTION_SHADER, sh),
                                       makeArraySec<D9CCommandChunkWireUmaConstBank>(
                                           D9C_COMMAND_CHUNK_SECTION_UMA_CONST_BANK, umaSec)}));
      struct InlineVsC0 {
        D9CCommandChunkWireConstantRange range;
        float val[4];
      };
      const InlineVsC0 c0{{0u, 1u}, {39.0f, 0.0f, 0.0f, 0.0f}};
      std::vector<std::byte> c0Bytes(sizeof(c0));
      std::memcpy(c0Bytes.data(), &c0, sizeof(c0));
      wb.addRecord(D9C_COMMAND_RECORD_SET_VS_CONST_F, c0Bytes);
      wb.addRecord(D9C_COMMAND_RECORD_DRAW_PRIMITIVE, packDrawRecord(dh, {}));
      submitAndFlush(wb);
      const auto bgra = readPixel00();
      require(std::abs(int(bgra[0]) - 102) <= 1 && std::abs(int(bgra[1]) - 204) <= 1 &&
                  std::abs(int(bgra[2]) - 51) <= 1 && bgra[3] == 255,
              "Subtest D3: partial inline SET_VS_CONST_F after UmaFlat lost untouched c40");
    }

    // D3b: Inherit a sparse c0 write, replace it with an indexed UmaFlat
    // alias, then sparsely override c0 in a DRAW section.
    // The final direct shader exposes c0.x in red and the untouched flat c40
    // in green/blue/alpha, so stale alias state changes the exact readback.
    // Expected RGBA=(0.2, 0.6, 0.8, 1.0) -> BGRA=(204, 153, 51, 255).
    vsRegs[0] = {39.0f, 0.0f, 0.0f, 0.0f};
    vsRegs[6] = {1.0f, 0.0f, 0.0f, 1.0f};
    vsRegs[40] = {0.0f, 0.6f, 0.8f, 1.0f};
    const auto beforeFlat = dxmt9::perf::readFlatConstStats();
    {
      WireBuilder wb;
      struct InlineVsC0 {
        D9CCommandChunkWireConstantRange range;
        float val[4];
      } inheritedC0{{0u, 1u}, {7.0f, 0.0f, 0.0f, 0.0f}};
      std::vector<std::byte> inheritedBytes(sizeof(inheritedC0));
      std::memcpy(inheritedBytes.data(), &inheritedC0, sizeof(inheritedC0));
      wb.addRecord(D9C_COMMAND_RECORD_SET_VS_CONST_F, inheritedBytes);

      const auto vsFlat = writeUmaBank(0u, kUmaFlatBank, vsRegs);
      const std::array<D9CCommandChunkWireUmaConstBank, 1> umaSec = {vsFlat};
      const unsigned hVsIdx = wb.addHandle(vsIdxId);
      const unsigned hPsCol = wb.addHandle(psColId);
      const std::array<D9CCommandChunkWireShaderBinding, 2> indexedShaders = {{
          {0u, 1u, hVsIdx, 0u},
          {1u, 1u, hPsCol, 0u},
      }};
      D9CCommandChunkWireDrawHeader dh{};
      dh.primitiveType = 4u;
      dh.primitiveCount = 1u;
      wb.addRecord(D9C_COMMAND_RECORD_DRAW_PRIMITIVE,
                   packDrawRecord(dh, {makeArraySec<D9CCommandChunkWireShaderBinding>(
                                           D9C_COMMAND_CHUNK_SECTION_SHADER, indexedShaders),
                                       makeArraySec<D9CCommandChunkWireUmaConstBank>(
                                           D9C_COMMAND_CHUNK_SECTION_UMA_CONST_BANK, umaSec)}));
      submitAndFlush(wb);
      const auto indexedBgra = readPixel00();
      require(std::abs(int(indexedBgra[0]) - 204) <= 1 &&
                  std::abs(int(indexedBgra[1]) - 153) <= 1 && indexedBgra[2] <= 1 &&
                  indexedBgra[3] == 255,
              "Subtest D3b: indexed UmaFlat alias must expose c40 before sparse override");
    }

    const auto afterFlat = dxmt9::perf::readFlatConstStats();
    require(afterFlat[0] > beforeFlat[0], "indexed full snapshot reached direct UMA binding");
    // Change just the relative address, repeat the patch, then restore the base.
    // The first write gathers once. The second reuses that slice across CBs.
    for (const float index : {5.0f, 5.0f, 39.0f}) {
      WireBuilder wb;
      const std::array<std::array<float, 4>, 1> delta = {{{index, 0.0f, 0.0f, 0.0f}}};
      D9CCommandChunkWireDrawHeader dh{};
      dh.primitiveType = 4u;
      dh.primitiveCount = 1u;
      wb.addRecord(
          D9C_COMMAND_RECORD_DRAW_PRIMITIVE,
          packDrawRecord(dh, {makeConstRangeSec(D9C_COMMAND_CHUNK_SECTION_VS_CONST_F, 0u, delta)}));
      submitAndFlush(wb);
      const auto pixel = readPixel00();
      require(
          pixel[3] == 255 && (index == 5.0f ? pixel[0] == 0 && pixel[1] == 0 && pixel[2] == 255
                                            : pixel[0] == 204 && pixel[1] == 153 && pixel[2] == 0),
          "IndexedConstTransport.IndexedReadsAgree on consecutive inline DRAW deltas");
    }
    const auto afterDelta = dxmt9::perf::readFlatConstStats();
    require(afterDelta[0] > afterFlat[0] && afterDelta[1] == afterFlat[1] &&
                afterDelta[2] == afterFlat[2] + 4096u && afterDelta[3] == afterFlat[3],
            "indexed patch gathers once, reuses its slice, then resumes direct binding");

    // Extend the overlay over c6. The relative read must still see the original
    // red c6 before a second address change selects the newly patched c20.
    {
      WireBuilder wb;
      D9CCommandChunkWireDrawHeader dh{};
      dh.primitiveType = 4u;
      dh.primitiveCount = 1u;
      const std::array<std::array<float, 4>, 1> address = {{{5.f, 0.f, 0.f, 0.f}}};
      const std::array<std::array<float, 4>, 1> blue = {{{0.f, 0.f, 1.f, 1.f}}};
      wb.addRecord(D9C_COMMAND_RECORD_DRAW_PRIMITIVE,
                   packDrawRecord(
                       dh, {makeConstRangeSec(D9C_COMMAND_CHUNK_SECTION_VS_CONST_F, 0u, address)}));
      wb.addRecord(
          D9C_COMMAND_RECORD_DRAW_PRIMITIVE,
          packDrawRecord(dh, {makeConstRangeSec(D9C_COMMAND_CHUNK_SECTION_VS_CONST_F, 20u, blue)}));
      submitAndFlush(wb);
      require(readPixel00() == std::array<std::uint8_t, 4>{0, 0, 255, 255},
              "indexed draw must preserve c6 inside a disjoint overlay gap");
      const auto afterGap = dxmt9::perf::readFlatConstStats();
      require(afterGap[1] == afterDelta[1] + 19ull * 16u,
              "only the gap between c0 and c20 is copied into the shadow");
      WireBuilder next;
      const std::array<std::array<float, 4>, 1> selectBlue = {{{19.f, 0.f, 0.f, 0.f}}};
      next.addRecord(D9C_COMMAND_RECORD_DRAW_PRIMITIVE,
                     packDrawRecord(dh, {makeConstRangeSec(D9C_COMMAND_CHUNK_SECTION_VS_CONST_F, 0u,
                                                           selectBlue)}));
      submitAndFlush(next);
      require(readPixel00() == std::array<std::uint8_t, 4>{255, 0, 0, 255},
              "indexed draw must see c20 in the persistent overlay");
    }

    {
      WireBuilder wb;
      const std::array<D9CCommandChunkWireShaderBinding, 1> directShader = {{
          {0u, 1u, wb.addHandle(vsDirId), 0u},
      }};
      const std::array<std::array<float, 4>, 1> sparseOverride = {{{0.2f, 0.0f, 0.0f, 0.0f}}};
      D9CCommandChunkWireDrawHeader dh{};
      dh.primitiveType = 4u;
      dh.primitiveCount = 1u;
      wb.addRecord(D9C_COMMAND_RECORD_DRAW_PRIMITIVE,
                   packDrawRecord(dh, {makeArraySec<D9CCommandChunkWireShaderBinding>(
                                           D9C_COMMAND_CHUNK_SECTION_SHADER, directShader),
                                       makeConstRangeSec(D9C_COMMAND_CHUNK_SECTION_VS_CONST_F, 0u,
                                                         sparseOverride)}));
      submitAndFlush(wb);
      const auto bgra = readPixel00();
      require(std::abs(int(bgra[0]) - 204) <= 1 && std::abs(int(bgra[1]) - 153) <= 1 &&
                  std::abs(int(bgra[2]) - 51) <= 1 && bgra[3] == 255,
              "Subtest D3b: sparse DRAW override after indexed UmaFlat lost c0 or preserved c40");
    }

    // D4: Pin a static UmaFlat VS slice, override the address to select c40,
    // then push PS bank 0 past capacity/4 to force promotion of the merged file.
    vsRegs[0] = {5.0f, 0.0f, 0.0f, 0.0f};
    vsRegs[40] = {0.6f, 0.4f, 0.2f, 1.0f};
    {
      const auto vsFlat = writeUmaBank(0u, kUmaFlatBank, vsRegs);
      const std::uint64_t flatStartCursor = vsFlat.ringCursor;
      const std::array<D9CCommandChunkWireUmaConstBank, 1> umaSec = {vsFlat};
      {
        WireBuilder wb;
        const unsigned hVsIdx = wb.addHandle(vsIdxId);
        const D9CCommandChunkWireShaderBinding sh{0u, 1u, hVsIdx, 0u};
        D9CCommandChunkWireDrawHeader dh{};
        dh.primitiveType = 4u;
        dh.primitiveCount = 1u;
        wb.addRecord(D9C_COMMAND_RECORD_DRAW_PRIMITIVE,
                     packDrawRecord(dh, {makeSec(D9C_COMMAND_CHUNK_SECTION_SHADER, sh),
                                         makeArraySec<D9CCommandChunkWireUmaConstBank>(
                                             D9C_COMMAND_CHUNK_SECTION_UMA_CONST_BANK, umaSec)}));
        const std::array<std::array<float, 4>, 1> selectHigh = {{{39.f, 0.f, 0.f, 0.f}}};
        wb.addRecord(D9C_COMMAND_RECORD_DRAW_PRIMITIVE,
                     packDrawRecord(dh, {makeConstRangeSec(D9C_COMMAND_CHUNK_SECTION_VS_CONST_F, 0u,
                                                           selectHigh)}));
        submitAndFlush(wb);
      }
      const std::uint64_t targetCursor = flatStartCursor + (alloc.capacity / 4u) + 16384u;
      while (alloc.writeCursor < targetCursor) {
        WireBuilder wb;
        for (int i = 0; i < 64 && alloc.writeCursor < targetCursor; ++i) {
          const auto psB0 = writeUmaBank(1u, 0u, {{0.1f, 0.2f, 0.3f, 1.0f}});
          const std::array<D9CCommandChunkWireUmaConstBank, 1> psSec = {psB0};
          D9CCommandChunkWireDrawHeader dh{};
          dh.primitiveType = 4u;
          dh.primitiveCount = 1u;
          wb.addRecord(D9C_COMMAND_RECORD_DRAW_PRIMITIVE,
                       packDrawRecord(dh, {makeArraySec<D9CCommandChunkWireUmaConstBank>(
                                              D9C_COMMAND_CHUNK_SECTION_UMA_CONST_BANK, psSec)}));
        }
        submitAndFlush(wb);
      }
      const std::uint64_t completedAfter =
          __atomic_load_n(&constHdr->gpuCompletedCursor, __ATOMIC_ACQUIRE);
      require(completedAfter >= flatStartCursor + (alloc.capacity / 4u),
              "Subtest D4: static UmaFlat promotion must advance gpuCompletedCursor");
      std::memset(constData + (flatStartCursor & (alloc.capacity - 1u)), 0, 4096u);
      {
        WireBuilder wb;
        D9CCommandChunkWireDrawHeader dh{};
        dh.primitiveType = 4u;
        dh.primitiveCount = 1u;
        wb.addRecord(D9C_COMMAND_RECORD_DRAW_PRIMITIVE, packDrawRecord(dh, {}));
        submitAndFlush(wb);
      }
      const auto bgra = readPixel00();
      require(std::abs(int(bgra[0]) - 51) <= 1 && std::abs(int(bgra[1]) - 102) <= 1 &&
                  std::abs(int(bgra[2]) - 153) <= 1 && bgra[3] == 255,
              "Subtest D4: promoted static UmaFlat VS must preserve exact GPU color");
    }

    dxmt9c_shader_release(psCol);
    dxmt9c_shader_release(vsDir);
    dxmt9c_shader_release(vsIdx);
  }

  dxmt9c_shader_release(ps);
  dxmt9c_shader_release(vs);
  dxmt9c_vdecl_release(vdecl);
  dxmt9c_buffer_release(vb);
  dxmt9c_surface_release(rt);
  dxmt9c_device_release(dev);
  dxmt9c_factory_release(fac);
}

}  // namespace

int main() {
  setenv("DXMT9_PERF_COUNTERS", "1", 1);
  @autoreleasepool {
    testAnalyzeD3dbcConstMeta();
    testConstShadowPartialRangeDifferentialProperty();
    testEventStallTrackerHysteresis();
    testUmaConstRingAllocatorAndPromotion();
    testLiveMetal4UmaConstRingGpuOracle();
  }
  std::printf("pe_const_cut_and_uma_ring_prop_spec: ALL PASS\n");
  return 0;
}
