#pragma once

#include "dxmt9/assert.hpp"
#include "dxmt9/core_constants.hpp"
#include "dxmt9/core_low4gb_backing.hpp"
#include "dxmt9/query_end_marker.hpp"
#include "dxmt9/query_occlusion.hpp"
#include "dxmt9/query_poll_snapshot.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <type_traits>
#include <unordered_set>
#include <utility>
#include <vector>

namespace dxmt9 {
class PresentOutput;
struct PresentOutputTarget;
class PresentMirrorTicket;
class CommandQueue;
}  // namespace dxmt9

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
  // Opaque lease on the concrete rename-ring entry. The upper runtime owns
  // the token type; keeping this shared reference in RawCommandChunk makes
  // the pool reject that backing as a rename target until raw replay ends.
  std::shared_ptr<void> backingResidency;
  bool requiresCapturedBacking = false;
};

namespace fixture {

// Fixture/offline draw shape kept out of production draw submission. Runtime
// code should use CanonicalDrawState + DrawParam spans instead.
struct DrawDesc {
  PrimitiveType primitiveType = PrimitiveType::TriangleList;
  u32 primitiveCount = 0;
  u32 startVertex = 0;
  i32 baseVertexIndex = 0;
  u32 startIndex = 0;
  Handle indexBuffer{};
  IndexType indexType = IndexType::UInt16;
  VertexDeclSnapshot vertexDecl{};
  std::array<u32, kMaxStreams> streamFrequencies = [] {
    std::array<u32, kMaxStreams> frequencies{};
    frequencies.fill(1);
    return frequencies;
  }();
  ShaderRef vertexShader{};
  ShaderRef pixelShader{};
  VertexShaderConstants vsConst{};
  PixelShaderConstants psConst{};
  std::array<TextureBinding, kMaxTextures> textures{};
  std::array<SamplerSnapshot, kMaxSamplers> samplers{};
  RenderStateSnapshot rs{};
  RenderTargetSnapshot rts{};
  ViewportScissor viewport{};
  Matrix4x4 worldViewProj{};
  Matrix4x4 ffpView{};
  Matrix4x4 ffpWorldView{};
  Matrix4x4 ffpNormalMatrix{};
  Material material{};
  std::array<Light, kMaxLights> lights{};
  std::array<Matrix4x4, 4> ffpBlendWorldViewProj{};
  std::array<Matrix4x4, 4> ffpBlendWorldView{};
  std::array<Matrix4x4, 4> ffpBlendNormalMatrix{};
  std::array<Matrix4x4, kMaxTextureStages> textureTransforms{};
  u32 clipPlaneMask = 0;
  std::array<ClipPlane, kMaxClipPlanes> clipPlanes{};
  std::vector<u8> userVertexData;
  std::vector<u8> userIndexData;
};

}  // namespace fixture

class Device;
class Buffer;
class Texture;
class Surface;
class Query;
class SwapChain;

struct BufferRangeUploadSpec {
  u64 handleValue = 0;
  u64 dstOffset = 0;
  u32 srcOffset = 0;
  u32 size = 0;
  u32 flags = 0;
};

class BackendDevice {
public:
  using DeviceLostObserver = std::function<void(bool)>;
  using PresentationStatusObserver = std::function<void(bool)>;

  virtual ~BackendDevice() = default;

  // Resource CRUD: all default to no-op returning empty handles. Production
  // routes through dxmt9::Device (DeviceImpl implements these against the
  // dxmt9::resources::Pool it owns). BackendDevice-side overrides remain
  // only on MockBackendDevice for tests that assert on BackendDevice
  // behavior directly.
  virtual BufferHandle createBuffer(const BufferDesc& desc) {
    (void)desc;
    return {};
  }
  virtual TextureHandle createTexture(const TextureDesc& desc) {
    (void)desc;
    return {};
  }
  virtual SurfaceHandle createSurface(const SurfaceDesc& desc) {
    (void)desc;
    return {};
  }
  virtual SurfaceHandle createSurfaceForTexture(TextureHandle texture, u32 level,
                                                const SurfaceDesc& desc) {
    (void)texture;
    (void)level;
    (void)desc;
    return {};
  }
  virtual void destroyBuffer(BufferHandle handle) { (void)handle; }
  virtual void destroyTexture(TextureHandle handle) { (void)handle; }
  virtual void destroySurface(SurfaceHandle handle) { (void)handle; }
  virtual void* mapBuffer(BufferHandle handle, u32 flags) {
    (void)handle;
    (void)flags;
    return nullptr;
  }
  virtual void unmapBuffer(BufferHandle handle) { (void)handle; }
  virtual void uploadBufferData(BufferHandle handle, std::span<const u8> bytes) {
    (void)handle;
    (void)bytes;
  }
  // Upload a bounded byte range into a buffer. The complete shadow is passed
  // so legacy backends can safely retain their full-upload behavior; the
  // production device consumes only [offset, offset + byteCount).
  virtual void uploadBufferDataRange(BufferHandle handle, std::span<const u8> fullBytes, u64 offset,
                                     u64 byteCount) {
    (void)offset;
    (void)byteCount;
    uploadBufferData(handle, fullBytes);
  }
  virtual void uploadBufferDataSlice(BufferHandle handle, u64 offset,
                                     std::span<const u8> rangeBytes) {
    (void)handle;
    (void)offset;
    (void)rangeBytes;
  }
  virtual bool uploadBufferDataRanges(std::span<const BufferRangeUploadSpec> ranges,
                                      std::span<const u8> data) {
    for (const auto& range : ranges) {
      if (range.srcOffset > data.size() || range.size > data.size() - range.srcOffset) {
        return false;
      }
      uploadBufferDataSlice(BufferHandle{range.handleValue}, range.dstOffset,
                            data.subspan(range.srcOffset, range.size));
    }
    return true;
  }
  virtual void uploadTextureLevel(TextureHandle handle, u32 level, u32 width, u32 height, u32 depth,
                                  u32 pitch, u32 slicePitch, std::span<const u8> bytes) {
    (void)handle;
    (void)level;
    (void)width;
    (void)height;
    (void)depth;
    (void)pitch;
    (void)slicePitch;
    (void)bytes;
  }
  virtual bool supportsManagedTextureMirrorRelease() const noexcept { return false; }
  virtual bool readbackManagedTextureLevel(TextureHandle handle, u32 level, u32 width, u32 height,
                                           u32 depth, u32 pitch, u32 slicePitch,
                                           std::span<u8> dst) {
    (void)handle;
    (void)level;
    (void)width;
    (void)height;
    (void)depth;
    (void)pitch;
    (void)slicePitch;
    (void)dst;
    return false;
  }
  virtual void submitClear(const ClearDesc& desc) { (void)desc; }
  virtual void submitSurfaceCopy(const SurfaceCopyDesc& desc) { (void)desc; }
  virtual void submitStretchRect(const StretchRectDesc& desc) { (void)desc; }
  virtual void submitReadback(const ReadbackDesc& desc) { (void)desc; }
  virtual void submitColorFill(const ColorFillDesc& desc) { (void)desc; }
  virtual void submitDepthResolve(const DepthResolveDesc& desc) { (void)desc; }
  virtual void submitGenerateMipmaps(const GenerateMipmapsDesc& desc) { (void)desc; }
  virtual void present(const SwapDesc& desc) { (void)desc; }
  virtual void setDeviceLostObserver(DeviceLostObserver observer) { (void)observer; }
  virtual void setPresentationStatusObserver(PresentationStatusObserver observer) {
    (void)observer;
  }
  virtual void setMaxFrameLatency(u32 latency) { (void)latency; }
  virtual HResult waitForVBlank(const SwapDesc& desc) {
    (void)desc;
    return D3D_OK;
  }
  virtual bool readbackSurface(const ReadbackDesc& desc, ReadbackPixels& pixels) {
    (void)desc;
    (void)pixels;
    return false;
  }
  virtual void flush() {}
};

struct DeviceState;

// Canonical FFP variant-key builders. Determinism contract: for any
// `DeviceState` value `s`, repeated invocations `makeFfpVertexKey(s)` /
// `makeFfpPixelKey(s)` produce keys whose member bytes and `hash` are
// equal, and whose `operator==` returns true. Conversely, any single
// D3D9 render-state / texture-stage-state bit that the key reads MUST
// flip the resulting key to compare unequal — otherwise PSO cache lookups
// would silently merge unrelated shader variants. See the comments on
// `FfpVertexKey` / `FfpPixelKey` in `core_constants.hpp`. Implementation
// lives in `src/d3d9/core/core_ffp_keys.cpp`; regression-guarded by
// `tests/native/core/core_ffp_state_key_spec.cpp` and
// `tests/native/backend/ffp_key_determinism_spec.cpp`.
FfpVertexKey makeFfpVertexKey(const DeviceState& state);
FfpPixelKey makeFfpPixelKey(const DeviceState& state);

namespace fixture {

FlatDrawStateKey makeFlatDrawStateKey(const DrawDesc& desc);
FlatDrawStateRecord makeFlatDrawStateRecord(const DrawDesc& desc);
DrawShaderLayoutContext makeDrawShaderLayoutContext(const DrawDesc& desc);

}  // namespace fixture

struct DeviceState {
  Viewport viewport{};
  Rect scissorRect{};
  bool scissorEnabled = false;
  RenderStateTable renderStates;
  std::array<TextureStageStateTable, kMaxTextureStages> textureStageStates{};
  std::array<SamplerStateTable, kMaxSamplers> samplerStates{};
  TransformTable transforms;
  std::array<Light, kMaxLights> lights{};
  std::array<bool, kMaxLights> lightEnabled{};
  Material material{};
  std::array<std::shared_ptr<Buffer>, kMaxStreams> streamBuffers{};
  std::array<u32, kMaxStreams> streamOffsets{};
  std::array<u32, kMaxStreams> streamStrides{};
  std::array<u32, kMaxStreams> streamFrequencies = [] {
    std::array<u32, kMaxStreams> frequencies{};
    frequencies.fill(1);
    return frequencies;
  }();
  std::shared_ptr<Buffer> indexBuffer;
  IndexType indexType = IndexType::UInt16;
  VertexDeclSnapshot vertexDecl{};
  u32 fvf = 0;
  ShaderRef vertexShader{};
  ShaderRef pixelShader{};
  VertexShaderConstants vsConst{};
  PixelShaderConstants psConst{};
  std::array<std::shared_ptr<Texture>, kMaxTextures> textures{};
  std::array<RenderTargetAttachment, kMaxRenderTargets> renderTargets{};
  RenderTargetAttachment depthStencil{};
  std::array<ClipPlane, kMaxClipPlanes> clipPlanes{};
  bool inScene = false;

  void reset();
};

class Buffer {
public:
  Buffer(std::shared_ptr<Device> owner, BufferHandle handle, BufferDesc desc);
  ~Buffer();

  Buffer(const Buffer&) = delete;
  Buffer& operator=(const Buffer&) = delete;

  BufferHandle handle() const noexcept { return handle_; }
  const BufferDesc& desc() const noexcept { return desc_; }
  bool valid() const noexcept { return valid_; }
  std::shared_ptr<Device> device() const noexcept { return owner_.lock(); }
  LockedRegion lock(u64 offset, u64 size, u32 flags);
  void unlock(bool upload = true);
  bool canDirectUnlockRange(size_t rangeSize) const noexcept;
  void unlockDirectRange(std::span<const u8> writtenRange);
  void invalidate();
  std::span<const u8> bytes() const noexcept { return storage_; }

  // R-BACK-44.2 — the Managed mutation-offload transaction needs the live lock
  // extent to stage the exact dirty span, and it must still be readable AFTER
  // the transaction's staging step because lock-state clearing on every layer is
  // deferred until the task is committed. These are plain reads of the same
  // fields `unlock()` consumes; they are meaningful only while `locked()`.
  bool locked() const noexcept { return locked_; }
  u64 lockedOffset() const noexcept { return lockedOffset_; }
  u64 lockedSize() const noexcept { return lockedSize_; }
  u32 lockedFlags() const noexcept { return lockedFlags_; }
  const std::shared_ptr<dxmt9::Device>& backend() const noexcept { return backend_; }

  // R-BACK-44.2 step 3's tail: the same unmap + lock-state clearing `unlock()`
  // performs, with the byte materialization omitted because a committed
  // mutation task now owns it. Split out rather than expressed as
  // `unlock(false)` because that spelling means "read-only lock, nothing to
  // publish", and this one means "the publish is queued".
  void finishDeferredUnlock();

private:
  friend class Device;

  std::weak_ptr<Device> owner_;
  std::shared_ptr<dxmt9::Device> backend_;
  BufferHandle handle_{};
  BufferDesc desc_{};
  std::vector<u8> storage_;
  bool valid_ = true;
  bool locked_ = false;
  u64 lockedOffset_ = 0;
  u64 lockedSize_ = 0;
  u32 lockedFlags_ = 0;
};

class Texture : public std::enable_shared_from_this<Texture> {
public:
  Texture(std::shared_ptr<Device> owner, TextureHandle handle, TextureDesc desc);
  ~Texture();

  Texture(const Texture&) = delete;
  Texture& operator=(const Texture&) = delete;

  TextureHandle handle() const noexcept { return handle_; }
  const TextureDesc& desc() const noexcept { return desc_; }
  bool valid() const noexcept { return valid_; }
  u32 lod() const noexcept { return lod_; }
  std::shared_ptr<Device> device() const noexcept { return owner_.lock(); }
  u32 levelCount() const noexcept;
  u32 setLod(u32 lod);
  u32 subresourceCount() const noexcept { return static_cast<u32>(levels_.size()); }
  u32 mipLevelForSubresource(u32 subresource) const noexcept;
  LockedRegion lockRect(u32 subresource, const Rect* rect, u32 flags);
  LockedRegion lockRectDeferredBacking(u32 subresource, u32 flags);
  void unlockRect(u32 subresource);
  void unlockRectDeferred(u32 subresource);
  struct InlineUploadData {
    u32 width = 0;
    u32 height = 0;
    u32 depth = 1;
    u32 pitch = 0;
    u32 slicePitch = 0;
    std::span<const u8> bytes{};
  };

  void finishOffloadedUnlock(u32 subresource);
  std::optional<InlineUploadData> prepareInlineUpload(u32 subresource) const;
  std::optional<InlineUploadData> prepareDirectShadowInlineUpload(
      u32 subresource, const u8* shadowPtr, std::size_t shadowSize, u32 shadowRowBytes,
      u32 shadowPitch, u32 shadowRows, u32 shadowSlices, u32 shadowSlicePitch);
  void releaseCpuMirrorIfEligible(u32 subresource);
  void markExternalGpuUpload(u32 subresource);
  void unlockRectReadOnly(u32 subresource);
  std::shared_ptr<Surface> surfaceLevel(u32 subresource);
  std::span<const u8> levelBytes(u32 subresource) const;
  bool isLevelAllocated(u32 subresource) const noexcept;
  std::size_t levelExpectedByteSize(u32 subresource) const noexcept;
  std::uint8_t* ensureAndGetLevelData(u32 subresource);
  bool isLevelLow4GBPromoted(u32 subresource) const noexcept;
  u8 levelLockCount(u32 subresource) const noexcept;
  bool tryPromoteLevelToLow4GB(u32 subresource, std::size_t minCapacityBytes, bool preserveBytes,
                               std::size_t budgetCapBytes = low4GBTextureBackingBudgetBytes(),
                               Low4GBBackingBudget* budgetOverride = nullptr) noexcept;
  void fillColor(u32 subresource, const Rect* rect, ColorRGBA color);
  void fillColor(const Rect* rect, ColorRGBA color);
  void copyFrom(const Texture& src);
  HResult generateMipSubLevels();
  HResult enqueueGenerateMipSubLevels();
  void invalidate();

private:
  friend class Device;

  struct LevelStorage {
    u32 width = 0;
    u32 height = 0;
    u32 depth = 1;
    u32 pitch = 0;
    u32 slicePitch = 0;
    std::size_t expectedByteSize = 0;
    mutable LevelByteStorage bytes;
    u8 lockCount = 0;
    bool dirty = false;
    mutable bool cpuMirrorReleased = false;
  };

  std::weak_ptr<Device> owner_;
  std::shared_ptr<dxmt9::Device> backend_;
  TextureHandle handle_{};
  TextureDesc desc_{};
  std::vector<LevelStorage> levels_;
  std::vector<std::weak_ptr<Surface>> surfaces_;
  u32 lod_ = 0;
  bool valid_ = true;
  bool locked_ = false;

  void ensureLevelHydrated(u32 subresource, bool discardContents) const;
  void ensureLevelAllocated(u32 subresource) const;
  void syncLevelToBackend(u32 level);
};

class Surface : public std::enable_shared_from_this<Surface> {
public:
  enum class ContainerKind {
    None,
    Texture,
    Device,
  };

  Surface(std::shared_ptr<Device> owner, SurfaceHandle handle, SurfaceDesc desc);
  Surface(std::shared_ptr<Device> owner, SurfaceHandle handle, std::shared_ptr<Texture> texture,
          u32 level);
  ~Surface();

  Surface(const Surface&) = delete;
  Surface& operator=(const Surface&) = delete;

  SurfaceHandle handle() const noexcept { return handle_; }
  const SurfaceDesc& desc() const noexcept { return desc_; }
  bool valid() const noexcept {
    if (!valid_) {
      return false;
    }
    if (containerKind_ == ContainerKind::Texture) {
      auto texture = textureContainer_.lock();
      return texture && texture->valid();
    }
    return true;
  }
  ContainerKind containerKind() const noexcept { return containerKind_; }
  // R-FORMAT-12: a D3DFMT_NULL render target is colorless — it carries no
  // color backing storage and the backend render pass omits its color
  // attachment, leaving the depth/stencil attachment as the effective
  // target. Derived purely from the surface format so the marker stays in
  // lockstep with classification (Format::NullRt) at zero storage cost.
  bool isNullRenderTarget() const noexcept { return desc_.format == Format::NullRt; }
  // Bytes of CPU-side color backing allocated for a device-owned surface.
  // Zero for a NULL render target (no color storage) and for any
  // texture-container surface (the container owns the bytes). Exposed for
  // the colorless-RT contract test.
  std::size_t colorBackingByteSize() const noexcept { return standaloneBytes_.size(); }
  u32 multiSampleCount() const noexcept { return dxmt9::core::sampleCount(desc_.multiSampleType); }
  std::shared_ptr<Texture> textureContainer() const noexcept { return textureContainer_.lock(); }
  std::shared_ptr<Device> deviceContainer() const noexcept { return owner_.lock(); }
  u32 level() const noexcept { return level_; }
  bool isStandaloneLow4GBPromoted() const noexcept;
  u8 standaloneLockCount() const noexcept { return standaloneLockCount_; }
  bool tryPromoteStandaloneToLow4GB(std::size_t minCapacityBytes, bool preserveBytes,
                                    std::size_t budgetCapBytes = low4GBTextureBackingBudgetBytes(),
                                    Low4GBBackingBudget* budgetOverride = nullptr) noexcept;
  LockedRegion lockRect(const Rect* rect, u32 flags);
  void unlockRect();
  void unlockRectReadOnly();
  void fillColor(const Rect* rect, ColorRGBA color);
  void copyFrom(const Surface& src);
  void invalidate();

private:
  friend class Device;

  void ensureStandaloneBytes();
  std::weak_ptr<Device> owner_;
  std::shared_ptr<dxmt9::Device> backend_;
  std::weak_ptr<Texture> textureContainer_;
  SurfaceHandle handle_{};
  SurfaceDesc desc_{};
  u32 level_ = 0;
  ContainerKind containerKind_ = ContainerKind::None;
  bool valid_ = true;
  LevelByteStorage standaloneBytes_;
  u32 standalonePitch_ = 0;
  u8 standaloneLockCount_ = 0;
  bool locked_ = false;
};

class Query : public std::enable_shared_from_this<Query> {
public:
  explicit Query(QueryType type);
  ~Query();

  Query(const Query&) = delete;
  Query& operator=(const Query&) = delete;

  QueryType type() const noexcept { return type_; }
  void begin(u64 sequenceId);
  void end(u64 sequenceId);
  void resolve(u64 value);
  bool resolved() const noexcept { return resolvedValue_.has_value(); }
  std::optional<u64> resolvedValue() const noexcept { return resolvedValue_; }
  u64 issuedSequenceId() const noexcept { return issuedSequenceId_; }
  u64 identity() const noexcept { return identity_; }
  u64 issueOrdinal() const noexcept { return issueOrdinal_; }
  u64 issueDeviceEpoch() const noexcept { return issueDeviceEpoch_; }
  query::Fence backendFence() const noexcept { return backendFence_.snapshot(); }
  std::optional<query::WriterIdentity> backendMarkerOwner() const noexcept {
    return backendFence_.marker
               ? std::optional<query::WriterIdentity>(backendFence_.marker->owner())
               : std::nullopt;
  }
  bool deferredBackendFence() const noexcept { return bool(backendFence_.marker); }
  void setTimestampResult(query::TimestampResultRef ts) noexcept {
    timestampResult_ = std::move(ts);
  }
  HRESULT getData(void* output, size_t size, u32 flags, u64 completedSequenceId) const;

private:
  friend class Device;
  QueryType type_;
  u64 identity_ = 0;
  u64 issueOrdinal_ = 0;
  u64 issueDeviceEpoch_ = 0;
  query::EndReceipt backendFence_{};
  std::shared_ptr<query::OcclusionResult> occlusionResult_;
  query::TimestampResultRef timestampResult_;
  bool failedIssue_ = false;
  u64 issuedSequenceId_ = 0;
  bool active_ = false;
  std::optional<u64> resolvedValue_;
};

class SwapChain : public std::enable_shared_from_this<SwapChain> {
public:
  SwapChain(std::shared_ptr<Device> owner, SwapChainHandle handle, PresentParameters params,
            std::shared_ptr<Surface> backBuffer, std::shared_ptr<Surface> depthStencil);
  ~SwapChain();

  SwapChain(const SwapChain&) = delete;
  SwapChain& operator=(const SwapChain&) = delete;

  SwapChainHandle handle() const noexcept { return handle_; }
  const PresentParameters& params() const noexcept { return params_; }
  std::shared_ptr<Surface> backBuffer() const noexcept { return backBuffer_; }
  std::shared_ptr<Surface> depthStencilSurface() const noexcept { return depthStencilSurface_; }
  std::shared_ptr<Device> device() const noexcept { return owner_.lock(); }
  bool displaySyncEnabled() const noexcept;
  void resize(const PresentParameters& params);
  HResult present(std::shared_ptr<dxmt9::Device> device, const SwapDesc& desc);

  // Queue-local opaque binding registered by WSI adoption. Zero when
  // no Presenter could be constructed (test path / hwnd=0). Travels on
  // core::SwapDesc; the unix-side CommandQueue resolves it back to a
  // Presenter* (and any pending drawable token). The value snapshot is safe
  // to use after this call: replacement invalidates its registry generation,
  // so a late consumer resolves it to nullptr rather than a freed Presenter.
  PresentId snapshotPresentId() const noexcept;

  // Cold Render Tape mirror operations are serialized with Presenter
  // replacement. Never expose the owning raw Presenter pointer to callers.
  bool reservePresentMirror(const dxmt9::PresentOutputTarget& target,
                            std::shared_ptr<dxmt9::PresentMirrorTicket> ticket) noexcept;
  void cancelPresentMirror(const std::shared_ptr<dxmt9::PresentMirrorTicket>& ticket) noexcept;

  // Installs a typed cold-path output target for provider identity replay.
  // Existing queue binding and Presenter encode semantics remain in use.
  bool installPresentOutput(std::shared_ptr<dxmt9::PresentOutput> output) noexcept;
  void restoreWindowPresenter() noexcept;
  HResult adoptWsiSurface(u32 protocol, u64 hwnd, u64 surfaceToken, u64 layerToken) noexcept;
  HResult teardownWsiSurface() noexcept;

private:
  std::unique_ptr<dxmt9::Presenter> makeWindowPresenter(u32 protocol, u64 hwnd, u64 layerToken,
                                                        HResult& failure) const noexcept;
  std::shared_ptr<dxmt9::Device> lockUpperDevice() const noexcept;
  void unregisterPresenter();

  std::weak_ptr<Device> owner_;
  // Kept separately so SwapChain member destruction can unregister before
  // the upper queue dies even after owner_.lock() stops succeeding while the
  // owning core::Device destructor is already running.
  std::weak_ptr<dxmt9::Device> upperDevice_;
  SwapChainHandle handle_{};
  PresentParameters params_{};
  std::shared_ptr<Surface> backBuffer_;
  std::shared_ptr<Surface> depthStencilSurface_;
  std::unique_ptr<dxmt9::Presenter> presenter_{};
  PresentId presentId_{};
  u32 wsiProtocol_ = 0u;
  u64 wsiHwnd_ = 0u;
  u64 wsiLayerToken_ = 0u;
  mutable std::mutex wsiMutex_;
};

class Device : public std::enable_shared_from_this<Device> {
public:
  Device(AdapterInfo adapter, BackendLimits limits, PresentParameters params, u32 behaviorFlags,
         std::shared_ptr<dxmt9::Device> upperDevice = {}, bool extendedDevice = false);
  ~Device();

  Device(const Device&) = delete;
  Device& operator=(const Device&) = delete;

  const AdapterInfo& adapter() const noexcept { return adapter_; }
  const BackendLimits& limits() const noexcept { return limits_; }
  const DeviceCaps& caps() const noexcept { return caps_; }
  const DeviceState& state() const noexcept { return state_; }
  DeviceState& mutableState() noexcept { return state_; }
  DeviceState& mutableShaderConstantsState() noexcept { return state_; }
  DeviceState& mutableVertexShaderConstantsState() noexcept { return state_; }
  DeviceState& mutablePixelShaderConstantsState() noexcept { return state_; }
  DeviceState& mutableVertexShaderFloatConstantsState(u32, u32) noexcept { return state_; }
  DeviceState& mutableVertexShaderIntConstantsState(u32, u32) noexcept { return state_; }
  DeviceState& mutableVertexShaderBoolConstantsState(u32, u32) noexcept { return state_; }
  DeviceState& mutablePixelShaderFloatConstantsState(u32, u32) noexcept { return state_; }
  DeviceState& mutablePixelShaderIntConstantsState(u32, u32) noexcept { return state_; }
  DeviceState& mutablePixelShaderBoolConstantsState(u32, u32) noexcept { return state_; }
  const PresentParameters& presentParameters() const noexcept { return presentParameters_; }
  // Transitional accessor — returns the cached upper-device ptr, which
  // exposes both resource-ops + submit/present now (via the dxmt9::Device
  // interface promoted in Step 2a/2b). Name kept for back-compat; will be
  // renamed to upperDevice() once all call sites migrate.
  std::shared_ptr<dxmt9::Device> backend() const noexcept { return backend_; }

  [[nodiscard]] std::shared_ptr<Buffer> createBuffer(const BufferDesc& desc);
  [[nodiscard]] std::shared_ptr<Texture> createTexture(const TextureDesc& desc);
  [[nodiscard]] std::shared_ptr<Surface> createSurface(const SurfaceDesc& desc);
  [[nodiscard]] std::shared_ptr<Buffer> openSharedBuffer(const std::shared_ptr<Buffer>& source);
  [[nodiscard]] std::shared_ptr<Texture> openSharedTexture(const std::shared_ptr<Texture>& source);
  [[nodiscard]] std::shared_ptr<Surface> openSharedSurface(const std::shared_ptr<Surface>& source);
  [[nodiscard]] std::shared_ptr<Query> createQuery(QueryType type);
  [[nodiscard]] std::shared_ptr<SwapChain> createAdditionalSwapChain(
      const PresentParameters& params);
  std::shared_ptr<SwapChain> swapChain(size_t index = 0) const;
  size_t swapChainCount() const noexcept { return swapChains_.size(); }
  HResult testCooperativeLevel() const;
  HResult checkDeviceState() const;
  HResult resetEx(const PresentParameters& params, const DisplayModeEx* fullscreenMode = nullptr);
  HResult presentEx(const Rect* sourceRect = nullptr, const Rect* destRect = nullptr,
                    Handle destinationWindowOverride = {}, const void* dirtyRegion = nullptr,
                    u32 flags = 0);
  // R-BACK-2.51(g) — consumed (read + reset to false) by the very next
  // presentEx() call, which stamps it onto that call's snapshotted
  // SwapDesc::pacedByPresentOrdinal. The D3D9 chunk-replay path
  // (device_c_chunk_replay.cpp's D9C_COMMAND_RECORD_PRESENT case) calls
  // this immediately before dispatching a Present record whose ordinal
  // pacing already ran via dxmt9::Device::waitPresentOrdinalBoundary, so
  // CommandQueue::submitPresent knows to skip its own inline boundary for
  // that specific present. Not reentrant across multiple pending presents —
  // the caller sets it and dispatches the paced present synchronously, with
  // no other presentEx() call able to interleave.
  void setNextPresentPacedByOrdinal(bool paced) noexcept { nextPresentPacedByOrdinal_ = paced; }
  HResult setMaximumFrameLatency(u32 latency);
  u32 maximumFrameLatency() const noexcept { return maximumFrameLatency_; }
  HResult waitForVBlank(size_t swapChainIndex = 0);
  HResult checkResourceResidency(std::span<void* const> resources = {}) const;
  DisplayModeEx getDisplayModeEx(size_t swapChainIndex = 0) const;
  HResult getGPUThreadPriority(i32* priority) const;
  HResult setGPUThreadPriority(i32 priority);
  HResult setConvolutionMonoKernel();
  HResult composeRects();
  void setDeviceLost(bool lost) noexcept { deviceLost_ = lost; }
  void setPresentOccluded(bool occluded) noexcept { presentOccluded_ = occluded; }

  HResult setRenderState(u32 key, u32 value);
  HResult setRenderStateFloat(u32 key, f32 value);
  u32 getRenderState(u32 key) const;
  f32 getRenderStateFloat(u32 key, f32 defaultValue = 0.0f) const;
  HResult setTextureStageState(u32 stage, u32 key, u32 value);
  u32 getTextureStageState(u32 stage, u32 key) const;
  HResult setSamplerState(u32 sampler, u32 key, u32 value);
  u32 getSamplerState(u32 sampler, u32 key) const;
  HResult setTransform(u32 key, const Matrix4x4& matrix);
  HResult setLight(u32 index, const Light& light);
  HResult lightEnable(u32 index, bool enable);
  HResult setMaterial(const Material& material);
  HResult setTexture(u32 stage, std::shared_ptr<Texture> texture);
  HResult setStreamSource(u32 stream, std::shared_ptr<Buffer> buffer, u32 offset, u32 stride);
  HResult setStreamSourceFreq(u32 stream, u32 frequency);
  HResult setIndices(std::shared_ptr<Buffer> buffer, IndexType indexType = IndexType::UInt16);
  HResult setFVF(u32 fvf);
  HResult setVertexDeclaration(std::vector<VertexElement> elements);
  HResult setVertexShader(const ShaderRef& shader);
  HResult setPixelShader(const ShaderRef& shader);
  HResult setClipPlane(u32 index, const ClipPlane& plane);
  HResult setViewport(const Viewport& viewport);
  Viewport viewport() const noexcept { return state_.viewport; }
  HResult setScissorRect(const Rect& rect);
  Rect scissorRect() const noexcept { return state_.scissorRect; }
  HResult setRenderTarget(u32 index, std::shared_ptr<Surface> surface);
  HResult setDepthStencilSurface(std::shared_ptr<Surface> surface);

  HResult beginScene();
  HResult endScene();
  HResult clear(const ClearDesc& desc);
  HResult present();
  HResult reset(const PresentParameters& params);
  HResult checkDeviceMultiSampleType(Format format, MultiSampleType type) const;

  HResult issueQuery(const std::shared_ptr<Query>& query, bool begin);
  HResult issueDirectWireQuery(const std::shared_ptr<Query>& query, bool begin, u64 chunkSeqId,
                               bool& scopeChanged, query::OcclusionScopeRef& scope);
  HResult getQueryData(const std::shared_ptr<Query>& query, void* output, size_t size, u32 flags);
  [[nodiscard]] QueryPollSnapshot captureQueryPollSnapshot(
      const std::shared_ptr<Query>& query) const;
  // Cold capture recheck: atomic control/epoch only, never enters the backend
  // queue while the caller holds replay-ledger or snapshot ownership locks.
  bool queryPollSnapshotCurrent(const QueryPollSnapshot& snapshot) const noexcept;
  // Grant independent polling of an already captured, actually published
  // writer receipt without consulting the mutable public Query.
  bool promotePublishedQueryPollSnapshot(QueryPollSnapshot& snapshot) const;
  HResult pollQuerySnapshot(const QueryPollSnapshot& snapshot, void* output, size_t size,
                            u32 flags) const;
  void completeUpTo(u64 sequenceId);
  u64 submittedSequenceId() const noexcept { return submittedSequenceId_; }
  u64 completedSequenceId() const noexcept { return completedSequenceId_; }
  void initializeDefaultSwapChain();

  ClearDesc snapshotClearDesc(const ClearDesc& desc) const;
  SwapDesc snapshotSwapDesc() const;

  // Per-device gamma ramp shadow — D3D9 SetGammaRamp transports the 1.5 KB
  // payload through the D9C bridge to here; snapshotSwapDesc embeds the
  // current ramp into every present so the unix-side Presenter can apply
  // it without a parallel ABI entry. `setGammaRamp(nullptr)` is a no-op
  // (D3D9 has no error channel — defensive copy of wined3d shape). The
  // identity check is recomputed every Set; default state is identity
  // (entries[i] = i << 8 per channel) so an app that never calls
  // SetGammaRamp never trips the apply pass.
  void setGammaRamp(const GammaRamp* ramp) noexcept;
  const GammaRamp& gammaRamp() const noexcept { return gammaRamp_; }
  bool gammaRampIsIdentity() const noexcept { return gammaRampIsIdentity_; }

  HResult fillSurface(const std::shared_ptr<Surface>& surface, const Rect* rect, ColorRGBA color);
  HResult stretchRect(const std::shared_ptr<Surface>& src, const Rect* srcRect,
                      const std::shared_ptr<Surface>& dst, const Rect* dstRect, bool linear);
  HResult updateSurface(const std::shared_ptr<Surface>& src, const Rect* srcRect,
                        const std::shared_ptr<Surface>& dst, i32 dstX, i32 dstY);
  HResult updateSurface(const std::shared_ptr<Surface>& src, const std::shared_ptr<Surface>& dst) {
    return updateSurface(src, nullptr, dst, 0, 0);
  }
  HResult updateTexture(const std::shared_ptr<Texture>& src, const std::shared_ptr<Texture>& dst);
  HResult getRenderTargetData(const std::shared_ptr<Surface>& src,
                              const std::shared_ptr<Surface>& dst);
  // R-FORMAT-11 — RESZ MSAA depth resolve. `msaaDepth` is the bound
  // multisampled depth-stencil surface; `intzDest` is the stage-0 INTZ
  // destination texture. Builds a DepthResolveDesc from the surface handle +
  // the texture's level-0 surface handle and submits it to the backend
  // queue, mirroring stretchRect's submit path. Fire-and-forget surface op.
  HResult reszDepthResolve(const std::shared_ptr<Surface>& msaaDepth,
                           const std::shared_ptr<Texture>& intzDest);

private:
  struct ExperimentCaptureConfig {
    std::string path;
    std::string dir;
    u32 frame = 0;
    std::vector<u32> frames;
    u32 rangeStart = 0;
    u32 rangeEnd = 0;
    u32 rangeInterval = 0;
    bool captured = false;
    u32 capturedCount = 0;
    u32 droppedCount = 0;
  };

  friend class SwapChain;
  friend class Texture;

  void registerBuffer(const std::shared_ptr<Buffer>& buffer);
  void registerTexture(const std::shared_ptr<Texture>& texture);
  void registerSurface(const std::shared_ptr<Surface>& surface);
  void invalidateDefaultPoolResources();
  HResult submitClearInternal(const ClearDesc& desc);
  HResult submitPresentInternal(const SwapDesc& desc);
  void maybeCaptureExperimentFrame();
  u32 experimentCaptureRequestedCount() const;
  void recordExperimentCaptureSkip(const std::string& capturePath, const char* reason);
  void resetState();
  HResult resetValidated(const PresentParameters& params);
  void notifyTextureLodChanged(const Texture& texture);

  AdapterInfo adapter_{};
  BackendLimits limits_{};
  DeviceCaps caps_{};
  std::shared_ptr<dxmt9::Device> backend_;
  std::shared_ptr<dxmt9::Device> upperDevice_{};

public:
  const std::shared_ptr<dxmt9::Device>& upperDevice() const noexcept { return upperDevice_; }

private:
  PresentParameters presentParameters_{};
  [[maybe_unused]] u32 behaviorFlags_ = 0;
  bool extendedDevice_ = false;
  // R-BACK-2.51(g) — see setNextPresentPacedByOrdinal() doc above.
  bool nextPresentPacedByOrdinal_ = false;
  DeviceState state_{};
  std::vector<std::weak_ptr<Buffer>> buffers_;
  std::vector<std::weak_ptr<Texture>> textures_;
  std::vector<std::weak_ptr<Surface>> surfaces_;
  std::vector<std::shared_ptr<SwapChain>> swapChains_;
  std::shared_ptr<Query> activeOcclusionQuery_;
  query::OcclusionScopeRef activeGpuOcclusionScope_;
  u64 activeOcclusionCount_ = 0;
  u64 nextHandle_ = 1;
  u64 submittedSequenceId_ = 0;
  u64 completedSequenceId_ = 0;
  std::atomic<u64> queryDeviceEpoch_{1};
  u32 presentCount_ = 0;
  u32 maximumFrameLatency_ = kDefaultFrameLatency;
  bool inScene_ = false;
  std::atomic<bool> deviceLost_{false};
  // Reset is a control boundary. A snapshot poll that races it must fail
  // closed even when the old epoch has not been published yet.
  std::atomic<bool> queryResetInProgress_{false};
  bool presentOccluded_ = false;
  ExperimentCaptureConfig experimentCapture_{};
  // Gamma ramp shadow — initialized to the identity ramp in the
  // constructor (see core.cpp). Recomputed on every setGammaRamp; the
  // identity flag is the fast-path that lets the unix presenter skip
  // the gamma-apply encoder altogether.
  GammaRamp gammaRamp_{};
  bool gammaRampIsIdentity_ = true;
};

class Factory {
public:
  // Consume an upper dxmt9::Device (retained as shared_ptr so child D3D9
  // objects can share it). The Factory derives limits_ and backend_ from
  // the upper Device for the existing resource-creation code paths.
  explicit Factory(std::shared_ptr<dxmt9::Device> device);

  // Test-only convenience: wrap an existing BackendDevice in a stub
  // dxmt9::Device. Used by unit tests that inject a recording backend
  // without going through WMT device selection.
  Factory(BackendLimits limits, std::shared_ptr<BackendDevice> backend);

  // Test-only convenience: build a factory with the given limits and no
  // backend — for tests that exercise adapter enumeration without ever
  // creating a Device.
  explicit Factory(BackendLimits limits);

  size_t adapterCount() const noexcept { return adapters_.size(); }
  const AdapterInfo* tryAdapter(size_t index) const noexcept;
  const DeviceCaps* tryCaps(size_t index) const noexcept;
  const AdapterInfo& adapter(size_t index) const noexcept;
  const DeviceCaps& caps(size_t index) const noexcept;
  AdapterIdentifier getAdapterIdentifier(size_t index) const;
  std::vector<DisplayMode> enumAdapterModes(size_t index, Format format) const;
  DisplayMode getAdapterDisplayMode(size_t index) const;
  u32 getAdapterMonitor(size_t index) const;
  HRESULT checkDeviceType(size_t adapterIndex, DeviceType deviceType, Format adapterFormat,
                          Format backBufferFormat, bool windowed) const;
  HRESULT checkDeviceFormat(size_t adapterIndex, Format format, u32 usage) const;
  HRESULT checkDeviceMultiSampleType(size_t adapterIndex, Format format,
                                     MultiSampleType type) const;
  std::shared_ptr<Device> createDevice(size_t adapterIndex, const PresentParameters& params,
                                       u32 behaviorFlags = 0);
  std::shared_ptr<Device> createDeviceEx(size_t adapterIndex, const PresentParameters& params,
                                         const DisplayModeEx* fullscreenMode = nullptr,
                                         u32 behaviorFlags = 0);

  std::shared_ptr<dxmt9::Device> upperDevice() const noexcept { return device_; }

private:
  std::shared_ptr<Device> createDeviceValidated(size_t adapterIndex,
                                                const PresentParameters& params, u32 behaviorFlags,
                                                bool extendedDevice);

  std::shared_ptr<dxmt9::Device> device_;
  BackendLimits limits_{};
  std::vector<AdapterInfo> adapters_;
  std::vector<DeviceCaps> adapterCaps_;
};

}  // namespace dxmt9::core
