#include "device_c_direct_queue.hpp"
#include "device_c_common.hpp"
#include "device_c_chunk_validate.hpp"
#include "dxmt9/dxmt9_device.hpp"

#include <cassert>
#include <cstdio>
#include <cstring>

using namespace dxmt9;
using namespace dxmt9::direct_wire;

int main() {
  for (const char* value : std::array<const char*, 7>{nullptr, "", "serial", "0", "off", "false", "foo"})
    assert(resolveExecutionLane(value, false) == ExecutionLane::SerialFinalSlotThread);
  assert(resolveExecutionLane("direct-wire", false) == ExecutionLane::DirectWireEncode);
  assert(resolveExecutionLane("direct-wire", true) == ExecutionLane::SerialFinalSlotThread);
  unsetenv("DXMT9_EXECUTION_LANE");
  unsetenv("DXMT9_CPU_READY_TAPE");
  unsetenv("DXMT9_RENDER_TAPE_CAPTURE");
  unsetenv("DXMT_TRACE_RENDER");
  unsetenv("DXMT9_RENDER_PARTITION_MODE");
  const D9CPresentParams params{
      .backBufferWidth = 4, .backBufferHeight = 4, .backBufferFormat = 21,
      .backBufferCount = 1, .swapEffect = 1, .windowed = 1,
      .presentationInterval = 0x80000000u};
  auto* factory = dxmt9c_factory_create();
  assert(factory);
  auto* legacy = dxmt9c_factory_create_device(factory, 0, &params, 0, nullptr);
  assert(legacy && !legacy->directWireEnabled);
  assert(legacy->dev().upperDevice()->executionLane() == ExecutionLane::SerialFinalSlotThread);
  dxmt9c_device_release(legacy);
  dxmt9c_factory_release(factory);

  setenv("DXMT9_EXECUTION_LANE", "direct-wire", 1);
  factory = dxmt9c_factory_create();
  assert(factory);
  auto* device = dxmt9c_factory_create_device(factory, 0, &params, 0, nullptr);
  assert(device && device->directWireEnabled && !device->replayOffload);
  auto upper = device->dev().upperDevice();
  assert(upper->executionLane() == ExecutionLane::DirectWireEncode);
  auto* rt = dxmt9c_device_get_render_target(device, 0);
  auto* query = dxmt9c_device_create_query(device, 8);
  assert(rt && query);

  D9CCommandChunkWireDrawHeader state{};
  state.sectionCount = 2;
  state.sectionTableOffset = sizeof(state);
  state.sectionPayloadOffset = sizeof(state) + 2 * sizeof(D9CCommandChunkWireSectionDesc);
  const D9CCommandChunkWireRenderTargetBinding binding{0, 1, 0, 0};
  const D9CViewport viewport{0, 0, 4, 4, 0, 1};
  const std::array<D9CCommandChunkWireSectionDesc, 2> sections{{
      {7, sizeof(binding), 1, state.sectionPayloadOffset, sizeof(binding)},
      {9, sizeof(viewport), 1, state.sectionPayloadOffset + static_cast<unsigned>(sizeof(binding)), sizeof(viewport)}}};
  const auto stateBytes = state.sectionPayloadOffset + sizeof(binding) + sizeof(viewport);
  const D9CCommandChunkWireClear clear{1, 0xff336699, 1, 0, 0, sizeof(D9CCommandChunkWireClear)};
  const D9CCommandChunkWireQueryIssue issue{1, 1};
  struct Vertex { float x, y, z, rhw; std::uint32_t color; };
  const std::array<Vertex, 3> vertices{{
      {0, 0, 0, 1, 0xffff0000}, {4, 0, 0, 1, 0xffff0000}, {0, 4, 0, 1, 0xffff0000}}};
  D9CCommandChunkWireDrawHeader draw{};
  draw.primitiveType = 4;
  draw.primitiveCount = 1;
  draw.stride = sizeof(Vertex);
  draw.sectionCount = 3;
  draw.sectionTableOffset = sizeof(draw);
  draw.sectionPayloadOffset = sizeof(draw) + 3 * sizeof(D9CCommandChunkWireSectionDesc);
  const D9CCommandChunkWireRenderState cull{22, 1};
  const D9CCommandChunkWireVertexInput input{1, 0, 0x44, D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX};
  const auto vertexOffset = draw.sectionPayloadOffset + sizeof(cull) + sizeof(input);
  const std::array<D9CCommandChunkWireSectionDesc, 3> drawSections{{
      {1, sizeof(cull), 1, draw.sectionPayloadOffset, sizeof(cull)},
      {5, sizeof(input), 1, draw.sectionPayloadOffset + static_cast<unsigned>(sizeof(cull)), sizeof(input)},
      {25, 1, sizeof(vertices), static_cast<unsigned>(vertexOffset), sizeof(vertices)}}};
  const auto drawBytes = vertexOffset + sizeof(vertices);
  const std::array<D9CCommandChunkWireRecordHeader, 4> records{{
      {28, 0, 0, static_cast<unsigned>(stateBytes), 0, 1, 0, 0},
      {20, 0, static_cast<unsigned>(stateBytes), sizeof(clear), 1, 0, 0, 0},
      {3, 0, static_cast<unsigned>(stateBytes + sizeof(clear)), static_cast<unsigned>(drawBytes), 1, 0, 0, 0},
      {26, 0, static_cast<unsigned>(stateBytes + sizeof(clear) + drawBytes), sizeof(issue), 1, 1, 0, 0}}};
  const std::array<D9CCommandChunkWireHandleEntry, 2> handles{{
      {D9C_CHUNK_HANDLE_KIND_SURFACE, rt->wireIdentity.generation, rt->wireIdentity.objectId},
      {D9C_CHUNK_HANDLE_KIND_QUERY, query->wireIdentity.generation, query->wireIdentity.objectId}}};
  const D9CCommandChunkWireHeader header{2, 48, 32, 16, 48, 4,
      48 + sizeof(records), 2, 48 + sizeof(records) + sizeof(handles),
      static_cast<unsigned>(stateBytes + sizeof(clear) + drawBytes + sizeof(issue)), 0, 0};
  std::vector<std::byte> blob(header.payloadArenaOffset + header.payloadArenaSize);
  std::memcpy(blob.data(), &header, sizeof(header));
  std::memcpy(blob.data() + header.recordTableOffset, records.data(), sizeof(records));
  std::memcpy(blob.data() + header.handleTableOffset, handles.data(), sizeof(handles));
  auto* payload = blob.data() + header.payloadArenaOffset;
  std::memcpy(payload, &state, sizeof(state));
  std::memcpy(payload + state.sectionTableOffset, sections.data(), sizeof(sections));
  std::memcpy(payload + state.sectionPayloadOffset, &binding, sizeof(binding));
  std::memcpy(payload + state.sectionPayloadOffset + sizeof(binding), &viewport, sizeof(viewport));
  std::memcpy(payload + stateBytes, &clear, sizeof(clear));
  auto* drawPayload = payload + stateBytes + sizeof(clear);
  std::memcpy(drawPayload, &draw, sizeof(draw));
  std::memcpy(drawPayload + draw.sectionTableOffset, drawSections.data(), sizeof(drawSections));
  std::memcpy(drawPayload + draw.sectionPayloadOffset, &cull, sizeof(cull));
  std::memcpy(drawPayload + draw.sectionPayloadOffset + sizeof(cull), &input, sizeof(input));
  std::memcpy(drawPayload + vertexOffset, vertices.data(), sizeof(vertices));
  std::memcpy(drawPayload + drawBytes, &issue, sizeof(issue));
  const auto address = reinterpret_cast<std::uintptr_t>(blob.data());
  D9CCommandChunk chunk{};
  chunk.version = D9C_COMMAND_CHUNK_VERSION;
  chunk.recordCount = records.size();
  chunk.handleCount = handles.size();
  chunk.recordBytes = blob.size();
  chunk.records = {static_cast<std::uint32_t>(address), static_cast<std::uint32_t>(address >> 32)};
  const auto validation = d3d9::validateCommandChunk(blob,
      {chunk.version, chunk.recordCount, chunk.handleCount, chunk.producerIdentity});
  if (!validation.valid()) std::fprintf(stderr, "validation=%u record=%u section=%u handle=%u\n",
      static_cast<unsigned>(validation.status), validation.failedRecordIndex,
      validation.failedSectionIndex, validation.failedHandleIndex);
  assert(dxmt9c_device_commit_chunk(device, &chunk) == core::D3D_OK);
  assert(d3d9::drainDirectQueue(device, "routing-spec"));
  assert(!device->replayOffload && device->directWireSlabPool->inUseCount() == 0);
  assert(upper->directEncodeQueue()->progress().completedSeqId == 1);
  assert(query->obj->backendFence().sequence == 1);
  core::ReadbackDesc readback{};
  readback.source = rt->obj->handle();
  core::ReadbackPixels pixels;
  assert(upper->readbackSurface(readback, pixels));
  assert(pixels.bytes.size() >= pixels.pitch * 4);
  bool sawClear = false, sawDraw = false;
  for (unsigned y = 0; y < 4; ++y) {
    for (unsigned x = 0; x < 4; ++x) {
      const auto* p = pixels.bytes.data() + y * pixels.pitch + x * 4;
      sawClear |= p[0] == 0x99 && p[1] == 0x66 && p[2] == 0x33;
      sawDraw |= p[0] == 0 && p[1] == 0 && p[2] == 0xff;
    }
  }
  assert(sawClear && sawDraw);
  upper->resetDirectEncodeState();
  assert(dxmt9c_device_commit_chunk(device, &chunk) == core::D3D_OK);
  assert(d3d9::drainDirectQueue(device, "routing-after-reset"));
  assert(upper->directEncodeQueue()->progress().completedSeqId == 2);
  assert(query->obj->backendFence().sequence == 2);
  auto* managed = dxmt9c_device_create_vertex_buffer(device, 16, 0, 0, 1);
  assert(managed);
  void* mapped = nullptr;
  assert(dxmt9c_buffer_lock(managed, 0, 16, &mapped, 0) == core::D3D_OK);
  std::memset(mapped, 0x5a, 16);
  assert(dxmt9c_buffer_unlock(managed) == core::D3D_OK);
  assert(d3d9::drainDirectQueue(device, "routing-managed-mutation"));
  assert(!device->replayOffload);
  auto* record = upper->pool()->findBuffer(managed->obj->handle().value);
  assert(record && record->contents);
  assert(static_cast<const unsigned char*>(record->contents)[15] == 0x5a);
  dxmt9c_buffer_release(managed);
  dxmt9c_query_release(query);
  dxmt9c_surface_release(rt);
  dxmt9c_device_release(device);
  dxmt9c_factory_release(factory);
  setenv("DXMT9_RENDER_TAPE_CAPTURE", "1", 1);
  factory = dxmt9c_factory_create();
  assert(factory);
  auto* conflict = dxmt9c_factory_create_device(factory, 0, &params, 0, nullptr);
  assert(conflict && !conflict->directWireEnabled);
  assert(conflict->dev().upperDevice()->executionLane() == ExecutionLane::SerialFinalSlotThread);
  dxmt9c_device_release(conflict);
  dxmt9c_factory_release(factory);
  unsetenv("DXMT9_RENDER_TAPE_CAPTURE");
  unsetenv("DXMT9_EXECUTION_LANE");
  std::puts("PASS: selector, live legacy/direct routing, query fence, Metal clear/draw pixels, drain/reset/teardown");
}
