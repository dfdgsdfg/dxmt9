#pragma once

#include "d3d9_pe_state_tables.hpp"

// These interfaces are deliberately only forward-declared here.  The shadow
// stores COM identity tokens, never dereferences them; this keeps the native
// state algebra independent of the Windows SDK while making each category's
// token type explicit.
struct IDirect3DBaseTexture9;
struct IDirect3DVertexBuffer9;
struct IDirect3DVertexShader9;
struct IDirect3DPixelShader9;
struct IDirect3DVertexDeclaration9;
struct IDirect3DIndexBuffer9;
struct IDirect3DSurface9;
struct IDirect3DQuery9;

struct StateBlockStreamSourceValue {
  struct BufferRef {
    constexpr BufferRef() noexcept = default;
    constexpr IDirect3DVertexBuffer9* raw() const noexcept { return value; }
    friend constexpr bool operator==(BufferRef a, IDirect3DVertexBuffer9* b) noexcept {
      return a.raw() == b;
    }

  private:
    IDirect3DVertexBuffer9* value = nullptr;
    constexpr explicit BufferRef(IDirect3DVertexBuffer9* rawValue) noexcept : value(rawValue) {}
    friend struct StateBlockBufferRefFactory;
#if defined(DXMT9_STATEBLOCK_TEST_SEAM)
    friend struct StateBlockBufferTestFactory;
#endif
  };
  BufferRef buffer{};
  std::uint32_t offset = 0u;
  std::uint32_t stride = 0u;
};

class StateBlockBufferRefCapability {
public:
  constexpr IDirect3DVertexBuffer9* raw() const noexcept { return value_; }

private:
  constexpr explicit StateBlockBufferRefCapability(IDirect3DVertexBuffer9* value) noexcept
      : value_(value) {}
  IDirect3DVertexBuffer9* value_ = nullptr;
  template <typename Public, typename Raw, typename Wire>
  friend struct D3D9PeValidatedObject;
};

struct StateBlockBufferRefFactory {
  static constexpr StateBlockStreamSourceValue::BufferRef fromValidated(
      StateBlockBufferRefCapability capability) noexcept {
    return StateBlockStreamSourceValue::BufferRef(capability.raw());
  }
};

#if defined(DXMT9_STATEBLOCK_TEST_SEAM)
struct StateBlockBufferTestFactory {
  template <typename P>
  static StateBlockStreamSourceValue::BufferRef fromFake(P* raw) noexcept {
    return StateBlockStreamSourceValue::BufferRef(reinterpret_cast<IDirect3DVertexBuffer9*>(raw));
  }
  static StateBlockStreamSourceValue::BufferRef fromFake(std::uintptr_t raw) noexcept {
    return StateBlockStreamSourceValue::BufferRef(reinterpret_cast<IDirect3DVertexBuffer9*>(raw));
  }
};
#endif

struct StateBlockTextureTag;
struct StateBlockVertexShaderTag;
struct StateBlockPixelShaderTag;
struct StateBlockVertexDeclarationTag;
struct StateBlockIndexBufferTag;
struct StateBlockRenderTargetTag;
struct StateBlockDepthStencilTag;

template <typename Tag>
struct StateBlockComRefTraits;
template <typename Tag>
struct StateBlockComRefFactory;
#if defined(DXMT9_STATEBLOCK_TEST_SEAM)
template <typename Tag>
struct StateBlockComTestFactory;
#endif

template <>
struct StateBlockComRefTraits<StateBlockTextureTag> {
  using raw_type = IDirect3DBaseTexture9;
};
template <>
struct StateBlockComRefTraits<StateBlockVertexShaderTag> {
  using raw_type = IDirect3DVertexShader9;
};
template <>
struct StateBlockComRefTraits<StateBlockPixelShaderTag> {
  using raw_type = IDirect3DPixelShader9;
};
template <>
struct StateBlockComRefTraits<StateBlockVertexDeclarationTag> {
  using raw_type = IDirect3DVertexDeclaration9;
};
template <>
struct StateBlockComRefTraits<StateBlockIndexBufferTag> {
  using raw_type = IDirect3DIndexBuffer9;
};
template <>
struct StateBlockComRefTraits<StateBlockRenderTargetTag> {
  using raw_type = IDirect3DSurface9;
};
template <>
struct StateBlockComRefTraits<StateBlockDepthStencilTag> {
  using raw_type = IDirect3DSurface9;
};

template <typename Tag>
class StateBlockComRefCapability {
public:
  using raw_type = typename StateBlockComRefTraits<Tag>::raw_type;
  constexpr raw_type* raw() const noexcept { return value_; }

private:
  constexpr explicit StateBlockComRefCapability(raw_type* value) noexcept : value_(value) {}
  raw_type* value_ = nullptr;
  template <typename Public, typename Raw, typename Wire>
  friend struct D3D9PeValidatedObject;
};

template <typename Tag>
struct StateBlockComRef {
  using raw_type = typename StateBlockComRefTraits<Tag>::raw_type;
  constexpr StateBlockComRef() noexcept = default;
  constexpr raw_type* raw() const noexcept { return value; }
  friend constexpr bool operator==(StateBlockComRef a, StateBlockComRef b) noexcept {
    return a.raw() == b.raw();
  }
  friend constexpr bool operator==(StateBlockComRef a, raw_type* b) noexcept {
    return a.raw() == b;
  }

private:
  raw_type* value = nullptr;
  constexpr explicit StateBlockComRef(raw_type* rawValue) noexcept : value(rawValue) {}
  friend struct StateBlockComRefFactory<Tag>;
#if defined(DXMT9_STATEBLOCK_TEST_SEAM)
  friend struct StateBlockComTestFactory<Tag>;
#endif
};

template <typename Tag>
struct StateBlockComRefFactory {
  using Ref = StateBlockComRef<Tag>;
  using raw_type = typename Ref::raw_type;
  static constexpr Ref fromValidated(StateBlockComRefCapability<Tag> capability) noexcept {
    return Ref(capability.raw());
  }
};

#if defined(DXMT9_STATEBLOCK_TEST_SEAM)
template <typename Tag>
struct StateBlockComTestFactory {
  using Ref = StateBlockComRef<Tag>;
  using raw_type = typename Ref::raw_type;
  template <typename P>
  static constexpr Ref fromFake(P* raw) noexcept {
    return Ref(reinterpret_cast<raw_type*>(raw));
  }
  static constexpr Ref fromFake(std::uintptr_t raw) noexcept {
    return Ref(reinterpret_cast<raw_type*>(raw));
  }
};
#endif
using StateBlockTextureRef = StateBlockComRef<StateBlockTextureTag>;
using StateBlockVertexShaderRef = StateBlockComRef<StateBlockVertexShaderTag>;
using StateBlockPixelShaderRef = StateBlockComRef<StateBlockPixelShaderTag>;
using StateBlockVertexDeclarationRef = StateBlockComRef<StateBlockVertexDeclarationTag>;
using StateBlockIndexBufferRef = StateBlockComRef<StateBlockIndexBufferTag>;
using StateBlockRenderTargetRef = StateBlockComRef<StateBlockRenderTargetTag>;
using StateBlockDepthStencilRef = StateBlockComRef<StateBlockDepthStencilTag>;

template <typename Ref>
struct StateBlockComRefTagFor;
#define DXMT9_STATEBLOCK_REF_TAG(ref_, tag_) \
  template <>                                \
  struct StateBlockComRefTagFor<ref_> {      \
    using type = tag_;                       \
  };
DXMT9_STATEBLOCK_REF_TAG(StateBlockTextureRef, StateBlockTextureTag)
DXMT9_STATEBLOCK_REF_TAG(StateBlockVertexShaderRef, StateBlockVertexShaderTag)
DXMT9_STATEBLOCK_REF_TAG(StateBlockPixelShaderRef, StateBlockPixelShaderTag)
DXMT9_STATEBLOCK_REF_TAG(StateBlockVertexDeclarationRef, StateBlockVertexDeclarationTag)
DXMT9_STATEBLOCK_REF_TAG(StateBlockIndexBufferRef, StateBlockIndexBufferTag)
DXMT9_STATEBLOCK_REF_TAG(StateBlockRenderTargetRef, StateBlockRenderTargetTag)
DXMT9_STATEBLOCK_REF_TAG(StateBlockDepthStencilRef, StateBlockDepthStencilTag)
#undef DXMT9_STATEBLOCK_REF_TAG

enum class StateBlockApplyCategoryRole : std::uint8_t {
  Value,
  ImplicitFvf,
  CandidateOwnedVertexDeclaration,
  // Staged roles stay contiguous: Prepare and lifetime coverage use this
  // boundary to classify every pre-effect retain role exhaustively.
  StagedTexture,
  StagedStreamSource,
  StagedVertexShader,
  StagedPixelShader,
  StagedIndexBuffer,
  StagedRenderTarget,
  StagedDepthStencil,
};

using StateBlockClipPlaneValue = std::array<float, 4>;

enum class StateBlockApplyPhysicalKind : std::uint8_t {
  Keyed,
  Fixed,
  Constant,
};

// The one authoritative APPLY PHYSICAL inventory. Its 26 rows are the four
// keyed stores, sixteen fixed stores, and six constant stores physically
// owned by StateBlockRecorded. Clear, candidate lifetime, Apply Prepare, and
// Apply Commit all instantiate the typed physical visitor, so adding a row
// without defining every relevant behavior is a compile failure.
#define DXMT9_STATEBLOCK_APPLY_PHYSICAL_INVENTORY(KEYED, FIXED, CONSTANT)                         \
  KEYED(renderStates)                                                                             \
  KEYED(textureStageStates)                                                                       \
  KEYED(samplerStates)                                                                            \
  KEYED(transforms)                                                                               \
  FIXED(textures, textures_, StateBlockTextureRef, kPeTextureSlots, StagedTexture)                \
  FIXED(streamSources, streamSources_, StateBlockStreamSourceValue, D9C_DRAW_PACKET_MAX_STREAMS,  \
        StagedStreamSource)                                                                       \
  FIXED(streamFrequencies, streamFrequencies_, std::uint32_t, D9C_DRAW_PACKET_MAX_STREAMS, Value) \
  FIXED(vertexShader, vertexShader_, StateBlockVertexShaderRef, 1, StagedVertexShader)            \
  FIXED(pixelShader, pixelShader_, StateBlockPixelShaderRef, 1, StagedPixelShader)                \
  FIXED(fvf, fvf_, std::uint32_t, 1, ImplicitFvf)                                                 \
  FIXED(vertexDeclaration, vertexDeclaration_, StateBlockVertexDeclarationRef, 1,                 \
        CandidateOwnedVertexDeclaration)                                                          \
  FIXED(indexBuffer, indexBuffer_, StateBlockIndexBufferRef, 1, StagedIndexBuffer)                \
  FIXED(renderTargets, renderTargets_, StateBlockRenderTargetRef,                                 \
        D9C_DRAW_PACKET_MAX_RENDER_TARGETS, StagedRenderTarget)                                   \
  FIXED(depthStencil, depthStencil_, StateBlockDepthStencilRef, 1, StagedDepthStencil)            \
  FIXED(viewport, viewport_, D9CViewport, 1, Value)                                               \
  FIXED(scissor, scissor_, D9CRect, 1, Value)                                                     \
  FIXED(material, material_, D9CMaterial, 1, Value)                                               \
  FIXED(clipPlanes, clipPlanes_, StateBlockClipPlaneValue, 6, Value)                              \
  FIXED(lights, lights_, D9CLight, D9C_DRAW_PACKET_MAX_LIGHTS, Value)                             \
  FIXED(lightEnables, lightEnables_, std::uint32_t, D9C_DRAW_PACKET_MAX_LIGHTS, Value)            \
  CONSTANT(vsConstF)                                                                              \
  CONSTANT(vsConstI)                                                                              \
  CONSTANT(vsConstB)                                                                              \
  CONSTANT(psConstF)                                                                              \
  CONSTANT(psConstI)                                                                              \
  CONSTANT(psConstB)

enum class StateBlockApplyPhysicalStore : std::uint8_t {
#define DXMT9_STATEBLOCK_PHYSICAL_ENUM_KEYED(name) name,
#define DXMT9_STATEBLOCK_PHYSICAL_ENUM_FIXED(name, storage, type, slots, role) name,
#define DXMT9_STATEBLOCK_PHYSICAL_ENUM_CONSTANT(name) name,
  DXMT9_STATEBLOCK_APPLY_PHYSICAL_INVENTORY(DXMT9_STATEBLOCK_PHYSICAL_ENUM_KEYED,
                                            DXMT9_STATEBLOCK_PHYSICAL_ENUM_FIXED,
                                            DXMT9_STATEBLOCK_PHYSICAL_ENUM_CONSTANT)
#undef DXMT9_STATEBLOCK_PHYSICAL_ENUM_KEYED
#undef DXMT9_STATEBLOCK_PHYSICAL_ENUM_FIXED
#undef DXMT9_STATEBLOCK_PHYSICAL_ENUM_CONSTANT
      Count,
};

struct StateBlockApplyPhysicalDescriptor {
  StateBlockApplyPhysicalStore store;
  StateBlockApplyPhysicalKind kind;
  StateBlockApplyCategoryRole role;
};

#define DXMT9_STATEBLOCK_PHYSICAL_DESC_KEYED(name)                      \
  StateBlockApplyPhysicalDescriptor{StateBlockApplyPhysicalStore::name, \
                                    StateBlockApplyPhysicalKind::Keyed, \
                                    StateBlockApplyCategoryRole::Value},
#define DXMT9_STATEBLOCK_PHYSICAL_DESC_FIXED(name, storage, type, slots, role) \
  StateBlockApplyPhysicalDescriptor{StateBlockApplyPhysicalStore::name,        \
                                    StateBlockApplyPhysicalKind::Fixed,        \
                                    StateBlockApplyCategoryRole::role},
#define DXMT9_STATEBLOCK_PHYSICAL_DESC_CONSTANT(name)                      \
  StateBlockApplyPhysicalDescriptor{StateBlockApplyPhysicalStore::name,    \
                                    StateBlockApplyPhysicalKind::Constant, \
                                    StateBlockApplyCategoryRole::Value},
inline constexpr auto kStateBlockApplyPhysicalInventory =
    std::array{DXMT9_STATEBLOCK_APPLY_PHYSICAL_INVENTORY(DXMT9_STATEBLOCK_PHYSICAL_DESC_KEYED,
                                                         DXMT9_STATEBLOCK_PHYSICAL_DESC_FIXED,
                                                         DXMT9_STATEBLOCK_PHYSICAL_DESC_CONSTANT)};
#undef DXMT9_STATEBLOCK_PHYSICAL_DESC_KEYED
#undef DXMT9_STATEBLOCK_PHYSICAL_DESC_FIXED
#undef DXMT9_STATEBLOCK_PHYSICAL_DESC_CONSTANT

static_assert(kStateBlockApplyPhysicalInventory.size() == 26u,
              "StateBlock APPLY PHYSICAL inventory must name 26 stores");

template <StateBlockApplyPhysicalStore Wanted>
consteval StateBlockApplyPhysicalDescriptor stateBlockApplyPhysicalDescriptor() {
  constexpr bool found = [] {
    for (const auto descriptor : kStateBlockApplyPhysicalInventory) {
      if (descriptor.store == Wanted) return true;
    }
    return false;
  }();
  static_assert(found, "physical store omitted");
  for (const auto descriptor : kStateBlockApplyPhysicalInventory) {
    if (descriptor.store == Wanted) return descriptor;
  }
  return {};
}

enum class StateBlockCaptureDisposition : std::uint8_t {
  All,
  VertexState,
  PixelState,
  Explicit,
};

enum class StateBlockApplyPublication : std::uint8_t {
  BackendAuthoritative,
  PeReplayRequired,
};

// DirectWire replays all draw/state deltas exclusively from the PE semantic
// recorder and never consumes unix-side `core::Device::state()`. Therefore ALL
// StateBlock dispositions (`All`, `VertexState`, `PixelState`, `Explicit`) are
// 100% PE-native: Capture snapshots the PE shadow without flushing or crossing
// Wine, and Apply republishes changed values through the PE recorder.
constexpr StateBlockApplyPublication stateBlockApplyPublication(
    StateBlockCaptureDisposition) noexcept {
  return StateBlockApplyPublication::PeReplayRequired;
}

enum class StateBlockCaptureCategory : std::uint8_t {
  RenderState,
  TextureStageState,
  SamplerState,
  Transform,
  Texture,
  StreamSource,
  StreamFrequency,
  IndexBuffer,
  VertexShader,
  PixelShader,
  Fvf,
  VertexDeclaration,
  RenderTarget,
  DepthStencil,
  Viewport,
  Scissor,
  Material,
  ClipPlane,
  Light,
  LightEnable,
  VertexConstants,
  PixelConstants,
};

constexpr StateBlockCaptureDisposition stateBlockCaptureDispositionFromType(
    std::uint32_t type) noexcept {
  return type == 2u   ? StateBlockCaptureDisposition::PixelState
         : type == 3u ? StateBlockCaptureDisposition::VertexState
                      : StateBlockCaptureDisposition::All;
}

constexpr bool stateBlockCaptureCategorySelected(StateBlockCaptureDisposition disposition,
                                                 StateBlockCaptureCategory category) noexcept {
  if (disposition == StateBlockCaptureDisposition::All ||
      disposition == StateBlockCaptureDisposition::Explicit) {
    return true;
  }
  if (disposition == StateBlockCaptureDisposition::VertexState) {
    switch (category) {
      case StateBlockCaptureCategory::RenderState:
      case StateBlockCaptureCategory::TextureStageState:
      case StateBlockCaptureCategory::SamplerState:
      case StateBlockCaptureCategory::VertexShader:
      case StateBlockCaptureCategory::Fvf:
      case StateBlockCaptureCategory::VertexDeclaration:
      case StateBlockCaptureCategory::Light:
      case StateBlockCaptureCategory::LightEnable:
      case StateBlockCaptureCategory::VertexConstants:
        return true;
      default:
        return false;
    }
  }
  switch (category) {
    case StateBlockCaptureCategory::RenderState:
    case StateBlockCaptureCategory::TextureStageState:
    case StateBlockCaptureCategory::SamplerState:
    case StateBlockCaptureCategory::PixelShader:
    case StateBlockCaptureCategory::PixelConstants:
      return true;
    default:
      return false;
  }
}

// D3D9's mixed render/TSS/sampler families have vertex and pixel subsets.
// These are the numeric D3D9 enum values, kept here so the host shadow header
// remains independent of Windows headers while matching the backend masks.
constexpr bool stateBlockRenderStateSelected(StateBlockCaptureDisposition disposition,
                                             std::uint32_t key) noexcept {
  if (disposition == StateBlockCaptureDisposition::All ||
      disposition == StateBlockCaptureDisposition::Explicit)
    return true;
  if (disposition == StateBlockCaptureDisposition::VertexState) {
    return key == 9u || key == 22u || key == 29u || (key >= 34u && key <= 38u) || key == 48u ||
           (key >= 136u && key <= 137u) || key == 139u || (key >= 140u && key <= 143u) ||
           (key >= 145u && key <= 148u) || key == 151u || key == 152u ||
           (key >= 154u && key <= 163u) || key == 166u || key == 167u || key == 170u ||
           (key >= 172u && key <= 173u) || (key >= 178u && key <= 184u);
  }
  return key == 7u || key == 8u || key == 9u || key == 14u || key == 15u || key == 16u ||
         key == 19u || key == 20u || (key >= 23u && key <= 27u) || (key >= 52u && key <= 60u) ||
         (key >= 128u && key <= 135u) || key == 174u || key == 175u ||
         (key >= 185u && key <= 195u) || (key >= 198u && key <= 209u);
}

constexpr bool stateBlockTextureStageStateSelected(StateBlockCaptureDisposition disposition,
                                                   std::uint32_t key) noexcept {
  if (disposition == StateBlockCaptureDisposition::All ||
      disposition == StateBlockCaptureDisposition::Explicit)
    return true;
  if (disposition == StateBlockCaptureDisposition::VertexState) return key == 11u || key == 24u;
  return (key >= 1u && key <= 11u) || (key >= 22u && key <= 24u) || (key >= 26u && key <= 28u) ||
         key == 32u;
}

constexpr bool stateBlockSamplerStateSelected(StateBlockCaptureDisposition disposition,
                                              std::uint32_t key) noexcept {
  if (disposition == StateBlockCaptureDisposition::All ||
      disposition == StateBlockCaptureDisposition::Explicit)
    return true;
  return disposition == StateBlockCaptureDisposition::VertexState ? key == 13u
                                                                  : key >= 1u && key <= 12u;
}

inline std::uint32_t textureStageSlot(std::uint32_t stage) noexcept {
  return std::min<std::uint32_t>(stage, kPeTextureStageSlots - 1u);
}

inline bool vertexTextureSamplerSlot(std::uint32_t sampler, std::uint32_t& slot) noexcept {
  if (sampler < kD3dVertexTextureSampler0 || sampler > kD3dVertexTextureSampler3) {
    return false;
  }
  slot = kPeFragmentSamplerSlots + (sampler - kD3dVertexTextureSampler0);
  return true;
}

inline bool textureBindingSlot(std::uint32_t stage, std::uint32_t& slot) noexcept {
  if (stage < kPeFragmentSamplerSlots) {
    slot = stage;
    return true;
  }
  return vertexTextureSamplerSlot(stage, slot);
}

inline std::uint32_t textureStageStateSlot(std::uint32_t type) noexcept {
  return std::min<std::uint32_t>(type, kPeTextureStageStateSlots - 1u);
}

inline bool samplerSlot(std::uint32_t sampler, std::uint32_t& slot) noexcept {
  if (sampler < kPeFragmentSamplerSlots) {
    slot = sampler;
    return true;
  }
  return vertexTextureSamplerSlot(sampler, slot);
}

inline bool samplerStateSlot(std::uint32_t type, std::uint32_t& slot) noexcept {
  slot = type;
  return slot < kPeSamplerStateSlots;
}

// ---------------------------------------------------------------------------
// Typed slot keys (additive, migration-only untyped surface stays above).
//
// R-PE-TYPED-SLOTS: the audit that motivated this section found the tables
// above keyed by a bare std::uint32_t, so nothing at the type level stops
// e.g. a sampler index from being passed where a render-state slot, TSS
// type, or transform state was expected -- the only thing that would catch
// it is differential-golden coverage happening to exercise that exact path.
//
// Six distinct index spaces are in play here, verified against the code
// above rather than assumed:
//   - RenderStateSlot        D3DRS_* value, used directly as the
//                             FixedStateTable<kPeRenderStateSlots> index
//                             (renderStateShadow / pendingRenderStates /
//                             stateBlock recorded render states).
//   - TextureStageIndex      texture-stage ordinal (0..7), the ROW of the
//                             kPeTextureStageSlots x kPeTextureStageStateSlots
//                             matrices (tssShadow / pendingTss), produced by
//                             clamping via textureStageSlot().
//   - TextureStageStateType  D3DTSS_* type, the COLUMN of the same TSS
//                             matrices, produced by textureStageStateSlot().
//   - SamplerIndex           internal sampler slot (0..kPeSamplerSlots-1,
//                             fragment samplers then vertex-texture
//                             samplers), the ROW of samplerStateShadow /
//                             pendingSamplerStates, produced by samplerSlot()
//                             / textureBindingSlot() from an external
//                             D3DSAMP_*/D3DDMAPSAMPLER-relative ordinal.
//   - SamplerStateType       D3DSAMPLERSTATETYPE value, the COLUMN of the
//                             same sampler matrices, produced by
//                             samplerStateSlot().
//   - TransformState         D3DTRANSFORMSTATETYPE value, the external key
//                             FixedTransformTable::get/set/erase/contains
//                             accept directly (it does its own internal
//                             slotForState()/stateForSlot() remapping).
//
// Each index space is a one-word bounded value. Construction is centralized:
// invalid external ordinals produce the invalid sentinel and every table API
// consequently fails closed. The private raw constructor prevents callers
// from laundering an arbitrary integer through static_cast as the former
// empty enum-class tags allowed.
template <typename Tag, std::uint32_t Limit>
class BoundedSlotKey {
public:
  constexpr BoundedSlotKey() noexcept = default;

  static constexpr BoundedSlotKey fromRaw(std::uint32_t value) noexcept {
    return BoundedSlotKey(value < Limit ? value : kInvalid);
  }
  constexpr bool valid() const noexcept { return value_ < Limit; }
  constexpr std::uint32_t raw() const noexcept { return value_; }
  friend constexpr bool operator==(BoundedSlotKey, BoundedSlotKey) = default;

private:
  static constexpr std::uint32_t kInvalid = UINT32_MAX;
  explicit constexpr BoundedSlotKey(std::uint32_t value) noexcept : value_(value) {}

  std::uint32_t value_ = kInvalid;
};

struct RenderStateSlotTag;
struct TextureStageIndexTag;
struct TextureStageStateTypeTag;
struct SamplerIndexTag;
struct SamplerStateTypeTag;
struct TransformStateTag;
using RenderStateSlot = BoundedSlotKey<RenderStateSlotTag, kPeRenderStateSlots>;
using TextureStageIndex = BoundedSlotKey<TextureStageIndexTag, kPeTextureStageSlots>;
using TextureStageStateType = BoundedSlotKey<TextureStageStateTypeTag, kPeTextureStageStateSlots>;
using SamplerIndex = BoundedSlotKey<SamplerIndexTag, kPeSamplerSlots>;
using SamplerStateType = BoundedSlotKey<SamplerStateTypeTag, kPeSamplerStateSlots>;
struct StateBlockTextureSlotTag;
struct StateBlockStreamSlotTag;
struct StateBlockRenderTargetSlotTag;
using StateBlockTextureSlot = BoundedSlotKey<StateBlockTextureSlotTag, kPeTextureSlots>;
using StateBlockStreamSlot = BoundedSlotKey<StateBlockStreamSlotTag, D9C_DRAW_PACKET_MAX_STREAMS>;
using StateBlockRenderTargetSlot =
    BoundedSlotKey<StateBlockRenderTargetSlotTag, D9C_DRAW_PACKET_MAX_RENDER_TARGETS>;

class TransformState {
public:
  constexpr TransformState() noexcept = default;

  static TransformState fromRaw(std::uint32_t value) noexcept {
    std::uint32_t slot = 0u;
    return FixedTransformTable::slotForState(value, slot) ? TransformState(value)
                                                          : TransformState();
  }
  bool valid() const noexcept {
    std::uint32_t slot = 0u;
    return FixedTransformTable::slotForState(value_, slot);
  }
  constexpr std::uint32_t raw() const noexcept { return value_; }
  friend constexpr bool operator==(TransformState, TransformState) = default;

private:
  explicit constexpr TransformState(std::uint32_t value) noexcept : value_(value) {}

  std::uint32_t value_ = UINT32_MAX;
};

template <typename Tag, std::uint32_t Limit>
constexpr std::uint32_t rawSlot(BoundedSlotKey<Tag, Limit> key) noexcept {
  return key.raw();
}
constexpr std::uint32_t rawSlot(TransformState key) noexcept {
  return key.raw();
}

// Typed constructors. These wrap the existing untyped clamp/lookup
// functions above (textureStageSlot, textureStageStateSlot, samplerSlot,
// samplerStateSlot) rather than duplicating their logic, so the typed and
// untyped surfaces can never disagree about what a given external D3D9
// ordinal maps to.
constexpr RenderStateSlot renderStateSlotKey(std::uint32_t state) noexcept {
  return RenderStateSlot::fromRaw(state);
}
constexpr TextureStageIndex textureStageIndexKey(std::uint32_t stage) noexcept {
  return TextureStageIndex::fromRaw(stage);
}
constexpr TextureStageStateType textureStageStateTypeKey(std::uint32_t type) noexcept {
  return TextureStageStateType::fromRaw(type);
}
inline bool samplerIndexKey(std::uint32_t sampler, SamplerIndex& out) noexcept {
  std::uint32_t slot = 0;
  if (!samplerSlot(sampler, slot)) {
    return false;
  }
  out = SamplerIndex::fromRaw(slot);
  return true;
}
constexpr std::uint32_t samplerForSlot(SamplerIndex sampler) noexcept {
  const std::uint32_t slot = rawSlot(sampler);
  return slot < kPeFragmentSamplerSlots
             ? slot
             : kD3dVertexTextureSampler0 + (slot - kPeFragmentSamplerSlots);
}
inline bool samplerStateTypeKey(std::uint32_t type, SamplerStateType& out) noexcept {
  std::uint32_t slot = 0;
  if (!samplerStateSlot(type, slot)) {
    return false;
  }
  out = SamplerStateType::fromRaw(slot);
  return true;
}
inline TransformState transformStateKey(std::uint32_t state) noexcept {
  return TransformState::fromRaw(state);
}
constexpr StateBlockTextureSlot stateBlockTextureSlotKey(std::uint32_t slot) noexcept {
  return StateBlockTextureSlot::fromRaw(slot);
}
constexpr StateBlockStreamSlot stateBlockStreamSlotKey(std::uint32_t slot) noexcept {
  return StateBlockStreamSlot::fromRaw(slot);
}
constexpr StateBlockRenderTargetSlot stateBlockRenderTargetSlotKey(std::uint32_t slot) noexcept {
  return StateBlockRenderTargetSlot::fromRaw(slot);
}

template <StateBlockApplyPhysicalStore Store>
struct StateBlockFixedSlotTag;

template <StateBlockApplyPhysicalStore Store>
consteval std::uint32_t stateBlockFixedSlotLimit() {
#define DXMT9_STATEBLOCK_FIXED_LIMIT_KEYED(name)
#define DXMT9_STATEBLOCK_FIXED_LIMIT(name, storage, type, slots, role) \
  if constexpr (Store == StateBlockApplyPhysicalStore::name) {         \
    return static_cast<std::uint32_t>(slots);                          \
  } else
#define DXMT9_STATEBLOCK_FIXED_LIMIT_CONSTANT(name)
  DXMT9_STATEBLOCK_APPLY_PHYSICAL_INVENTORY(DXMT9_STATEBLOCK_FIXED_LIMIT_KEYED,
                                            DXMT9_STATEBLOCK_FIXED_LIMIT,
                                            DXMT9_STATEBLOCK_FIXED_LIMIT_CONSTANT)
#undef DXMT9_STATEBLOCK_FIXED_LIMIT_KEYED
#undef DXMT9_STATEBLOCK_FIXED_LIMIT
#undef DXMT9_STATEBLOCK_FIXED_LIMIT_CONSTANT
  {
    static_assert(Store != Store, "StateBlock store is not a fixed tracked store");
    return 0u;
  }
}

template <StateBlockApplyPhysicalStore Store>
using StateBlockFixedSlotKey =
    BoundedSlotKey<StateBlockFixedSlotTag<Store>, stateBlockFixedSlotLimit<Store>()>;

template <StateBlockApplyPhysicalStore Store>
constexpr StateBlockFixedSlotKey<Store> stateBlockFixedSlotKey(std::uint32_t slot) noexcept {
  return StateBlockFixedSlotKey<Store>::fromRaw(slot);
}

// Mutation-only façade for a single fixed store.  The store kind is part of
// the key type, and every operation validates that key before touching the
// flat occupancy/value arrays.  The façade itself is one reference and does
// not allocate or duplicate storage.
template <typename Key, typename T, std::size_t Slots>
class FixedTrackedStateWriter {
public:
  using value_type = T;

  explicit FixedTrackedStateWriter(FixedTrackedState<T, Slots>& state) noexcept : state_(state) {}

  bool contains(Key key) const noexcept { return key.valid() && state_.contains(rawSlot(key)); }
  bool get(Key key, T& value) const noexcept {
    return key.valid() && state_.get(rawSlot(key), value);
  }
  bool set(Key key, const T& value) noexcept {
    if (!key.valid()) return false;
    state_.set(rawSlot(key), value);
    return true;
  }
  bool erase(Key key) noexcept {
    if (!key.valid()) return false;
    state_.erase(rawSlot(key));
    return true;
  }
  void clear() noexcept { state_.clear(); }
  std::uint32_t size() const noexcept { return state_.size(); }
  bool empty() const noexcept { return state_.empty(); }
  template <typename Fn>
  void forEach(Fn&& fn) const {
    state_.forEach([&](std::size_t slot, const T& value) {
      const Key key = Key::fromRaw(static_cast<std::uint32_t>(slot));
      if (key.valid()) fn(key, value);
    });
  }

private:
  FixedTrackedState<T, Slots>& state_;
};

// Typed façades over the existing untyped tables. Each view holds a single
// reference to the same storage the untyped surface uses (no duplicated
// state, nothing to keep in sync) and forwards every call straight to the
// underlying get/set/contains/erase; the Key (and, for the matrix view,
// RowKey/ColKey) template parameters are fixed by the alias a call site
// uses, so passing a foreign key type is a hard compile error rather than a
// silent cross-index-space bug.
template <typename Key, std::size_t Slots>
class TypedStateTableView {
public:
  explicit constexpr TypedStateTableView(FixedStateTable<Slots>& table) noexcept : table_(table) {}

  bool contains(Key key) const noexcept { return table_.contains(rawSlot(key)); }
  bool empty() const noexcept { return table_.empty(); }
  std::uint32_t size() const noexcept { return table_.size(); }
  bool get(Key key, std::uint32_t& value) const noexcept { return table_.get(rawSlot(key), value); }
  void set(Key key, std::uint32_t value) noexcept { table_.set(rawSlot(key), value); }
  void erase(Key key) noexcept { table_.erase(rawSlot(key)); }
  void clear() noexcept { table_.clear(); }
  template <typename Fn>
  void forEach(Fn&& fn) const {
    table_.forEach([&](std::uint32_t slot, std::uint32_t value) {
      const Key key = Key::fromRaw(slot);
      if (key.valid()) fn(key, value);
    });
  }

private:
  FixedStateTable<Slots>& table_;
};

template <typename RowKey, typename ColKey, std::size_t Rows, std::size_t Slots>
class TypedStateMatrixView {
public:
  explicit constexpr TypedStateMatrixView(FixedStateMatrix<Rows, Slots>& matrix) noexcept
      : matrix_(matrix) {}

  bool contains(RowKey row, ColKey col) const noexcept {
    return matrix_.contains(rawSlot(row), rawSlot(col));
  }
  bool empty() const noexcept { return matrix_.empty(); }
  std::uint32_t size() const noexcept { return matrix_.size(); }
  bool get(RowKey row, ColKey col, std::uint32_t& value) const noexcept {
    return matrix_.get(rawSlot(row), rawSlot(col), value);
  }
  void set(RowKey row, ColKey col, std::uint32_t value) noexcept {
    matrix_.set(rawSlot(row), rawSlot(col), value);
  }
  void erase(RowKey row, ColKey col) noexcept { matrix_.erase(rawSlot(row), rawSlot(col)); }
  void clear() noexcept { matrix_.clear(); }
  template <typename Fn>
  void forEach(Fn&& fn) const {
    matrix_.forEach([&](std::uint32_t row, std::uint32_t col, std::uint32_t value) {
      const RowKey rowKey = RowKey::fromRaw(row);
      const ColKey colKey = ColKey::fromRaw(col);
      if (rowKey.valid() && colKey.valid()) fn(rowKey, colKey, value);
    });
  }

private:
  FixedStateMatrix<Rows, Slots>& matrix_;
};

class TypedTransformTableView {
public:
  explicit constexpr TypedTransformTableView(FixedTransformTable& table) noexcept : table_(table) {}

  bool contains(TransformState state) const noexcept { return table_.contains(rawSlot(state)); }
  bool empty() const noexcept { return table_.empty(); }
  std::uint32_t size() const noexcept { return table_.size(); }
  bool get(TransformState state, D9CMatrix& value) const noexcept {
    return table_.get(rawSlot(state), value);
  }
  void set(TransformState state, const D9CMatrix& value) noexcept {
    table_.set(rawSlot(state), value);
  }
  void erase(TransformState state) noexcept { table_.erase(rawSlot(state)); }
  void clear() noexcept { table_.clear(); }
  template <typename Fn>
  void forEach(Fn&& fn) const {
    table_.forEach([&](std::uint32_t state, const D9CMatrix& value) {
      const TransformState key = TransformState::fromRaw(state);
      if (key.valid()) fn(key, value);
    });
  }

private:
  FixedTransformTable& table_;
};

using RenderStateTableView = TypedStateTableView<RenderStateSlot, kPeRenderStateSlots>;
using TssTableView = TypedStateMatrixView<TextureStageIndex, TextureStageStateType,
                                          kPeTextureStageSlots, kPeTextureStageStateSlots>;
using SamplerStateTableView =
    TypedStateMatrixView<SamplerIndex, SamplerStateType, kPeSamplerSlots, kPeSamplerStateSlots>;

// Read-only counterparts, needed wherever the shadow is only reachable
// through a `const PeHotStateShadow&` (e.g. mini-replay / process-vertices
// read paths). Same zero-overhead reasoning as the mutable views above;
// these simply omit set/erase/clear because a const reference cannot offer
// them.
template <typename Key, std::size_t Slots>
class ConstTypedStateTableView {
public:
  explicit constexpr ConstTypedStateTableView(const FixedStateTable<Slots>& table) noexcept
      : table_(table) {}

  bool contains(Key key) const noexcept { return table_.contains(rawSlot(key)); }
  bool empty() const noexcept { return table_.empty(); }
  std::uint32_t size() const noexcept { return table_.size(); }
  bool get(Key key, std::uint32_t& value) const noexcept { return table_.get(rawSlot(key), value); }
  template <typename Fn>
  void forEach(Fn&& fn) const {
    table_.forEach([&](std::uint32_t slot, std::uint32_t value) {
      const Key key = Key::fromRaw(slot);
      if (key.valid()) fn(key, value);
    });
  }

private:
  const FixedStateTable<Slots>& table_;
};

template <typename RowKey, typename ColKey, std::size_t Rows, std::size_t Slots>
class ConstTypedStateMatrixView {
public:
  explicit constexpr ConstTypedStateMatrixView(const FixedStateMatrix<Rows, Slots>& matrix) noexcept
      : matrix_(matrix) {}

  bool contains(RowKey row, ColKey col) const noexcept {
    return matrix_.contains(rawSlot(row), rawSlot(col));
  }
  bool empty() const noexcept { return matrix_.empty(); }
  std::uint32_t size() const noexcept { return matrix_.size(); }
  bool get(RowKey row, ColKey col, std::uint32_t& value) const noexcept {
    return matrix_.get(rawSlot(row), rawSlot(col), value);
  }
  template <typename Fn>
  void forEach(Fn&& fn) const {
    matrix_.forEach([&](std::uint32_t row, std::uint32_t col, std::uint32_t value) {
      const RowKey rowKey = RowKey::fromRaw(row);
      const ColKey colKey = ColKey::fromRaw(col);
      if (rowKey.valid() && colKey.valid()) fn(rowKey, colKey, value);
    });
  }

private:
  const FixedStateMatrix<Rows, Slots>& matrix_;
};

class ConstTypedTransformTableView {
public:
  explicit constexpr ConstTypedTransformTableView(const FixedTransformTable& table) noexcept
      : table_(table) {}

  bool contains(TransformState state) const noexcept { return table_.contains(rawSlot(state)); }
  bool empty() const noexcept { return table_.empty(); }
  std::uint32_t size() const noexcept { return table_.size(); }
  bool get(TransformState state, D9CMatrix& value) const noexcept {
    return table_.get(rawSlot(state), value);
  }
  template <typename Fn>
  void forEach(Fn&& fn) const {
    table_.forEach([&](std::uint32_t state, const D9CMatrix& value) {
      const TransformState key = TransformState::fromRaw(state);
      if (key.valid()) fn(key, value);
    });
  }

private:
  const FixedTransformTable& table_;
};

using ConstRenderStateTableView = ConstTypedStateTableView<RenderStateSlot, kPeRenderStateSlots>;
using ConstTssTableView =
    ConstTypedStateMatrixView<TextureStageIndex, TextureStageStateType, kPeTextureStageSlots,
                              kPeTextureStageStateSlots>;
using ConstSamplerStateTableView = ConstTypedStateMatrixView<SamplerIndex, SamplerStateType,
                                                             kPeSamplerSlots, kPeSamplerStateSlots>;

// Single-pointer typed views over the pending bitmask domain of SplitFixed*.
template <typename Key, std::size_t Slots>
class PendingTypedStateTableView {
public:
  explicit constexpr PendingTypedStateTableView(SplitFixedStateTable<Slots>& table) noexcept
      : table_(table) {}

  bool contains(Key key) const noexcept { return table_.pendingContains(rawSlot(key)); }
  bool empty() const noexcept { return table_.pendingEmpty(); }
  std::uint32_t size() const noexcept { return table_.pendingSize(); }
  bool get(Key key, std::uint32_t& value) const noexcept {
    return table_.pendingGet(rawSlot(key), value);
  }
  void set(Key key, std::uint32_t value) noexcept { table_.pendingSet(rawSlot(key), value); }
  void erase(Key key) noexcept { table_.pendingErase(rawSlot(key)); }
  void clear() noexcept { table_.clearPending(); }
  template <typename Fn>
  void forEach(Fn&& fn) const {
    table_.pendingForEach([&](std::uint32_t slot, std::uint32_t value) {
      const Key key = Key::fromRaw(slot);
      if (key.valid()) fn(key, value);
    });
  }

private:
  SplitFixedStateTable<Slots>& table_;
};

template <typename Key, std::size_t Slots>
class ConstPendingTypedStateTableView {
public:
  explicit constexpr ConstPendingTypedStateTableView(
      const SplitFixedStateTable<Slots>& table) noexcept
      : table_(table) {}

  bool contains(Key key) const noexcept { return table_.pendingContains(rawSlot(key)); }
  bool empty() const noexcept { return table_.pendingEmpty(); }
  std::uint32_t size() const noexcept { return table_.pendingSize(); }
  bool get(Key key, std::uint32_t& value) const noexcept {
    return table_.pendingGet(rawSlot(key), value);
  }
  template <typename Fn>
  void forEach(Fn&& fn) const {
    table_.pendingForEach([&](std::uint32_t slot, std::uint32_t value) {
      const Key key = Key::fromRaw(slot);
      if (key.valid()) fn(key, value);
    });
  }

private:
  const SplitFixedStateTable<Slots>& table_;
};

template <typename RowKey, typename ColKey, std::size_t Rows, std::size_t Slots>
class PendingTypedStateMatrixView {
public:
  explicit constexpr PendingTypedStateMatrixView(
      SplitFixedStateMatrix<Rows, Slots>& matrix) noexcept
      : matrix_(matrix) {}

  bool contains(RowKey row, ColKey col) const noexcept {
    return matrix_.pendingContains(rawSlot(row), rawSlot(col));
  }
  bool empty() const noexcept { return matrix_.pendingEmpty(); }
  std::uint32_t size() const noexcept { return matrix_.pendingSize(); }
  bool get(RowKey row, ColKey col, std::uint32_t& value) const noexcept {
    return matrix_.pendingGet(rawSlot(row), rawSlot(col), value);
  }
  void set(RowKey row, ColKey col, std::uint32_t value) noexcept {
    matrix_.pendingSet(rawSlot(row), rawSlot(col), value);
  }
  void erase(RowKey row, ColKey col) noexcept { matrix_.pendingErase(rawSlot(row), rawSlot(col)); }
  void clear() noexcept { matrix_.clearPending(); }
  template <typename Fn>
  void forEach(Fn&& fn) const {
    matrix_.pendingForEach([&](std::uint32_t row, std::uint32_t col, std::uint32_t value) {
      const RowKey rowKey = RowKey::fromRaw(row);
      const ColKey colKey = ColKey::fromRaw(col);
      if (rowKey.valid() && colKey.valid()) fn(rowKey, colKey, value);
    });
  }

private:
  SplitFixedStateMatrix<Rows, Slots>& matrix_;
};

template <typename RowKey, typename ColKey, std::size_t Rows, std::size_t Slots>
class ConstPendingTypedStateMatrixView {
public:
  explicit constexpr ConstPendingTypedStateMatrixView(
      const SplitFixedStateMatrix<Rows, Slots>& matrix) noexcept
      : matrix_(matrix) {}

  bool contains(RowKey row, ColKey col) const noexcept {
    return matrix_.pendingContains(rawSlot(row), rawSlot(col));
  }
  bool empty() const noexcept { return matrix_.pendingEmpty(); }
  std::uint32_t size() const noexcept { return matrix_.pendingSize(); }
  bool get(RowKey row, ColKey col, std::uint32_t& value) const noexcept {
    return matrix_.pendingGet(rawSlot(row), rawSlot(col), value);
  }
  template <typename Fn>
  void forEach(Fn&& fn) const {
    matrix_.pendingForEach([&](std::uint32_t row, std::uint32_t col, std::uint32_t value) {
      const RowKey rowKey = RowKey::fromRaw(row);
      const ColKey colKey = ColKey::fromRaw(col);
      if (rowKey.valid() && colKey.valid()) fn(rowKey, colKey, value);
    });
  }

private:
  const SplitFixedStateMatrix<Rows, Slots>& matrix_;
};

class PendingTypedTransformTableView {
public:
  explicit constexpr PendingTypedTransformTableView(SplitFixedTransformTable& table) noexcept
      : table_(table) {}

  bool contains(TransformState state) const noexcept {
    return table_.pendingContains(rawSlot(state));
  }
  bool empty() const noexcept { return table_.pendingEmpty(); }
  std::uint32_t size() const noexcept { return table_.pendingSize(); }
  bool get(TransformState state, D9CMatrix& value) const noexcept {
    return table_.pendingGet(rawSlot(state), value);
  }
  void set(TransformState state, const D9CMatrix& value) noexcept {
    table_.pendingSet(rawSlot(state), value);
  }
  void erase(TransformState state) noexcept { table_.pendingErase(rawSlot(state)); }
  void clear() noexcept { table_.clearPending(); }
  template <typename Fn>
  void forEach(Fn&& fn) const {
    table_.pendingForEach([&](std::uint32_t state, const D9CMatrix& value) {
      const TransformState key = TransformState::fromRaw(state);
      if (key.valid()) fn(key, value);
    });
  }

private:
  SplitFixedTransformTable& table_;
};

class ConstPendingTypedTransformTableView {
public:
  explicit constexpr ConstPendingTypedTransformTableView(
      const SplitFixedTransformTable& table) noexcept
      : table_(table) {}

  bool contains(TransformState state) const noexcept {
    return table_.pendingContains(rawSlot(state));
  }
  bool empty() const noexcept { return table_.pendingEmpty(); }
  std::uint32_t size() const noexcept { return table_.pendingSize(); }
  bool get(TransformState state, D9CMatrix& value) const noexcept {
    return table_.pendingGet(rawSlot(state), value);
  }
  template <typename Fn>
  void forEach(Fn&& fn) const {
    table_.pendingForEach([&](std::uint32_t state, const D9CMatrix& value) {
      const TransformState key = TransformState::fromRaw(state);
      if (key.valid()) fn(key, value);
    });
  }

private:
  const SplitFixedTransformTable& table_;
};

using PendingRenderStateTableView =
    PendingTypedStateTableView<RenderStateSlot, kPeRenderStateSlots>;
using ConstPendingRenderStateTableView =
    ConstPendingTypedStateTableView<RenderStateSlot, kPeRenderStateSlots>;
using PendingTssTableView =
    PendingTypedStateMatrixView<TextureStageIndex, TextureStageStateType, kPeTextureStageSlots,
                                kPeTextureStageStateSlots>;
using ConstPendingTssTableView =
    ConstPendingTypedStateMatrixView<TextureStageIndex, TextureStageStateType, kPeTextureStageSlots,
                                     kPeTextureStageStateSlots>;
using PendingSamplerStateTableView =
    PendingTypedStateMatrixView<SamplerIndex, SamplerStateType, kPeSamplerSlots,
                                kPeSamplerStateSlots>;
using ConstPendingSamplerStateTableView =
    ConstPendingTypedStateMatrixView<SamplerIndex, SamplerStateType, kPeSamplerSlots,
                                     kPeSamplerStateSlots>;

inline D9CMatrix identityTransformMatrix() noexcept {
  D9CMatrix matrix{};
  matrix.m[0] = 1.0f;
  matrix.m[5] = 1.0f;
  matrix.m[10] = 1.0f;
  matrix.m[15] = 1.0f;
  return matrix;
}

inline bool matrixEquals(const D9CMatrix& a, const D9CMatrix& b) noexcept {
#if defined(__SSE2__)
  const auto* pa = reinterpret_cast<const __m128i*>(a.m);
  const auto* pb = reinterpret_cast<const __m128i*>(b.m);
  __m128i diff = _mm_xor_si128(_mm_loadu_si128(pa + 0), _mm_loadu_si128(pb + 0));
  diff = _mm_or_si128(diff, _mm_xor_si128(_mm_loadu_si128(pa + 1), _mm_loadu_si128(pb + 1)));
  diff = _mm_or_si128(diff, _mm_xor_si128(_mm_loadu_si128(pa + 2), _mm_loadu_si128(pb + 2)));
  diff = _mm_or_si128(diff, _mm_xor_si128(_mm_loadu_si128(pa + 3), _mm_loadu_si128(pb + 3)));
  return _mm_movemask_epi8(_mm_cmpeq_epi32(diff, _mm_setzero_si128())) == 0xffff;
#elif defined(__ARM_NEON)
  const auto* pa = reinterpret_cast<const std::uint32_t*>(a.m);
  const auto* pb = reinterpret_cast<const std::uint32_t*>(b.m);
  uint32x4_t diff = veorq_u32(vld1q_u32(pa + 0), vld1q_u32(pb + 0));
  diff = vorrq_u32(diff, veorq_u32(vld1q_u32(pa + 4), vld1q_u32(pb + 4)));
  diff = vorrq_u32(diff, veorq_u32(vld1q_u32(pa + 8), vld1q_u32(pb + 8)));
  diff = vorrq_u32(diff, veorq_u32(vld1q_u32(pa + 12), vld1q_u32(pb + 12)));
  return vmaxvq_u32(diff) == 0u;
#else
  return std::memcmp(&a, &b, sizeof(D9CMatrix)) == 0;
#endif
}
