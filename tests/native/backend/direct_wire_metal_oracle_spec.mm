#include "device_c_direct_queue.hpp"
// Same canonical V2 records, independent production devices, exact active-row
// bytes. Hashes are provenance only; equality never relies on a digest.
#import <Metal/Metal.h>

#include "device_c_common.hpp"
#include "device_c_chunk_validate.hpp"
#include "device_c_direct_wire_ingress.hpp"
#include "dxmt9/dxmt9_device.hpp"
#include "dxmt9/dxmt9_command_queue.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace dxmt9;
constexpr unsigned kSize = 16;
constexpr unsigned kNull = D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX;
void check(bool value, const char* message) {
  if (!value) throw std::runtime_error(message);
}
D9CWireHandle address(const void* p) {
  const auto value = reinterpret_cast<std::uintptr_t>(p);
  return {static_cast<unsigned>(value), static_cast<unsigned>(value >> 32)};
}
template <typename T>
void append(std::vector<std::byte>& bytes, const T& value) {
  const auto old = bytes.size();
  bytes.resize(old + sizeof(value));
  std::memcpy(bytes.data() + old, &value, sizeof(value));
}
struct Section {
  unsigned short kind;
  unsigned short elementSize;
  unsigned count;
  std::vector<std::byte> bytes;
};
template <typename T>
Section section(unsigned short kind, const T& value) {
  Section result{kind, sizeof(T), 1, {}};
  append(result.bytes, value);
  return result;
}
template <typename T, std::size_t N>
Section arraySection(unsigned short kind, const std::array<T, N>& value) {
  Section result{kind, sizeof(T), N, {}};
  append(result.bytes, value);
  return result;
}
std::vector<std::byte> state(D9CCommandChunkWireDrawHeader header,
                            std::vector<Section> sections) {
  std::sort(sections.begin(), sections.end(),
      [](const Section& a, const Section& b) { return a.kind < b.kind; });
  header.sectionCount = sections.size();
  header.sectionTableOffset = sizeof(header);
  header.sectionPayloadOffset = sizeof(header) +
      sections.size() * sizeof(D9CCommandChunkWireSectionDesc);
  std::vector<std::byte> result(header.sectionPayloadOffset);
  std::memcpy(result.data(), &header, sizeof(header));
  for (std::size_t i = 0; i < sections.size(); ++i) {
    const auto& s = sections[i];
    result.resize((result.size() + 3) & ~std::size_t{3});
    const D9CCommandChunkWireSectionDesc desc{s.kind, s.elementSize, s.count,
        static_cast<unsigned>(result.size()), static_cast<unsigned>(s.bytes.size())};
    std::memcpy(result.data() + sizeof(header) + i * sizeof(desc), &desc, sizeof(desc));
    result.insert(result.end(), s.bytes.begin(), s.bytes.end());
  }
  return result;
}
struct Wire {
  std::vector<D9CCommandChunkWireRecordHeader> records;
  std::vector<D9CCommandChunkWireHandleEntry> handles;
  std::vector<std::byte> payload;
  unsigned handle(const D9CWireObjectIdentity& id) {
    handles.push_back({id.kind, id.generation, id.objectId});
    return handles.size() - 1;
  }
  void record(unsigned type, const std::vector<std::byte>& bytes) {
    payload.resize((payload.size() + 3) & ~std::size_t{3});
    const unsigned first = records.empty() ? 0 :
        records.back().firstHandle + records.back().handleCount;
    records.push_back({type, 0, static_cast<unsigned>(payload.size()),
        static_cast<unsigned>(bytes.size()), first,
        static_cast<unsigned>(handles.size()) - first, 0, 0});
    payload.insert(payload.end(), bytes.begin(), bytes.end());
  }
  template <typename T> void record(unsigned type, const T& value) {
    std::vector<std::byte> bytes;
    append(bytes, value);
    record(type, bytes);
  }
  D9CCommandChunkWireHeader header() const {
    return {2, 48, 32, 16, 48, static_cast<unsigned>(records.size()),
        static_cast<unsigned>(48 + records.size() * sizeof(records[0])),
        static_cast<unsigned>(handles.size()),
        static_cast<unsigned>(48 + records.size() * sizeof(records[0]) +
            handles.size() * sizeof(handles[0])),
        static_cast<unsigned>(payload.size()), 0, 0};
  }
  std::vector<std::byte> blob() const {
    const auto h = header();
    std::vector<std::byte> bytes;
    append(bytes, h);
    for (const auto& r : records) append(bytes, r);
    for (const auto& entry : handles) append(bytes, entry);
    bytes.insert(bytes.end(), payload.begin(), payload.end());
    return bytes;
  }
};
struct Vertex { float x, y, z, rhw; unsigned color; };
struct Fixture {
  D9CFactory* factory = nullptr;
  D9CDevice* device = nullptr;
  D9CSurface* target = nullptr;
  D9CSurface* depth = nullptr;
  D9CBuffer* vb = nullptr;
  D9CBuffer* ib16 = nullptr;
  D9CBuffer* ib32 = nullptr;
  D9CQuery* event = nullptr;
  D9CQuery* occlusion = nullptr;
  explicit Fixture(bool direct) {
    setenv("DXMT9_EXECUTION_LANE", direct ? "direct-wire" : "serial", 1);
    factory = dxmt9c_factory_create();
    check(factory, "factory");
    const D9CPresentParams params{
        .backBufferWidth = kSize, .backBufferHeight = kSize,
        .backBufferFormat = 21, .backBufferCount = 1, .swapEffect = 1,
        .windowed = 1, .presentationInterval = 0x80000000u};
    device = dxmt9c_factory_create_device(factory, 0, &params, 0, nullptr);
    check(device && device->directWireEnabled == direct, "device lane selected explicitly");
    check(!direct || !device->replayOffload, "direct has no Replay worker");
    check(upper()->executionLane() == (direct ?
        direct_wire::ExecutionLane::DirectWireEncode :
        direct_wire::ExecutionLane::SerialFinalSlotThread), "upper lane proof");
    D9CCommandChunkNegotiation negotiation{};
    negotiation.peSupportedVersions = D9C_COMMAND_CHUNK_CAP_CURRENT;
    negotiation.pePreferredVersion = 2;
    negotiation.peSupportedTransports = 3;
    negotiation.pePreferredTransport = D9C_COMMAND_CHUNK_TRANSPORT_SEGMENTED_V1;
    check(dxmt9c_device_negotiate_command_chunk(device, &negotiation) == 0,
        "negotiate segmented transport");
    target = dxmt9c_device_get_render_target(device, 0);
    depth = dxmt9c_device_create_depth_stencil(device, kSize, kSize, 75, 0, 0, 0, nullptr);
    vb = dxmt9c_device_create_vertex_buffer(device, 4 * sizeof(Vertex), 0, 0x44, 0);
    ib16 = dxmt9c_device_create_index_buffer(device, 12, 0, 101, 0);
    ib32 = dxmt9c_device_create_index_buffer(device, 24, 0, 102, 0);
    event = dxmt9c_device_create_query(device, 8);
    occlusion = dxmt9c_device_create_query(device, 9);
    check(target && depth && vb && ib16 && ib32 && event && occlusion, "fixture resources");
    const std::array<unsigned short, 6> small{0, 1, 2, 2, 1, 3};
    const std::array<unsigned, 6> large{0, 1, 2, 2, 1, 3};
    upload(ib16, small);
    upload(ib32, large);
    upload(vb, vertices(0xff336699));
  }
  static std::array<Vertex, 4> vertices(unsigned color) {
    return {{{-1, -1, .5f, 1, color}, {33, -1, .5f, 1, color},
        {-1, 33, .5f, 1, color}, {33, 33, .5f, 1, color}}};
  }
  template <typename T> static void upload(D9CBuffer* b, const T& data) {
    void* p = nullptr;
    check(dxmt9c_buffer_lock(b, 0, sizeof(data), &p, 0) == 0 && p, "buffer lock");
    std::memcpy(p, &data, sizeof(data));
    check(dxmt9c_buffer_unlock(b) == 0, "buffer unlock");
  }
  Device* upper() { return device->dev().upperDevice().get(); }
  void submit(const Wire& wire, bool segmented = false) {
    const auto bytes = wire.blob();
    const auto valid = d3d9::validateCommandChunk(bytes,
        {D9C_COMMAND_CHUNK_VERSION, static_cast<unsigned>(wire.records.size()),
         static_cast<unsigned>(wire.handles.size()), {}});
    if (!valid.valid()) std::fprintf(stderr, "validation=%u record=%u section=%u\n",
        unsigned(valid.status), valid.failedRecordIndex, valid.failedSectionIndex);
    check(valid.valid(), "V2 admitted input");
    int result;
    if (segmented) {
      D9CCommandChunkSegmentedTransportV1 transport{};
      transport.header = wire.header();
      transport.records = address(wire.records.data());
      transport.recordBytes = wire.records.size() * sizeof(wire.records[0]);
      transport.handles = address(wire.handles.data());
      transport.handleBytes = wire.handles.size() * sizeof(wire.handles[0]);
      transport.payload = address(wire.payload.data());
      transport.payloadBytes = wire.payload.size();
      result = dxmt9c_device_commit_chunk_segmented(device, &transport);
    } else {
      D9CCommandChunk chunk{};
      chunk.version = D9C_COMMAND_CHUNK_VERSION;
      chunk.recordCount = wire.records.size();
      chunk.handleCount = wire.handles.size();
      chunk.recordBytes = bytes.size();
      chunk.records = address(bytes.data());
      result = dxmt9c_device_commit_chunk(device, &chunk);
    }
    check(result == 0, "commit canonical input");
    check(d3d9::drainDirectQueue(device, "same-input-metal-oracle"), "FIFO drain");
    upper()->flush();
    if (device->directWireEnabled) {
      check(!device->replayOffload, "no mid-chunk fallback");
      check(upper()->directEncodeQueue()->progress().completedSeqId > 0,
          "direct GPU completion progress proof");
    }
  }
  std::vector<unsigned char> pixels() {
    core::ReadbackPixels result;
    check(upper()->readbackSurface({.source = target->obj->handle()}, result), "Metal readback");
    check(result.pitch >= kSize * 4 && result.bytes.size() >= result.pitch * kSize,
        "bounded readback");
    std::vector<unsigned char> bytes(kSize * kSize * 4);
    for (unsigned y = 0; y < kSize; ++y)
      std::memcpy(bytes.data() + y * kSize * 4,
          result.bytes.data() + y * result.pitch, kSize * 4);
    return bytes;
  }
  ~Fixture() {
    dxmt9c_query_release(occlusion);
    dxmt9c_query_release(event);
    dxmt9c_buffer_release(ib32);
    dxmt9c_buffer_release(ib16);
    dxmt9c_buffer_release(vb);
    dxmt9c_surface_release(depth);
    dxmt9c_surface_release(target);
    dxmt9c_device_release(device);
    dxmt9c_factory_release(factory);
  }
};
void bind(Wire& w, Fixture& f) {
  const auto rt = w.handle(f.target->wireIdentity);
  w.record(28, state({}, {
      section(7, D9CCommandChunkWireRenderTargetBinding{0, 1, rt, 0}),
      section(9, D9CViewport{0, 0, kSize, kSize, 0, 1}),
      arraySection(1, std::array<D9CCommandChunkWireRenderState, 4>{{
          {22, 1}, {137, 0}, {7, 0}, {174, 0}}}),
      section(2, D9CCommandChunkWireTextureBinding{0, 1, kNull, 0}),
      arraySection(13, std::array<D9CDrawPacketTextureStageState, 4>{{
          {0, 1, 2}, {0, 2, 0}, {0, 4, 2}, {0, 5, 0}}}),
      arraySection(4, std::array<D9CCommandChunkWireShaderBinding, 2>{{
          {0, 1, kNull, 0}, {1, 1, kNull, 0}}}),
      section(5, D9CCommandChunkWireVertexInput{1, 0, 0x44, kNull})}));
}
void clear(Wire& w, unsigned flags, unsigned color, float z = 1,
           unsigned stencil = 0, bool partial = false) {
  std::vector<std::byte> bytes;
  append(bytes, D9CCommandChunkWireClear{flags, color, z, stencil,
      partial ? 1u : 0u, sizeof(D9CCommandChunkWireClear)});
  if (partial) append(bytes, D9CRect{4, 4, 12, 12});
  w.record(20, bytes);
}
void draw(Wire& w, Fixture& f, unsigned opcode = 3, unsigned color = 0xff336699,
          bool fan = false, bool wide = false) {
  D9CCommandChunkWireDrawHeader h{};
  h.primitiveType = fan ? 6 : 4;
  h.primitiveCount = 1;
  std::vector<Section> sections;
  if (opcode == 1 || opcode == 2) {
    const auto vb = w.handle(f.vb->wireIdentity);
    sections.push_back(section(3, D9CCommandChunkWireStreamBinding{
        0, 1, vb, 0, sizeof(Vertex), 1, 0}));
  } else {
    h.stride = sizeof(Vertex);
    const auto vertices = Fixture::vertices(color);
    sections.push_back(arraySection(25,
        std::array<Vertex, 3>{vertices[0], vertices[1], vertices[2]}));
    // UP data is a byte array, not a vertex-element section.
    sections.back().elementSize = 1;
    sections.back().count = sections.back().bytes.size();
  }
  if (opcode == 2 || opcode == 4) {
    h.numVertices = opcode == 4 ? 3 : 4;
    if (opcode == 2) {
      const auto ib = w.handle((wide ? f.ib32 : f.ib16)->wireIdentity);
      sections.push_back(section(6, D9CCommandChunkWireIndexBinding{1, ib}));
    } else {
      h.indexFormat = wide ? 102 : 101;
      if (wide) sections.push_back(arraySection(24, std::array<unsigned, 3>{0, 1, 2}));
      else sections.push_back(arraySection(24, std::array<unsigned short, 3>{0, 1, 2}));
      sections.back().elementSize = 1;
      sections.back().count = sections.back().bytes.size();
    }
  }
  w.record(opcode, state(h, std::move(sections)));
}
std::uint64_t hash(std::span<const unsigned char> bytes) {
  std::uint64_t h = 14695981039346656037ull;
  for (auto b : bytes) { h ^= b; h *= 1099511628211ull; }
  return h;
}
unsigned scenarios = 0;
std::vector<unsigned char> compare(const char* name, Fixture& serial, Fixture& direct,
                                 const Wire& a, const Wire& b, bool segmented = false) {
  // Wire identities are device-local; assert the canonical semantic payload and
  // record table are literally equal, rather than silently varying inputs.
  check(a.payload == b.payload, "identical canonical payloads");
  check(a.records.size() == b.records.size(), "same record count");
  serial.submit(a);
  direct.submit(b, segmented);
  const auto x = serial.pixels();
  const auto y = direct.pixels();
  std::printf("%s serialHash=%016llx directHash=%016llx directWireEnabled=1 replayOffload=null completedSeq=%llu\n",
      name, static_cast<unsigned long long>(hash(x)), static_cast<unsigned long long>(hash(y)),
      static_cast<unsigned long long>(direct.upper()->directEncodeQueue()->progress().completedSeqId));
  if (x != y) {
    for (std::size_t i = 0; i < x.size(); i += 4) if (std::memcmp(x.data()+i, y.data()+i, 4)) {
      std::fprintf(stderr, "pixel=%zu serial BGRA=%u,%u,%u,%u direct BGRA=%u,%u,%u,%u\n",
          i/4, x[i], x[i+1], x[i+2], x[i+3], y[i], y[i+1], y[i+2], y[i+3]);
      break;
    }
  }
  check(x == y, "exact serial/direct pixel parity");
  ++scenarios;
  std::printf("PASS: %s\n", name);
  return x;
}
} // namespace
int main() {
  try {
    @autoreleasepool {
      id<MTLDevice> metal = MTLCreateSystemDefaultDevice();
      if (!metal) return 77;
      std::printf("Metal GPU: %s\n", metal.name.UTF8String);
      [metal release];
      for (const char* name : {"DXMT9_CPU_READY_TAPE", "DXMT9_RENDER_TAPE_CAPTURE",
          "DXMT_TRACE_RENDER", "DXMT9_RENDER_PARTITION_MODE"}) unsetenv(name);
      setenv("DXMT9_OFFLOAD_COMMIT_REPLAY", "0", 1);
      setenv("DXMT9_METAL_OCCLUSION", "1", 1);
      Fixture serial(false), direct(true);
      for (unsigned opcode : {3u, 1u, 2u, 4u}) {
        for (bool fan : {false, true}) {
          Wire a, b;
          bind(a, serial); bind(b, direct);
          clear(a, 1, 0xff102030); clear(b, 1, 0xff102030);
          draw(a, serial, opcode, 0xff336699, fan);
          draw(b, direct, opcode, 0xff336699, fan);
          const auto label = std::string("draw-") + std::to_string(opcode) + (fan ? "-fan" : "-list");
          const auto bytes = compare(label.c_str(), serial, direct, a, b, opcode == 4);
          check(bytes[0] == 0x99 && bytes[1] == 0x66 && bytes[2] == 0x33 && bytes[3] == 0xff,
              "known FFP diffuse pixel rejects a vacuous black image");
        }
      }
      for (bool wide : {false, true}) {
        Wire a, b;
        bind(a, serial); bind(b, direct);
        clear(a, 1, 0); clear(b, 1, 0);
        draw(a, serial, 2, 0xff336699, false, wide);
        draw(b, direct, 2, 0xff336699, false, wide);
        compare(wide ? "IB32" : "IB16", serial, direct, a, b);
      }
      for (unsigned mode = 0; mode < 5; ++mode) {
        Wire a, b;
        const auto scene = [&](Wire& w, Fixture& f) {
          bind(w, f);
          clear(w, 1, 0xff102030);
          if (mode == 0) clear(w, 1, 0xffabcdef, 1, 0, true);
          if (mode == 1) {
            w.record(28, state({}, {
                section(1, D9CCommandChunkWireRenderState{174, 1}),
                section(10, D9CRect{4, 4, 12, 12})}));
            clear(w, 1, 0xffabcdef);
          }
          if (mode >= 2) {
            const auto ds = w.handle(f.depth->wireIdentity);
            w.record(28, state({}, {section(8,
                D9CCommandChunkWireDepthStencilBinding{1, ds})}));
            clear(w, 7, 0xff102030, .25f, 3);
            if (mode == 2) clear(w, 2, 0, .75f);
            if (mode == 3) clear(w, 4, 0, 1, 7);
            if (mode == 4) clear(w, 1, 0xffabcdef);
            w.record(28, state({}, {arraySection(1,
                std::array<D9CCommandChunkWireRenderState, 3>{{
                    {7, 1}, {14, 0}, {23, 2}}})}));
            draw(w, f);
          }
        };
        scene(a, serial); scene(b, direct);
        const auto label = "clear-preservation-" + std::to_string(mode);
        const auto pixels = compare(label.c_str(), serial, direct, a, b);
        if (mode == 0) {
          check(pixels[0] == 0x30 && pixels[1] == 0x20 && pixels[2] == 0x10,
              "partial clear preserves outside");
          const auto center = (8 * kSize + 8) * 4;
          check(pixels[center] == 0xef && pixels[center+1] == 0xcd && pixels[center+2] == 0xab,
              "partial clear changes inside");
        }
      }
      for (unsigned mode : {0u, 1u}) {
        Wire a, b;
        const auto scene = [&](Wire& w, Fixture& f) {
          bind(w, f);
          clear(w, 1, 0xff102030);
          if (mode == 0) {
            w.record(28, state({}, {section(9, D9CViewport{4, 4, 8, 8, 0, 1})}));
            clear(w, 1, 0xffabcdef, 1, 0, true);
          } else {
            w.record(28, state({}, {
                section(1, D9CCommandChunkWireRenderState{174, 1}),
                section(10, D9CRect{4, 4, 12, 12})}));
            draw(w, f);
          }
        };
        scene(a, serial); scene(b, direct);
        const auto bytes = compare(mode ? "scissored-draw" : "viewport-clear", serial, direct, a, b);
        check(bytes[0] == 0x30, "outside viewport/scissor preserved");
        check(bytes[(8 * kSize + 8) * 4] == (mode ? 0x99 : 0xef), "inside region changed");
      }
      for (unsigned model : {2u, 3u}) {
        // Project-authored mov oC0,c0; standalone SET_PS_CONST_F records
        // deliberately restore A after B across COLOR_FILL pass barriers.
        const std::array<unsigned, 5> code{
            0xffff0000u | (model << 8), 0x02000001, 0x800f0800, 0xa0e40000, 0xffff};
        auto* psA = dxmt9c_device_create_pixel_shader(serial.device, code.data());
        auto* psB = dxmt9c_device_create_pixel_shader(direct.device, code.data());
        check(psA && psB, "SM2/3 pixel shader");
        Wire a, b;
        const auto scene = [&](Wire& w, Fixture& f, D9CShader* ps) {
          bind(w, f);
          const auto shader = w.handle(ps->wireIdentity);
          w.record(28, state({}, {section(4, D9CCommandChunkWireShaderBinding{1, 1, shader, 0})}));
          clear(w, 1, 0);
          for (unsigned generation : {0u, 1u, 0u}) {
            std::vector<std::byte> constants;
            append(constants, D9CCommandChunkWireSetConst{0, 1});
            append(constants, generation ? std::array<float, 4>{0, 1, 0, 1} :
                std::array<float, 4>{1, 0, 0, 1});
            w.record(17, constants);
            const auto rt = w.handle(f.target->wireIdentity);
            w.record(23, D9CCommandChunkWireColorFill{rt, 0xff000000, 1, 0, {15, 15, 16, 16}});
            draw(w, f);
          }
        };
        scene(a, serial, psA); scene(b, direct, psB);
        const auto bytes = compare(model == 2 ? "SM2-A-B-A-reopen" : "SM3-A-B-A-reopen",
            serial, direct, a, b);
        check(bytes[0] == 0 && bytes[1] == 0 && bytes[2] == 255, "PS A restored");
        dxmt9c_shader_release(psA); dxmt9c_shader_release(psB);
      }
      {
        Wire a, b;
        const auto scene = [&](Wire& w, Fixture& f) {
          bind(w, f); clear(w, 1, 0xff102030);
          w.record(28, state({}, {section(9, D9CViewport{4, 4, 8, 8, 0, 1})}));
          clear(w, 1, 0xffabcdef);
        };
        scene(a, serial); scene(b, direct);
        serial.submit(a); direct.submit(b);
        const auto s = serial.pixels(), d = direct.pixels();
        check(s != d && s[0] == 0xef && d[0] == 0x30 &&
            d[(8*kSize+8)*4] == 0xef, "known serial viewport-only Clear limitation");
        std::printf("KNOWN-SERIAL-LIMITATION: viewport-only-clear serialHash=%016llx directHash=%016llx directViewportCorrect=1\n",
            static_cast<unsigned long long>(hash(s)), static_cast<unsigned long long>(hash(d)));
      }
      {
        auto* st = dxmt9c_device_create_render_target(serial.device, kSize, kSize, 21, 0, 0, 0, nullptr);
        auto* dt = dxmt9c_device_create_render_target(direct.device, kSize, kSize, 21, 0, 0, 0, nullptr);
        check(st && dt, "blit intermediate targets");
        Wire a, b;
        const auto scene = [&](Wire& w, Fixture& f, D9CSurface* temp) {
          bind(w, f); clear(w, 1, 0xff102030);
          const auto fill = w.handle(temp->wireIdentity);
          w.record(23, D9CCommandChunkWireColorFill{fill, 0xffabcdef, 0, 0, {}});
          const auto src = w.handle(temp->wireIdentity);
          const auto dst = w.handle(f.target->wireIdentity);
          w.record(22, D9CCommandChunkWireStretchRect{src, dst, 1, 1, 1, 0,
              {0, 0, 8, 8}, {4, 4, 12, 12}});
        };
        scene(a, serial, st); scene(b, direct, dt);
        compare("color-fill-scaled-stretch", serial, direct, a, b);
        dxmt9c_surface_release(st); dxmt9c_surface_release(dt);
      }
      {
        auto* st = dxmt9c_device_create_texture(serial.device, kSize, kSize, 0, 0x401, 21, 0);
        auto* dt = dxmt9c_device_create_texture(direct.device, kSize, kSize, 0, 0x401, 21, 0);
        check(st && dt, "alias textures");
        auto* ss = dxmt9c_texture_get_surface_level(st, 0);
        auto* ds = dxmt9c_texture_get_surface_level(dt, 0);
        check(ss && ds, "mip-zero surface aliases");
        struct TexturedVertex { float x, y, z, rhw; unsigned color; float u, v; };
        Wire a, b;
        const auto scene = [&](Wire& w, Fixture& f, D9CTexture* texture, D9CSurface* alias) {
          bind(w, f);
          const auto rt = w.handle(alias->wireIdentity);
          w.record(28, state({}, {section(7, D9CCommandChunkWireRenderTargetBinding{0, 1, rt, 0})}));
          clear(w, 1, 0xff102030);
          draw(w, f, 3, 0xff102030);
          clear(w, 1, 0xffabcdef, 1, 0, true);
          const auto destination = w.handle(f.target->wireIdentity);
          const auto sample = w.handle(texture->wireIdentity);
          w.record(28, state({}, {
              section(2, D9CCommandChunkWireTextureBinding{0, 1, sample, 0}),
              section(5, D9CCommandChunkWireVertexInput{1, 0, 0x144, kNull}),
              section(7, D9CCommandChunkWireRenderTargetBinding{0, 1, destination, 0}),
              arraySection(13, std::array<D9CDrawPacketTextureStageState, 4>{{
                  {0, 1, 2}, {0, 2, 2}, {0, 4, 2}, {0, 5, 2}}}),
              arraySection(14, std::array<D9CDrawPacketSamplerState, 3>{{
                  {0, 5, 1}, {0, 6, 1}, {0, 7, 0}}})}));
          D9CCommandChunkWireDrawHeader h{};
          h.primitiveType = 4; h.primitiveCount = 1; h.stride = sizeof(TexturedVertex);
          auto vertices = arraySection(25, std::array<TexturedVertex, 3>{{
              {-1, -1, .5f, 1, 0xffffffff, 0, 0},
              {33, -1, .5f, 1, 0xffffffff, 2, 0},
              {-1, 33, .5f, 1, 0xffffffff, 0, 2}}});
          vertices.elementSize = 1; vertices.count = vertices.bytes.size();
          w.record(3, state(h, {vertices}));
          const auto mip = w.handle(texture->wireIdentity);
          w.record(30, D9CCommandChunkWireGenerateMipmaps{mip});
        };
        scene(a, serial, st, ss); scene(b, direct, dt, ds);
        const auto bytes = compare("alias-RT-to-texture-FFP-mipmaps", serial, direct, a, b);
        check(bytes[0] != bytes[(8*kSize+8)*4], "sampled nonuniform texture pattern");
        dxmt9c_surface_release(ss); dxmt9c_surface_release(ds);
        dxmt9c_texture_release(st); dxmt9c_texture_release(dt);
      }
      {
        const auto resources = [](Fixture& f) {
          std::array<D9CTexture*, 2> textures{
              dxmt9c_device_create_texture(f.device, kSize, kSize, 1, 0, 21, 2),
              dxmt9c_device_create_texture(f.device, kSize, kSize, 1, 0, 21, 0)};
          check(textures[0] && textures[1], "update textures");
          D9CLockedRect lock{};
          check(dxmt9c_texture_lock_rect(textures[0], 0, &lock, nullptr, 0) == 0, "source texture lock");
          for (unsigned y = 0; y < kSize; ++y) for (unsigned x = 0; x < kSize; ++x) {
            const unsigned color = (x < 8) ? 0xff123456 : 0xffabcdef;
            std::memcpy(static_cast<std::byte*>(lock.bits) + y * lock.pitch + x * 4, &color, 4);
          }
          check(dxmt9c_texture_unlock_rect(textures[0], 0) == 0, "source texture unlock");
          return textures;
        };
        const auto s = resources(serial), d = resources(direct);
        auto* ss = dxmt9c_texture_get_surface_level(s[0], 0);
        auto* ds = dxmt9c_texture_get_surface_level(d[0], 0);
        auto* sd = dxmt9c_texture_get_surface_level(s[1], 0);
        auto* dd = dxmt9c_texture_get_surface_level(d[1], 0);
        check(ss && ds && sd && dd, "update surface levels");
        for (unsigned type : {24u, 25u}) {
          Wire a, b;
          const auto scene = [&](Wire& w, Fixture& f, const std::array<D9CTexture*, 2>& textures,
                                 D9CSurface* source, D9CSurface* destination) {
            bind(w, f); clear(w, 1, 0);
            if (type == 24) {
              const auto src = w.handle(textures[0]->wireIdentity);
              const auto dst = w.handle(textures[1]->wireIdentity);
              w.record(24, D9CCommandChunkWireUpdateTexture{src, dst});
              const auto from = w.handle(destination->wireIdentity);
              const auto to = w.handle(f.target->wireIdentity);
              w.record(22, D9CCommandChunkWireStretchRect{from, to, 0, 0, 1, 0, {}, {}});
            } else {
              const auto src = w.handle(source->wireIdentity);
              const auto dst = w.handle(f.target->wireIdentity);
              w.record(25, D9CCommandChunkWireUpdateSurface{src, dst, 0, 0, {}, {}});
            }
          };
          scene(a, serial, s, ss, sd); scene(b, direct, d, ds, dd);
          compare(type == 24 ? "update-texture" : "update-surface", serial, direct, a, b);
        }
        for (auto* surface : {ss, ds, sd, dd}) dxmt9c_surface_release(surface);
        for (auto* texture : s) dxmt9c_texture_release(texture);
        for (auto* texture : d) dxmt9c_texture_release(texture);
      }
      // Query scopes use real Metal visibility storage, not a CPU draw count.
      {
        Wire a, b;
        const auto scene = [&](Wire& w, Fixture& f) {
          bind(w, f);
          clear(w, 1, 0);
          const auto begin = w.handle(f.occlusion->wireIdentity);
          w.record(26, D9CCommandChunkWireQueryIssue{begin, 2});
          draw(w, f);
          const auto end = w.handle(f.occlusion->wireIdentity);
          w.record(26, D9CCommandChunkWireQueryIssue{end, 1});
          const auto event = w.handle(f.event->wireIdentity);
          w.record(26, D9CCommandChunkWireQueryIssue{event, 1});
        };
        scene(a, serial); scene(b, direct);
        compare("event-occlusion", serial, direct, a, b);
        unsigned se = 0, de = 0, so = 0, dO = 0;
        const auto ser = dxmt9c_query_get_data(serial.event, &se, sizeof(se), 1);
        const auto der = dxmt9c_query_get_data(direct.event, &de, sizeof(de), 1);
        std::printf("event statuses=%x,%x values=%u,%u\n", ser, der, se, de);
        check(ser == 0 && der == 0 && se == de, "event exact completion");
        check(dxmt9c_query_get_data(serial.occlusion, &so, sizeof(so), 1) == 0 &&
            dxmt9c_query_get_data(direct.occlusion, &dO, sizeof(dO), 1) == 0 && so == dO && so != 0,
            "occlusion exact nonzero GPU sample count");
        std::printf("PASS: queries serialEvent=%u directEvent=%u serialSamples=%u directSamples=%u\n",
            se, de, so, dO);
      }
      // This changes admitted input, not readback bytes: the same comparator
      // must reject the mutated full-screen diffuse draw on two consecutive runs.
      Wire original, mutated;
      bind(original, serial); bind(mutated, direct);
      clear(original, 1, 0); clear(mutated, 1, 0);
      draw(original, serial, 3, 0xff336699);
      draw(mutated, direct, 3, 0xffaa7722);
      serial.submit(original);
      const auto baseline = serial.pixels();
      for (unsigned repeat = 0; repeat < 2; ++repeat) {
        direct.submit(mutated);
        const auto changed = direct.pixels();
        check(baseline != changed, "negative control comparator detects divergence");
        std::printf("PASS: negative-control-%u baseline=%016llx mutated=%016llx detected=1\n",
            repeat, static_cast<unsigned long long>(hash(baseline)),
            static_cast<unsigned long long>(hash(changed)));
      }
      std::printf("PASS: %u same-input scenarios\n", scenarios);
    }
    return 0;
  } catch (const std::exception& e) {
    std::fprintf(stderr, "FAIL: %s\n", e.what());
    return 1;
  }
}
