#pragma once

#include "d3d9_pe_retainer.hpp"
#include "d3d9_pe_wire_handle.hpp"
#include "wire/device_c_chunk_schema.hpp"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <span>
#include <type_traits>
#include <vector>

namespace dxmt9::d3d9::pe {

// Differential and Bootstrap fixtures may switch one compatibility builder
// between exact and mutable layouts. Keep that test-only reset target typed;
// the production recorder never owns or selects this builder.
enum class CommandChunkResetTarget : std::uint8_t {
  MutableOracle,
};

// Payload values are copied verbatim into the bounded wire blob. Admission is
// intentionally closed over the fixed payload types used by the producer.
// Variable tails and sparse sections have separate closed adapters below; raw
// byte append/overwrite is private to CommandChunkBuilder.
template <typename T>
struct IsApprovedWirePayloadValue : std::false_type {};

#define DXMT9_PE_APPROVED_WIRE_PAYLOAD(Type) \
  template <>                                \
  struct IsApprovedWirePayloadValue<Type> : std::true_type {}

DXMT9_PE_APPROVED_WIRE_PAYLOAD(D9CCommandChunkWireDrawHeader);
DXMT9_PE_APPROVED_WIRE_PAYLOAD(D9CCommandChunkWireConstantRange);
DXMT9_PE_APPROVED_WIRE_PAYLOAD(D9CCommandChunkWireSetConst);
DXMT9_PE_APPROVED_WIRE_PAYLOAD(D9CCommandChunkWireClear);
DXMT9_PE_APPROVED_WIRE_PAYLOAD(D9CCommandChunkWirePresent);
DXMT9_PE_APPROVED_WIRE_PAYLOAD(D9CCommandChunkWireStretchRect);
DXMT9_PE_APPROVED_WIRE_PAYLOAD(D9CCommandChunkWireColorFill);
DXMT9_PE_APPROVED_WIRE_PAYLOAD(D9CCommandChunkWireUpdateTexture);
DXMT9_PE_APPROVED_WIRE_PAYLOAD(D9CCommandChunkWireUpdateSurface);
DXMT9_PE_APPROVED_WIRE_PAYLOAD(D9CCommandChunkWireQueryIssue);
DXMT9_PE_APPROVED_WIRE_PAYLOAD(D9CCommandChunkWireReadback);
DXMT9_PE_APPROVED_WIRE_PAYLOAD(D9CCommandChunkWireReszDepthResolve);
DXMT9_PE_APPROVED_WIRE_PAYLOAD(D9CCommandChunkWireGenerateMipmaps);
DXMT9_PE_APPROVED_WIRE_PAYLOAD(std::uint32_t);

#undef DXMT9_PE_APPROVED_WIRE_PAYLOAD

template <typename T>
inline constexpr bool isWireSafePayloadValue =
    std::is_standard_layout_v<std::remove_cv_t<T>> &&
    std::is_trivially_copyable_v<std::remove_cv_t<T>> && !std::is_reference_v<T> &&
    IsApprovedWirePayloadValue<std::remove_cv_t<T>>::value;

// Exact section-kind qualification for every POD section payload emitted by
// the PE producer. A new section payload type is unusable until it is added to
// this registry, which is the auditable pointer-free boundary for typed array
// copies. Byte-addressed constant and UP-data sections are admitted only by
// their dedicated, rule-checked adapters.
#define DXMT9_PE_WIRE_SECTION_SCHEMA(X)                                              \
  X(D9CCommandChunkWireRenderState, D9C_COMMAND_CHUNK_SECTION_RENDER_STATE)          \
  X(D9CCommandChunkWireTextureBinding, D9C_COMMAND_CHUNK_SECTION_TEXTURE)            \
  X(D9CCommandChunkWireStreamBinding, D9C_COMMAND_CHUNK_SECTION_STREAM)              \
  X(D9CCommandChunkWireShaderBinding, D9C_COMMAND_CHUNK_SECTION_SHADER)              \
  X(D9CCommandChunkWireVertexInput, D9C_COMMAND_CHUNK_SECTION_VERTEX_INPUT)          \
  X(D9CCommandChunkWireIndexBinding, D9C_COMMAND_CHUNK_SECTION_INDEX_BUFFER)         \
  X(D9CCommandChunkWireRenderTargetBinding, D9C_COMMAND_CHUNK_SECTION_RENDER_TARGET) \
  X(D9CCommandChunkWireDepthStencilBinding, D9C_COMMAND_CHUNK_SECTION_DEPTH_STENCIL) \
  X(D9CViewport, D9C_COMMAND_CHUNK_SECTION_VIEWPORT)                                 \
  X(D9CRect, D9C_COMMAND_CHUNK_SECTION_SCISSOR)                                      \
  X(D9CMaterial, D9C_COMMAND_CHUNK_SECTION_MATERIAL)                                 \
  X(D9CCommandChunkWireClipPlane, D9C_COMMAND_CHUNK_SECTION_CLIP_PLANE)              \
  X(D9CDrawPacketTextureStageState, D9C_COMMAND_CHUNK_SECTION_TEXTURE_STAGE_STATE)   \
  X(D9CDrawPacketSamplerState, D9C_COMMAND_CHUNK_SECTION_SAMPLER_STATE)              \
  X(D9CDrawPacketTransform, D9C_COMMAND_CHUNK_SECTION_TRANSFORM)                     \
  X(D9CCommandChunkWireLight, D9C_COMMAND_CHUNK_SECTION_LIGHT)                       \
  X(D9CCommandChunkWireLightEnable, D9C_COMMAND_CHUNK_SECTION_LIGHT_ENABLE)          \
  X(D9CCommandChunkWireUmaConstBank, D9C_COMMAND_CHUNK_SECTION_UMA_CONST_BANK)

template <typename T>
struct ApprovedWireSectionPayload {
  static constexpr std::uint16_t kind = std::numeric_limits<std::uint16_t>::max();
};

#define DXMT9_PE_APPROVED_WIRE_SECTION(Type, Kind)     \
  template <>                                          \
  struct ApprovedWireSectionPayload<Type> {            \
    static_assert(std::is_standard_layout_v<Type>);    \
    static_assert(std::is_trivially_copyable_v<Type>); \
    static constexpr std::uint16_t kind = Kind;        \
  };
DXMT9_PE_WIRE_SECTION_SCHEMA(DXMT9_PE_APPROVED_WIRE_SECTION)
#undef DXMT9_PE_APPROVED_WIRE_SECTION

struct WireSectionPayloadDescriptor {
  std::uint16_t kind;
  std::uint16_t elementSize;
};

#define DXMT9_PE_WIRE_SECTION_DESCRIPTOR(Type, Kind) \
  WireSectionPayloadDescriptor{Kind, sizeof(Type)},
inline constexpr auto kWireSectionPayloadDescriptors =
    std::array{DXMT9_PE_WIRE_SECTION_SCHEMA(DXMT9_PE_WIRE_SECTION_DESCRIPTOR)};
#undef DXMT9_PE_WIRE_SECTION_DESCRIPTOR

consteval bool wireSectionPayloadRegistryComplete() noexcept {
  std::size_t typedRuleCount = 0u;
  for (const auto& rule : kSectionRules) {
    if ((rule.ruleFlags & (SectionRuleConstantRange | SectionRuleRawBytes)) != 0u) {
      continue;
    }
    ++typedRuleCount;
    std::size_t matches = 0u;
    for (const auto descriptor : kWireSectionPayloadDescriptors) {
      matches +=
          descriptor.kind == rule.kind && descriptor.elementSize == rule.elementSize ? 1u : 0u;
    }
    if (matches != 1u) return false;
  }
  return typedRuleCount == kWireSectionPayloadDescriptors.size();
}

static_assert(wireSectionPayloadRegistryComplete(),
              "every POD section rule needs one exact typed registry row");

#undef DXMT9_PE_WIRE_SECTION_SCHEMA

template <typename T>
inline constexpr bool isWireSafeSectionPayload =
    std::is_standard_layout_v<std::remove_cv_t<T>> &&
    std::is_trivially_copyable_v<std::remove_cv_t<T>> && !std::is_reference_v<T> &&
    !std::is_pointer_v<std::remove_cv_t<T>> &&
    ApprovedWireSectionPayload<std::remove_cv_t<T>>::kind !=
        std::numeric_limits<std::uint16_t>::max();

struct PeWireObjectRef {
  D9CWireObjectIdentity identity{};
  void* object = nullptr;

  bool valid(std::uint32_t expectedKind) const noexcept {
    return object && identity.kind == expectedKind &&
           identity.kind <= D9C_CHUNK_HANDLE_KIND_QUERY && identity.generation != 0u &&
           identity.objectId != 0u;
  }
};

static_assert(sizeof(PeWireObjectRef) == 24u);
static_assert(alignof(PeWireObjectRef) == 8u);
static_assert(std::is_trivially_copyable_v<PeWireObjectRef>);

template <std::uint32_t Kind>
struct PeLocalObjectRef : PeWireObjectRef {
  static constexpr std::uint32_t kind = Kind;

  bool valid() const noexcept { return PeWireObjectRef::valid(Kind); }
};

using TextureRef = PeLocalObjectRef<D9C_CHUNK_HANDLE_KIND_TEXTURE>;
using BufferRef = PeLocalObjectRef<D9C_CHUNK_HANDLE_KIND_BUFFER>;
using SurfaceRef = PeLocalObjectRef<D9C_CHUNK_HANDLE_KIND_SURFACE>;
using ShaderRef = PeLocalObjectRef<D9C_CHUNK_HANDLE_KIND_SHADER>;
using DeclarationRef = PeLocalObjectRef<D9C_CHUNK_HANDLE_KIND_VERTEX_DECL>;
using QueryRef = PeLocalObjectRef<D9C_CHUNK_HANDLE_KIND_QUERY>;

struct PeLocalObjectIdentity {
  std::uint32_t kind = 0u;
  void* object = nullptr;

  friend bool operator==(const PeLocalObjectIdentity&, const PeLocalObjectIdentity&) = default;
};

template <std::uint32_t Kind>
constexpr PeLocalObjectIdentity localIdentity(const PeLocalObjectRef<Kind>& object) noexcept {
  return PeLocalObjectIdentity{.kind = Kind, .object = object.object};
}

template <typename Ref>
constexpr Ref qualifyLocalRef(const PeWireObjectRef& object) noexcept {
  static_assert(std::is_base_of_v<PeWireObjectRef, Ref>);
  Ref out{};
  if (object.identity.kind != Ref::kind) {
    return out;
  }
  out.identity = object.identity;
  out.object = object.object;
  return out;
}

#define DXMT9_PE_PIN_LOCAL_REF(Type)                        \
  static_assert(sizeof(Type) == sizeof(PeWireObjectRef));   \
  static_assert(alignof(Type) == alignof(PeWireObjectRef)); \
  static_assert(std::is_trivially_copyable_v<Type>)

DXMT9_PE_PIN_LOCAL_REF(TextureRef);
DXMT9_PE_PIN_LOCAL_REF(BufferRef);
DXMT9_PE_PIN_LOCAL_REF(SurfaceRef);
DXMT9_PE_PIN_LOCAL_REF(ShaderRef);
DXMT9_PE_PIN_LOCAL_REF(DeclarationRef);
DXMT9_PE_PIN_LOCAL_REF(QueryRef);

#undef DXMT9_PE_PIN_LOCAL_REF

inline std::atomic<std::uint64_t>& wireIdentityGetterCallCounter() noexcept {
  static std::atomic<std::uint64_t> counter{0u};
  return counter;
}

inline void noteWireIdentityGetterCall() noexcept {
  wireIdentityGetterCallCounter().fetch_add(1u, std::memory_order_relaxed);
}

inline std::uint64_t wireIdentityGetterCallCount() noexcept {
  return wireIdentityGetterCallCounter().load(std::memory_order_relaxed);
}

template <typename Object, typename Getter>
bool cacheWireObjectRef(Object* object, std::uint32_t expectedKind, Getter&& getter,
                        PeWireObjectRef& out) {
  out = {};
  if (!object) {
    return false;
  }
  noteWireIdentityGetterCall();
  D9CWireObjectIdentity identity{};
  if (getter(object, &identity) < 0 || identity.kind != expectedKind || identity.generation == 0u ||
      identity.objectId == 0u) {
    return false;
  }
  out.identity = identity;
  out.object = object;
  return true;
}

// Production wrappers know their local kind at the call site. Keep that
// knowledge in the output type so a cache call cannot accidentally publish a
// texture identity into a buffer-local slot. The four-field wire contract is
// unchanged; the qualification exists only on the PE side.
template <typename Object, typename Getter, typename Ref>
bool cacheWireObjectRef(Object* object, Getter&& getter, Ref& out,
                        const D9CWireObjectIdentity* seededIdentity = nullptr) {
  static_assert(std::is_base_of_v<PeWireObjectRef, Ref>);
  out = {};
  if (!object) {
    return false;
  }
  if (seededIdentity && seededIdentity->kind == Ref::kind && seededIdentity->generation != 0u &&
      seededIdentity->objectId != 0u) {
    out.identity = *seededIdentity;
    out.object = object;
    return true;
  }
  noteWireIdentityGetterCall();
  D9CWireObjectIdentity identity{};
  if (getter(object, &identity) < 0 || identity.kind != Ref::kind || identity.generation == 0u ||
      identity.objectId == 0u) {
    return false;
  }
  out.identity = identity;
  out.object = object;
  return true;
}

// Pure, pointer-width-independent D9C V2 table/table/arena layout.  A valid
// plan describes exact used counts, not spare capacity: unused table rows
// would move the payload arena and therefore change the canonical wire bytes.
struct ExactCommandChunkLayoutPlan {
  std::uint32_t recordCount = 0u;
  std::uint32_t handleCount = 0u;
  std::uint32_t payloadBytes = 0u;
  std::uint32_t recordTableOffset = 0u;
  std::uint32_t handleTableOffset = 0u;
  std::uint32_t payloadArenaOffset = 0u;
  std::uint32_t totalBytes = 0u;

  constexpr bool valid() const noexcept {
    const auto alignUp = [](std::uint64_t value, std::uint64_t alignment,
                            std::uint64_t& result) constexpr noexcept {
      if (alignment == 0u) {
        return false;
      }
      const auto remainder = value % alignment;
      const auto padding = remainder == 0u ? 0u : alignment - remainder;
      if (value > std::numeric_limits<std::uint64_t>::max() - padding) {
        return false;
      }
      result = value + padding;
      return true;
    };
    const std::uint64_t recordEnd =
        static_cast<std::uint64_t>(recordTableOffset) +
        static_cast<std::uint64_t>(recordCount) * D9C_COMMAND_CHUNK_WIRE_RECORD_HEADER_SIZE;
    std::uint64_t expectedHandleTableOffset = 0u;
    const std::uint64_t handleEnd =
        static_cast<std::uint64_t>(handleTableOffset) +
        static_cast<std::uint64_t>(handleCount) * D9C_COMMAND_CHUNK_WIRE_HANDLE_ENTRY_SIZE;
    std::uint64_t expectedPayloadArenaOffset = 0u;
    return totalBytes >= D9C_COMMAND_CHUNK_WIRE_HEADER_SIZE &&
           recordTableOffset == D9C_COMMAND_CHUNK_WIRE_HEADER_SIZE &&
           alignUp(recordEnd, alignof(D9CCommandChunkWireHandleEntry), expectedHandleTableOffset) &&
           expectedHandleTableOffset == handleTableOffset &&
           alignUp(handleEnd, alignof(std::uint32_t), expectedPayloadArenaOffset) &&
           expectedPayloadArenaOffset == payloadArenaOffset &&
           static_cast<std::uint64_t>(payloadArenaOffset) + payloadBytes == totalBytes;
  }
};

static_assert(sizeof(ExactCommandChunkLayoutPlan) == 28u);
static_assert(alignof(ExactCommandChunkLayoutPlan) == 4u);
static_assert(std::is_trivially_copyable_v<ExactCommandChunkLayoutPlan>);

[[nodiscard]] constexpr ExactCommandChunkLayoutPlan planExactCommandChunkLayout(
    std::uint32_t recordCount, std::uint32_t handleCount, std::uint32_t payloadBytes) noexcept {
  constexpr std::uint64_t kLimit = std::numeric_limits<std::uint32_t>::max();
  const std::uint64_t recordTableOffset = D9C_COMMAND_CHUNK_WIRE_HEADER_SIZE;
  const std::uint64_t recordEnd = recordTableOffset + static_cast<std::uint64_t>(recordCount) *
                                                          D9C_COMMAND_CHUNK_WIRE_RECORD_HEADER_SIZE;
  const auto alignUp = [](std::uint64_t value, std::uint64_t alignment,
                          std::uint64_t& result) constexpr noexcept {
    if (alignment == 0u) {
      return false;
    }
    const auto remainder = value % alignment;
    const auto padding = remainder == 0u ? 0u : alignment - remainder;
    if (value > std::numeric_limits<std::uint64_t>::max() - padding) {
      return false;
    }
    result = value + padding;
    return true;
  };
  std::uint64_t handleTableOffset = 0u;
  if (!alignUp(recordEnd, alignof(D9CCommandChunkWireHandleEntry), handleTableOffset)) {
    return {};
  }
  const std::uint64_t handleEnd = handleTableOffset + static_cast<std::uint64_t>(handleCount) *
                                                          D9C_COMMAND_CHUNK_WIRE_HANDLE_ENTRY_SIZE;
  std::uint64_t payloadArenaOffset = 0u;
  if (!alignUp(handleEnd, alignof(std::uint32_t), payloadArenaOffset)) {
    return {};
  }
  const std::uint64_t totalBytes = payloadArenaOffset + payloadBytes;
  if (handleTableOffset > kLimit || payloadArenaOffset > kLimit || totalBytes > kLimit) {
    return {};
  }
  return ExactCommandChunkLayoutPlan{
      .recordCount = recordCount,
      .handleCount = handleCount,
      .payloadBytes = payloadBytes,
      .recordTableOffset = static_cast<std::uint32_t>(recordTableOffset),
      .handleTableOffset = static_cast<std::uint32_t>(handleTableOffset),
      .payloadArenaOffset = static_cast<std::uint32_t>(payloadArenaOffset),
      .totalBytes = static_cast<std::uint32_t>(totalBytes),
  };
}

static_assert(planExactCommandChunkLayout(2u, 3u, 40u).valid());
static_assert(planExactCommandChunkLayout(2u, 3u, 40u).handleTableOffset == 112u);
static_assert(planExactCommandChunkLayout(2u, 3u, 40u).handleTableOffset %
                  alignof(D9CCommandChunkWireHandleEntry) ==
              0u);
static_assert(planExactCommandChunkLayout(2u, 3u, 40u).payloadArenaOffset == 160u);
static_assert(planExactCommandChunkLayout(2u, 3u, 40u).payloadArenaOffset %
                  alignof(std::uint32_t) ==
              0u);
static_assert(planExactCommandChunkLayout(2u, 3u, 40u).totalBytes == 200u);
static_assert(!ExactCommandChunkLayoutPlan{
    .recordCount = 2u,
    .handleCount = 3u,
    .payloadBytes = 40u,
    .recordTableOffset = 48u,
    .handleTableOffset = 113u,
    .payloadArenaOffset = 161u,
    .totalBytes = 201u,
}
                   .valid());
static_assert(
    !planExactCommandChunkLayout(std::numeric_limits<std::uint32_t>::max(), 0u, 0u).valid());

struct PePresentBatch {
  D9CCommandChunkWirePresent command{};
  SurfaceRef source{};

  bool valid() const noexcept { return source.valid(); }
};

static_assert(std::is_trivially_copyable_v<PePresentBatch>);

struct PeReadbackBatch {
  SurfaceRef source{};
  SurfaceRef destination{};

  bool valid() const noexcept { return source.valid() && destination.valid(); }
};

static_assert(std::is_trivially_copyable_v<PeReadbackBatch>);

template <typename Wire>
struct SparseBindingInput {
  static_assert(std::is_trivially_copyable_v<Wire>);

  Wire wire{};
  PeWireObjectRef object{};
};

struct SparseConstantRangeInput {
  std::uint32_t startRegister = 0u;
  std::uint32_t registerCount = 0u;
  std::span<const std::byte> registerBytes{};

  bool present() const noexcept { return registerCount != 0u; }
};

struct SparseStateInput {
  // This is producer metadata, not wire data.  It carries the effective
  // disposition from state preparation through append and settlement so a
  // full snapshot may project clean LiveShadow rows without inventing
  // PendingDelta tokens.
  bool fullSnapshot = false;
  std::span<const D9CCommandChunkWireRenderState> renderStates{};
  std::span<const SparseBindingInput<D9CCommandChunkWireTextureBinding>> textures{};
  std::span<const SparseBindingInput<D9CCommandChunkWireStreamBinding>> streams{};
  std::span<const SparseBindingInput<D9CCommandChunkWireShaderBinding>> shaders{};
  std::span<const SparseBindingInput<D9CCommandChunkWireVertexInput>> vertexInputs{};
  std::span<const SparseBindingInput<D9CCommandChunkWireIndexBinding>> indexBuffers{};
  std::span<const SparseBindingInput<D9CCommandChunkWireRenderTargetBinding>> renderTargets{};
  std::span<const SparseBindingInput<D9CCommandChunkWireDepthStencilBinding>> depthStencils{};
  std::span<const D9CViewport> viewports{};
  std::span<const D9CRect> scissors{};
  std::span<const D9CMaterial> materials{};
  std::span<const D9CCommandChunkWireClipPlane> clipPlanes{};
  std::span<const D9CDrawPacketTextureStageState> textureStageStates{};
  std::span<const D9CDrawPacketSamplerState> samplerStates{};
  std::span<const D9CDrawPacketTransform> transforms{};
  std::span<const D9CCommandChunkWireLight> lights{};
  std::span<const D9CCommandChunkWireLightEnable> lightEnables{};
  SparseConstantRangeInput vsFloatConstants{};
  SparseConstantRangeInput vsIntConstants{};
  SparseConstantRangeInput vsBoolConstants{};
  SparseConstantRangeInput psFloatConstants{};
  SparseConstantRangeInput psIntConstants{};
  SparseConstantRangeInput psBoolConstants{};
  std::span<const std::byte> upIndexData{};
  std::span<const std::byte> upVertexData{};
};

}  // namespace dxmt9::d3d9::pe
