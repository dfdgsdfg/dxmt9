#pragma once

#include "dxmt9/core_constants.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <span>
#include <vector>

namespace dxmt9::core {

// Fixed-capacity vertex element list. DOD-flat substitute for the previous
// std::vector<VertexElement>: same observable surface (size/empty/range
// iteration/indexing/initializer-list assignment, equality compares only the
// first `count` elements) but inline storage with a hard cap of
// kMaxVertexElements. Extra elements past the cap are dropped — production
// fixed-function and shader pipelines emit far fewer than this bound.
struct VertexElementArray {
  std::array<VertexElement, kMaxVertexElements> data{};
  u8 count = 0;

  constexpr std::size_t size() const noexcept { return count; }
  constexpr bool empty() const noexcept { return count == 0; }
  static constexpr std::size_t max_size() noexcept { return kMaxVertexElements; }
  constexpr void clear() noexcept {
    data = {};
    count = 0;
  }

  constexpr VertexElement& operator[](std::size_t index) noexcept { return data[index]; }
  constexpr const VertexElement& operator[](std::size_t index) const noexcept {
    return data[index];
  }

  constexpr auto begin() noexcept { return data.begin(); }
  constexpr auto end() noexcept { return data.begin() + count; }
  constexpr auto begin() const noexcept { return data.begin(); }
  constexpr auto end() const noexcept { return data.begin() + count; }
  constexpr auto cbegin() const noexcept { return data.cbegin(); }
  constexpr auto cend() const noexcept { return data.cbegin() + count; }

  constexpr void push_back(const VertexElement& element) noexcept {
    if (count < kMaxVertexElements) {
      data[count++] = element;
    }
  }

  constexpr void assign(std::span<const VertexElement> source) noexcept {
    const std::size_t n = std::min<std::size_t>(source.size(), kMaxVertexElements);
    data = {};
    for (std::size_t i = 0; i < n; ++i) {
      data[i] = source[i];
    }
    count = static_cast<u8>(n);
  }

  VertexElementArray() = default;

  VertexElementArray(std::initializer_list<VertexElement> source) noexcept {
    assign(std::span<const VertexElement>(source.begin(), source.size()));
  }

  VertexElementArray& operator=(std::initializer_list<VertexElement> source) noexcept {
    assign(std::span<const VertexElement>(source.begin(), source.size()));
    return *this;
  }

  VertexElementArray& operator=(const std::vector<VertexElement>& source) noexcept {
    assign(std::span<const VertexElement>(source.data(), source.size()));
    return *this;
  }

  friend constexpr bool operator==(const VertexElementArray& a,
                                   const VertexElementArray& b) noexcept {
    if (a.count != b.count) {
      return false;
    }
    for (u8 i = 0; i < a.count; ++i) {
      if (!(a.data[i] == b.data[i])) {
        return false;
      }
    }
    return true;
  }

  friend bool operator==(const VertexElementArray& a,
                         const std::vector<VertexElement>& b) noexcept {
    if (a.count != b.size()) {
      return false;
    }
    for (u8 i = 0; i < a.count; ++i) {
      if (!(a.data[i] == b[i])) {
        return false;
      }
    }
    return true;
  }

  friend bool operator==(const std::vector<VertexElement>& a,
                         const VertexElementArray& b) noexcept {
    return b == a;
  }
};

struct VertexDeclSnapshot {
  VertexElementArray elements{};
  std::array<StreamBinding, kMaxStreams> streams{};
  u32 fvf = 0;

  friend bool operator==(const VertexDeclSnapshot&, const VertexDeclSnapshot&) = default;
};

struct FlatStateEntry {
  u32 state = 0;
  u32 value = 0;

  friend constexpr bool operator==(const FlatStateEntry&, const FlatStateEntry&) = default;
};

// Sorted, fixed-capacity state-id → value set produced by
// `makeFlatStateSet`. Invariant: `entries[0..count)` is sorted in
// ascending order by `state`; `entries[count..MaxEntries)` is zero-
// initialized. `findFlatState` relies on the sorted prefix to binary
// search in O(log N). Anything that constructs a FlatStateSet without
// going through `makeFlatStateSet` must preserve the same order.
template <std::size_t MaxEntries>
struct FlatStateSet {
  std::array<FlatStateEntry, MaxEntries> entries{};
  u32 count = 0;
  u64 hash = 0;
  bool overflow = false;

  friend constexpr bool operator==(const FlatStateSet&, const FlatStateSet&) = default;
};

using FlatRenderStateSet = FlatStateSet<kMaxFlatRenderStates>;

template <std::size_t MaxEntries>
constexpr const FlatStateEntry* findFlatState(const FlatStateSet<MaxEntries>& set,
                                              u32 state) noexcept {
  const auto* first = set.entries.data();
  const auto* last = first + (set.count <= MaxEntries ? set.count : MaxEntries);
  const auto* hit = std::lower_bound(
      first, last, state,
      [](const FlatStateEntry& entry, u32 needle) noexcept { return entry.state < needle; });
  if (hit == last || hit->state != state) {
    return nullptr;
  }
  return hit;
}

template <std::size_t MaxEntries>
constexpr u32 flatStateOr(const FlatStateSet<MaxEntries>& set, u32 state, u32 fallback) noexcept {
  if (const auto* entry = findFlatState(set, state)) {
    return entry->value;
  }
  return fallback;
}

struct FlatDrawStateKey {
  std::array<Handle, kMaxStreams> streamBuffers{};
  std::array<u32, kMaxStreams> streamOffsets{};
  std::array<u32, kMaxStreams> streamStrides{};
  std::array<u32, kMaxStreams> streamFrequencies{};
  u32 streamMask = 0;
  Handle indexBuffer{};
  u32 vertexElementCount = 0;
  u32 fvf = 0;
  u64 vertexDeclHash = 0;
  ShaderRef::Kind vertexShaderKind = ShaderRef::Kind::None;
  ShaderRef::Kind pixelShaderKind = ShaderRef::Kind::None;
  u64 vertexShaderHash = 0;
  u64 pixelShaderHash = 0;
  u64 vertexConstantsHash = 0;
  u64 pixelConstantsHash = 0;
  std::array<Handle, kMaxTextures> textures{};
  std::array<u32, kMaxTextures> textureLods{};
  u32 textureMask = 0;
  std::array<u64, kMaxTextureStages> textureStageStateHashes{};
  std::array<u64, kMaxSamplers> samplerStateHashes{};
  u32 samplerStateMask = 0;
  u64 renderStateHash = 0;
  std::array<RenderTargetAttachment, kMaxRenderTargets> colorAttachments{};
  RenderTargetAttachment depthStencil{};
  u32 renderTargetMask = 0;
  u64 viewportHash = 0;
  u64 worldViewProjHash = 0;
  u64 ffpBlendWorldViewProjHash = 0;
  u64 textureTransformsHash = 0;
  u32 nonIdentityTextureTransformStageMask = 0;
  u32 clipPlaneMask = 0;
  u64 clipPlanesHash = 0;

  friend constexpr bool operator==(const FlatDrawStateKey&, const FlatDrawStateKey&) = default;
};

using FlatBaseDrawStateSummary = FlatDrawStateKey;

struct FlatDrawStateRecord {
  FlatDrawStateKey key{};
  std::array<Handle, kMaxStreams> streamBuffers{};
  std::array<u32, kMaxStreams> streamOffsets{};
  std::array<u32, kMaxStreams> streamStrides{};
  std::array<u32, kMaxStreams> streamFrequencies{};
  u32 streamMask = 0;
  Handle indexBuffer{};
  std::array<Handle, kMaxTextures> textures{};
  std::array<u32, kMaxTextures> textureLods{};
  u32 textureMask = 0;
  FlatRenderStateSet renderStates{};
  std::array<FlatStateSet<kMaxFlatTextureStageStates>, kMaxTextureStages> textureStageStates{};
  std::array<FlatStateSet<kMaxSamplerStates>, kMaxSamplers> samplerStates{};
  std::array<RenderTargetAttachment, kMaxRenderTargets> colorAttachments{};
  RenderTargetAttachment depthStencil{};
  u32 renderTargetMask = 0;
  ViewportScissor viewport{};
  u64 vertexConstantsHash = 0;
  u64 pixelConstantsHash = 0;
  u64 worldViewProjHash = 0;
  u64 ffpBlendWorldViewProjHash = 0;
  u64 textureTransformsHash = 0;
  u32 nonIdentityTextureTransformStageMask = 0;
  u32 clipPlaneMask = 0;
  u64 clipPlanesHash = 0;

  friend constexpr bool operator==(const FlatDrawStateRecord&,
                                   const FlatDrawStateRecord&) = default;
};

struct DrawShaderLayoutContext {
  VertexDeclSnapshot vertexDecl{};
  ShaderRef vertexShader{};
  ShaderRef pixelShader{};
  u32 clipPlaneMask = 0;

  friend bool operator==(const DrawShaderLayoutContext&, const DrawShaderLayoutContext&) = default;
};

struct FlatDrawStateView {
  const FlatDrawStateRecord* hot = nullptr;
  const DrawShaderLayoutContext* shaderLayout = nullptr;

  constexpr const FlatDrawStateKey& key() const noexcept { return hot->key; }
  constexpr bool hasShaderContext() const noexcept { return shaderLayout != nullptr; }
  constexpr const DrawShaderLayoutContext& shaderContext() const noexcept { return *shaderLayout; }
};

struct DrawBufferBindingSnapshot {
  u64 metalHandle = 0;
  u64 contentsAddress = 0;
  u64 gpuAddress = 0;
  u64 baseOffset = 0;
  u64 byteSize = 0;
  u64 contentRevision = 0;

  constexpr bool valid() const noexcept { return metalHandle != 0; }
};

enum class ChunkBufferBindingCaptureResult : u8 {
  Unsupported,
  Complete,
  MissingRequired,
};

struct ChunkBufferBindingSnapshot {
  Handle buffer{};
  DrawBufferBindingSnapshot snapshot{};
  bool requiresCapturedBacking = false;
};

}  // namespace dxmt9::core
