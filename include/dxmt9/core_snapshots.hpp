#pragma once

#include "dxmt9/core_constants.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <string>
#include <type_traits>
#include <unordered_set>
#include <utility>
#include <vector>

namespace dxmt9::core {

template <std::size_t MaxEntries>
struct StateValueTable {
  struct Entry {
    u32 first = 0;
    u32 second = 0;
  };

  struct ValueRef {
    StateValueTable* table = nullptr;
    u32 key = 0;

    constexpr operator u32() const noexcept { return table ? table->at(key) : 0u; }

    constexpr ValueRef& operator=(u32 value) noexcept {
      if (table) {
        table->set(key, value);
      }
      return *this;
    }

    constexpr ValueRef& operator=(const ValueRef& value) noexcept {
      return *this = static_cast<u32>(value);
    }
  };

  std::array<u32, MaxEntries> values{};
  std::array<u64, (MaxEntries + 63u) / 64u> occupied{};
  std::array<u64, (MaxEntries + 63u) / 64u> dirty{};
  u32 count = 0;
  u64 rollingHash = 0;

  static constexpr bool validKey(u32 key) noexcept { return key < MaxEntries; }

  static constexpr u64 entryHash(u32 key, u32 value) noexcept {
    u64 hash = 1469598103934665603ull;
    hash ^= key;
    hash *= 1099511628211ull;
    hash ^= value;
    hash *= 1099511628211ull;
    return hash;
  }

  static constexpr u64 bit(u32 key) noexcept { return 1ull << (key % 64u); }

  static constexpr std::size_t word(u32 key) noexcept { return key / 64u; }

  constexpr bool contains(u32 key) const noexcept {
    return validKey(key) && (occupied[word(key)] & bit(key)) != 0;
  }

  constexpr bool empty() const noexcept { return count == 0; }

  constexpr std::size_t size() const noexcept { return count; }

  constexpr u32 at(u32 key) const noexcept { return contains(key) ? values[key] : 0u; }

  constexpr u32 valueOr(u32 key, u32 fallback = 0u) const noexcept {
    return contains(key) ? values[key] : fallback;
  }

  constexpr ValueRef operator[](u32 key) noexcept { return ValueRef{.table = this, .key = key}; }

  constexpr u32 operator[](u32 key) const noexcept { return at(key); }

  constexpr void set(u32 key, u32 value) noexcept {
    if (!validKey(key)) {
      return;
    }
    const auto mask = bit(key);
    const auto slot = word(key);
    if ((occupied[slot] & mask) != 0) {
      if (values[key] == value) {
        return;
      }
      rollingHash ^= entryHash(key, values[key]);
    } else {
      occupied[slot] |= mask;
      ++count;
    }
    values[key] = value;
    dirty[slot] |= mask;
    rollingHash ^= entryHash(key, value);
  }

  constexpr void erase(u32 key) noexcept {
    if (!contains(key)) {
      return;
    }
    const auto mask = bit(key);
    const auto slot = word(key);
    rollingHash ^= entryHash(key, values[key]);
    values[key] = 0;
    occupied[slot] &= ~mask;
    dirty[slot] |= mask;
    --count;
  }

  constexpr void clear() noexcept {
    values = {};
    occupied = {};
    dirty = {};
    count = 0;
    rollingHash = 0;
  }

  constexpr void clearDirty() noexcept { dirty = {}; }

  class const_iterator {
  public:
    using value_type = Entry;
    using difference_type = std::ptrdiff_t;
    using iterator_category = std::forward_iterator_tag;

    constexpr const_iterator() = default;
    constexpr const_iterator(const StateValueTable* table, u32 index)
        : table_(table), index_(index) {
      advance();
    }

    constexpr value_type operator*() const noexcept {
      return Entry{.first = index_, .second = table_->values[index_]};
    }

    constexpr const value_type* operator->() const noexcept {
      cached_ = **this;
      return &cached_;
    }

    constexpr const_iterator& operator++() noexcept {
      ++index_;
      advance();
      return *this;
    }

    constexpr bool operator==(const const_iterator& other) const noexcept {
      return table_ == other.table_ && index_ == other.index_;
    }

    constexpr bool operator!=(const const_iterator& other) const noexcept {
      return !(*this == other);
    }

  private:
    constexpr void advance() noexcept {
      if (!table_) {
        return;
      }
      while (index_ < MaxEntries && !table_->contains(index_)) {
        ++index_;
      }
    }

    const StateValueTable* table_ = nullptr;
    u32 index_ = MaxEntries;
    mutable value_type cached_{};
  };

  constexpr const_iterator begin() const noexcept { return const_iterator{this, 0}; }

  constexpr const_iterator end() const noexcept {
    return const_iterator{this, static_cast<u32>(MaxEntries)};
  }

  constexpr const_iterator find(u32 key) const noexcept {
    return contains(key) ? const_iterator{this, key} : end();
  }

  friend constexpr bool operator==(const StateValueTable& a, const StateValueTable& b) noexcept {
    return a.values == b.values && a.occupied == b.occupied && a.count == b.count &&
           a.rollingHash == b.rollingHash;
  }
};

using RenderStateTable = StateValueTable<kMaxStateSlots>;
using TextureStageStateTable = StateValueTable<kMaxTextureStageStates>;
using SamplerStateTable = StateValueTable<kMaxSamplerStates>;

struct TextureBinding {
  Handle handle{};
  u32 lod = 0;
  StateValueTable<kMaxTextureStageStates> stageStates{};

  friend bool operator==(const TextureBinding&, const TextureBinding&) = default;
};

struct SamplerSnapshot {
  StateValueTable<kMaxSamplerStates> states{};

  friend bool operator==(const SamplerSnapshot&, const SamplerSnapshot&) = default;
};

template <size_t FloatCount>
struct ShaderConstantSnapshot {
  std::array<std::array<f32, 4>, FloatCount> float4{};
  std::array<std::array<i32, 4>, kMaxIntegerConstants> int4{};
  std::array<bool, kMaxBoolConstants> bools{};

  friend bool operator==(const ShaderConstantSnapshot&, const ShaderConstantSnapshot&) = default;
};

using VertexShaderConstants = ShaderConstantSnapshot<kMaxVertexConstants>;
using PixelShaderConstants = ShaderConstantSnapshot<kMaxPixelConstants>;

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

struct RenderTargetSnapshot {
  std::array<RenderTargetAttachment, kMaxRenderTargets> color{};
  RenderTargetAttachment depthStencil{};
};

struct RenderStateSnapshot {
  StateValueTable<kMaxStateSlots> values{};

  friend bool operator==(const RenderStateSnapshot&, const RenderStateSnapshot&) = default;
};

struct TransformTable {
  struct Entry {
    u32 first = 0;
    Matrix4x4 second{};
  };

  struct ValueRef {
    TransformTable* table = nullptr;
    u32 key = 0;

    ValueRef& operator=(const Matrix4x4& value) noexcept {
      if (table) {
        table->set(key, value);
      }
      return *this;
    }

    ValueRef& operator=(const ValueRef& value) noexcept {
      return *this = static_cast<Matrix4x4>(value);
    }

    operator Matrix4x4() const noexcept {
      return table ? table->valueOr(key, Matrix4x4{}) : Matrix4x4{};
    }
  };

  std::array<Matrix4x4, kMaxTransformSlots> values{};
  std::array<u64, (kMaxTransformSlots + 63u) / 64u> occupied{};
  std::array<u64, (kMaxTransformSlots + 63u) / 64u> dirty{};
  u32 count = 0;
  u64 rollingHash = 0;

  static constexpr bool validKey(u32 key) noexcept { return key < kMaxTransformSlots; }

  static constexpr u64 bit(u32 key) noexcept { return 1ull << (key % 64u); }

  static constexpr std::size_t word(u32 key) noexcept { return key / 64u; }

  static u64 matrixHash(const Matrix4x4& matrix) noexcept {
    u64 hash = 1469598103934665603ull;
    for (f32 value : matrix.m) {
      hash ^= static_cast<u64>(std::bit_cast<u32>(value));
      hash *= 1099511628211ull;
    }
    return hash;
  }

  static u64 entryHash(u32 key, const Matrix4x4& value) noexcept {
    u64 hash = 1469598103934665603ull;
    hash ^= key;
    hash *= 1099511628211ull;
    hash ^= matrixHash(value);
    hash *= 1099511628211ull;
    return hash;
  }

  bool contains(u32 key) const noexcept {
    return validKey(key) && (occupied[word(key)] & bit(key)) != 0;
  }

  bool empty() const noexcept { return count == 0; }

  std::size_t size() const noexcept { return count; }

  const Matrix4x4& at(u32 key) const noexcept { return values[key]; }

  Matrix4x4 valueOr(u32 key, const Matrix4x4& fallback) const noexcept {
    return contains(key) ? values[key] : fallback;
  }

  ValueRef operator[](u32 key) noexcept { return ValueRef{.table = this, .key = key}; }

  Matrix4x4 operator[](u32 key) const noexcept { return contains(key) ? values[key] : Matrix4x4{}; }

  void set(u32 key, const Matrix4x4& value) noexcept {
    if (!validKey(key)) {
      return;
    }
    const auto mask = bit(key);
    const auto slot = word(key);
    if ((occupied[slot] & mask) != 0) {
      if (values[key] == value) {
        return;
      }
      rollingHash ^= entryHash(key, values[key]);
    } else {
      occupied[slot] |= mask;
      ++count;
    }
    values[key] = value;
    dirty[slot] |= mask;
    rollingHash ^= entryHash(key, value);
  }

  void erase(u32 key) noexcept {
    if (!contains(key)) {
      return;
    }
    const auto mask = bit(key);
    const auto slot = word(key);
    rollingHash ^= entryHash(key, values[key]);
    values[key] = {};
    occupied[slot] &= ~mask;
    dirty[slot] |= mask;
    --count;
  }

  void clear() noexcept {
    values = {};
    occupied = {};
    dirty = {};
    count = 0;
    rollingHash = 0;
  }

  void clearDirty() noexcept { dirty = {}; }

  class const_iterator {
  public:
    using value_type = Entry;
    using difference_type = std::ptrdiff_t;
    using iterator_category = std::forward_iterator_tag;

    const_iterator() = default;
    const_iterator(const TransformTable* table, u32 index) : table_(table), index_(index) {
      advance();
    }

    value_type operator*() const noexcept {
      return Entry{.first = index_, .second = table_->values[index_]};
    }

    const value_type* operator->() const noexcept {
      cached_ = **this;
      return &cached_;
    }

    const_iterator& operator++() noexcept {
      ++index_;
      advance();
      return *this;
    }

    bool operator==(const const_iterator& other) const noexcept {
      return table_ == other.table_ && index_ == other.index_;
    }

    bool operator!=(const const_iterator& other) const noexcept { return !(*this == other); }

  private:
    void advance() noexcept {
      if (!table_) {
        return;
      }
      while (index_ < kMaxTransformSlots && !table_->contains(index_)) {
        ++index_;
      }
    }

    const TransformTable* table_ = nullptr;
    u32 index_ = kMaxTransformSlots;
    mutable value_type cached_{};
  };

  const_iterator begin() const noexcept { return const_iterator{this, 0}; }

  const_iterator end() const noexcept { return const_iterator{this, kMaxTransformSlots}; }

  const_iterator find(u32 key) const noexcept {
    return contains(key) ? const_iterator{this, key} : end();
  }

  friend bool operator==(const TransformTable& a, const TransformTable& b) noexcept {
    return a.values == b.values && a.occupied == b.occupied && a.count == b.count &&
           a.rollingHash == b.rollingHash;
  }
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
