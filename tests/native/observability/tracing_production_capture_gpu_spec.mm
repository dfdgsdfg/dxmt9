#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#include "provider/device_c_common.hpp"
#include "metal/dxmt9_device.hpp"
#include "provider/device_c_direct_queue.hpp"
#include "tracing/dxmt9_trace.hpp"
#include "tracing/config.hpp"

#include <array>
#include <algorithm>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <span>
#include <stdexcept>
#include <thread>
#include <vector>

namespace {
using namespace dxmt9;
constexpr std::uint32_t kWidth = 16;
constexpr std::uint32_t kHeight = 16;

void check(bool value, const char* what) {
  if (!value) throw std::runtime_error(what);
}

template <typename T>
void append(std::vector<std::byte>& bytes, const T& value) {
  const auto offset = bytes.size();
  bytes.resize(offset + sizeof(value));
  std::memcpy(bytes.data() + offset, &value, sizeof(value));
}

struct Section {
  std::uint16_t kind;
  std::uint16_t elementSize;
  std::uint32_t count;
  std::vector<std::byte> bytes;
};

template <typename T>
Section section(std::uint16_t kind, const T& value) {
  Section result{kind, static_cast<std::uint16_t>(sizeof(T)), 1u, {}};
  append(result.bytes, value);
  return result;
}

template <typename T, std::size_t N>
Section arraySection(std::uint16_t kind, const std::array<T, N>& values) {
  Section result{kind, static_cast<std::uint16_t>(sizeof(T)), static_cast<std::uint32_t>(N), {}};
  for (const auto& value : values)
    append(result.bytes, value);
  return result;
}

std::vector<std::byte> drawState(std::vector<Section> sections) {
  std::sort(sections.begin(), sections.end(),
            [](const Section& a, const Section& b) { return a.kind < b.kind; });
  D9CCommandChunkWireDrawHeader header{};
  header.sectionCount = static_cast<std::uint32_t>(sections.size());
  header.sectionTableOffset = sizeof(header);
  header.sectionPayloadOffset =
      sizeof(header) +
      static_cast<std::uint32_t>(sections.size() * sizeof(D9CCommandChunkWireSectionDesc));
  std::vector<std::byte> result(header.sectionPayloadOffset);
  std::memcpy(result.data(), &header, sizeof(header));
  for (std::size_t i = 0; i < sections.size(); ++i) {
    const auto& part = sections[i];
    result.resize((result.size() + 3u) & ~std::size_t{3u});
    const D9CCommandChunkWireSectionDesc desc{part.kind, part.elementSize, part.count,
                                              static_cast<std::uint32_t>(result.size()),
                                              static_cast<std::uint32_t>(part.bytes.size())};
    std::memcpy(result.data() + sizeof(header) + i * sizeof(desc), &desc, sizeof(desc));
    result.insert(result.end(), part.bytes.begin(), part.bytes.end());
  }
  return result;
}

struct Wire {
  std::vector<D9CCommandChunkWireRecordHeader> records;
  std::vector<D9CCommandChunkWireHandleEntry> handles;
  std::vector<std::byte> payload;

  std::uint32_t handle(const D9CWireObjectIdentity& identity) {
    handles.push_back({identity.kind, identity.generation, identity.objectId});
    return static_cast<std::uint32_t>(handles.size() - 1u);
  }
  void record(std::uint32_t type, std::span<const std::byte> data) {
    payload.resize((payload.size() + 3u) & ~std::size_t{3u});
    const std::uint32_t first =
        records.empty() ? 0u : records.back().firstHandle + records.back().handleCount;
    records.push_back({type, 0u, static_cast<std::uint32_t>(payload.size()),
                       static_cast<std::uint32_t>(data.size()), first,
                       static_cast<std::uint32_t>(handles.size()) - first, 0u, 0u});
    payload.insert(payload.end(), data.begin(), data.end());
  }
  void record(std::uint32_t type, const std::vector<std::byte>& data) {
    record(type, std::span<const std::byte>(data));
  }
  template <typename T>
  void record(std::uint32_t type, const T& value) {
    std::vector<std::byte> data;
    append(data, value);
    record(type, std::span<const std::byte>(data));
  }
  std::vector<std::byte> blob() const {
    const std::uint32_t recordOffset = sizeof(D9CCommandChunkWireHeader);
    const std::uint32_t handlesOffset =
        recordOffset + static_cast<std::uint32_t>(records.size() * sizeof(records[0]));
    const std::uint32_t payloadOffset =
        handlesOffset + static_cast<std::uint32_t>(handles.size() * sizeof(handles[0]));
    const D9CCommandChunkWireHeader header{D9C_COMMAND_CHUNK_WIRE_VERSION,
                                           D9C_COMMAND_CHUNK_WIRE_HEADER_SIZE,
                                           D9C_COMMAND_CHUNK_WIRE_RECORD_HEADER_SIZE,
                                           D9C_COMMAND_CHUNK_WIRE_HANDLE_ENTRY_SIZE,
                                           recordOffset,
                                           static_cast<std::uint32_t>(records.size()),
                                           handlesOffset,
                                           static_cast<std::uint32_t>(handles.size()),
                                           payloadOffset,
                                           static_cast<std::uint32_t>(payload.size()),
                                           0u,
                                           0u};
    std::vector<std::byte> result;
    append(result, header);
    for (const auto& record : records)
      append(result, record);
    for (const auto& handle : handles)
      append(result, handle);
    result.insert(result.end(), payload.begin(), payload.end());
    return result;
  }
};

struct Fixture {
  D9CFactory* factory = nullptr;
  D9CDevice* device = nullptr;
  D9CSurface* target = nullptr;

  Fixture() {
    factory = dxmt9c_factory_create();
    check(factory != nullptr, "create provider factory");
    D9CPresentParams params{};
    params.backBufferWidth = kWidth;
    params.backBufferHeight = kHeight;
    params.backBufferFormat = 21u;
    params.backBufferCount = 1u;
    params.swapEffect = 1u;
    params.windowed = 1u;
    params.presentationInterval = 0x80000000u;
    check(dxmt9c_factory_create_device2(factory, 0u, &params, 0u, nullptr, &device) == 0 && device,
          "create production D3D9 device");
    check(device->directWireEnabled && device->sharedCommandRing &&
              device->sharedCommandRing->header && device->sharedCommandRing->data,
          "production DirectWire shared command ring is available");
    target = dxmt9c_device_get_render_target(device, 0u, nullptr);
    check(target != nullptr, "get default render target");
  }

  void awaitWorkerPark() const {
    auto* header = device->sharedCommandRing->header;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (__atomic_load_n(&header->consumerSleeping, __ATOMIC_ACQUIRE) == 0u &&
           std::chrono::steady_clock::now() < deadline) {
      std::this_thread::yield();
    }
    check(__atomic_load_n(&header->consumerSleeping, __ATOMIC_ACQUIRE) == 1u,
          "production encode worker parked on the shared command ring before publication");
  }

  void submitSharedRing(const Wire& wire) {
    const auto bytes = wire.blob();
    auto ring = device->sharedCommandRing;
    auto* header = ring->header;
    const std::uint64_t producerSeq = __atomic_load_n(&header->producerSeq, __ATOMIC_ACQUIRE);
    const std::uint64_t consumerSeq = __atomic_load_n(&header->consumerSeq, __ATOMIC_ACQUIRE);
    check(producerSeq == consumerSeq, "test publishes one ring slot at a time");
    const std::uint32_t slot = static_cast<std::uint32_t>(producerSeq % ring->slotCount);
    check(bytes.size() <= ring->slotCapacity, "test wire chunk fits shared command slot");
    std::memcpy(ring->data + static_cast<std::size_t>(slot) * ring->slotCapacity, bytes.data(),
                bytes.size());
    auto& meta = header->slots[slot];
    meta.byteSize = static_cast<std::uint32_t>(bytes.size());
    meta.recordCount = static_cast<std::uint32_t>(wire.records.size());
    meta.handleCount = static_cast<std::uint32_t>(wire.handles.size());
    meta.seqToken = producerSeq + 1u;
    meta.flags = 0u;
    meta.producerIdentity = {producerSeq + 1u, producerSeq + 1u, producerSeq + 1u,
                             producerSeq + 1u};
    __atomic_store_n(&meta.state, 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&header->producerSeq, producerSeq + 1u, __ATOMIC_SEQ_CST);
    check(dxmt9c_device_commit_shared_command_slot(device, D9C_SHARED_COMMAND_RING_DOORBELL, 0u,
                                                   &meta.producerIdentity) == 0,
          "doorbell published production shared command slot");
    check(d3d9::drainDirectQueue(device, "perfetto-production-capture"),
          "production shared ring ingress and encode drained");
    auto upper = device->dev().upperDevice();
    check(upper != nullptr, "production Metal device exists");
    upper->flush();
    check(upper && upper->directEncodeQueue()->progress().completedSeqId > 0,
          "Metal command buffer completed for production ring work");
    core::ReadbackPixels pixels;
    check(upper->readbackSurface({.source = target->obj->handle()}, pixels),
          "production clear result is readable");
    check(!pixels.bytes.empty(), "readback returned pixels");
    check(pixels.bytes.size() >= 4u && pixels.bytes[0] == 0x56u && pixels.bytes[1] == 0x34u &&
              pixels.bytes[2] == 0x12u && pixels.bytes[3] == 0xffu,
          "production shared-ring clear produces expected BGRA pixel");
  }

  void submitContiguous(const Wire& wire) {
    const auto bytes = wire.blob();
    const auto address = reinterpret_cast<std::uintptr_t>(bytes.data());
    const D9CCommandChunk chunk{
        D9C_COMMAND_CHUNK_VERSION,
        static_cast<std::uint32_t>(wire.records.size()),
        static_cast<std::uint32_t>(bytes.size()),
        {static_cast<std::uint32_t>(address), static_cast<std::uint32_t>(address >> 32)},
        static_cast<std::uint32_t>(wire.handles.size()),
        {1u, 1u, 1u, 1u}};
    check(dxmt9c_device_commit_chunk(device, &chunk) == 0,
          "production contiguous DirectWire ingress accepts canonical V2 chunk");
    check(d3d9::drainDirectQueue(device, "perfetto-production-contiguous-capture"),
          "production contiguous ingress and encode drained");
    auto upper = device->dev().upperDevice();
    check(upper != nullptr, "production Metal device exists");
    upper->flush();
    core::ReadbackPixels pixels;
    check(upper->readbackSurface({.source = target->obj->handle()}, pixels),
          "contiguous DirectWire clear result is readable");
    check(!pixels.bytes.empty(), "contiguous readback returned pixels");
    check(pixels.bytes.size() >= 4u && pixels.bytes[0] == 0x56u && pixels.bytes[1] == 0x34u &&
              pixels.bytes[2] == 0x12u && pixels.bytes[3] == 0xffu,
          "contiguous DirectWire clear produces expected BGRA pixel");
  }

  ~Fixture() {
    dxmt9c_surface_release(target);
    dxmt9c_device_release(device);
    dxmt9c_factory_release(factory);
  }
};

[[maybe_unused]] void produceClear(Fixture& fixture) {
  Wire wire;
  const auto rt = wire.handle(fixture.target->wireIdentity);
  wire.record(
      28, drawState({section(7, D9CCommandChunkWireRenderTargetBinding{0u, 1u, rt, 0u}),
                     section(9, D9CViewport{0u, 0u, kWidth, kHeight, 0.0f, 1.0f}),
                     arraySection(1,
                                  std::array<D9CCommandChunkWireRenderState, 4>{
                                      {{22u, 1u}, {137u, 0u}, {7u, 0u}, {174u, 0u}}}),
                     section(2,
                             D9CCommandChunkWireTextureBinding{
                                 0u, 1u, D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX, 0u}),
                     arraySection(13,
                                  std::array<D9CDrawPacketTextureStageState, 4>{
                                      {{0u, 1u, 2u}, {0u, 2u, 0u}, {0u, 4u, 2u}, {0u, 5u, 0u}}}),
                     arraySection(4,
                                  std::array<D9CCommandChunkWireShaderBinding, 2>{
                                      {{0u, 1u, D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX, 0u},
                                       {1u, 1u, D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX, 0u}}}),
                     section(5, D9CCommandChunkWireVertexInput{
                                    1u, 0u, 0x44u, D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX})}));
  const D9CCommandChunkWireClear clear{1u, 0xff123456u, 1.0f,
                                       0u, 0u,          sizeof(D9CCommandChunkWireClear)};
  wire.record(20, clear);
  fixture.awaitWorkerPark();
  fixture.submitSharedRing(wire);
  fixture.submitContiguous(wire);
}

}  // namespace

int main(int argc, char** argv) {
  if (argc != 2) return 2;
#if !DXMT9_TEST_PERFETTO
  (void)argv;
  return 77;
#else
  using namespace dxmt9::tracing;
  try {
    @autoreleasepool {
      const auto requestPath = std::filesystem::path(argv[1]);
      const auto parsed = parse_request(requestPath.string());
      check(parsed.has_value(), "trace request parses");
      const auto& request = *parsed;
      TraceConfig config{requestPath.c_str(), request.receipt_path.c_str(),
                         request.raw_path.c_str(), request.pftrace_path.c_str()};
      check(prepare_and_start(config), "trace session starts through production facade");
      for (unsigned i = 0; i != 500 && !enabled(); ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      check(enabled(), "capture window is open");
      {
        Fixture fixture;
        const bool expectGpu = request.gpu_requested;
        const bool expectStages = expectGpu && request.gpu_level == "encoder-stage";
        check(gpu_enabled() == expectGpu,
              "production Metal device obeys the requested GPU collection gate");
        check(gpu_stage_enabled() == expectStages,
              "production Metal device obeys the requested encoder-stage level gate");
        produceClear(fixture);
      }
      const auto receipt = std::filesystem::path(request.receipt_path);
      check(std::filesystem::exists(receipt), "production capture receipt exists");
      std::cout << "production trace artifacts: " << request.raw_path << " " << request.pftrace_path
                << "\n";
    }
  } catch (const std::exception& error) {
    std::cerr << "production trace capture failed: " << error.what() << '\n';
    return 1;
  }
  return 0;
#endif
}
