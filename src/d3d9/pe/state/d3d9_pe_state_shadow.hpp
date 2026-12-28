#pragma once

#include "pe/state/d3d9_pe_state_tables.hpp"
#include "pe/state/d3d9_pe_state_views.hpp"

class PeHotStateShadow;

class LiveShadow {
public:
  LiveShadow() noexcept = default;
  LiveShadow(const LiveShadow& rhs)
      : viewportShadow_(rhs.viewportShadow_),
        scissorShadow_(rhs.scissorShadow_),
        materialShadow_(rhs.materialShadow_),
        lightEnableShadow_(rhs.lightEnableShadow_),
        renderStates_(rhs.renderStates_),
        textureStageStates_(rhs.textureStageStates_),
        samplerStates_(rhs.samplerStates_),
        transforms_(rhs.transforms_ ? std::make_unique<SplitFixedTransformTable>(*rhs.transforms_)
                                    : nullptr) {
    std::memcpy(clipPlaneShadow_, rhs.clipPlaneShadow_, sizeof(clipPlaneShadow_));
    std::memcpy(lightShadow_, rhs.lightShadow_, sizeof(lightShadow_));
  }
  LiveShadow& operator=(const LiveShadow& rhs) {
    if (this == &rhs) return *this;
    viewportShadow_ = rhs.viewportShadow_;
    scissorShadow_ = rhs.scissorShadow_;
    materialShadow_ = rhs.materialShadow_;
    std::memcpy(clipPlaneShadow_, rhs.clipPlaneShadow_, sizeof(clipPlaneShadow_));
    std::memcpy(lightShadow_, rhs.lightShadow_, sizeof(lightShadow_));
    lightEnableShadow_ = rhs.lightEnableShadow_;
    renderStates_ = rhs.renderStates_;
    textureStageStates_ = rhs.textureStageStates_;
    samplerStates_ = rhs.samplerStates_;
    if (rhs.transforms_) {
      if (transforms_) {
        *transforms_ = *rhs.transforms_;
      } else {
        transforms_ = std::make_unique<SplitFixedTransformTable>(*rhs.transforms_);
      }
    } else if (transforms_) {
      transforms_->live.clear();
      transforms_->clearPending();
    }
    return *this;
  }
  LiveShadow(LiveShadow&&) noexcept = default;
  LiveShadow& operator=(LiveShadow&&) noexcept = default;

private:
  static const SplitFixedTransformTable& emptyTransforms() noexcept {
    static const SplitFixedTransformTable kEmpty{};
    return kEmpty;
  }
  [[gnu::noinline]] SplitFixedTransformTable& allocateTransformsSlow() noexcept {
    transforms_.reset(new (std::nothrow) SplitFixedTransformTable());
    return *transforms_;
  }
  SplitFixedTransformTable& ensureTransforms() noexcept {
    if (__builtin_expect(!transforms_, 0)) {
      return allocateTransformsSlow();
    }
    return *transforms_;
  }
  bool transformsPendingEmpty() const noexcept {
    return !transforms_ || transforms_->pendingEmpty();
  }

  D9CViewport viewportShadow_{};
  D9CRect scissorShadow_{};
  D9CMaterial materialShadow_{};
  float clipPlaneShadow_[6 * 4]{};
  D9CLight lightShadow_[D9C_DRAW_PACKET_MAX_LIGHTS]{};
  std::uint32_t lightEnableShadow_ = 0;

  RenderStateTableView renderStates() noexcept { return RenderStateTableView(renderStates_.live); }
  TssTableView textureStageStates() noexcept { return TssTableView(textureStageStates_.live); }
  SamplerStateTableView samplerStates() noexcept {
    return SamplerStateTableView(samplerStates_.live);
  }
  TypedTransformTableView transforms() noexcept {
    return TypedTransformTableView(ensureTransforms().live);
  }
  PendingRenderStateTableView pendingRenderStates() noexcept {
    return PendingRenderStateTableView(renderStates_);
  }
  PendingTssTableView pendingTextureStageStates() noexcept {
    return PendingTssTableView(textureStageStates_);
  }
  PendingSamplerStateTableView pendingSamplerStates() noexcept {
    return PendingSamplerStateTableView(samplerStates_);
  }
  PendingTypedTransformTableView pendingTransforms() noexcept {
    return PendingTypedTransformTableView(ensureTransforms());
  }

public:
  ConstRenderStateTableView renderStates() const noexcept {
    return ConstRenderStateTableView(renderStates_.live);
  }
  ConstTssTableView textureStageStates() const noexcept {
    return ConstTssTableView(textureStageStates_.live);
  }
  ConstSamplerStateTableView samplerStates() const noexcept {
    return ConstSamplerStateTableView(samplerStates_.live);
  }
  ConstTypedTransformTableView transforms() const noexcept {
    return ConstTypedTransformTableView((transforms_ ? *transforms_ : emptyTransforms()).live);
  }
  ConstPendingRenderStateTableView pendingRenderStates() const noexcept {
    return ConstPendingRenderStateTableView(renderStates_);
  }
  ConstPendingTssTableView pendingTextureStageStates() const noexcept {
    return ConstPendingTssTableView(textureStageStates_);
  }
  ConstPendingSamplerStateTableView pendingSamplerStates() const noexcept {
    return ConstPendingSamplerStateTableView(samplerStates_);
  }
  ConstPendingTypedTransformTableView pendingTransforms() const noexcept {
    return ConstPendingTypedTransformTableView(transforms_ ? *transforms_ : emptyTransforms());
  }

private:
  void clearServerTables() noexcept {
    renderStates_.live.clear();
    textureStageStates_.live.clear();
    samplerStates_.live.clear();
    if (transforms_) transforms_->live.clear();
  }
  void clearPendingTables() noexcept {
    renderStates_.clearPending();
    textureStageStates_.clearPending();
    samplerStates_.clearPending();
    if (transforms_) transforms_->clearPending();
  }

private:
  SplitFixedStateTable<kPeRenderStateSlots> renderStates_{};
  SplitFixedStateMatrix<kPeTextureStageSlots, kPeTextureStageStateSlots> textureStageStates_{};
  SplitFixedStateMatrix<kPeSamplerSlots, kPeSamplerStateSlots> samplerStates_{};
  // Cold 17.1 KB FFP transform table lazily allocated only on first SetTransform.
  std::unique_ptr<SplitFixedTransformTable> transforms_{};
  friend class PeHotStateShadow;
};

// One-word summary bits for `PendingDelta::pendingCategoryMask_`.
inline constexpr std::uint32_t kPePendingCatRenderStates = 1u << 0u;
inline constexpr std::uint32_t kPePendingCatTextures = 1u << 1u;
inline constexpr std::uint32_t kPePendingCatStreams = 1u << 2u;
inline constexpr std::uint32_t kPePendingCatFvf = 1u << 3u;
inline constexpr std::uint32_t kPePendingCatVs = 1u << 4u;
inline constexpr std::uint32_t kPePendingCatPs = 1u << 5u;
inline constexpr std::uint32_t kPePendingCatVdecl = 1u << 6u;
inline constexpr std::uint32_t kPePendingCatIb = 1u << 7u;
inline constexpr std::uint32_t kPePendingCatRt = 1u << 8u;
inline constexpr std::uint32_t kPePendingCatDs = 1u << 9u;
inline constexpr std::uint32_t kPePendingCatViewport = 1u << 10u;
inline constexpr std::uint32_t kPePendingCatScissor = 1u << 11u;
inline constexpr std::uint32_t kPePendingCatMaterial = 1u << 12u;
inline constexpr std::uint32_t kPePendingCatClipPlanes = 1u << 13u;
inline constexpr std::uint32_t kPePendingCatTss = 1u << 14u;
inline constexpr std::uint32_t kPePendingCatSamplers = 1u << 15u;
inline constexpr std::uint32_t kPePendingCatTransforms = 1u << 16u;
inline constexpr std::uint32_t kPePendingCatLights = 1u << 17u;
inline constexpr std::uint32_t kPePendingCatLightEnables = 1u << 18u;
inline constexpr std::uint32_t kPePendingCatColdMask =
    kPePendingCatRt | kPePendingCatDs | kPePendingCatViewport | kPePendingCatScissor |
    kPePendingCatMaterial | kPePendingCatClipPlanes | kPePendingCatTss | kPePendingCatSamplers |
    kPePendingCatTransforms | kPePendingCatLights | kPePendingCatLightEnables;
inline constexpr std::uint32_t kPePendingCatColdHotMask =
    kPePendingCatMaterial | kPePendingCatClipPlanes | kPePendingCatTransforms |
    kPePendingCatLights | kPePendingCatLightEnables;

// Generation-qualified witness for a PendingDelta snapshot.  The generation
// lives in PeHotStateShadow's existing layout reservation so this capability
// adds no hot-state storage.  Consumers must reject stale tickets instead of
// erasing a newer value by key.
struct PendingDeltaTicket {
  std::uint64_t generation = 0u;

  constexpr bool valid() const noexcept { return generation != 0u; }
};

// Clear only represented in-domain bits.  The old per-slot consumers ignored
// out-of-domain bits by construction; retaining that property is what makes a
// bulk settlement a refinement rather than a broad PendingDelta clear.
template <std::uint32_t SlotCount>
constexpr std::uint32_t consumeRepresentedMask(std::uint32_t pending,
                                               std::uint32_t represented) noexcept {
  static_assert(SlotCount <= 32u);
  constexpr std::uint32_t validMask = SlotCount == 32u ? 0xffffffffu : (1u << SlotCount) - 1u;
  return pending & ~(represented & validMask);
}

class alignas(std::uint64_t) PendingDelta {
private:
  // One-word summary bitmask across all 19 pending state categories so
  // `hasPendingHotState()` and `anyCold` evaluate in a single instruction.
  std::uint32_t pendingCategoryMask_ = 0u;
  // Compact 32-bit monotonic generation co-located in the hot PendingDelta
  // cache line (avoiding 64-bit addl/adcl emulation on 32-bit x86).
  std::uint32_t pendingGeneration_ = 1u;
  // Scalar pending categories stay flat and allocation-free. Keyed pending
  // occupancy bitmasks share single value storage in LiveShadow::SplitFixed*.
  std::uint32_t pendingTextureMask_ = 0;
  std::uint32_t pendingStreamMask_ = 0;
  bool pendingFvf_ = false;
  bool pendingVs_ = false;
  bool pendingPs_ = false;
  bool pendingVdecl_ = false;
  bool pendingIb_ = false;
  std::uint32_t pendingRtMask_ = 0;
  bool pendingDs_ = false;
  bool pendingViewport_ = false;
  bool pendingScissor_ = false;
  bool pendingMaterial_ = false;
  std::uint32_t pendingClipPlaneMask_ = 0;
  std::uint32_t pendingLightSlotMask_ = 0;
  std::uint32_t pendingLightEnableValidMask_ = 0;
  std::uint32_t pendingLightEnableMask_ = 0;

  void clearScalarHotState() noexcept {
    pendingCategoryMask_ = 0u;
    pendingTextureMask_ = 0;
    pendingStreamMask_ = 0;
    pendingFvf_ = false;
    pendingVs_ = false;
    pendingPs_ = false;
    pendingVdecl_ = false;
    pendingIb_ = false;
    pendingRtMask_ = 0;
    pendingDs_ = false;
    pendingViewport_ = false;
    pendingScissor_ = false;
    pendingMaterial_ = false;
    pendingClipPlaneMask_ = 0;
    pendingLightSlotMask_ = 0;
    pendingLightEnableValidMask_ = 0;
    pendingLightEnableMask_ = 0;
  }

  friend class PeHotStateShadow;
};

class StateBlockRecorded {
public:
  enum class Category : std::uint8_t {
#define DXMT9_STATEBLOCK_CATEGORY_ENUM_KEYED(name)
#define DXMT9_STATEBLOCK_CATEGORY_ENUM_FIXED(name, storage, type, slots, role) name,
#define DXMT9_STATEBLOCK_CATEGORY_ENUM_CONSTANT(name)
    DXMT9_STATEBLOCK_APPLY_PHYSICAL_INVENTORY(DXMT9_STATEBLOCK_CATEGORY_ENUM_KEYED,
                                              DXMT9_STATEBLOCK_CATEGORY_ENUM_FIXED,
                                              DXMT9_STATEBLOCK_CATEGORY_ENUM_CONSTANT)
#undef DXMT9_STATEBLOCK_CATEGORY_ENUM_KEYED
#undef DXMT9_STATEBLOCK_CATEGORY_ENUM_FIXED
#undef DXMT9_STATEBLOCK_CATEGORY_ENUM_CONSTANT
        Count,
  };

  // The remaining categories are intentionally explicit rather than a
  // heterogeneous map.  Their occupancy bits are the tracked-key set;
  // values are written only by recording-phase setters and are never read
  // by ordinary getters or the producer's pending/live paths.
  using TextureState = FixedTrackedState<StateBlockTextureRef, kPeTextureSlots>;
  class Writer {
  public:
    Writer(const Writer&) = delete;
    Writer& operator=(const Writer&) = delete;
    Writer(Writer&&) = delete;
    Writer& operator=(Writer&&) = delete;

    RenderStateTableView renderStates() noexcept { return state_.renderStates(); }
    TssTableView textureStageStates() noexcept { return state_.textureStageStates(); }
    SamplerStateTableView samplerStates() noexcept { return state_.samplerStates(); }
    TypedTransformTableView transforms() noexcept { return state_.transforms(); }
#define DXMT9_STATEBLOCK_WRITER_ACCESSOR(name, storage, type, slots, role)  \
  auto name() noexcept {                                                    \
    using Key = StateBlockFixedSlotKey<StateBlockApplyPhysicalStore::name>; \
    return FixedTrackedStateWriter<Key, type, slots>(state_.storage);       \
  }
#define DXMT9_STATEBLOCK_WRITER_ACCESSOR_KEYED(name)
#define DXMT9_STATEBLOCK_WRITER_ACCESSOR_CONSTANT(name)
    DXMT9_STATEBLOCK_APPLY_PHYSICAL_INVENTORY(DXMT9_STATEBLOCK_WRITER_ACCESSOR_KEYED,
                                              DXMT9_STATEBLOCK_WRITER_ACCESSOR,
                                              DXMT9_STATEBLOCK_WRITER_ACCESSOR_CONSTANT)
#undef DXMT9_STATEBLOCK_WRITER_ACCESSOR_KEYED
#undef DXMT9_STATEBLOCK_WRITER_ACCESSOR_CONSTANT
#undef DXMT9_STATEBLOCK_WRITER_ACCESSOR
    PeStateBlockConstRecorded& constants() noexcept { return state_.constants; }
    template <typename Release>
    void selectFvf(std::uint32_t value, Release&& release) noexcept {
      auto declarations = vertexDeclaration();
      const auto declarationKey =
          stateBlockFixedSlotKey<StateBlockApplyPhysicalStore::vertexDeclaration>(0u);
      StateBlockVertexDeclarationRef prior{};
      if (declarations.get(declarationKey, prior)) {
        release(prior);
        declarations.erase(declarationKey);
      }
      state_.vertexDeclarationRecorded = false;
      fvf().set(stateBlockFixedSlotKey<StateBlockApplyPhysicalStore::fvf>(0u), value);
    }
    void selectVertexDeclaration() noexcept {
      fvf().erase(stateBlockFixedSlotKey<StateBlockApplyPhysicalStore::fvf>(0u));
      state_.vertexDeclarationRecorded = true;
    }
    void setVertexDeclarationRecorded(bool value) noexcept {
      state_.vertexDeclarationRecorded = value;
    }
    void clear() noexcept { state_.clearForBegin(); }

  private:
    explicit Writer(StateBlockRecorded& state) noexcept : state_(state) {}
    StateBlockRecorded& state_;
    friend class StateBlockRecorded;
  };

  Writer writer() noexcept { return Writer(*this); }
  const StateBlockRecorded& snapshot() const noexcept { return *this; }

#define DXMT9_STATEBLOCK_DECLARE_ACCESSOR(name, storage, type, slots, role) \
  using name##State = FixedTrackedState<type, slots>;                       \
  const name##State& name() const noexcept {                                \
    return storage;                                                         \
  }
#define DXMT9_STATEBLOCK_ACCESSOR_KEYED(name)
#define DXMT9_STATEBLOCK_ACCESSOR_CONSTANT(name)
  DXMT9_STATEBLOCK_APPLY_PHYSICAL_INVENTORY(DXMT9_STATEBLOCK_ACCESSOR_KEYED,
                                            DXMT9_STATEBLOCK_DECLARE_ACCESSOR,
                                            DXMT9_STATEBLOCK_ACCESSOR_CONSTANT)
#undef DXMT9_STATEBLOCK_ACCESSOR_KEYED
#undef DXMT9_STATEBLOCK_ACCESSOR_CONSTANT
#undef DXMT9_STATEBLOCK_DECLARE_ACCESSOR

  bool vertexDeclarationWasRecorded() const noexcept { return vertexDeclarationRecorded; }

private:
  // Fixed, kind-qualified recorded sets. Explicit recording writes are
  // last-write-wins; MultiplyTransform never enters transforms_.
  bool vertexDeclarationRecorded = false;

  template <typename Fn>
  void forEachCategory(Fn&& fn) noexcept {
#define DXMT9_STATEBLOCK_VISIT_CATEGORY(name, storage, type, slots, role) \
  fn(Category::name, storage);
#define DXMT9_STATEBLOCK_VISIT_CATEGORY_KEYED(name)
#define DXMT9_STATEBLOCK_VISIT_CATEGORY_CONSTANT(name)
    DXMT9_STATEBLOCK_APPLY_PHYSICAL_INVENTORY(DXMT9_STATEBLOCK_VISIT_CATEGORY_KEYED,
                                              DXMT9_STATEBLOCK_VISIT_CATEGORY,
                                              DXMT9_STATEBLOCK_VISIT_CATEGORY_CONSTANT)
#undef DXMT9_STATEBLOCK_VISIT_CATEGORY_KEYED
#undef DXMT9_STATEBLOCK_VISIT_CATEGORY_CONSTANT
#undef DXMT9_STATEBLOCK_VISIT_CATEGORY
  }

public:
  template <typename Fn>
  void forEachCategory(Fn&& fn) const noexcept {
#define DXMT9_STATEBLOCK_VISIT_CATEGORY_CONST(name, storage, type, slots, role) \
  fn(Category::name, storage);
#define DXMT9_STATEBLOCK_VISIT_CATEGORY_CONST_KEYED(name)
#define DXMT9_STATEBLOCK_VISIT_CATEGORY_CONST_CONSTANT(name)
    DXMT9_STATEBLOCK_APPLY_PHYSICAL_INVENTORY(DXMT9_STATEBLOCK_VISIT_CATEGORY_CONST_KEYED,
                                              DXMT9_STATEBLOCK_VISIT_CATEGORY_CONST,
                                              DXMT9_STATEBLOCK_VISIT_CATEGORY_CONST_CONSTANT)
#undef DXMT9_STATEBLOCK_VISIT_CATEGORY_CONST_KEYED
#undef DXMT9_STATEBLOCK_VISIT_CATEGORY_CONST_CONSTANT
#undef DXMT9_STATEBLOCK_VISIT_CATEGORY_CONST
  }

private:
  template <typename Fn>
  void forEachTypedCategory(Fn&& fn) noexcept {
#define DXMT9_STATEBLOCK_VISIT_TYPED(name, storage, type, slots, role) \
  fn.template operator()<Category::name>(storage);
#define DXMT9_STATEBLOCK_VISIT_TYPED_KEYED(name)
#define DXMT9_STATEBLOCK_VISIT_TYPED_CONSTANT(name)
    DXMT9_STATEBLOCK_APPLY_PHYSICAL_INVENTORY(DXMT9_STATEBLOCK_VISIT_TYPED_KEYED,
                                              DXMT9_STATEBLOCK_VISIT_TYPED,
                                              DXMT9_STATEBLOCK_VISIT_TYPED_CONSTANT)
#undef DXMT9_STATEBLOCK_VISIT_TYPED_KEYED
#undef DXMT9_STATEBLOCK_VISIT_TYPED_CONSTANT
#undef DXMT9_STATEBLOCK_VISIT_TYPED
  }

public:
  template <typename Fn>
  void forEachTypedCategory(Fn&& fn) const noexcept {
#define DXMT9_STATEBLOCK_VISIT_TYPED_CONST(name, storage, type, slots, role) \
  fn.template operator()<Category::name>(storage);
#define DXMT9_STATEBLOCK_VISIT_TYPED_CONST_KEYED(name)
#define DXMT9_STATEBLOCK_VISIT_TYPED_CONST_CONSTANT(name)
    DXMT9_STATEBLOCK_APPLY_PHYSICAL_INVENTORY(DXMT9_STATEBLOCK_VISIT_TYPED_CONST_KEYED,
                                              DXMT9_STATEBLOCK_VISIT_TYPED_CONST,
                                              DXMT9_STATEBLOCK_VISIT_TYPED_CONST_CONSTANT)
#undef DXMT9_STATEBLOCK_VISIT_TYPED_CONST_KEYED
#undef DXMT9_STATEBLOCK_VISIT_TYPED_CONST_CONSTANT
#undef DXMT9_STATEBLOCK_VISIT_TYPED_CONST
  }

private:
  template <StateBlockApplyPhysicalStore Store>
  decltype(auto) applyPhysicalStorage() noexcept {
    if constexpr (Store == StateBlockApplyPhysicalStore::renderStates) {
      return renderStates();
    } else if constexpr (Store == StateBlockApplyPhysicalStore::textureStageStates) {
      return textureStageStates();
    } else if constexpr (Store == StateBlockApplyPhysicalStore::samplerStates) {
      return samplerStates();
    } else if constexpr (Store == StateBlockApplyPhysicalStore::transforms) {
      return transforms();
#define DXMT9_STATEBLOCK_STORAGE_KEYED(name)
#define DXMT9_STATEBLOCK_STORAGE_FIXED(name, storage, type, slots, role) \
  }                                                                      \
  else if constexpr (Store == StateBlockApplyPhysicalStore::name) {      \
    return (storage);
#define DXMT9_STATEBLOCK_STORAGE_CONSTANT(name)                     \
  }                                                                 \
  else if constexpr (Store == StateBlockApplyPhysicalStore::name) { \
    return (constants.name);
      DXMT9_STATEBLOCK_APPLY_PHYSICAL_INVENTORY(DXMT9_STATEBLOCK_STORAGE_KEYED,
                                                DXMT9_STATEBLOCK_STORAGE_FIXED,
                                                DXMT9_STATEBLOCK_STORAGE_CONSTANT)
#undef DXMT9_STATEBLOCK_STORAGE_KEYED
#undef DXMT9_STATEBLOCK_STORAGE_FIXED
#undef DXMT9_STATEBLOCK_STORAGE_CONSTANT
    } else {
      []<bool handled = false>() {
        static_assert(handled, "StateBlock physical storage omitted");
      }();
    }
  }

public:
  template <StateBlockApplyPhysicalStore Store>
  decltype(auto) applyPhysicalStorage() const noexcept {
    if constexpr (Store == StateBlockApplyPhysicalStore::renderStates) {
      return renderStates();
    } else if constexpr (Store == StateBlockApplyPhysicalStore::textureStageStates) {
      return textureStageStates();
    } else if constexpr (Store == StateBlockApplyPhysicalStore::samplerStates) {
      return samplerStates();
    } else if constexpr (Store == StateBlockApplyPhysicalStore::transforms) {
      return transforms();
#define DXMT9_STATEBLOCK_CONST_STORAGE_KEYED(name)
#define DXMT9_STATEBLOCK_CONST_STORAGE_FIXED(name, storage, type, slots, role) \
  }                                                                            \
  else if constexpr (Store == StateBlockApplyPhysicalStore::name) {            \
    return std::as_const(storage);
#define DXMT9_STATEBLOCK_CONST_STORAGE_CONSTANT(name)               \
  }                                                                 \
  else if constexpr (Store == StateBlockApplyPhysicalStore::name) { \
    return std::as_const(constants.name);
      DXMT9_STATEBLOCK_APPLY_PHYSICAL_INVENTORY(DXMT9_STATEBLOCK_CONST_STORAGE_KEYED,
                                                DXMT9_STATEBLOCK_CONST_STORAGE_FIXED,
                                                DXMT9_STATEBLOCK_CONST_STORAGE_CONSTANT)
#undef DXMT9_STATEBLOCK_CONST_STORAGE_KEYED
#undef DXMT9_STATEBLOCK_CONST_STORAGE_FIXED
#undef DXMT9_STATEBLOCK_CONST_STORAGE_CONSTANT
    } else {
      []<bool handled = false>() {
        static_assert(handled, "StateBlock physical storage omitted");
      }();
    }
  }

private:
  template <typename Fn>
  void forEachApplyPhysical(Fn&& fn) noexcept {
#define DXMT9_STATEBLOCK_VISIT_PHYSICAL_KEYED(name)           \
  fn.template operator()<StateBlockApplyPhysicalStore::name>( \
      applyPhysicalStorage<StateBlockApplyPhysicalStore::name>());
#define DXMT9_STATEBLOCK_VISIT_PHYSICAL_FIXED(name, storage, type, slots, role) \
  DXMT9_STATEBLOCK_VISIT_PHYSICAL_KEYED(name)
#define DXMT9_STATEBLOCK_VISIT_PHYSICAL_CONSTANT(name) DXMT9_STATEBLOCK_VISIT_PHYSICAL_KEYED(name)
    DXMT9_STATEBLOCK_APPLY_PHYSICAL_INVENTORY(DXMT9_STATEBLOCK_VISIT_PHYSICAL_KEYED,
                                              DXMT9_STATEBLOCK_VISIT_PHYSICAL_FIXED,
                                              DXMT9_STATEBLOCK_VISIT_PHYSICAL_CONSTANT)
#undef DXMT9_STATEBLOCK_VISIT_PHYSICAL_KEYED
#undef DXMT9_STATEBLOCK_VISIT_PHYSICAL_FIXED
#undef DXMT9_STATEBLOCK_VISIT_PHYSICAL_CONSTANT
  }

public:
  template <typename Fn>
  void forEachApplyPhysical(Fn&& fn) const noexcept {
#define DXMT9_STATEBLOCK_VISIT_CONST_PHYSICAL_KEYED(name)     \
  fn.template operator()<StateBlockApplyPhysicalStore::name>( \
      applyPhysicalStorage<StateBlockApplyPhysicalStore::name>());
#define DXMT9_STATEBLOCK_VISIT_CONST_PHYSICAL_FIXED(name, storage, type, slots, role) \
  DXMT9_STATEBLOCK_VISIT_CONST_PHYSICAL_KEYED(name)
#define DXMT9_STATEBLOCK_VISIT_CONST_PHYSICAL_CONSTANT(name) \
  DXMT9_STATEBLOCK_VISIT_CONST_PHYSICAL_KEYED(name)
    DXMT9_STATEBLOCK_APPLY_PHYSICAL_INVENTORY(DXMT9_STATEBLOCK_VISIT_CONST_PHYSICAL_KEYED,
                                              DXMT9_STATEBLOCK_VISIT_CONST_PHYSICAL_FIXED,
                                              DXMT9_STATEBLOCK_VISIT_CONST_PHYSICAL_CONSTANT)
#undef DXMT9_STATEBLOCK_VISIT_CONST_PHYSICAL_KEYED
#undef DXMT9_STATEBLOCK_VISIT_CONST_PHYSICAL_FIXED
#undef DXMT9_STATEBLOCK_VISIT_CONST_PHYSICAL_CONSTANT
  }

  template <typename Fn>
  void forEachOwnedComRef(Fn&& fn) const noexcept {
    forEachApplyPhysical([&]<StateBlockApplyPhysicalStore Store>(const auto& storage) {
      constexpr auto descriptor = stateBlockApplyPhysicalDescriptor<Store>();
      if constexpr (descriptor.kind == StateBlockApplyPhysicalKind::Fixed) {
        storage.forEach(
            [&](std::size_t, const auto& value) { visitOwnedValue<descriptor.role>(value, fn); });
      }
    });
  }

  bool has(Category wanted) const noexcept {
    bool present = false;
    forEachCategory([&](Category category, const auto& values) {
      present = present || (category == wanted && !values.empty());
    });
    return present;
  }

private:
  RenderStateTableView renderStates() noexcept { return RenderStateTableView(renderStates_); }
  TssTableView textureStageStates() noexcept { return TssTableView(textureStageStates_); }
  SamplerStateTableView samplerStates() noexcept { return SamplerStateTableView(samplerStates_); }
  TypedTransformTableView transforms() noexcept { return TypedTransformTableView(transforms_); }

public:
  ConstRenderStateTableView renderStates() const noexcept {
    return ConstRenderStateTableView(renderStates_);
  }
  ConstTssTableView textureStageStates() const noexcept {
    return ConstTssTableView(textureStageStates_);
  }
  ConstSamplerStateTableView samplerStates() const noexcept {
    return ConstSamplerStateTableView(samplerStates_);
  }
  ConstTypedTransformTableView transforms() const noexcept {
    return ConstTypedTransformTableView(transforms_);
  }
  const PeStateBlockConstRecorded& constantSnapshot() const noexcept { return constants; }

private:
  void clearForBegin() noexcept {
    forEachApplyPhysical([]<StateBlockApplyPhysicalStore>(auto&& storage) { storage.clear(); });
    vertexDeclarationRecorded = false;
  }

private:
  template <StateBlockApplyCategoryRole Role, typename T, typename Fn>
  static void visitOwnedValue(const T& value, Fn&& fn) noexcept {
    constexpr bool ownsComRef =
        Role == StateBlockApplyCategoryRole::CandidateOwnedVertexDeclaration ||
        Role >= StateBlockApplyCategoryRole::StagedTexture;
    if constexpr (ownsComRef) {
      static_assert(
          requires { value.raw(); } || std::is_same_v<T, StateBlockStreamSourceValue>,
          "owned StateBlock category needs a typed COM ref");
      if constexpr (requires { value.raw(); }) {
        fn(value);
      } else {
        fn(value.buffer);
      }
    } else {
      static_assert(
          !requires { value.raw(); } && !std::is_same_v<T, StateBlockStreamSourceValue>,
          "COM-ref StateBlock category needs an ownership role");
    }
  }

#define DXMT9_STATEBLOCK_DECLARE_STORAGE(name, storage, type, slots, role) \
  FixedTrackedState<type, slots> storage{};
#define DXMT9_STATEBLOCK_DECLARE_STORAGE_KEYED(name)
#define DXMT9_STATEBLOCK_DECLARE_STORAGE_CONSTANT(name)
  DXMT9_STATEBLOCK_APPLY_PHYSICAL_INVENTORY(DXMT9_STATEBLOCK_DECLARE_STORAGE_KEYED,
                                            DXMT9_STATEBLOCK_DECLARE_STORAGE,
                                            DXMT9_STATEBLOCK_DECLARE_STORAGE_CONSTANT)
#undef DXMT9_STATEBLOCK_DECLARE_STORAGE_KEYED
#undef DXMT9_STATEBLOCK_DECLARE_STORAGE_CONSTANT
#undef DXMT9_STATEBLOCK_DECLARE_STORAGE
  FixedStateTable<kPeRenderStateSlots> renderStates_{};
  FixedStateMatrix<kPeTextureStageSlots, kPeTextureStageStateSlots> textureStageStates_{};
  FixedStateMatrix<kPeSamplerSlots, kPeSamplerStateSlots> samplerStates_{};
  FixedTransformTable transforms_{};
  PeStateBlockConstRecorded constants{};
};

#undef DXMT9_STATEBLOCK_APPLY_PHYSICAL_INVENTORY

class PeHotStateShadow : public LiveShadow, public PendingDelta {
  class Maintenance {
  public:
    // Scalar domains are only mutable through this capability.  The
    // references remain flat members of the hot shadow; this wrapper is
    // a borrowed, allocation-free phase token for bounded production
    // writers.
    D9CViewport& viewportShadow() noexcept { return shadow_.LiveShadow::viewportShadow_; }
    D9CRect& scissorShadow() noexcept { return shadow_.LiveShadow::scissorShadow_; }
    D9CMaterial& materialShadow() noexcept { return shadow_.LiveShadow::materialShadow_; }
    float* clipPlaneShadow() noexcept { return shadow_.LiveShadow::clipPlaneShadow_; }
    D9CLight* lightShadow() noexcept { return shadow_.LiveShadow::lightShadow_; }
    std::uint32_t& lightEnableShadow() noexcept { return shadow_.LiveShadow::lightEnableShadow_; }
    std::uint32_t& pendingTextureMask() noexcept {
      return shadow_.PendingDelta::pendingTextureMask_;
    }
    std::uint32_t& pendingStreamMask() noexcept { return shadow_.PendingDelta::pendingStreamMask_; }
    bool& pendingFvf() noexcept { return shadow_.PendingDelta::pendingFvf_; }
    bool& pendingVs() noexcept { return shadow_.PendingDelta::pendingVs_; }
    bool& pendingPs() noexcept { return shadow_.PendingDelta::pendingPs_; }
    bool& pendingVdecl() noexcept { return shadow_.PendingDelta::pendingVdecl_; }
    bool& pendingIb() noexcept { return shadow_.PendingDelta::pendingIb_; }
    std::uint32_t& pendingRtMask() noexcept { return shadow_.PendingDelta::pendingRtMask_; }
    bool& pendingDs() noexcept { return shadow_.PendingDelta::pendingDs_; }
    bool& pendingViewport() noexcept { return shadow_.PendingDelta::pendingViewport_; }
    bool& pendingScissor() noexcept { return shadow_.PendingDelta::pendingScissor_; }
    bool& pendingMaterial() noexcept { return shadow_.PendingDelta::pendingMaterial_; }
    std::uint32_t& pendingClipPlaneMask() noexcept {
      return shadow_.PendingDelta::pendingClipPlaneMask_;
    }
    std::uint32_t& pendingLightSlotMask() noexcept {
      return shadow_.PendingDelta::pendingLightSlotMask_;
    }
    std::uint32_t& pendingLightEnableValidMask() noexcept {
      return shadow_.PendingDelta::pendingLightEnableValidMask_;
    }
    std::uint32_t& pendingLightEnableMask() noexcept {
      return shadow_.PendingDelta::pendingLightEnableMask_;
    }
    RenderStateTableView renderStateShadowTyped() noexcept {
      return shadow_.LiveShadow::renderStates();
    }
    PendingRenderStateTableView pendingRenderStatesTyped() noexcept {
      return shadow_.LiveShadow::pendingRenderStates();
    }
    TssTableView tssShadowTyped() noexcept { return shadow_.LiveShadow::textureStageStates(); }
    PendingTssTableView pendingTssTyped() noexcept {
      return shadow_.LiveShadow::pendingTextureStageStates();
    }
    SamplerStateTableView samplerStateShadowTyped() noexcept {
      return shadow_.LiveShadow::samplerStates();
    }
    PendingSamplerStateTableView pendingSamplerStatesTyped() noexcept {
      return shadow_.LiveShadow::pendingSamplerStates();
    }
    TypedTransformTableView transformShadowTyped() noexcept {
      return shadow_.LiveShadow::transforms();
    }
    PendingTypedTransformTableView pendingTransformsTyped() noexcept {
      return shadow_.LiveShadow::pendingTransforms();
    }
    void clearServerShadowTables() noexcept { shadow_.LiveShadow::clearServerTables(); }

  private:
    explicit Maintenance(PeHotStateShadow& shadow) noexcept : shadow_(shadow) {
      // Mutable references are an intentionally conservative invalidation
      // point for plans that may have borrowed the pending frontier.
      shadow_.bumpPendingGeneration();
    }
    PeHotStateShadow& shadow_;
    friend class PeHotStateShadow;

  public:
    ~Maintenance() noexcept { shadow_.recomputePendingCategoryMask(); }
  };

public:
  class Transition {
  public:
    __attribute__((always_inline)) void setRenderState(RenderStateSlot key,
                                                       std::uint32_t value) noexcept {
      shadow_.LiveShadow::renderStates_.setBoth(rawSlot(key), value);
      shadow_.PendingDelta::pendingCategoryMask_ |= kPePendingCatRenderStates;
      shadow_.bumpPendingGeneration();
    }
    __attribute__((always_inline)) SplitStateFastSetStatus trySetRenderStateFast(
        RenderStateSlot key, std::uint32_t value, std::uint32_t maxPending) noexcept {
      const auto status =
          shadow_.LiveShadow::renderStates_.trySetLiveAndPending(rawSlot(key), value, maxPending);
      if (status == SplitStateFastSetStatus::Applied) {
        shadow_.PendingDelta::pendingCategoryMask_ |= kPePendingCatRenderStates;
        shadow_.bumpPendingGeneration();
      }
      return status;
    }
    __attribute__((always_inline)) void setTextureStageState(TextureStageIndex stage,
                                                             TextureStageStateType type,
                                                             std::uint32_t value) noexcept {
      shadow_.LiveShadow::textureStageStates_.setBoth(rawSlot(stage), rawSlot(type), value);
      shadow_.PendingDelta::pendingCategoryMask_ |= kPePendingCatTss;
      shadow_.bumpPendingGeneration();
    }
    __attribute__((always_inline)) SplitStateFastSetStatus
    trySetTextureStageStateFast(TextureStageIndex stage, TextureStageStateType type,
                                std::uint32_t value, std::uint32_t maxPending) noexcept {
      const auto status = shadow_.LiveShadow::textureStageStates_.trySetLiveAndPending(
          rawSlot(stage), rawSlot(type), value, maxPending);
      if (status == SplitStateFastSetStatus::Applied) {
        shadow_.PendingDelta::pendingCategoryMask_ |= kPePendingCatTss;
        shadow_.bumpPendingGeneration();
      }
      return status;
    }
    __attribute__((always_inline)) void setSamplerState(SamplerIndex sampler, SamplerStateType type,
                                                        std::uint32_t value) noexcept {
      shadow_.LiveShadow::samplerStates_.setBoth(rawSlot(sampler), rawSlot(type), value);
      shadow_.PendingDelta::pendingCategoryMask_ |= kPePendingCatSamplers;
      shadow_.bumpPendingGeneration();
    }
    __attribute__((always_inline)) SplitStateFastSetStatus
    trySetSamplerStateFast(SamplerIndex sampler, SamplerStateType type, std::uint32_t value,
                           std::uint32_t maxPending) noexcept {
      const auto status = shadow_.LiveShadow::samplerStates_.trySetLiveAndPending(
          rawSlot(sampler), rawSlot(type), value, maxPending);
      if (status == SplitStateFastSetStatus::Applied) {
        shadow_.PendingDelta::pendingCategoryMask_ |= kPePendingCatSamplers;
        shadow_.bumpPendingGeneration();
      }
      return status;
    }
    void setTransform(TransformState key, const D9CMatrix& value) noexcept {
      shadow_.LiveShadow::ensureTransforms().setBoth(rawSlot(key), value);
      shadow_.PendingDelta::pendingCategoryMask_ |= kPePendingCatTransforms;
      shadow_.bumpPendingGeneration();
    }
    void setViewport(const D9CViewport& value) noexcept {
      shadow_.LiveShadow::viewportShadow_ = value;
      shadow_.PendingDelta::pendingViewport_ = true;
      shadow_.PendingDelta::pendingCategoryMask_ |= kPePendingCatViewport;
      shadow_.bumpPendingGeneration();
    }
    void setScissor(const D9CRect& value) noexcept {
      shadow_.LiveShadow::scissorShadow_ = value;
      shadow_.PendingDelta::pendingScissor_ = true;
      shadow_.PendingDelta::pendingCategoryMask_ |= kPePendingCatScissor;
      shadow_.bumpPendingGeneration();
    }
    void setMaterial(const D9CMaterial& value) noexcept {
      shadow_.LiveShadow::materialShadow_ = value;
      shadow_.PendingDelta::pendingMaterial_ = true;
      shadow_.PendingDelta::pendingCategoryMask_ |= kPePendingCatMaterial;
      shadow_.bumpPendingGeneration();
    }
    void setClipPlane(std::uint32_t slot, const float* value) noexcept {
      if (slot >= 6u || !value) return;
      std::memcpy(shadow_.LiveShadow::clipPlaneShadow_ + slot * 4u, value, sizeof(float) * 4u);
      shadow_.PendingDelta::pendingClipPlaneMask_ |= 1u << slot;
      shadow_.PendingDelta::pendingCategoryMask_ |= kPePendingCatClipPlanes;
      shadow_.bumpPendingGeneration();
    }
    void setLight(std::uint32_t slot, const D9CLight& value) noexcept {
      if (slot >= D9C_DRAW_PACKET_MAX_LIGHTS) return;
      shadow_.LiveShadow::lightShadow_[slot] = value;
      shadow_.PendingDelta::pendingLightSlotMask_ |= 1u << slot;
      shadow_.PendingDelta::pendingCategoryMask_ |= kPePendingCatLights;
      shadow_.bumpPendingGeneration();
    }
    void setLightEnable(std::uint32_t slot, bool enabled) noexcept {
      if (slot >= D9C_DRAW_PACKET_MAX_LIGHTS) return;
      const std::uint32_t bit = 1u << slot;
      shadow_.PendingDelta::pendingLightEnableValidMask_ |= bit;
      if (enabled) {
        shadow_.PendingDelta::pendingLightEnableMask_ |= bit;
        shadow_.LiveShadow::lightEnableShadow_ |= bit;
      } else {
        shadow_.PendingDelta::pendingLightEnableMask_ &= ~bit;
        shadow_.LiveShadow::lightEnableShadow_ &= ~bit;
      }
      shadow_.PendingDelta::pendingCategoryMask_ |= kPePendingCatLightEnables;
      shadow_.bumpPendingGeneration();
    }

    template <typename Fn>
      requires std::is_nothrow_invocable_v<Fn&&>
    __attribute__((always_inline)) void bindTexture(std::uint32_t slot, Fn&& bind) noexcept {
      if (slot >= D9C_DRAW_PACKET_MAX_TEXTURES) return;
      std::forward<Fn>(bind)();
      shadow_.PendingDelta::pendingTextureMask_ |= 1u << slot;
      shadow_.PendingDelta::pendingCategoryMask_ |= kPePendingCatTextures;
      shadow_.bumpPendingGeneration();
    }
    template <typename Fn>
      requires std::is_nothrow_invocable_v<Fn&&>
    __attribute__((always_inline)) void bindStream(std::uint32_t slot, Fn&& bind) noexcept {
      if (slot >= D9C_DRAW_PACKET_MAX_STREAMS) return;
      std::forward<Fn>(bind)();
      shadow_.PendingDelta::pendingStreamMask_ |= 1u << slot;
      shadow_.PendingDelta::pendingCategoryMask_ |= kPePendingCatStreams;
      shadow_.bumpPendingGeneration();
    }
    template <typename Fn>
      requires std::is_nothrow_invocable_v<Fn&&>
    __attribute__((always_inline)) void bindRenderTarget(std::uint32_t slot, Fn&& bind) noexcept {
      if (slot >= D9C_DRAW_PACKET_MAX_RENDER_TARGETS) return;
      std::forward<Fn>(bind)();
      shadow_.PendingDelta::pendingRtMask_ |= 1u << slot;
      shadow_.PendingDelta::pendingCategoryMask_ |= kPePendingCatRt;
      shadow_.bumpPendingGeneration();
    }
    template <typename Fn>
      requires std::is_nothrow_invocable_v<Fn&&>
    __attribute__((always_inline)) void bindDepthStencil(Fn&& bind) noexcept {
      std::forward<Fn>(bind)();
      shadow_.PendingDelta::pendingDs_ = true;
      shadow_.PendingDelta::pendingCategoryMask_ |= kPePendingCatDs;
      shadow_.bumpPendingGeneration();
    }
    template <typename Fn>
      requires std::is_nothrow_invocable_v<Fn&&>
    __attribute__((always_inline)) void bindVertexInput(Fn&& bind) noexcept {
      std::forward<Fn>(bind)();
      shadow_.PendingDelta::pendingFvf_ = true;
      shadow_.PendingDelta::pendingVdecl_ = true;
      shadow_.PendingDelta::pendingCategoryMask_ |= (kPePendingCatFvf | kPePendingCatVdecl);
      shadow_.bumpPendingGeneration();
    }
    template <typename Fn>
      requires std::is_nothrow_invocable_v<Fn&&>
    __attribute__((always_inline)) void bindVertexShader(Fn&& bind) noexcept {
      std::forward<Fn>(bind)();
      shadow_.PendingDelta::pendingVs_ = true;
      shadow_.PendingDelta::pendingCategoryMask_ |= kPePendingCatVs;
      shadow_.bumpPendingGeneration();
    }
    template <typename Fn>
      requires std::is_nothrow_invocable_v<Fn&&>
    __attribute__((always_inline)) void bindPixelShader(Fn&& bind) noexcept {
      std::forward<Fn>(bind)();
      shadow_.PendingDelta::pendingPs_ = true;
      shadow_.PendingDelta::pendingCategoryMask_ |= kPePendingCatPs;
      shadow_.bumpPendingGeneration();
    }
    template <typename Fn>
      requires std::is_nothrow_invocable_v<Fn&&>
    __attribute__((always_inline)) void bindIndexBuffer(Fn&& bind) noexcept {
      std::forward<Fn>(bind)();
      shadow_.PendingDelta::pendingIb_ = true;
      shadow_.PendingDelta::pendingCategoryMask_ |= kPePendingCatIb;
      shadow_.bumpPendingGeneration();
    }

  private:
    explicit Transition(PeHotStateShadow& shadow) noexcept : shadow_(shadow) {}
    PeHotStateShadow& shadow_;
    friend class PeHotStateShadow;
  };

  // Immutable, ticket-scoped view of the PendingDelta frontier.  The view
  // borrows the hot shadow and is therefore only valid while its generation
  // witness still matches.  This keeps the producer from accidentally
  // reading a newer setter frontier after a plan has been prepared.
  class PendingDeltaView {
  public:
    PendingDeltaView() noexcept = default;
    bool valid() const noexcept {
      return shadow_ != nullptr && ticket_.valid() && shadow_->pendingTicketMatches(ticket_);
    }
    PendingDeltaTicket ticket() const noexcept { return ticket_; }
    std::uint32_t pendingTextureMask() const noexcept {
      return shadow_->PendingDelta::pendingTextureMask_;
    }
    std::uint32_t pendingStreamMask() const noexcept {
      return shadow_->PendingDelta::pendingStreamMask_;
    }
    bool pendingFvf() const noexcept { return shadow_->PendingDelta::pendingFvf_; }
    bool pendingVs() const noexcept { return shadow_->PendingDelta::pendingVs_; }
    bool pendingPs() const noexcept { return shadow_->PendingDelta::pendingPs_; }
    bool pendingVdecl() const noexcept { return shadow_->PendingDelta::pendingVdecl_; }
    bool pendingIb() const noexcept { return shadow_->PendingDelta::pendingIb_; }
    std::uint32_t pendingRtMask() const noexcept { return shadow_->PendingDelta::pendingRtMask_; }
    bool pendingDs() const noexcept { return shadow_->PendingDelta::pendingDs_; }
    bool pendingViewport() const noexcept { return shadow_->PendingDelta::pendingViewport_; }
    bool pendingScissor() const noexcept { return shadow_->PendingDelta::pendingScissor_; }
    bool pendingMaterial() const noexcept { return shadow_->PendingDelta::pendingMaterial_; }
    std::uint32_t pendingClipPlaneMask() const noexcept {
      return shadow_->PendingDelta::pendingClipPlaneMask_;
    }
    std::uint32_t pendingLightSlotMask() const noexcept {
      return shadow_->PendingDelta::pendingLightSlotMask_;
    }
    std::uint32_t pendingLightEnableValidMask() const noexcept {
      return shadow_->PendingDelta::pendingLightEnableValidMask_;
    }
    ConstPendingRenderStateTableView pendingRenderStatesTyped() const noexcept {
      return shadow_->LiveShadow::pendingRenderStates();
    }
    ConstPendingTssTableView pendingTssTyped() const noexcept {
      return shadow_->LiveShadow::pendingTextureStageStates();
    }
    ConstPendingSamplerStateTableView pendingSamplerStatesTyped() const noexcept {
      return shadow_->LiveShadow::pendingSamplerStates();
    }
    ConstPendingTypedTransformTableView pendingTransformsTyped() const noexcept {
      return shadow_->LiveShadow::pendingTransforms();
    }

  private:
    PendingDeltaView(const PeHotStateShadow& shadow, PendingDeltaTicket ticket) noexcept
        : shadow_(&shadow), ticket_(ticket) {}
    const PeHotStateShadow* shadow_ = nullptr;
    PendingDeltaTicket ticket_{};
    friend class PeHotStateShadow;
  };

  PendingDeltaView pendingDeltaView(PendingDeltaTicket ticket = {}) const noexcept {
    const auto current = pendingTicket();
    return PendingDeltaView(*this, ticket.valid() ? ticket : current);
  }

  class Snapshot {
  public:
    const D9CViewport& viewportShadow() const noexcept {
      return shadow_.LiveShadow::viewportShadow_;
    }
    const D9CRect& scissorShadow() const noexcept { return shadow_.LiveShadow::scissorShadow_; }
    const D9CMaterial& materialShadow() const noexcept {
      return shadow_.LiveShadow::materialShadow_;
    }
    const float* clipPlaneShadow() const noexcept { return shadow_.LiveShadow::clipPlaneShadow_; }
    const D9CLight* lightShadow() const noexcept { return shadow_.LiveShadow::lightShadow_; }
    std::uint32_t lightEnableShadow() const noexcept {
      return shadow_.LiveShadow::lightEnableShadow_;
    }
    std::uint32_t pendingTextureMask() const noexcept {
      return shadow_.PendingDelta::pendingTextureMask_;
    }
    std::uint32_t pendingStreamMask() const noexcept {
      return shadow_.PendingDelta::pendingStreamMask_;
    }
    bool pendingFvf() const noexcept { return shadow_.PendingDelta::pendingFvf_; }
    bool pendingVs() const noexcept { return shadow_.PendingDelta::pendingVs_; }
    bool pendingPs() const noexcept { return shadow_.PendingDelta::pendingPs_; }
    bool pendingVdecl() const noexcept { return shadow_.PendingDelta::pendingVdecl_; }
    bool pendingIb() const noexcept { return shadow_.PendingDelta::pendingIb_; }
    std::uint32_t pendingRtMask() const noexcept { return shadow_.PendingDelta::pendingRtMask_; }
    bool pendingDs() const noexcept { return shadow_.PendingDelta::pendingDs_; }
    bool pendingViewport() const noexcept { return shadow_.PendingDelta::pendingViewport_; }
    bool pendingScissor() const noexcept { return shadow_.PendingDelta::pendingScissor_; }
    bool pendingMaterial() const noexcept { return shadow_.PendingDelta::pendingMaterial_; }
    std::uint32_t pendingClipPlaneMask() const noexcept {
      return shadow_.PendingDelta::pendingClipPlaneMask_;
    }
    std::uint32_t pendingLightSlotMask() const noexcept {
      return shadow_.PendingDelta::pendingLightSlotMask_;
    }
    std::uint32_t pendingLightEnableValidMask() const noexcept {
      return shadow_.PendingDelta::pendingLightEnableValidMask_;
    }
    std::uint32_t pendingLightEnableMask() const noexcept {
      return shadow_.PendingDelta::pendingLightEnableMask_;
    }
    ConstRenderStateTableView renderStateShadowTyped() const noexcept {
      return shadow_.LiveShadow::renderStates();
    }
    ConstPendingRenderStateTableView pendingRenderStatesTyped() const noexcept {
      return shadow_.LiveShadow::pendingRenderStates();
    }
    ConstTssTableView tssShadowTyped() const noexcept {
      return shadow_.LiveShadow::textureStageStates();
    }
    ConstPendingTssTableView pendingTssTyped() const noexcept {
      return shadow_.LiveShadow::pendingTextureStageStates();
    }
    ConstSamplerStateTableView samplerStateShadowTyped() const noexcept {
      return shadow_.LiveShadow::samplerStates();
    }
    ConstPendingSamplerStateTableView pendingSamplerStatesTyped() const noexcept {
      return shadow_.LiveShadow::pendingSamplerStates();
    }
    ConstTypedTransformTableView transformShadowTyped() const noexcept {
      return shadow_.LiveShadow::transforms();
    }
    ConstPendingTypedTransformTableView pendingTransformsTyped() const noexcept {
      return shadow_.LiveShadow::pendingTransforms();
    }

  private:
    explicit Snapshot(const PeHotStateShadow& shadow) noexcept : shadow_(shadow) {}
    const PeHotStateShadow& shadow_;
    friend class PeHotStateShadow;
  };

  class ConditionalPendingConsumer;

  class Consumer {
  public:
    bool acceptRenderStateBatch(std::span<const D9CCommandChunkWireRenderState> accepted,
                                const dxmt9::d3d9::pe::AppendPlan& plan) noexcept {
      if (!valid() || !plan.valid() || !plan.consumeRepresentedPending() || !plan.recordDurable()) {
        return false;
      }
      for (const auto& entry : accepted) {
        if (!renderStateSlotKey(entry.state).valid()) return false;
      }
      auto table = shadow_.LiveShadow::pendingRenderStates();
      for (const auto& entry : accepted) {
        table.erase(renderStateSlotKey(entry.state));
      }
      if (shadow_.LiveShadow::renderStates_.pendingEmpty()) {
        shadow_.PendingDelta::pendingCategoryMask_ &= ~kPePendingCatRenderStates;
      }
      return true;
    }
    bool acceptTextureStageStateBatch(std::span<const D9CDrawPacketTextureStageState> accepted,
                                      const dxmt9::d3d9::pe::AppendPlan& plan) noexcept {
      if (!valid() || !plan.valid() || !plan.consumeRepresentedPending() || !plan.recordDurable()) {
        return false;
      }
      for (const auto& entry : accepted) {
        if (!textureStageIndexKey(entry.stage).valid() ||
            !textureStageStateTypeKey(entry.type).valid()) {
          return false;
        }
      }
      auto table = shadow_.LiveShadow::pendingTextureStageStates();
      for (const auto& entry : accepted) {
        table.erase(textureStageIndexKey(entry.stage), textureStageStateTypeKey(entry.type));
      }
      if (shadow_.LiveShadow::textureStageStates_.pendingEmpty()) {
        shadow_.PendingDelta::pendingCategoryMask_ &= ~kPePendingCatTss;
      }
      return true;
    }
    bool acceptSamplerStateBatch(std::span<const D9CDrawPacketSamplerState> accepted,
                                 const dxmt9::d3d9::pe::AppendPlan& plan) noexcept {
      if (!valid() || !plan.valid() || !plan.consumeRepresentedPending() || !plan.recordDurable()) {
        return false;
      }
      for (const auto& entry : accepted) {
        if (!SamplerIndex::fromRaw(entry.sampler).valid() ||
            !SamplerStateType::fromRaw(entry.type).valid()) {
          return false;
        }
      }
      auto table = shadow_.LiveShadow::pendingSamplerStates();
      for (const auto& entry : accepted) {
        table.erase(SamplerIndex::fromRaw(entry.sampler), SamplerStateType::fromRaw(entry.type));
      }
      if (shadow_.LiveShadow::samplerStates_.pendingEmpty()) {
        shadow_.PendingDelta::pendingCategoryMask_ &= ~kPePendingCatSamplers;
      }
      return true;
    }
    bool acceptTransformBatch(std::span<const D9CDrawPacketTransform> accepted,
                              const dxmt9::d3d9::pe::AppendPlan& plan) noexcept {
      if (!valid() || !plan.valid() || !plan.consumeRepresentedPending() || !plan.recordDurable()) {
        return false;
      }
      for (const auto& entry : accepted) {
        if (!transformStateKey(entry.state).valid()) return false;
      }
      if (!shadow_.LiveShadow::transformsPendingEmpty()) {
        auto table = shadow_.LiveShadow::pendingTransforms();
        for (const auto& entry : accepted) {
          table.erase(transformStateKey(entry.state));
        }
      }
      if (shadow_.LiveShadow::transformsPendingEmpty()) {
        shadow_.PendingDelta::pendingCategoryMask_ &= ~kPePendingCatTransforms;
      }
      return true;
    }
    void clearPendingHotState() noexcept {
      shadow_.LiveShadow::clearPendingTables();
      shadow_.PendingDelta::clearScalarHotState();
    }
    void acceptAllRenderStates() noexcept {
      shadow_.LiveShadow::renderStates_.clearPending();
      shadow_.PendingDelta::pendingCategoryMask_ &= ~kPePendingCatRenderStates;
    }
    void acceptAllTextureStageStates() noexcept {
      shadow_.LiveShadow::textureStageStates_.clearPending();
      shadow_.PendingDelta::pendingCategoryMask_ &= ~kPePendingCatTss;
    }
    void acceptAllSamplerStates() noexcept {
      shadow_.LiveShadow::samplerStates_.clearPending();
      shadow_.PendingDelta::pendingCategoryMask_ &= ~kPePendingCatSamplers;
    }
    void acceptAllTransforms() noexcept {
      if (shadow_.LiveShadow::transforms_) shadow_.LiveShadow::transforms_->clearPending();
      shadow_.PendingDelta::pendingCategoryMask_ &= ~kPePendingCatTransforms;
    }
    void acceptTextureMask(std::uint32_t represented) noexcept {
      shadow_.PendingDelta::pendingTextureMask_ =
          consumeRepresentedMask<D9C_DRAW_PACKET_MAX_TEXTURES>(
              shadow_.PendingDelta::pendingTextureMask_, represented);
      if (shadow_.PendingDelta::pendingTextureMask_ == 0u) {
        shadow_.PendingDelta::pendingCategoryMask_ &= ~kPePendingCatTextures;
      }
    }
    void acceptStreamMask(std::uint32_t represented) noexcept {
      shadow_.PendingDelta::pendingStreamMask_ =
          consumeRepresentedMask<D9C_DRAW_PACKET_MAX_STREAMS>(
              shadow_.PendingDelta::pendingStreamMask_, represented);
      if (shadow_.PendingDelta::pendingStreamMask_ == 0u) {
        shadow_.PendingDelta::pendingCategoryMask_ &= ~kPePendingCatStreams;
      }
    }
    void acceptRenderTargetMask(std::uint32_t represented) noexcept {
      shadow_.PendingDelta::pendingRtMask_ =
          consumeRepresentedMask<D9C_DRAW_PACKET_MAX_RENDER_TARGETS>(
              shadow_.PendingDelta::pendingRtMask_, represented);
      if (shadow_.PendingDelta::pendingRtMask_ == 0u) {
        shadow_.PendingDelta::pendingCategoryMask_ &= ~kPePendingCatRt;
      }
    }
    void acceptClipPlaneMask(std::uint32_t represented) noexcept {
      shadow_.PendingDelta::pendingClipPlaneMask_ =
          consumeRepresentedMask<6u>(shadow_.PendingDelta::pendingClipPlaneMask_, represented);
      if (shadow_.PendingDelta::pendingClipPlaneMask_ == 0u) {
        shadow_.PendingDelta::pendingCategoryMask_ &= ~kPePendingCatClipPlanes;
      }
    }
    void acceptLightMask(std::uint32_t represented) noexcept {
      shadow_.PendingDelta::pendingLightSlotMask_ =
          consumeRepresentedMask<D9C_DRAW_PACKET_MAX_LIGHTS>(
              shadow_.PendingDelta::pendingLightSlotMask_, represented);
      if (shadow_.PendingDelta::pendingLightSlotMask_ == 0u) {
        shadow_.PendingDelta::pendingCategoryMask_ &= ~kPePendingCatLights;
      }
    }
    void acceptLightEnableMask(std::uint32_t represented) noexcept {
      const auto pending = consumeRepresentedMask<D9C_DRAW_PACKET_MAX_LIGHTS>(
          shadow_.PendingDelta::pendingLightEnableValidMask_, represented);
      const auto enabled = consumeRepresentedMask<D9C_DRAW_PACKET_MAX_LIGHTS>(
          shadow_.PendingDelta::pendingLightEnableMask_, represented);
      shadow_.PendingDelta::pendingLightEnableValidMask_ = pending;
      shadow_.PendingDelta::pendingLightEnableMask_ = enabled;
      if (pending == 0u) {
        shadow_.PendingDelta::pendingCategoryMask_ &= ~kPePendingCatLightEnables;
      }
    }
    void acceptTexture(std::uint32_t slot) noexcept {
      if (slot < D9C_DRAW_PACKET_MAX_TEXTURES) {
        shadow_.PendingDelta::pendingTextureMask_ &= ~(1u << slot);
        if (shadow_.PendingDelta::pendingTextureMask_ == 0u) {
          shadow_.PendingDelta::pendingCategoryMask_ &= ~kPePendingCatTextures;
        }
      }
    }
    void acceptStream(std::uint32_t slot) noexcept {
      if (slot < D9C_DRAW_PACKET_MAX_STREAMS) {
        shadow_.PendingDelta::pendingStreamMask_ &= ~(1u << slot);
        if (shadow_.PendingDelta::pendingStreamMask_ == 0u) {
          shadow_.PendingDelta::pendingCategoryMask_ &= ~kPePendingCatStreams;
        }
      }
    }
    void acceptVertexShader() noexcept {
      shadow_.PendingDelta::pendingVs_ = false;
      shadow_.PendingDelta::pendingCategoryMask_ &= ~kPePendingCatVs;
    }
    void acceptPixelShader() noexcept {
      shadow_.PendingDelta::pendingPs_ = false;
      shadow_.PendingDelta::pendingCategoryMask_ &= ~kPePendingCatPs;
    }
    void acceptVertexDeclaration() noexcept {
      shadow_.PendingDelta::pendingVdecl_ = false;
      shadow_.PendingDelta::pendingFvf_ = false;
      shadow_.PendingDelta::pendingCategoryMask_ &= ~(kPePendingCatVdecl | kPePendingCatFvf);
    }
    void acceptFvf() noexcept {
      shadow_.PendingDelta::pendingFvf_ = false;
      shadow_.PendingDelta::pendingCategoryMask_ &= ~kPePendingCatFvf;
    }
    void acceptIndexBuffer() noexcept {
      shadow_.PendingDelta::pendingIb_ = false;
      shadow_.PendingDelta::pendingCategoryMask_ &= ~kPePendingCatIb;
    }
    void acceptRenderTarget(std::uint32_t slot) noexcept {
      if (slot < D9C_DRAW_PACKET_MAX_RENDER_TARGETS) {
        shadow_.PendingDelta::pendingRtMask_ &= ~(1u << slot);
        if (shadow_.PendingDelta::pendingRtMask_ == 0u) {
          shadow_.PendingDelta::pendingCategoryMask_ &= ~kPePendingCatRt;
        }
      }
    }
    void acceptDepthStencil() noexcept {
      shadow_.PendingDelta::pendingDs_ = false;
      shadow_.PendingDelta::pendingCategoryMask_ &= ~kPePendingCatDs;
    }
    void acceptViewport() noexcept {
      shadow_.PendingDelta::pendingViewport_ = false;
      shadow_.PendingDelta::pendingCategoryMask_ &= ~kPePendingCatViewport;
    }
    void acceptScissor() noexcept {
      shadow_.PendingDelta::pendingScissor_ = false;
      shadow_.PendingDelta::pendingCategoryMask_ &= ~kPePendingCatScissor;
    }
    void acceptMaterial() noexcept {
      shadow_.PendingDelta::pendingMaterial_ = false;
      shadow_.PendingDelta::pendingCategoryMask_ &= ~kPePendingCatMaterial;
    }
    void acceptClipPlane(std::uint32_t slot) noexcept {
      if (slot < 6u) {
        shadow_.PendingDelta::pendingClipPlaneMask_ &= ~(1u << slot);
        if (shadow_.PendingDelta::pendingClipPlaneMask_ == 0u) {
          shadow_.PendingDelta::pendingCategoryMask_ &= ~kPePendingCatClipPlanes;
        }
      }
    }
    void acceptLight(std::uint32_t slot) noexcept {
      if (slot < D9C_DRAW_PACKET_MAX_LIGHTS) {
        shadow_.PendingDelta::pendingLightSlotMask_ &= ~(1u << slot);
        if (shadow_.PendingDelta::pendingLightSlotMask_ == 0u) {
          shadow_.PendingDelta::pendingCategoryMask_ &= ~kPePendingCatLights;
        }
      }
    }
    void acceptLightEnable(std::uint32_t slot) noexcept {
      if (slot >= D9C_DRAW_PACKET_MAX_LIGHTS) return;
      const std::uint32_t bit = 1u << slot;
      shadow_.PendingDelta::pendingLightEnableValidMask_ &= ~bit;
      shadow_.PendingDelta::pendingLightEnableMask_ &= ~bit;
      if (shadow_.PendingDelta::pendingLightEnableValidMask_ == 0u) {
        shadow_.PendingDelta::pendingCategoryMask_ &= ~kPePendingCatLightEnables;
      }
    }

    bool valid() const noexcept { return true; }

  private:
    explicit Consumer(PeHotStateShadow& shadow) noexcept : shadow_(shadow) {}
    PeHotStateShadow& shadow_;
    friend class ConditionalPendingConsumer;
    friend class PeHotStateShadow;
  };

  // Conditional settlement carries the generation witness separately from
  // the ordinary one-reference consumer.  The hot `Consumer` remains a
  // pointer-sized capability; this cold/conditional form intentionally costs
  // one additional word only at callers that need stale-ticket rejection.
  class ConditionalPendingConsumer {
  public:
    bool valid() const noexcept {
      return ticket_.valid() && consumer_.shadow_.pendingTicketMatches(ticket_);
    }
    bool acceptRenderStateBatch(std::span<const D9CCommandChunkWireRenderState> accepted,
                                const dxmt9::d3d9::pe::AppendPlan& plan) noexcept {
      return valid() && consumer_.acceptRenderStateBatch(accepted, plan);
    }
    bool acceptTextureStageStateBatch(std::span<const D9CDrawPacketTextureStageState> accepted,
                                      const dxmt9::d3d9::pe::AppendPlan& plan) noexcept {
      return valid() && consumer_.acceptTextureStageStateBatch(accepted, plan);
    }
    bool acceptSamplerStateBatch(std::span<const D9CDrawPacketSamplerState> accepted,
                                 const dxmt9::d3d9::pe::AppendPlan& plan) noexcept {
      return valid() && consumer_.acceptSamplerStateBatch(accepted, plan);
    }
    bool acceptTransformBatch(std::span<const D9CDrawPacketTransform> accepted,
                              const dxmt9::d3d9::pe::AppendPlan& plan) noexcept {
      return valid() && consumer_.acceptTransformBatch(accepted, plan);
    }
    void clearPendingHotState() noexcept {
      if (valid()) consumer_.clearPendingHotState();
    }
    void acceptAllRenderStates() noexcept {
      if (valid()) consumer_.acceptAllRenderStates();
    }
    void acceptAllTextureStageStates() noexcept {
      if (valid()) consumer_.acceptAllTextureStageStates();
    }
    void acceptAllSamplerStates() noexcept {
      if (valid()) consumer_.acceptAllSamplerStates();
    }
    void acceptAllTransforms() noexcept {
      if (valid()) consumer_.acceptAllTransforms();
    }
    void acceptTexture(std::uint32_t slot) noexcept {
      if (valid()) consumer_.acceptTexture(slot);
    }
    void acceptStream(std::uint32_t slot) noexcept {
      if (valid()) consumer_.acceptStream(slot);
    }
    void acceptVertexShader() noexcept {
      if (valid()) consumer_.acceptVertexShader();
    }
    void acceptPixelShader() noexcept {
      if (valid()) consumer_.acceptPixelShader();
    }
    void acceptVertexDeclaration() noexcept {
      if (valid()) consumer_.acceptVertexDeclaration();
    }
    void acceptFvf() noexcept {
      if (valid()) consumer_.acceptFvf();
    }
    void acceptIndexBuffer() noexcept {
      if (valid()) consumer_.acceptIndexBuffer();
    }
    void acceptRenderTarget(std::uint32_t slot) noexcept {
      if (valid()) consumer_.acceptRenderTarget(slot);
    }
    void acceptDepthStencil() noexcept {
      if (valid()) consumer_.acceptDepthStencil();
    }
    void acceptViewport() noexcept {
      if (valid()) consumer_.acceptViewport();
    }
    void acceptScissor() noexcept {
      if (valid()) consumer_.acceptScissor();
    }
    void acceptMaterial() noexcept {
      if (valid()) consumer_.acceptMaterial();
    }
    void acceptClipPlane(std::uint32_t slot) noexcept {
      if (valid()) consumer_.acceptClipPlane(slot);
    }
    void acceptLight(std::uint32_t slot) noexcept {
      if (valid()) consumer_.acceptLight(slot);
    }
    void acceptLightEnable(std::uint32_t slot) noexcept {
      if (valid()) consumer_.acceptLightEnable(slot);
    }

  private:
    explicit ConditionalPendingConsumer(PeHotStateShadow& shadow,
                                        PendingDeltaTicket ticket) noexcept
        : consumer_(shadow), ticket_(ticket) {}
    Consumer consumer_;
    PendingDeltaTicket ticket_{};
    friend class PeHotStateShadow;
  };

  Transition transition() noexcept { return Transition(*this); }
  Snapshot snapshot() const noexcept { return Snapshot(*this); }
  Consumer consume() noexcept { return Consumer(*this); }
  ConditionalPendingConsumer consume(PendingDeltaTicket ticket) noexcept {
    return ConditionalPendingConsumer(*this, ticket);
  }

  PendingDeltaTicket pendingTicket() const noexcept {
    return PendingDeltaTicket{static_cast<std::uint64_t>(PendingDelta::pendingGeneration_)};
  }
  bool pendingTicketMatches(PendingDeltaTicket ticket) const noexcept {
    return ticket.valid() &&
           ticket.generation == static_cast<std::uint64_t>(PendingDelta::pendingGeneration_);
  }

#if defined(DXMT9_PE_SHADOW_TEST_SEAM)
  using Writer = Maintenance;
  Writer writer() noexcept { return Writer(*this); }
#endif

  ConstRenderStateTableView renderStateShadowTyped() const noexcept {
    return snapshot().renderStateShadowTyped();
  }
  const D9CViewport& viewportShadow() const noexcept { return LiveShadow::viewportShadow_; }
  const D9CRect& scissorShadow() const noexcept { return LiveShadow::scissorShadow_; }
  const D9CMaterial& materialShadow() const noexcept { return LiveShadow::materialShadow_; }
  const float* clipPlaneShadow() const noexcept { return LiveShadow::clipPlaneShadow_; }
  const D9CLight* lightShadow() const noexcept { return LiveShadow::lightShadow_; }
  std::uint32_t lightEnableShadow() const noexcept { return LiveShadow::lightEnableShadow_; }
  std::uint32_t pendingTextureMask() const noexcept { return PendingDelta::pendingTextureMask_; }
  std::uint32_t pendingStreamMask() const noexcept { return PendingDelta::pendingStreamMask_; }
  bool pendingFvf() const noexcept { return PendingDelta::pendingFvf_; }
  bool pendingVs() const noexcept { return PendingDelta::pendingVs_; }
  bool pendingPs() const noexcept { return PendingDelta::pendingPs_; }
  bool pendingVdecl() const noexcept { return PendingDelta::pendingVdecl_; }
  bool pendingIb() const noexcept { return PendingDelta::pendingIb_; }
  std::uint32_t pendingRtMask() const noexcept { return PendingDelta::pendingRtMask_; }
  bool pendingDs() const noexcept { return PendingDelta::pendingDs_; }
  bool pendingViewport() const noexcept { return PendingDelta::pendingViewport_; }
  bool pendingScissor() const noexcept { return PendingDelta::pendingScissor_; }
  bool pendingMaterial() const noexcept { return PendingDelta::pendingMaterial_; }
  std::uint32_t pendingClipPlaneMask() const noexcept {
    return PendingDelta::pendingClipPlaneMask_;
  }
  std::uint32_t pendingLightSlotMask() const noexcept {
    return PendingDelta::pendingLightSlotMask_;
  }
  std::uint32_t pendingLightEnableValidMask() const noexcept {
    return PendingDelta::pendingLightEnableValidMask_;
  }
  std::uint32_t pendingLightEnableMask() const noexcept {
    return PendingDelta::pendingLightEnableMask_;
  }
  ConstPendingRenderStateTableView pendingRenderStatesTyped() const noexcept {
    return snapshot().pendingRenderStatesTyped();
  }
  ConstTssTableView tssShadowTyped() const noexcept { return snapshot().tssShadowTyped(); }
  ConstPendingTssTableView pendingTssTyped() const noexcept { return snapshot().pendingTssTyped(); }
  ConstSamplerStateTableView samplerStateShadowTyped() const noexcept {
    return snapshot().samplerStateShadowTyped();
  }
  ConstPendingSamplerStateTableView pendingSamplerStatesTyped() const noexcept {
    return snapshot().pendingSamplerStatesTyped();
  }
  ConstTypedTransformTableView transformShadowTyped() const noexcept {
    return snapshot().transformShadowTyped();
  }
  ConstPendingTypedTransformTableView pendingTransformsTyped() const noexcept {
    return snapshot().pendingTransformsTyped();
  }

  std::size_t prepareRenderStateBatch(
      std::span<D9CCommandChunkWireRenderState> out) const noexcept {
    std::size_t count = 0u;
    pendingRenderStatesTyped().forEach([&](RenderStateSlot key, std::uint32_t value) {
      if (count < out.size()) {
        out[count++] = {rawSlot(key), value};
      }
    });
    return count;
  }
  std::size_t prepareTextureStageStateBatch(
      std::span<D9CDrawPacketTextureStageState> out) const noexcept {
    std::size_t count = 0u;
    pendingTssTyped().forEach(
        [&](TextureStageIndex stage, TextureStageStateType type, std::uint32_t value) {
          if (count < out.size()) {
            out[count++] = {rawSlot(stage), rawSlot(type), value};
          }
        });
    return count;
  }
  std::size_t prepareSamplerStateBatch(std::span<D9CDrawPacketSamplerState> out) const noexcept {
    std::size_t count = 0u;
    pendingSamplerStatesTyped().forEach(
        [&](SamplerIndex sampler, SamplerStateType type, std::uint32_t value) {
          if (count < out.size()) {
            out[count++] = {rawSlot(sampler), rawSlot(type), value};
          }
        });
    return count;
  }
  std::size_t prepareTransformBatch(std::span<D9CDrawPacketTransform> out) const noexcept {
    std::size_t count = 0u;
    pendingTransformsTyped().forEach([&](TransformState state, const D9CMatrix& value) {
      if (count < out.size()) {
        out[count++] = {rawSlot(state), 0u, value};
      }
    });
    return count;
  }

  std::uint32_t pendingCategoryMask() const noexcept { return PendingDelta::pendingCategoryMask_; }

  std::uint32_t computeExactPendingCategoryMask() const noexcept {
    std::uint32_t mask = 0u;
    if (!LiveShadow::renderStates_.pendingEmpty()) mask |= kPePendingCatRenderStates;
    if (PendingDelta::pendingTextureMask_ != 0u) mask |= kPePendingCatTextures;
    if (PendingDelta::pendingStreamMask_ != 0u) mask |= kPePendingCatStreams;
    if (PendingDelta::pendingFvf_) mask |= kPePendingCatFvf;
    if (PendingDelta::pendingVs_) mask |= kPePendingCatVs;
    if (PendingDelta::pendingPs_) mask |= kPePendingCatPs;
    if (PendingDelta::pendingVdecl_) mask |= kPePendingCatVdecl;
    if (PendingDelta::pendingIb_) mask |= kPePendingCatIb;
    if (PendingDelta::pendingRtMask_ != 0u) mask |= kPePendingCatRt;
    if (PendingDelta::pendingDs_) mask |= kPePendingCatDs;
    if (PendingDelta::pendingViewport_) mask |= kPePendingCatViewport;
    if (PendingDelta::pendingScissor_) mask |= kPePendingCatScissor;
    if (PendingDelta::pendingMaterial_) mask |= kPePendingCatMaterial;
    if (PendingDelta::pendingClipPlaneMask_ != 0u) mask |= kPePendingCatClipPlanes;
    if (!LiveShadow::textureStageStates_.pendingEmpty()) mask |= kPePendingCatTss;
    if (!LiveShadow::samplerStates_.pendingEmpty()) mask |= kPePendingCatSamplers;
    if (!LiveShadow::transformsPendingEmpty()) mask |= kPePendingCatTransforms;
    if (PendingDelta::pendingLightSlotMask_ != 0u) mask |= kPePendingCatLights;
    if (PendingDelta::pendingLightEnableValidMask_ != 0u) mask |= kPePendingCatLightEnables;
    return mask;
  }

  void recomputePendingCategoryMask() noexcept {
    PendingDelta::pendingCategoryMask_ = computeExactPendingCategoryMask();
  }

  __attribute__((always_inline)) bool hasPendingHotState() const noexcept {
    return PendingDelta::pendingCategoryMask_ != 0u;
  }

  __attribute__((always_inline)) bool hasPendingColdHotState() const noexcept {
    return (PendingDelta::pendingCategoryMask_ & kPePendingCatColdHotMask) != 0u;
  }

  bool renderStateEqualsTyped(RenderStateSlot state, std::uint32_t value) const noexcept {
    std::uint32_t shadowValue = 0;
    return snapshot().renderStateShadowTyped().get(state, shadowValue) && shadowValue == value;
  }

private:
  Maintenance maintenance() noexcept { return Maintenance(*this); }
  friend class D3D9DeviceImpl;

  __attribute__((always_inline)) void bumpPendingGeneration() noexcept {
    const std::uint32_t next = PendingDelta::pendingGeneration_ + 1u;
    PendingDelta::pendingGeneration_ = next != 0u ? next : 1u;
  }
};

static_assert(sizeof(PendingDelta) == 48u);
static_assert(sizeof(LiveShadow) < 6400u);
static_assert(sizeof(PeHotStateShadow) < 6500u);
static_assert(sizeof(PendingRenderStateTableView) == sizeof(void*));
static_assert(sizeof(PendingTssTableView) == sizeof(void*));
static_assert(sizeof(PendingSamplerStateTableView) == sizeof(void*));
static_assert(sizeof(PendingTypedTransformTableView) == sizeof(void*));
static_assert(alignof(PendingDelta) == alignof(std::uint64_t));
static_assert(alignof(StateBlockRecorded) == alignof(std::uint64_t));
static_assert(alignof(PeHotStateShadow) == alignof(std::uint64_t));
static_assert(std::is_trivially_copyable_v<PendingDelta>);
static_assert(std::is_trivially_copyable_v<StateBlockRecorded>);
