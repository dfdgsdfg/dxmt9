// SPDX-License-Identifier: LGPL-2.1-or-later
#include "direct_encoder_abi.h"
#include "direct_wire_reference.hpp"
#include "provider/wire/device_c_chunk_validate.hpp"

#include <cstdlib>
#include <new>

namespace {
thread_local bool measuring = false;
thread_local uint64_t allocations = 0;
}  // namespace
void* operator new(size_t n) {
  if (measuring) ++allocations;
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
  if (measuring) ++allocations;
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
using namespace dxmt9;
using namespace dxmt9::direct_wire;
using namespace dxmt9::direct_wire::test;
template <class T>
std::vector<std::byte> bytes(T value) {
  std::vector<std::byte> out(sizeof(T));
  std::memcpy(out.data(), &value, sizeof(T));
  return out;
}
struct Section {
  unsigned kind, width, count;
  std::vector<std::byte> data;
};
template <class T>
Section section(unsigned kind, T value) {
  return {kind, sizeof(T), 1, bytes(value)};
}
std::vector<std::byte> draw(std::vector<Section> sections, Dxmt9EncoderCommand c) {
  std::sort(sections.begin(), sections.end(), [](auto& a, auto& b) { return a.kind < b.kind; });
  D9CCommandChunkWireDrawHeader h{};
  h.primitiveType = c.flags & 1 ? 6 : 4;
  h.primitiveCount = 1;
  h.numVertices = 3;
  h.stride = 12;
  h.indexFormat = 101;
  h.flags = 0;
  h.sectionCount = sections.size();
  h.sectionTableOffset = sizeof(h);
  h.sectionPayloadOffset = sizeof(h) + sections.size() * sizeof(D9CCommandChunkWireSectionDesc);
  auto out = bytes(h);
  out.resize(h.sectionPayloadOffset);
  for (unsigned i = 0; i < sections.size(); ++i) {
    auto& s = sections[i];
    while (out.size() % 4)
      out.push_back(std::byte{});
    D9CCommandChunkWireSectionDesc d{static_cast<uint16_t>(s.kind), static_cast<uint16_t>(s.width),
                                     s.count, static_cast<unsigned>(out.size()),
                                     static_cast<unsigned>(s.data.size())};
    std::memcpy(out.data() + h.sectionTableOffset + i * sizeof(d), &d, sizeof(d));
    out.insert(out.end(), s.data.begin(), s.data.end());
  }
  return out;
}
struct Builder {
  DirectWireSlabPool pool{1};
  ValidatedWireChunk chunk;
  std::vector<D9CCommandChunkWireRecordHeader> records;
  std::vector<std::byte> arena;
  Builder() {
    for (unsigned i = 0; i < 12; ++i) {
      DirectWireHandleRef ref;
      ref.handle = core::Handle{2 + i};
      chunk.handles.push_back(std::move(ref));
    }
  }
  ~Builder() {
    if (!chunk.slab.empty()) {
      chunk.slab.finishDecode();
      pool.release(std::move(chunk.slab));
    }
  }
  bool add(Dxmt9EncoderCommand c) {
    std::vector<std::byte> p;
    unsigned op = c.opcode;
    if ((op >= 1 && op <= 4) || op == 28) {
      std::vector<Section> s;
      if (op == 28) switch (c.selector % 4) {
          case 0:
            s.push_back(section(7, D9CCommandChunkWireRenderTargetBinding{0, 1, c.value % 6, 0}));
            s.push_back(section(8, D9CCommandChunkWireDepthStencilBinding{1, 6 + c.value % 6}));
            break;
          case 1:
            s.push_back(section(2, D9CCommandChunkWireTextureBinding{0, 1, c.value % 12, 0}));
            break;
          case 2:
            s.push_back(
                section(4, D9CCommandChunkWireShaderBinding{c.flags % 2, 1, c.value % 12, 0}));
            break;
          case 3:
            s.push_back(section(1, D9CCommandChunkWireRenderState{174, c.value % 2}));
            s.push_back(section(9, D9CViewport{0, 0, 64, 64, 0, 1}));
            s.push_back(section(10, D9CRect{0, 0, 32, 32}));
            break;
        }
      if (op == 3 || op == 4)
        s.push_back({25, 1, 36, std::vector<std::byte>(36, std::byte(c.value))});
      if (op == 4) s.push_back({24, 1, 6, std::vector<std::byte>(6, std::byte(c.value))});
      p = draw(std::move(s), c);
    } else if (op >= 14 && op <= 19) {
      const unsigned width = (op - 14) % 3 == 2 ? 4 : 16;
      p = bytes(D9CCommandChunkWireConstantRange{c.selector % 16, 1});
      p.resize(8 + width);
      for (unsigned i = 8; i < p.size(); i += 4)
        std::memcpy(p.data() + i, &c.value, 4);
    } else
      switch (op) {
        case 20: {
          unsigned aspects = c.flags & 7;
          if (!aspects) return false;
          bool partial = c.flags & 8;
          p = bytes(D9CCommandChunkWireClear{aspects, c.value, 0.25f, c.value, partial ? 1u : 0u,
                                             partial ? 24u : 0u});
          if (partial) {
            auto r = bytes(D9CRect{0, 0, 32, 32});
            p.insert(p.end(), r.begin(), r.end());
          }
          break;
        }
        case 21:
          p = bytes(D9CCommandChunkWirePresent{});
          chunk.hasPresent = true;
          break;
        case 22:
          p = bytes(D9CCommandChunkWireStretchRect{});
          break;
        case 23:
          p = bytes(D9CCommandChunkWireColorFill{});
          break;
        case 24:
          p = bytes(D9CCommandChunkWireUpdateTexture{});
          break;
        case 25:
          p = bytes(D9CCommandChunkWireUpdateSurface{});
          break;
        case 26:
          p = bytes(D9CCommandChunkWireQueryIssue{});
          break;
        case 27:
          p = bytes(D9CCommandChunkWireReadback{});
          break;
        case 29:
          p = bytes(D9CCommandChunkWireReszDepthResolve{});
          break;
        case 30:
          p = bytes(D9CCommandChunkWireGenerateMipmaps{});
          break;
        default:
          return false;
      }
    while (arena.size() % 8)
      arena.push_back(std::byte{});
    records.push_back(
        {op, 0, static_cast<unsigned>(arena.size()), static_cast<unsigned>(p.size()), 0, 0, 0, 0});
    arena.insert(arena.end(), p.begin(), p.end());
    return true;
  }
  void seal(unsigned seq) {
    D9CCommandChunkWireHeader h{2,
                                48,
                                32,
                                16,
                                48,
                                static_cast<unsigned>(records.size()),
                                0,
                                0,
                                static_cast<unsigned>(48 + records.size() * 32),
                                static_cast<unsigned>(arena.size()),
                                0,
                                0};
    auto slab = pool.tryAcquire(h.payloadArenaOffset + arena.size());
    if (!slab) throw std::bad_alloc{};
    chunk.slab = std::move(*slab);
    std::memcpy(chunk.slab.data(), &h, sizeof(h));
    if (!records.empty()) std::memcpy(chunk.slab.data() + 48, records.data(), records.size() * 32);
    if (!arena.empty())
      std::memcpy(chunk.slab.data() + h.payloadArenaOffset, arena.data(), arena.size());
    chunk.chunkSeqId = seq;
    chunk.presentOrdinal = seq;
    chunk.recordCount = records.size();
    chunk.handleCount = chunk.handles.size();
  }
};
// Separate symbolic owner list, not the production hazard or pass predicates.
// State survives chunks, while physical passes and policy windows do not.
struct RawModel {
  unsigned rt = 2, ds = 8, texture = 0;
  unsigned run(std::span<const Dxmt9EncoderCommand> commands, Dxmt9EncoderChunk cfg) {
    bool open = false, pending = false;
    unsigned writerRt = 0, writerDs = 0, hazards = 0, window = 0, commits = 0;
    auto boundary = [&](bool more) {
      open = false;
      if (more && ((cfg.policy == 1 && commits < cfg.cap) ||
                   (cfg.policy == 2 && cfg.cap && window >= cfg.cap))) {
        ++commits;
        window = 0;
      }
    };
    for (unsigned i = 0; i < commands.size(); ++i) {
      auto c = commands[i];
      unsigned op = c.opcode;
      if (op == 28) {
        if (c.selector % 4 == 0) {
          rt = 2 + c.value % 6;
          ds = 8 + c.value % 6;
        }
        if (c.selector % 4 == 1) texture = 2 + c.value % 12;
      } else if (op >= 1 && op <= 4) {
        bool hazard =
            open && texture && (texture / 2 == writerRt / 2 || texture / 2 == writerDs / 2);
        if (hazard || (open && (writerRt != rt || writerDs != ds))) {
          hazards += hazard;
          boundary(true);
        }
        open = true;
        pending = false;
        writerRt = rt;
        writerDs = ds;
        ++window;
        if (i + 1 < commands.size() && cfg.policy == 2 && cfg.cap && window >= cfg.cap) {
          open = false;
          window = 0;
          ++commits;
        }
      } else if (op == 20) {
        if (open) boundary(i + 1 < commands.size());
        pending = !(c.flags & 8) && !cfg.clipped;
      } else if (op < 14 || op > 19) {
        bool hadWork = open || pending;
        open = pending = false;
        if (hadWork || (cfg.policy == 2 && cfg.cap && window >= cfg.cap))
          boundary(i + 1 < commands.size());
      }
    }
    return hazards;
  }
};
void resetRecorder(FakeMetalBackendOps& fake) {
  fake.semantic = SemanticRecorder{};
  fake.events.clear();
  fake.drawDirty.clear();
  fake.drawRanges.clear();
  fake.steps = 0;
  fake.passOpen = false;
  fake.tails = fake.prefixes = fake.fusedOpens = 0;
  fake.bindingsMatch = true;
}
Dxmt9EncoderResult run(const Dxmt9EncoderCommand* commands, size_t n,
                       const Dxmt9EncoderChunk* chunks, size_t count) {
  Dxmt9EncoderResult out{};
  auto fail = [&](unsigned code, unsigned index) {
    out.error = code;
    out.failed_chunk = index;
  };
  if ((!commands && n) || (!chunks && count) || count > 256) {
    fail(1, 0);
    return out;
  }
  // Positive control for both direct and container C++ allocations.
  allocations = 0;
  measuring = true;
  void* (*volatile allocate)(size_t) = &::operator new;
  void* p = allocate(17);
  measuring = false;
  ::operator delete(p);
  if (allocations != 1) {
    fail(6, 0);
    return out;
  }
  DirectMetalEncoder encoder;
  encoder.state().bindToCurrentThread();
  DirectMetalEncoder warm;
  warm.state().bindToCurrentThread();
  SerialReferenceOracle reference;
  SemanticRecorder prior;
  RawModel raw;
  raw.rt = raw.ds = 0;
  for (unsigned index = 0; index < count; ++index) {
    auto cfg = chunks[index];
    if (cfg.first > n || cfg.count > n - cfg.first || cfg.count > 1024 || cfg.policy > 2) {
      fail(1, index);
      return out;
    }
    Builder b;
    for (unsigned i = 0; i < cfg.count; ++i)
      if (!b.add(commands[cfg.first + i])) {
        fail(1, index);
        return out;
      }
    b.seal(index + 1);
    reference.semantic.observations.clear();
    reference.clipped = cfg.clipped != 0;
    reference.run(b.chunk);
    const auto program = cfg.count
                             ? std::span<const Dxmt9EncoderCommand>(commands + cfg.first, cfg.count)
                             : std::span<const Dxmt9EncoderCommand>{};
    unsigned expectedRaw = raw.run(program, cfg);
    FakeMetalBackendOps fake;
    fake.clipped = cfg.clipped != 0;
    // Warm the identical concrete path on an independent persistent encoder,
    // then reset only test recording capacity; measured state is untouched.
    warm.encodeWireChunk(b.chunk, fake, {static_cast<MidChunkCommitPolicy>(cfg.policy), cfg.cap});
    resetRecorder(fake);
    fake.clipped = cfg.clipped != 0;
    fake.semantic.memory = prior.memory;
    fake.failAt = cfg.fault_step == UINT32_MAX ? SIZE_MAX : cfg.fault_step;
    allocations = 0;
    measuring = true;
    DirectEncodeChunkResult r;
    try {
      r = encoder.encodeWireChunk(b.chunk, fake,
                                  {static_cast<MidChunkCommitPolicy>(cfg.policy), cfg.cap});
    } catch (...) {
      measuring = false;
      throw;
    }
    measuring = false;
    if (!r.terminalFailure) out.warm_heap_allocs += allocations;
    ++out.chunks;
    out.records += cfg.count;
    out.draws += r.encodedDraws;
    out.opened_passes += r.openedPasses;
    out.fused_clears += r.pendingClearsFused;
    out.flushed_clears += r.pendingClearsFlushed;
    out.raw_splits += r.rawHazardSplits;
    out.committed_sub_cbs += r.committedSubCbs;
    out.backend_steps = fake.steps;
    if (allocations && !r.terminalFailure)
      fail(6, index);
    else if (!fake.bindingsMatch || fake.passOpen)
      fail(4, index);
    else if (r.terminalFailure) {
      ++out.fault_checks;
      if (r.succeeded || fake.tails || r.prefixDrained != (r.committedSubCbs > 0) ||
          fake.prefixes != r.committedSubCbs || fake.steps != size_t(cfg.fault_step) + 1)
        fail(7, index);
    } else if (!r.succeeded || fake.tails != 1 || r.prefixDrained ||
               r.committedSubCbs != fake.prefixes + 1)
      fail(7, index);
    if (!out.error) {
      const auto& a = fake.semantic.observations;
      const auto& e = reference.semantic.observations;
      if ((!r.terminalFailure && a.size() != e.size()) || a.size() > e.size())
        fail(2, index);
      else
        for (unsigned j = 0; j < a.size(); ++j)
          if (a[j] != e[j]) {
            fail(2, index);
            out.failed_observation = j;
            break;
          }
      if (!out.error && !r.terminalFailure && fake.semantic.memory != reference.semantic.memory)
        fail(3, index);
      if (!out.error && !r.terminalFailure && r.rawHazardSplits != expectedRaw) fail(5, index);
      // Linear architectural envelopes, independent of wall-clock timing.
      if (!out.error && (r.openedPasses > 2 * cfg.count || r.committedSubCbs > cfg.count + 1 ||
                         r.encodedDraws > cfg.count || r.pendingClearsFused > cfg.count))
        fail(8, index);
    }
    prior.memory = fake.semantic.memory;
    if (out.error || r.terminalFailure) return out;
  }
  return out;
}
// Use exactly the bytes consumed by dxmt9-bench. The structured driver above
// uses an out-of-band handle table and cannot supply a frozen V2 workload.
Dxmt9EncoderResult wireCost(const uint8_t* data, size_t size, uint32_t policy) {
  using namespace dxmt9::d3d9;
  Dxmt9EncoderResult out{};
  out.error = 1;
  if (!data || size < sizeof(D9CCommandChunkWireHeader) || size > 65536 || policy > 1) return out;
  const auto* bytes = reinterpret_cast<const std::byte*>(data);
  const auto h = wireLoad<D9CCommandChunkWireHeader>(bytes);
  if (h.recordCount < 5 || h.recordCount > 65 || h.handleCount > 33) return out;
  ImportedChunkView view{};
  const CommandChunkEnvelope envelope{.recordCount = h.recordCount, .handleCount = h.handleCount};
  if (!validateCommandChunk({bytes, size}, envelope, &view).valid()) return out;
  unsigned draws = 0;
  bool pendingClear = false;
  for (size_t i = 0; i < view.records.size(); ++i) {
    const auto record = view.record(i);
    if (i && record.header.type == 20) {
      if (pendingClear || !record.handles.empty()) return out;
      pendingClear = true;
      continue;
    }
    if (record.header.type != (i ? 1u : 28u) || record.sections.size() != 1 ||
        record.sections.front().kind != (i ? 2u : 7u) || record.handles.size() != 1)
      return out;
    const auto owner = record.handles.front().objectId;
    if (i ? (owner != 3 && owner != 5) : owner != 2) return out;
    const auto binding = record.section(0).payload;
    if (binding.size() != 16 || wireLoad<uint32_t>(binding.data()) != 0 ||
        wireLoad<uint32_t>(binding.data() + 4) != 1)
      return out;
    pendingClear = false;
    if (i) ++draws;
  }
  if (pendingClear || draws < 4 || draws > 32 || h.handleCount != draws + 1) return out;
  Builder b;
  b.chunk.handles.clear();
  for (const auto& handle : view.handles) {
    if (handle.objectId > 127) return out;
    DirectWireHandleRef ref;
    ref.handle = core::Handle{static_cast<uint32_t>(handle.objectId)};
    b.chunk.handles.push_back(std::move(ref));
  }
  auto slab = b.pool.tryAcquire(size);
  if (!slab) return out;
  b.chunk.slab = std::move(*slab);
  std::memcpy(b.chunk.slab.data(), bytes, size);
  b.chunk.recordCount = h.recordCount;
  b.chunk.handleCount = h.handleCount;
  b.chunk.chunkSeqId = 1;
  SerialReferenceOracle reference;
  reference.run(b.chunk);
  const DirectEncodeChunkOptions options{static_cast<MidChunkCommitPolicy>(policy), 256};
  FakeMetalBackendOps fake;
  DirectMetalEncoder warm;
  warm.state().bindToCurrentThread();
  if (!warm.encodeWireChunk(b.chunk, fake, options).succeeded) {
    out.error = 7;
    return out;
  }
  resetRecorder(fake);
  DirectMetalEncoder encoder;
  encoder.state().bindToCurrentThread();
  allocations = 0;
  measuring = true;
  const auto r = encoder.encodeWireChunk(b.chunk, fake, options);
  measuring = false;
  out.chunks = 1;
  out.records = h.recordCount;
  out.draws = r.encodedDraws;
  out.opened_passes = r.openedPasses;
  out.fused_clears = r.pendingClearsFused;
  out.flushed_clears = r.pendingClearsFlushed;
  out.raw_splits = r.rawHazardSplits;
  out.committed_sub_cbs = r.committedSubCbs;
  out.warm_heap_allocs = allocations;
  out.error = 0;
  if (!r.succeeded || r.terminalFailure || fake.passOpen || fake.tails != 1 ||
      r.encodedDraws != draws || r.committedSubCbs != fake.prefixes + 1)
    out.error = 7;
  else if (!fake.bindingsMatch)
    out.error = 4;
  else if (fake.semantic.observations != reference.semantic.observations)
    out.error = 2;
  else if (fake.semantic.memory != reference.semantic.memory)
    out.error = 3;
  else if (allocations)
    out.error = 6;
  else if (r.openedPasses > 2 * h.recordCount || r.committedSubCbs > h.recordCount + 1)
    out.error = 8;
  return out;
}
}  // namespace

extern "C" Dxmt9EncoderResult dxmt9_ephyra_wire_cost(const uint8_t* bytes, size_t size,
                                                     uint32_t policy) {
  try {
    return wireCost(bytes, size, policy);
  } catch (...) {
    measuring = false;
    Dxmt9EncoderResult out{};
    out.error = 9;
    return out;
  }
}

extern "C" Dxmt9EncoderResult dxmt9_ephyra_direct_encoder(const Dxmt9EncoderCommand* commands,
                                                          size_t n, const Dxmt9EncoderChunk* chunks,
                                                          size_t count) {
  try {
    return run(commands, n, chunks, count);
  } catch (...) {
    measuring = false;
    Dxmt9EncoderResult r{};
    r.error = 9;
    return r;
  }
}
