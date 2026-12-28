// SPDX-License-Identifier: LGPL-2.1-or-later
#include "direct_binding_shadow_abi.h"
#include "metal/state/dxmt9_direct_binding_shadow.hpp"

#include <array>
#include <cstdint>
#include <cstdlib>
#include <cstring>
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
using dxmt9::direct_wire::BufferBindAction;
using dxmt9::direct_wire::DirectBindingShadow;

struct BufferSlotState {
  bool valid = false;
  uint64_t handle = 0;
  uint64_t offset = 0;
  bool operator==(const BufferSlotState&) const = default;
};

struct HandleSlotState {
  bool valid = false;
  uint64_t handle = 0;
  bool operator==(const HandleSlotState&) const = default;
};

struct RasterizerState {
  bool valid = false;
  uint32_t fill = 0;
  uint32_t cull = 0;
  uint32_t depthBiasBits = 0;
  uint32_t slopeBiasBits = 0;
  bool operator==(const RasterizerState&) const = default;
};

struct ViewportState {
  bool valid = false;
  double originX = 0.0;
  double originY = 0.0;
  double width = 0.0;
  double height = 0.0;
  double znear = 0.0;
  double zfar = 1.0;
  bool operator==(const ViewportState&) const = default;
};

struct ScissorState {
  bool valid = false;
  uint64_t x = 0;
  uint64_t y = 0;
  uint64_t width = 0;
  uint64_t height = 0;
  bool operator==(const ScissorState&) const = default;
};

struct EncoderSnapshot {
  uint64_t pso = 0;
  std::array<BufferSlotState, DirectBindingShadow::kConstStages> constants{};
  std::array<BufferSlotState, DirectBindingShadow::kMaxStreams> streams{};
  std::array<HandleSlotState, DirectBindingShadow::kMaxFragSamplers> fragTex{};
  std::array<HandleSlotState, DirectBindingShadow::kMaxVertSamplers> vertTex{};
  std::array<HandleSlotState, DirectBindingShadow::kMaxFragSamplers> fragSamp{};
  std::array<HandleSlotState, DirectBindingShadow::kMaxVertSamplers> vertSamp{};
  RasterizerState rasterizer{};
  ViewportState viewport{};
  ScissorState scissor{};

  void reset() { *this = EncoderSnapshot{}; }
};

bool applyBufferAction(BufferSlotState& metalSlot, BufferSlotState& expectedSlot,
                       BufferBindAction action, uint64_t handle, uint64_t offset,
                       Dxmt9ShadowResult& out) {
  expectedSlot = BufferSlotState{true, handle, offset};
  switch (action) {
    case BufferBindAction::Skip:
      ++out.skip_ops;
      return metalSlot == expectedSlot;
    case BufferBindAction::SetBuffer:
      ++out.set_buffer_ops;
      metalSlot = expectedSlot;
      return true;
    case BufferBindAction::SetOffset:
      ++out.set_offset_ops;
      if (handle == 0u || !metalSlot.valid || metalSlot.handle != handle ||
          metalSlot.handle == 0u) {
        return false;
      }
      metalSlot.offset = offset;
      return metalSlot == expectedSlot;
  }
  return false;
}

bool checkConsistent(const EncoderSnapshot& metalRef, const EncoderSnapshot& expected) {
  if (expected.pso != 0u && metalRef.pso != expected.pso) return false;
  for (size_t i = 0; i < expected.constants.size(); ++i) {
    if (expected.constants[i].valid && metalRef.constants[i] != expected.constants[i]) return false;
  }
  for (size_t i = 0; i < expected.streams.size(); ++i) {
    if (expected.streams[i].valid && metalRef.streams[i] != expected.streams[i]) return false;
  }
  for (size_t i = 0; i < expected.fragTex.size(); ++i) {
    if (expected.fragTex[i].valid && metalRef.fragTex[i] != expected.fragTex[i]) return false;
  }
  for (size_t i = 0; i < expected.vertTex.size(); ++i) {
    if (expected.vertTex[i].valid && metalRef.vertTex[i] != expected.vertTex[i]) return false;
  }
  for (size_t i = 0; i < expected.fragSamp.size(); ++i) {
    if (expected.fragSamp[i].valid && metalRef.fragSamp[i] != expected.fragSamp[i]) return false;
  }
  for (size_t i = 0; i < expected.vertSamp.size(); ++i) {
    if (expected.vertSamp[i].valid && metalRef.vertSamp[i] != expected.vertSamp[i]) return false;
  }
  if (expected.rasterizer.valid && metalRef.rasterizer != expected.rasterizer) return false;
  if (expected.viewport.valid && metalRef.viewport != expected.viewport) return false;
  if (expected.scissor.valid && metalRef.scissor != expected.scissor) return false;
  return true;
}

ViewportState decodeViewport(const Dxmt9ShadowCommand& cmd) {
  const double ox = static_cast<double>(cmd.a & 0x3FFu);
  const double oy = static_cast<double>((cmd.a >> 10) & 0x3FFu);
  const double w = static_cast<double>(1u + (cmd.b & 0xFFFu));
  const double h = static_cast<double>(1u + ((cmd.b >> 12) & 0xFFFu));
  const double zn = static_cast<double>(cmd.c & 0xFFu) / 255.0;
  const double zf = zn + static_cast<double>(1u + (cmd.d & 0xFFu)) / 255.0;
  return ViewportState{true, ox, oy, w, h, zn, zf};
}
}  // namespace

extern "C" Dxmt9ShadowResult dxmt9_ephyra_direct_binding_shadow(const Dxmt9ShadowCommand* commands,
                                                                size_t count) {
  Dxmt9ShadowResult result{};
  if (count > 0 && commands == nullptr) {
    result.error = 1u;
    return result;
  }

  struct AllocGuard {
    bool prevMeasuring;
    AllocGuard() : prevMeasuring(measuring) {
      allocations = 0;
      measuring = true;
    }
    ~AllocGuard() { measuring = prevMeasuring; }
  } guard;

  DirectBindingShadow shadow{};
  EncoderSnapshot metalRef{};
  EncoderSnapshot expected{};
  bool passOpen = false;

  for (size_t i = 0; i < count; ++i) {
    const auto& cmd = commands[i];
    ++result.steps;
    auto fail = [&](uint32_t err = 1u) {
      result.error = err;
      result.failed_step = static_cast<uint32_t>(i);
      result.warm_heap_allocs = allocations;
      return result;
    };

    if (cmd.op == 0u) {
      if (passOpen) return fail();
      shadow.resetPass();
      metalRef.reset();
      expected.reset();
      passOpen = true;
      ++result.passes;
      continue;
    }

    if (!passOpen) return fail();

    switch (cmd.op) {
      case 1u: {
        metalRef.reset();
        expected.reset();
        passOpen = false;
        break;
      }
      case 2u: {
        if (cmd.handle == 0u) return fail();
        expected.pso = cmd.handle;
        if (shadow.decidePsoBind(cmd.handle)) {
          metalRef.pso = cmd.handle;
        } else {
          ++result.skip_ops;
        }
        if (metalRef.pso != expected.pso) return fail(2u);
        break;
      }
      case 3u: {
        const unsigned stage = cmd.slot % static_cast<uint32_t>(DirectBindingShadow::kConstStages);
        const uint64_t effOffset = (cmd.handle != 0u) ? cmd.offset : 0u;
        // Verify null handle never yields SetOffset even with non-zero offset query.
        if (cmd.handle == 0u && cmd.offset != 0u) {
          DirectBindingShadow probe = shadow;
          if (probe.decideConstBind(stage, 0u, cmd.offset) == BufferBindAction::SetOffset) {
            return fail(3u);
          }
        }
        const auto action = shadow.decideConstBind(stage, cmd.handle, effOffset);
        if (!applyBufferAction(metalRef.constants[stage], expected.constants[stage], action,
                               cmd.handle, effOffset, result)) {
          return fail(2u);
        }
        break;
      }
      case 4u: {
        const unsigned slot = cmd.slot % static_cast<uint32_t>(DirectBindingShadow::kMaxStreams);
        const uint64_t effOffset = (cmd.handle != 0u) ? cmd.offset : 0u;
        if (cmd.handle == 0u && cmd.offset != 0u) {
          DirectBindingShadow probe = shadow;
          if (probe.decideStreamBind(slot, 0u, cmd.offset) == BufferBindAction::SetOffset) {
            return fail(3u);
          }
        }
        const auto action = shadow.decideStreamBind(slot, cmd.handle, effOffset);
        if (!applyBufferAction(metalRef.streams[slot], expected.streams[slot], action, cmd.handle,
                               effOffset, result)) {
          return fail(2u);
        }
        break;
      }
      case 5u: {
        if (cmd.handle == 0u) return fail();
        const auto action = shadow.decideStreamBind(0u, cmd.handle, cmd.offset);
        if (!applyBufferAction(metalRef.streams[0], expected.streams[0], action, cmd.handle,
                               cmd.offset, result)) {
          return fail(2u);
        }
        ++result.draws;
        break;
      }
      case 6u: {
        const unsigned slot =
            cmd.slot % static_cast<uint32_t>(DirectBindingShadow::kMaxFragSamplers);
        expected.fragTex[slot] = HandleSlotState{true, cmd.handle};
        if (shadow.decideFragTexBind(slot, cmd.handle)) {
          metalRef.fragTex[slot] = expected.fragTex[slot];
        } else {
          ++result.skip_ops;
        }
        if (metalRef.fragTex[slot] != expected.fragTex[slot]) return fail(2u);
        break;
      }
      case 7u: {
        const unsigned slot =
            cmd.slot % static_cast<uint32_t>(DirectBindingShadow::kMaxVertSamplers);
        expected.vertTex[slot] = HandleSlotState{true, cmd.handle};
        if (shadow.decideVertTexBind(slot, cmd.handle)) {
          metalRef.vertTex[slot] = expected.vertTex[slot];
        } else {
          ++result.skip_ops;
        }
        if (metalRef.vertTex[slot] != expected.vertTex[slot]) return fail(2u);
        break;
      }
      case 8u: {
        const unsigned slot =
            cmd.slot % static_cast<uint32_t>(DirectBindingShadow::kMaxFragSamplers);
        expected.fragSamp[slot] = HandleSlotState{true, cmd.handle};
        if (shadow.decideFragSampBind(slot, cmd.handle)) {
          metalRef.fragSamp[slot] = expected.fragSamp[slot];
        } else {
          ++result.skip_ops;
        }
        if (metalRef.fragSamp[slot] != expected.fragSamp[slot]) return fail(2u);
        break;
      }
      case 9u: {
        const unsigned slot =
            cmd.slot % static_cast<uint32_t>(DirectBindingShadow::kMaxVertSamplers);
        expected.vertSamp[slot] = HandleSlotState{true, cmd.handle};
        if (shadow.decideVertSampBind(slot, cmd.handle)) {
          metalRef.vertSamp[slot] = expected.vertSamp[slot];
        } else {
          ++result.skip_ops;
        }
        if (metalRef.vertSamp[slot] != expected.vertSamp[slot]) return fail(2u);
        break;
      }
      case 10u: {
        expected.rasterizer = RasterizerState{true, cmd.a, cmd.b, cmd.c, cmd.d};
        if (shadow.decideRasterizerBind(cmd.a, cmd.b, cmd.c, cmd.d)) {
          metalRef.rasterizer = expected.rasterizer;
        } else {
          ++result.skip_ops;
        }
        if (metalRef.rasterizer != expected.rasterizer) return fail(2u);
        break;
      }
      case 11u: {
        expected.viewport = decodeViewport(cmd);
        if (shadow.decideViewportBind(expected.viewport.originX, expected.viewport.originY,
                                      expected.viewport.width, expected.viewport.height,
                                      expected.viewport.znear, expected.viewport.zfar)) {
          metalRef.viewport = expected.viewport;
        } else {
          ++result.skip_ops;
        }
        if (metalRef.viewport != expected.viewport) return fail(2u);
        break;
      }
      case 12u: {
        expected.scissor = ScissorState{true, cmd.a, cmd.b, cmd.c, cmd.d};
        if (shadow.decideScissorBind(cmd.a, cmd.b, cmd.c, cmd.d)) {
          metalRef.scissor = expected.scissor;
        } else {
          ++result.skip_ops;
        }
        if (metalRef.scissor != expected.scissor) return fail(2u);
        break;
      }
      case 13u: {
        if (!checkConsistent(metalRef, expected)) return fail(4u);
        ++result.draws;
        break;
      }
      default:
        return fail();
    }
  }

  result.warm_heap_allocs = allocations;
  return result;
}
