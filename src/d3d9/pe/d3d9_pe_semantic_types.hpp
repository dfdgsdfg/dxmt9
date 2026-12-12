#pragma once

// Chunk-scoped semantic ownership for the PE recorder.
//
// This is deliberately a value/typed layer.  A producer may pass its
// call-local typed views to admit(), but this owner never stores a wire object
// reference or a borrowed span.  Physical objects are pinned immediately and
// are represented by kind-qualified typed slots for the rest of the chunk.
// The owner is the sole all-family production final-wire transaction.
// Compatibility builders remain test/bootstrap oracles, never fallbacks.

#include "d3d9_pe_producer_views.hpp"
#include "d3d9_pe_constant_settlement.hpp"
#include "d3d9_pe_retainer.hpp"
#include "d3d9_pe_sparse_iteration.hpp"
#include "d3d9_pe_semantic_tokens.hpp"
#include "d3d9_pe_semantic_owner_phase_observer.hpp"
#include "dxmt9/copy_materialization_ledger.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <new>
#include <span>
#include <tuple>
#include <type_traits>
#include <utility>

namespace dxmt9::d3d9::pe {

inline constexpr std::uint32_t kPeSemanticNoSlot = std::numeric_limits<std::uint32_t>::max();

template <std::uint32_t Kind>
struct PeSemanticQualifiedIdentity {
  D9CWireObjectIdentity value{};

  constexpr bool valid() const noexcept {
    return value.kind == Kind && value.generation != 0u && value.objectId != 0u;
  }
  friend constexpr bool operator==(const PeSemanticQualifiedIdentity& left,
                                   const PeSemanticQualifiedIdentity& right) noexcept {
    return left.value.kind == right.value.kind && left.value.generation == right.value.generation &&
           left.value.objectId == right.value.objectId;
  }
};

using PeSemanticSurfaceIdentity = PeSemanticQualifiedIdentity<D9C_CHUNK_HANDLE_KIND_SURFACE>;
using PeSemanticTextureIdentity = PeSemanticQualifiedIdentity<D9C_CHUNK_HANDLE_KIND_TEXTURE>;
using PeSemanticBufferIdentity = PeSemanticQualifiedIdentity<D9C_CHUNK_HANDLE_KIND_BUFFER>;
using PeSemanticShaderIdentity = PeSemanticQualifiedIdentity<D9C_CHUNK_HANDLE_KIND_SHADER>;
using PeSemanticDeclarationIdentity =
    PeSemanticQualifiedIdentity<D9C_CHUNK_HANDLE_KIND_VERTEX_DECL>;
using PeSemanticQueryIdentity = PeSemanticQualifiedIdentity<D9C_CHUNK_HANDLE_KIND_QUERY>;

template <typename Object, typename Identity>
struct PeSemanticPhysicalPin {
  Object* object = nullptr;
  Identity identity{};
  std::uint32_t chunkWireIndex = kPeSemanticNoSlot;

  bool valid() const noexcept { return object != nullptr && identity.valid(); }
};

struct PeSemanticArenaRange {
  std::uint32_t offset = 0u;
  std::uint32_t count = 0u;

  bool empty() const noexcept { return count == 0u; }
};

// The input is borrowed only during admit().  It is intentionally closed over
// the current producer vocabulary: fixed values remain typed and only
// constants, UP data, and clear rectangles are span inputs.
struct PeSemanticRecordInput {
  PeSemanticProducerKind producer = PeSemanticProducerKind::DrawPrimitive;
  std::uint32_t recordType = 0u;
  std::uint32_t recordFlags = D9C_COMMAND_CHUNK_RECORD_FLAG_NONE;
  std::uint64_t sourceOrdinal = 0u;
  std::uint64_t recordOrdinal = 0u;

  D9CCommandChunkWireDrawHeader draw{};
  D9CCommandChunkWireSetConst setConst{};
  D9CCommandChunkWireClear clear{};
  D9CCommandChunkWirePresent present{};
  D9CCommandChunkWireStretchRect stretchRect{};
  D9CCommandChunkWireColorFill colorFill{};
  D9CCommandChunkWireUpdateSurface updateSurface{};
  D9CCommandChunkWireQueryIssue queryIssue{};
  std::uint32_t updateFlags = 0u;
  std::uint32_t reszFlags = 0u;
  std::uint32_t mipmapFlags = 0u;

  // Direct fixed-record object inputs, already kind-qualified by the caller.
  SurfaceRef surface0{};
  SurfaceRef surface1{};
  TextureRef texture0{};
  TextureRef texture1{};
  BufferRef buffer0{};
  BufferRef buffer1{};
  ShaderRef shader0{};
  ShaderRef shader1{};
  DeclarationRef declaration{};
  QueryRef query{};

  SparseStateInput sparse{};
  std::span<const std::byte> constantBytes{};
  std::span<const D9CRect> clearRects{};
};

// Pure admission facts for one immutable record input.  This is deliberately
// independent of owner counters: the owner uses it as a local layout/count
// oracle before applying its owner-qualified retention delta.
// Identity counts are qualified by kind/generation/objectId and deduplicated
// within the record, matching the final-wire handle table semantics.
struct PeSemanticAdmissionPlan {
  bool valid = false;
  std::uint32_t recordType = 0u;
  std::uint32_t handleCount = 0u;
  std::uint32_t payloadBytes = 0u;
  std::uint32_t rectCount = 0u;
  std::uint32_t semanticBytes = 0u;
  // Public differential/oracle projection; compact production quota consumers
  // use PeSemanticPreparedSparseLayout::quotaDeltas as the sole authority.
  std::array<std::uint32_t, 17u> sparseCounts{};
  // Public differential/oracle projection. Compact production witnesses use
  // PeSemanticCompactAdmissionPlan instead of materializing this summary.
  std::array<std::uint32_t, 6u> uniquePinCounts{};
};

static_assert(std::is_trivially_copyable_v<PeSemanticAdmissionPlan>);

// Generic production preparation still needs the full sparse quota projection
// for foreign/non-compact producers, but its retention result is already
// carried by the owner-local delta witness.  Keep the six-entry unique-pin
// projection on the public oracle only.
struct PeSemanticProductionAdmissionPlan {
  bool valid = false;
  std::uint32_t recordType = 0u;
  std::uint32_t handleCount = 0u;
  std::uint32_t payloadBytes = 0u;
  std::uint32_t rectCount = 0u;
  std::uint32_t semanticBytes = 0u;
  std::array<std::uint32_t, 17u> sparseCounts{};
};

static_assert(std::is_trivially_copyable_v<PeSemanticProductionAdmissionPlan>);

// Compact production preparation needs only the facts consumed by capacity
// and emission. Sparse quota and unique-count projections remain in the public
// oracle plan above, not in this hot-path witness.
struct PeSemanticCompactAdmissionPlan {
  bool valid = false;
  std::uint32_t recordType = 0u;
  std::uint32_t handleCount = 0u;
  std::uint32_t payloadBytes = 0u;
  std::uint32_t rectCount = 0u;
  std::uint32_t semanticBytes = 0u;
};

static_assert(std::is_trivially_copyable_v<PeSemanticCompactAdmissionPlan>);

// A prepared draw section is the complete destination-independent part of a
// record's payload layout.  The source spans remain call-local; only their
// bounded schema facts cross into append.  In particular, payloadOffset is
// relative to the record payload (and includes the fixed draw header and
// section table), so writers can consume this layout without realigning or
// recounting the source a second time.
struct PeSemanticPreparedSection {
  std::uint16_t kind;
  std::uint16_t elementSize;
  std::uint32_t count;
  std::uint32_t payloadOffset;
  std::uint32_t byteSize;
};

struct PeSemanticPreparedSparseLayout {
  std::array<PeSemanticPreparedSection, D9C_COMMAND_CHUNK_SECTION_COUNT> sections;
  std::array<std::uint32_t, 17u> quotaDeltas;
  std::uint32_t sectionCount;
  std::uint32_t payloadBytes;
  std::uint32_t rectDelta;
  std::uint32_t semanticDelta;
  bool valid;

  PeSemanticPreparedSparseLayout() noexcept {}
  void reset() noexcept {
    sectionCount = 0u;
    payloadBytes = 0u;
    rectDelta = 0u;
    semanticDelta = 0u;
    valid = false;
    quotaDeltas.fill(0u);
  }
};

static_assert(std::is_trivially_copyable_v<PeSemanticPreparedSection>);
static_assert(std::is_trivially_copyable_v<PeSemanticPreparedSparseLayout>);

// The first seventeen canonical section kinds map one-to-one to the logical
// sparse quota categories. The prepared section inventory is the immutable
// active-set witness; constants and UP tails intentionally do not participate
// in sparse quota publication.
template <typename Visit>
  requires std::is_nothrow_invocable_r_v<bool, Visit&, std::size_t, std::uint32_t>
bool forEachPreparedSparseQuota(const PeSemanticPreparedSparseLayout& layout,
                                Visit&& visit) noexcept {
  if (layout.sectionCount > layout.sections.size()) return false;
  for (std::size_t i = 0u; i < layout.sectionCount; ++i) {
    const auto kind = layout.sections[i].kind;
    if (kind < D9C_COMMAND_CHUNK_SECTION_RENDER_STATE ||
        kind > D9C_COMMAND_CHUNK_SECTION_LIGHT_ENABLE)
      continue;
    const auto quota = static_cast<std::size_t>(kind - D9C_COMMAND_CHUNK_SECTION_RENDER_STATE);
    if (!visit(quota, layout.quotaDeltas[quota])) return false;
  }
  return true;
}

// R-CORE-REC-7.16: one row per binding occurrence. Unlike the former owned
// binding arenas it
// carries no wire row copy: the source row is serialized directly while the
// admission-qualified pin (whose typed owner record carries kind, generation,
// and object identity) supplies the ownership witness and wire remap.
struct PeSemanticBindingLocator {
  // This is an active-prefix scratch record.  The planner writes every field
  // before advancing bindingOccurrences.count; inactive storage is never
  // initialized or consumed.
  std::uint32_t mappingOrdinal;
  std::uint32_t occurrence;
  bool wireValid;
  bool hasPin;
};

static_assert(std::is_trivially_copyable_v<PeSemanticBindingLocator>);
static_assert(sizeof(PeSemanticBindingLocator) == 12u);

inline constexpr std::size_t kPeSemanticMaxBindingOccurrences =
    static_cast<std::size_t>(sectionRule(D9C_COMMAND_CHUNK_SECTION_TEXTURE)->maxCount) +
    static_cast<std::size_t>(sectionRule(D9C_COMMAND_CHUNK_SECTION_STREAM)->maxCount) +
    static_cast<std::size_t>(sectionRule(D9C_COMMAND_CHUNK_SECTION_SHADER)->maxCount) +
    static_cast<std::size_t>(sectionRule(D9C_COMMAND_CHUNK_SECTION_VERTEX_INPUT)->maxCount) +
    static_cast<std::size_t>(sectionRule(D9C_COMMAND_CHUNK_SECTION_INDEX_BUFFER)->maxCount) +
    static_cast<std::size_t>(sectionRule(D9C_COMMAND_CHUNK_SECTION_RENDER_TARGET)->maxCount) +
    static_cast<std::size_t>(sectionRule(D9C_COMMAND_CHUNK_SECTION_DEPTH_STENCIL)->maxCount);

struct PeSemanticBindingOccurrencePlan {
  std::array<PeSemanticBindingLocator, kPeSemanticMaxBindingOccurrences> values;
  std::array<PeSemanticArenaRange, 7u> ranges;
  std::size_t count = 0u;

  PeSemanticBindingOccurrencePlan() noexcept {}
  void reset() noexcept {
    ranges.fill({});
    count = 0u;
  }
};

static_assert(std::is_trivially_copyable_v<PeSemanticBindingOccurrencePlan>);

inline constexpr std::size_t kPeSemanticMaxRecordHandles = 64u;

// Standalone emission context retained for generic callers and differential
// tests. Prepared records use PeSemanticPreparedIdentityWitness below so the
// qualified identity is stored only once.
struct PeSemanticEmissionHandleContext {
  std::array<D9CWireObjectIdentity, kPeSemanticMaxRecordHandles> identities;
  std::size_t count = 0u;

  PeSemanticEmissionHandleContext() noexcept {}

  // Planning overwrites every identity below the active frontier through
  // appendKnownUnique(). Reset only that frontier: inactive identities are
  // never consumed, so clearing this roughly 1 KiB array would duplicate the
  // prepared-record value initialization on every admission.
  void resetFrontier() noexcept { count = 0u; }

  bool add(const D9CWireObjectIdentity& identity) noexcept {
    for (std::size_t i = 0u; i < count; ++i) {
      if (identities[i].kind == identity.kind && identities[i].generation == identity.generation &&
          identities[i].objectId == identity.objectId) {
        return true;
      }
    }
    if (count == identities.size()) return false;
    identities[count++] = identity;
    return true;
  }

  // The caller may use this only after PeSemanticIdentitySet::add() has
  // reported `newlyWireVisible`: that proof establishes that this identity is
  // not already present in the wire witness.  Keep this path bounds-only so
  // admission does not linearly deduplicate a second time; a full witness
  // fails closed without writing past its fixed storage.
  bool appendKnownUnique(const D9CWireObjectIdentity& identity) noexcept {
    if (count >= identities.size()) return false;
    identities[count++] = identity;
    return true;
  }
};

static_assert(std::is_trivially_copyable_v<PeSemanticEmissionHandleContext>);
static_assert(sizeof(PeSemanticEmissionHandleContext) <=
              sizeof(D9CWireObjectIdentity) * kPeSemanticMaxRecordHandles +
                  std::max(sizeof(std::size_t), alignof(D9CWireObjectIdentity)));

// The sole prepared-admission identity authority. Identity entries retain
// first-retain order; wireOrdinals records first-wire promotion order without
// copying identities. The active prefixes are bounded and all writes precede
// their frontier updates, so null/inactive tails remain untouched.
template <std::size_t MaxEntries>
struct PeSemanticPreparedIdentityWitnessT {
  static constexpr std::size_t entryCapacity = MaxEntries;
  struct Entry {
    D9CWireObjectIdentity identity;
    const void* object;
    std::uint32_t pin;
    std::uint32_t wireIndex;
  };

  std::array<Entry, MaxEntries> entries;
  std::array<std::uint32_t, std::min(MaxEntries, kPeSemanticMaxRecordHandles)> wireOrdinals;
  std::size_t count = 0u;
  std::size_t wireCount = 0u;

  PeSemanticPreparedIdentityWitnessT() noexcept {}

  static bool sameIdentity(const D9CWireObjectIdentity& left,
                           const D9CWireObjectIdentity& right) noexcept {
    return left.kind == right.kind && left.generation == right.generation &&
           left.objectId == right.objectId;
  }

  void reset() noexcept {
    count = 0u;
    wireCount = 0u;
  }

private:
  template <bool AlwaysWire, bool ReportWirePromotion, typename... RuntimeWireArgs>
  bool addImpl(const PeWireObjectRef& ref, std::uint32_t kind, bool& newlyRetained,
               std::size_t* identityOrdinal, RuntimeWireArgs... runtimeWireArgs) noexcept {
    static_assert((AlwaysWire && !ReportWirePromotion && sizeof...(RuntimeWireArgs) == 0u) ||
                      (!AlwaysWire && ReportWirePromotion &&
                       std::is_same_v<std::tuple<RuntimeWireArgs...>, std::tuple<bool, bool*>>),
                  "identity witness addImpl received an invalid wire argument pack");
    bool wire = true;
    bool* newlyWireVisible = nullptr;
    if constexpr (!AlwaysWire) {
      // These are by-value snapshots. In particular, the input wire value
      // must survive when a caller aliases it with either output reference.
      const auto runtime = std::tuple<RuntimeWireArgs...>(runtimeWireArgs...);
      wire = std::get<0>(runtime);
      newlyWireVisible = std::get<1>(runtime);
    }
    newlyRetained = false;
    if constexpr (ReportWirePromotion) *newlyWireVisible = false;
    const bool wireVisible = AlwaysWire || wire;
    if (!ref.object) {
      return ref.identity.kind == 0u && ref.identity.generation == 0u &&
             ref.identity.objectId == 0u;
    }
    if (!ref.valid(kind)) return false;
    for (std::size_t i = 0u; i < count; ++i) {
      auto& entry = entries[i];
      if (entry.identity.kind == ref.identity.kind &&
          entry.identity.objectId == ref.identity.objectId) {
        if (entry.identity.generation != ref.identity.generation || entry.object != ref.object) {
          return false;
        }
        if (wireVisible && entry.wireIndex == kPeSemanticNoSlot) {
          if (wireCount >= wireOrdinals.size()) return false;
          wireOrdinals[wireCount] = static_cast<std::uint32_t>(i);
          entry.wireIndex = static_cast<std::uint32_t>(wireCount);
          ++wireCount;
          if constexpr (ReportWirePromotion) *newlyWireVisible = true;
        }
        if (identityOrdinal) *identityOrdinal = i;
        return true;
      }
    }
    if (count >= entries.size() || (wireVisible && wireCount >= wireOrdinals.size())) return false;
    entries[count] = {.identity = ref.identity,
                      .object = ref.object,
                      .pin = kPeSemanticNoSlot,
                      .wireIndex = kPeSemanticNoSlot};
    const auto ordinal = count;
    if (identityOrdinal) *identityOrdinal = ordinal;
    if (wireVisible) {
      wireOrdinals[wireCount] = static_cast<std::uint32_t>(ordinal);
      entries[ordinal].wireIndex = static_cast<std::uint32_t>(wireCount);
      ++wireCount;
      if constexpr (ReportWirePromotion) *newlyWireVisible = true;
    }
    ++count;
    newlyRetained = true;
    return true;
  }

public:
  bool add(const PeWireObjectRef& ref, std::uint32_t kind, bool wire, bool& newlyRetained,
           bool& newlyWireVisible, std::size_t* identityOrdinal = nullptr) noexcept {
    return addImpl<false, true>(ref, kind, newlyRetained, identityOrdinal, wire, &newlyWireVisible);
  }

  bool addWire(const PeWireObjectRef& ref, std::uint32_t kind, bool& newlyRetained,
               std::size_t* identityOrdinal = nullptr) noexcept {
    return addImpl<true, false>(ref, kind, newlyRetained, identityOrdinal);
  }

  bool setPin(std::size_t identityOrdinal, std::uint32_t pin) noexcept {
    if (identityOrdinal >= count) return false;
    entries[identityOrdinal].pin = pin;
    return true;
  }

  Entry* findPin(const PeWireObjectRef& ref) noexcept {
    for (std::size_t i = 0u; i < count; ++i) {
      auto& entry = entries[i];
      if (sameIdentity(entry.identity, ref.identity) && entry.object == ref.object) return &entry;
    }
    return nullptr;
  }

  const Entry* findPin(const PeWireObjectRef& ref) const noexcept {
    for (std::size_t i = 0u; i < count; ++i) {
      const auto& entry = entries[i];
      if (sameIdentity(entry.identity, ref.identity) && entry.object == ref.object) return &entry;
    }
    return nullptr;
  }

  bool findWire(std::uint32_t kind, std::uint32_t pin, std::uint32_t& out) const noexcept {
    for (std::size_t i = 0u; i < count; ++i) {
      const auto& entry = entries[i];
      if (entry.identity.kind == kind && entry.pin == pin && entry.wireIndex != kPeSemanticNoSlot) {
        out = entry.wireIndex;
        return true;
      }
    }
    return false;
  }

  const Entry* wireEntry(std::size_t wireOrdinal) const noexcept {
    if (wireOrdinal >= wireCount || wireOrdinals[wireOrdinal] >= count) return nullptr;
    return &entries[wireOrdinals[wireOrdinal]];
  }

  const D9CWireObjectIdentity& wireIdentity(std::size_t wireOrdinal) const noexcept {
    return wireEntry(wireOrdinal)->identity;
  }
};

using PeSemanticPreparedIdentityWitness = PeSemanticPreparedIdentityWitnessT<80u>;
using PeSemanticCompactIdentityWitness =
    PeSemanticPreparedIdentityWitnessT<kPeSemanticMaxBindingOccurrences>;

static_assert(std::is_trivially_copyable_v<PeSemanticPreparedIdentityWitness>);
static_assert(std::is_trivially_copyable_v<PeSemanticCompactIdentityWitness>);
static_assert(sizeof(PeSemanticCompactIdentityWitness) < sizeof(PeSemanticPreparedIdentityWitness));

// Per-attempt facts that depend on the destination chunk.  The much larger
// PeSemanticRecordInput remains staged once and immutable; normal admission
// borrows it through PeSemanticRecordInputView and overlays only these values.
// Draws may point sparse at a destination-context projection owned by the
// recorder.  A CapacityPre rebase is the only path that rebuilds that bounded
// projection.
struct PeSemanticRecordDestinationContext {
  std::uint32_t recordType = 0u;
  std::uint64_t sourceOrdinal = 0u;
  std::uint64_t recordOrdinal = 0u;
  const SparseStateInput* sparse = nullptr;
};

struct PeSemanticRecordInputView {
  const PeSemanticRecordInput* staged = nullptr;
  PeSemanticRecordDestinationContext destination{};

  bool valid() const noexcept { return staged != nullptr && destination.sparse != nullptr; }
};

inline PeSemanticRecordInputView borrowPeSemanticRecordInput(
    const PeSemanticRecordInput& input) noexcept {
  return {
      .staged = &input,
      .destination =
          {
              .recordType = input.recordType,
              .sourceOrdinal = input.sourceOrdinal,
              .recordOrdinal = input.recordOrdinal,
              .sparse = &input.sparse,
          },
  };
}

inline bool validPeSemanticInput(const PeSemanticRecordInput&) noexcept {
  return true;
}
inline bool validPeSemanticInput(const PeSemanticRecordInputView& input) noexcept {
  return input.valid();
}
inline const PeSemanticRecordInput& stagedPeSemanticInput(
    const PeSemanticRecordInput& input) noexcept {
  return input;
}
inline const PeSemanticRecordInput& stagedPeSemanticInput(
    const PeSemanticRecordInputView& input) noexcept {
  return *input.staged;
}
inline std::uint32_t peSemanticRecordType(const PeSemanticRecordInput& input) noexcept {
  return input.recordType;
}
inline std::uint32_t peSemanticRecordType(const PeSemanticRecordInputView& input) noexcept {
  return input.destination.recordType;
}
inline std::uint64_t peSemanticSourceOrdinal(const PeSemanticRecordInput& input) noexcept {
  return input.sourceOrdinal;
}
inline std::uint64_t peSemanticSourceOrdinal(const PeSemanticRecordInputView& input) noexcept {
  return input.destination.sourceOrdinal;
}
inline std::uint64_t peSemanticRecordOrdinal(const PeSemanticRecordInput& input) noexcept {
  return input.recordOrdinal;
}
inline std::uint64_t peSemanticRecordOrdinal(const PeSemanticRecordInputView& input) noexcept {
  return input.destination.recordOrdinal;
}
inline const SparseStateInput& peSemanticSparse(const PeSemanticRecordInput& input) noexcept {
  return input.sparse;
}
inline const SparseStateInput& peSemanticSparse(const PeSemanticRecordInputView& input) noexcept {
  return *input.destination.sparse;
}

static_assert(std::is_trivially_copyable_v<PeSemanticRecordDestinationContext>);
static_assert(std::is_trivially_copyable_v<PeSemanticRecordInputView>);
static_assert(sizeof(PeSemanticRecordDestinationContext) <= 32u);
static_assert(sizeof(PeSemanticRecordInputView) <= 40u);
static_assert(sizeof(PeSemanticRecordInputView) < sizeof(PeSemanticRecordInput));

template <typename Input>
concept PeSemanticRecordInputLike =
    std::same_as<std::remove_cvref_t<Input>, PeSemanticRecordInput> ||
    std::same_as<std::remove_cvref_t<Input>, PeSemanticRecordInputView>;

constexpr bool isPeSemanticConstantProducer(PeSemanticProducerKind producer) noexcept {
  return producer == PeSemanticProducerKind::VsFloatConstant ||
         producer == PeSemanticProducerKind::VsIntConstant ||
         producer == PeSemanticProducerKind::VsBoolConstant ||
         producer == PeSemanticProducerKind::PsFloatConstant ||
         producer == PeSemanticProducerKind::PsIntConstant ||
         producer == PeSemanticProducerKind::PsBoolConstant;
}

constexpr bool isPeSemanticSparseProducer(PeSemanticProducerKind producer) noexcept {
  return producer == PeSemanticProducerKind::DrawPrimitive ||
         producer == PeSemanticProducerKind::DrawIndexedPrimitive ||
         producer == PeSemanticProducerKind::DrawPrimitiveUp ||
         producer == PeSemanticProducerKind::DrawIndexedPrimitiveUp ||
         producer == PeSemanticProducerKind::ApplyState;
}

constexpr std::uint32_t peSemanticRecordTypeForProducer(PeSemanticProducerKind producer) noexcept {
  for (const auto& row : kPeSemanticProducerPolicyTable) {
    if (row.kind == producer) return row.recordType;
  }
  return 0u;
}

// Closed runtime-family view used by production constant staging.  Unlike the
// generic oracle envelope it has no authority for direct refs, sparse rows,
// UP data, or rectangle tails.
struct PeSemanticConstantRecordInput {
  PeSemanticProducerKind producer = PeSemanticProducerKind::VsFloatConstant;
  std::uint32_t recordType = 0u;
  std::uint32_t recordFlags = D9C_COMMAND_CHUNK_RECORD_FLAG_NONE;
  std::uint64_t sourceOrdinal = 0u;
  std::uint64_t recordOrdinal = 0u;
  D9CCommandChunkWireSetConst setConst{};
  std::span<const std::byte> constantBytes{};
};

inline bool validPeSemanticInput(const PeSemanticConstantRecordInput&) noexcept {
  return true;
}
inline const PeSemanticConstantRecordInput& stagedPeSemanticInput(
    const PeSemanticConstantRecordInput& input) noexcept {
  return input;
}

// Call-local authority for the compact production sparse path. The recorder
// owns the noncopy plan; this view only couples it to the freshly revalidated
// lock capability and record ordinals for the duration of one owner call.
struct PeSemanticSparsePlanRecordInput {
  const RecorderLockCapability* access = nullptr;
  const SparseStatePlan* sparsePlan = nullptr;
  PeSemanticProducerKind producer = PeSemanticProducerKind::DrawPrimitive;
  std::uint32_t recordType = 0u;
  std::uint32_t recordFlags = D9C_COMMAND_CHUNK_RECORD_FLAG_NONE;
  std::uint64_t sourceOrdinal = 0u;
  std::uint64_t recordOrdinal = 0u;

  const SparseStatePlan::SourceFacts* qualifiedSource() const noexcept {
    if (access == nullptr || sparsePlan == nullptr) return nullptr;
    const auto* source = sparsePlan->source(*access);
    return source != nullptr && sparsePlan->destination().chunkContextFinalized &&
                   source->draw.recordType == recordType
               ? source
               : nullptr;
  }

  bool valid() const noexcept { return qualifiedSource() != nullptr; }
};

inline bool validPeSemanticInput(const PeSemanticSparsePlanRecordInput& input) noexcept {
  return input.valid();
}
inline std::uint32_t peSemanticRecordType(const PeSemanticSparsePlanRecordInput& input) noexcept {
  return input.recordType;
}
inline std::uint64_t peSemanticSourceOrdinal(
    const PeSemanticSparsePlanRecordInput& input) noexcept {
  return input.sourceOrdinal;
}
inline std::uint64_t peSemanticRecordOrdinal(
    const PeSemanticSparsePlanRecordInput& input) noexcept {
  return input.recordOrdinal;
}

inline PeSemanticProducerKind peSemanticProducer(const PeSemanticRecordInput& input) noexcept {
  return input.producer;
}
inline PeSemanticProducerKind peSemanticProducer(const PeSemanticRecordInputView& input) noexcept {
  return input.staged->producer;
}
inline PeSemanticProducerKind peSemanticProducer(
    const PeSemanticConstantRecordInput& input) noexcept {
  return input.producer;
}
inline PeSemanticProducerKind peSemanticProducer(
    const PeSemanticSparsePlanRecordInput& input) noexcept {
  return input.producer;
}
inline std::uint32_t peSemanticRecordType(const PeSemanticConstantRecordInput& input) noexcept {
  return input.recordType;
}
inline std::uint64_t peSemanticSourceOrdinal(const PeSemanticConstantRecordInput& input) noexcept {
  return input.sourceOrdinal;
}
inline std::uint64_t peSemanticRecordOrdinal(const PeSemanticConstantRecordInput& input) noexcept {
  return input.recordOrdinal;
}

template <typename Input>
concept PeSemanticConstantInputLike =
    std::same_as<std::remove_cvref_t<Input>, PeSemanticConstantRecordInput>;

template <typename Input>
concept PeSemanticSparsePlanInputLike =
    std::same_as<std::remove_cvref_t<Input>, PeSemanticSparsePlanRecordInput>;

template <typename Input>
constexpr PeSemanticOwnerSettlementFamily peSemanticOwnerSettlementFamily(
    const Input& input) noexcept {
  if constexpr (PeSemanticSparsePlanInputLike<Input>) {
    switch (peSemanticProducer(input)) {
      case PeSemanticProducerKind::DrawPrimitive:
        return PeSemanticOwnerSettlementFamily::SparseDraw;
      case PeSemanticProducerKind::DrawIndexedPrimitive:
        return PeSemanticOwnerSettlementFamily::SparseIndexedDraw;
      case PeSemanticProducerKind::ApplyState:
        return PeSemanticOwnerSettlementFamily::SparseApply;
      default:
        break;
    }
  } else if constexpr (PeSemanticConstantInputLike<Input>) {
    return PeSemanticOwnerSettlementFamily::Constant;
  }
  return PeSemanticOwnerSettlementFamily::OtherGeneric;
}

template <typename Input>
constexpr PeSemanticOwnerAdmissionFamily peSemanticOwnerAdmissionFamily(const Input&) noexcept {
  if constexpr (PeSemanticSparsePlanInputLike<Input>)
    return PeSemanticOwnerAdmissionFamily::Compact;
  else if constexpr (PeSemanticConstantInputLike<Input>)
    return PeSemanticOwnerAdmissionFamily::Constant;
  else
    return PeSemanticOwnerAdmissionFamily::Generic;
}

template <typename Input>
concept PeSemanticOwnedRecordInputLike =
    PeSemanticRecordInputLike<Input> || PeSemanticConstantInputLike<Input> ||
    PeSemanticSparsePlanInputLike<Input>;

// Typed standalone-constant input. Its closed shape proves absence of direct
// resources, sparse rows, and UP/rectangle tails, allowing constant admission
// to skip those families without changing the generic oracle envelope.
template <PeSemanticProducerKind Producer>
  requires(isPeSemanticConstantProducer(Producer))
struct PeSemanticTypedConstantInput {
  std::uint32_t recordFlags = D9C_COMMAND_CHUNK_RECORD_FLAG_NONE;
  std::uint64_t sourceOrdinal = 0u;
  std::uint64_t recordOrdinal = 0u;
  D9CCommandChunkWireSetConst setConst{};
  std::span<const std::byte> constantBytes{};

  PeSemanticConstantRecordInput asConstant() const noexcept {
    PeSemanticConstantRecordInput out{};
    out.producer = Producer;
    out.recordType = peSemanticRecordTypeForProducer(Producer);
    out.recordFlags = recordFlags;
    out.sourceOrdinal = sourceOrdinal;
    out.recordOrdinal = recordOrdinal;
    out.setConst = setConst;
    out.constantBytes = constantBytes;
    return out;
  }
};

static_assert(std::is_trivially_copyable_v<
              PeSemanticTypedConstantInput<PeSemanticProducerKind::VsFloatConstant>>);
static_assert(std::is_trivially_copyable_v<PeSemanticConstantRecordInput>);
static_assert(sizeof(PeSemanticConstantRecordInput) < sizeof(PeSemanticRecordInput));

namespace detail {

inline bool checkedSizeToU32(std::size_t value, std::uint32_t& out) noexcept {
  if (value > std::numeric_limits<std::uint32_t>::max()) return false;
  out = static_cast<std::uint32_t>(value);
  return true;
}

inline bool checkedSizeAdd(std::size_t lhs, std::size_t rhs, std::size_t& out) noexcept {
  if (rhs > std::numeric_limits<std::size_t>::max() - lhs) return false;
  out = lhs + rhs;
  return true;
}

inline bool checkedSizeMultiply(std::size_t lhs, std::size_t rhs, std::size_t& out) noexcept {
  if (lhs != 0u && rhs > std::numeric_limits<std::size_t>::max() / lhs) return false;
  out = lhs * rhs;
  return true;
}

inline bool checkedAlign(std::size_t value, std::size_t alignment, std::size_t& out) noexcept {
  if (alignment == 0u || (alignment & (alignment - 1u)) != 0u ||
      value > std::numeric_limits<std::size_t>::max() - (alignment - 1u))
    return false;
  out = (value + alignment - 1u) & ~(alignment - 1u);
  return true;
}

struct PeSemanticIdentitySet {
  // A record has at most 64 wire-visible handles; the extra slots cover the
  // direct typed pins retained by the owner but intentionally omitted from
  // the record-local wire handle table.  Wire visibility is a per-entry flag
  // rather than a second set: one walk then answers the retention question and
  // the final-wire handle count together, so admission and emission cannot
  // disagree about which identities a record carries.
  // The arrays deliberately have no member initializers.  Admission only
  // inspects the active [0, count) frontier, and the append below writes every
  // field of a new entry before publishing count; value-initializing the
  // inactive arrays would otherwise clear 1,680 bytes per prepare on x86.
  std::array<D9CWireObjectIdentity, 80u> values;
  std::array<const void*, 80u> objects;
  std::array<bool, 80u> wireVisible;
  std::size_t count;
  std::size_t wireCount;

  PeSemanticIdentitySet() noexcept : count(0u), wireCount(0u) {}
  PeSemanticIdentitySet(const PeSemanticIdentitySet&) = delete;
  PeSemanticIdentitySet& operator=(const PeSemanticIdentitySet&) = delete;
  PeSemanticIdentitySet(PeSemanticIdentitySet&&) = delete;
  PeSemanticIdentitySet& operator=(PeSemanticIdentitySet&&) = delete;

  // `newlyRetained` reports a newly seen identity that owns an object, while
  // `newlyWireVisible` reports the first encounter that makes it part of the
  // record-local wire table.  The latter is separate because a direct pin is
  // retained before a later sparse binding can promote the same identity.
  bool add(const PeWireObjectRef& ref, std::uint32_t kind, bool wire, bool& newlyRetained,
           bool& newlyWireVisible, std::size_t* identityOrdinal = nullptr) noexcept {
    newlyRetained = false;
    newlyWireVisible = false;
    if (!ref.object) {
      return ref.identity.kind == 0u && ref.identity.generation == 0u &&
             ref.identity.objectId == 0u;
    }
    if (!ref.valid(kind)) return false;
    for (std::size_t i = 0u; i < count; ++i) {
      if (values[i].kind == ref.identity.kind && values[i].objectId == ref.identity.objectId) {
        if (values[i].generation != ref.identity.generation || objects[i] != ref.object) {
          return false;
        }
        if (wire && !wireVisible[i]) {
          wireVisible[i] = true;
          ++wireCount;
          newlyWireVisible = true;
        }
        if (identityOrdinal) *identityOrdinal = i;
        return true;
      }
    }
    if (count == values.size()) return false;
    // Publish count only after all active identity/object/visibility fields
    // are fully written; every scan above is confined to the active frontier.
    values[count] = ref.identity;
    objects[count] = ref.object;
    wireVisible[count] = wire;
    if (identityOrdinal) *identityOrdinal = count;
    if (wire) {
      ++wireCount;
      newlyWireVisible = true;
    }
    ++count;
    newlyRetained = true;
    return true;
  }
};

template <PeSemanticRecordInputLike Input>
inline bool preparePeSemanticSparseLayout(const Input& input,
                                          PeSemanticPreparedSparseLayout& out) noexcept {
  out.reset();
  if (!validPeSemanticInput(input)) return false;
  const auto& staged = stagedPeSemanticInput(input);
  if (!isPeSemanticSparseProducer(staged.producer)) {
    std::size_t payloadBytes = 0u;
    switch (staged.producer) {
      case PeSemanticProducerKind::VsFloatConstant:
      case PeSemanticProducerKind::VsIntConstant:
      case PeSemanticProducerKind::VsBoolConstant:
      case PeSemanticProducerKind::PsFloatConstant:
      case PeSemanticProducerKind::PsIntConstant:
      case PeSemanticProducerKind::PsBoolConstant:
        if (!checkedSizeAdd(sizeof(D9CCommandChunkWireSetConst), staged.constantBytes.size(),
                            payloadBytes))
          return false;
        break;
      case PeSemanticProducerKind::Clear: {
        std::size_t rectBytes = 0u;
        if (!checkedSizeMultiply(staged.clearRects.size(), sizeof(D9CRect), rectBytes) ||
            !checkedSizeAdd(sizeof(D9CCommandChunkWireClear), rectBytes, payloadBytes))
          return false;
        break;
      }
      case PeSemanticProducerKind::Present:
        payloadBytes = sizeof(staged.present);
        break;
      case PeSemanticProducerKind::StretchRect:
        payloadBytes = sizeof(staged.stretchRect);
        break;
      case PeSemanticProducerKind::ColorFill:
        payloadBytes = sizeof(staged.colorFill);
        break;
      case PeSemanticProducerKind::UpdateTexture:
        payloadBytes = sizeof(D9CCommandChunkWireUpdateTexture);
        break;
      case PeSemanticProducerKind::UpdateSurface:
        payloadBytes = sizeof(staged.updateSurface);
        break;
      case PeSemanticProducerKind::QueryIssue:
        payloadBytes = sizeof(staged.queryIssue);
        break;
      case PeSemanticProducerKind::Readback:
        payloadBytes = sizeof(D9CCommandChunkWireReadback);
        break;
      case PeSemanticProducerKind::ReszDepthResolve:
        payloadBytes = sizeof(D9CCommandChunkWireReszDepthResolve);
        break;
      case PeSemanticProducerKind::GenerateMipmaps:
        payloadBytes = sizeof(D9CCommandChunkWireGenerateMipmaps);
        break;
      default:
        return false;
    }
    if (!checkedSizeToU32(payloadBytes, out.payloadBytes)) return false;
    out.valid = true;
    return true;
  }
  const auto& s = peSemanticSparse(input);
  const std::size_t activeSections =
      !s.renderStates.empty() + !s.textures.empty() + !s.streams.empty() + !s.shaders.empty() +
      !s.vertexInputs.empty() + !s.indexBuffers.empty() + !s.renderTargets.empty() +
      !s.depthStencils.empty() + !s.viewports.empty() + !s.scissors.empty() + !s.materials.empty() +
      !s.clipPlanes.empty() + !s.textureStageStates.empty() + !s.samplerStates.empty() +
      !s.transforms.empty() + !s.lights.empty() + !s.lightEnables.empty() +
      s.vsFloatConstants.present() + s.vsIntConstants.present() + s.vsBoolConstants.present() +
      s.psFloatConstants.present() + s.psIntConstants.present() + s.psBoolConstants.present() +
      !s.upIndexData.empty() + !s.upVertexData.empty();
  if (activeSections > D9C_COMMAND_CHUNK_SECTION_COUNT) return false;
  std::size_t cursor = sizeof(D9CCommandChunkWireDrawHeader);
  std::size_t tableBytes = 0u;
  if (!checkedSizeMultiply(activeSections, sizeof(D9CCommandChunkWireSectionDesc), tableBytes) ||
      !checkedSizeAdd(cursor, tableBytes, cursor)) {
    return false;
  }
  const auto append = [&](std::uint16_t kind, std::size_t count, std::size_t bytes,
                          std::size_t quota) noexcept {
    if (count == 0u) return true;
    if (out.sectionCount >= out.sections.size() ||
        (quota != std::numeric_limits<std::size_t>::max() && quota >= out.quotaDeltas.size()))
      return false;
    const auto* rule = sectionRule(kind);
    std::size_t aligned = 0u;
    std::uint32_t boundedCount = 0u;
    std::uint32_t boundedBytes = 0u;
    std::uint32_t boundedOffset = 0u;
    if (!rule || count > rule->maxCount || !checkedSizeToU32(count, boundedCount) ||
        !checkedSizeToU32(bytes, boundedBytes) ||
        !checkedAlign(cursor, rule->payloadAlignment, aligned) ||
        !checkedSizeToU32(aligned, boundedOffset) ||
        bytes > std::numeric_limits<std::size_t>::max() - aligned) {
      return false;
    }
    out.sections[out.sectionCount++] = {
        .kind = kind,
        .elementSize = rule->elementSize,
        .count = boundedCount,
        .payloadOffset = boundedOffset,
        .byteSize = boundedBytes,
    };
    if (quota != std::numeric_limits<std::size_t>::max()) out.quotaDeltas[quota] = boundedCount;
    cursor = aligned + bytes;
    return true;
  };
  const auto typed = [&](std::uint16_t kind, std::size_t count, std::size_t element,
                         std::size_t quota) noexcept {
    std::size_t bytes = 0u;
    return checkedSizeMultiply(count, element, bytes) && append(kind, count, bytes, quota);
  };
  const auto raw = [&](std::uint16_t kind, std::span<const std::byte> bytes,
                       std::size_t quota) noexcept {
    return append(kind, bytes.size(), bytes.size(), quota);
  };
  const auto constant = [&](std::uint16_t kind, const SparseConstantRangeInput& range,
                            std::size_t quota) noexcept {
    if (!range.present()) return true;
    const auto* rule = sectionRule(kind);
    std::size_t registerBytes = 0u;
    std::size_t bytes = 0u;
    if (!rule || range.registerCount > rule->maxCount ||
        static_cast<std::uint64_t>(range.startRegister) + range.registerCount > rule->maxCount ||
        !checkedSizeMultiply(static_cast<std::size_t>(range.registerCount), rule->elementSize,
                             registerBytes) ||
        range.registerBytes.size() != registerBytes ||
        !checkedSizeAdd(sizeof(D9CCommandChunkWireConstantRange), registerBytes, bytes)) {
      return false;
    }
    return append(kind, range.registerCount, bytes, quota);
  };
  if (!typed(D9C_COMMAND_CHUNK_SECTION_RENDER_STATE, s.renderStates.size(),
             sizeof(D9CCommandChunkWireRenderState), 0u) ||
      !typed(D9C_COMMAND_CHUNK_SECTION_TEXTURE, s.textures.size(),
             sizeof(D9CCommandChunkWireTextureBinding), 1u) ||
      !typed(D9C_COMMAND_CHUNK_SECTION_STREAM, s.streams.size(),
             sizeof(D9CCommandChunkWireStreamBinding), 2u) ||
      !typed(D9C_COMMAND_CHUNK_SECTION_SHADER, s.shaders.size(),
             sizeof(D9CCommandChunkWireShaderBinding), 3u) ||
      !typed(D9C_COMMAND_CHUNK_SECTION_VERTEX_INPUT, s.vertexInputs.size(),
             sizeof(D9CCommandChunkWireVertexInput), 4u) ||
      !typed(D9C_COMMAND_CHUNK_SECTION_INDEX_BUFFER, s.indexBuffers.size(),
             sizeof(D9CCommandChunkWireIndexBinding), 5u) ||
      !typed(D9C_COMMAND_CHUNK_SECTION_RENDER_TARGET, s.renderTargets.size(),
             sizeof(D9CCommandChunkWireRenderTargetBinding), 6u) ||
      !typed(D9C_COMMAND_CHUNK_SECTION_DEPTH_STENCIL, s.depthStencils.size(),
             sizeof(D9CCommandChunkWireDepthStencilBinding), 7u) ||
      !typed(D9C_COMMAND_CHUNK_SECTION_VIEWPORT, s.viewports.size(), sizeof(D9CViewport), 8u) ||
      !typed(D9C_COMMAND_CHUNK_SECTION_SCISSOR, s.scissors.size(), sizeof(D9CRect), 9u) ||
      !typed(D9C_COMMAND_CHUNK_SECTION_MATERIAL, s.materials.size(), sizeof(D9CMaterial), 10u) ||
      !typed(D9C_COMMAND_CHUNK_SECTION_CLIP_PLANE, s.clipPlanes.size(),
             sizeof(D9CCommandChunkWireClipPlane), 11u) ||
      !typed(D9C_COMMAND_CHUNK_SECTION_TEXTURE_STAGE_STATE, s.textureStageStates.size(),
             sizeof(D9CDrawPacketTextureStageState), 12u) ||
      !typed(D9C_COMMAND_CHUNK_SECTION_SAMPLER_STATE, s.samplerStates.size(),
             sizeof(D9CDrawPacketSamplerState), 13u) ||
      !typed(D9C_COMMAND_CHUNK_SECTION_TRANSFORM, s.transforms.size(),
             sizeof(D9CDrawPacketTransform), 14u) ||
      !typed(D9C_COMMAND_CHUNK_SECTION_LIGHT, s.lights.size(), sizeof(D9CCommandChunkWireLight),
             15u) ||
      !typed(D9C_COMMAND_CHUNK_SECTION_LIGHT_ENABLE, s.lightEnables.size(),
             sizeof(D9CCommandChunkWireLightEnable), 16u) ||
      !constant(D9C_COMMAND_CHUNK_SECTION_VS_CONST_F, s.vsFloatConstants,
                std::numeric_limits<std::size_t>::max()) ||
      !constant(D9C_COMMAND_CHUNK_SECTION_VS_CONST_I, s.vsIntConstants,
                std::numeric_limits<std::size_t>::max()) ||
      !constant(D9C_COMMAND_CHUNK_SECTION_VS_CONST_B, s.vsBoolConstants,
                std::numeric_limits<std::size_t>::max()) ||
      !constant(D9C_COMMAND_CHUNK_SECTION_PS_CONST_F, s.psFloatConstants,
                std::numeric_limits<std::size_t>::max()) ||
      !constant(D9C_COMMAND_CHUNK_SECTION_PS_CONST_I, s.psIntConstants,
                std::numeric_limits<std::size_t>::max()) ||
      !constant(D9C_COMMAND_CHUNK_SECTION_PS_CONST_B, s.psBoolConstants,
                std::numeric_limits<std::size_t>::max()) ||
      !raw(D9C_COMMAND_CHUNK_SECTION_UP_INDEX_DATA, s.upIndexData,
           std::numeric_limits<std::size_t>::max()) ||
      !raw(D9C_COMMAND_CHUNK_SECTION_UP_VERTEX_DATA, s.upVertexData,
           std::numeric_limits<std::size_t>::max())) {
    return false;
  }
  if (!checkedSizeToU32(cursor, out.payloadBytes)) return false;
  out.semanticDelta = 0u;
  const auto addSemantic = [&](std::size_t bytes) noexcept {
    if (bytes > std::numeric_limits<std::uint32_t>::max() - out.semanticDelta) return false;
    out.semanticDelta += static_cast<std::uint32_t>(bytes);
    return true;
  };
  if (!addSemantic(s.vsFloatConstants.registerBytes.size()) ||
      !addSemantic(s.vsIntConstants.registerBytes.size()) ||
      !addSemantic(s.vsBoolConstants.registerBytes.size()) ||
      !addSemantic(s.psFloatConstants.registerBytes.size()) ||
      !addSemantic(s.psIntConstants.registerBytes.size()) ||
      !addSemantic(s.psBoolConstants.registerBytes.size()) || !addSemantic(s.upIndexData.size()) ||
      !addSemantic(s.upVertexData.size()))
    return false;
  out.valid = true;
  return true;
}

inline bool preparePeSemanticSparsePlanLayout(const SparseStatePlan::SourceFacts& source,
                                              const SparseStatePlan::DestinationFacts& destination,
                                              PeSemanticPreparedSparseLayout& out) noexcept {
  static_assert(
      [] {
        for (const auto& rule : kSectionRules) {
          if (rule.payloadAlignment == 0u ||
              sizeof(D9CCommandChunkWireDrawHeader) % rule.payloadAlignment != 0u ||
              sizeof(D9CCommandChunkWireSectionDesc) % rule.payloadAlignment != 0u)
            return false;
        }
        return true;
      }(),
      "sparse layout bias must preserve every section alignment");
  out.reset();
  std::size_t cursor = 0u;
  const auto append = [&](std::uint16_t kind, std::size_t count, std::size_t bytes,
                          std::size_t quota) noexcept {
    if (count == 0u) return true;
    if (out.sectionCount >= D9C_COMMAND_CHUNK_SECTION_COUNT ||
        out.sectionCount >= out.sections.size() ||
        (quota != std::numeric_limits<std::size_t>::max() && quota >= out.quotaDeltas.size()))
      return false;
    const auto* rule = sectionRule(kind);
    std::size_t aligned = 0u;
    std::uint32_t boundedCount = 0u;
    std::uint32_t boundedBytes = 0u;
    std::uint32_t boundedOffset = 0u;
    if (!rule || count > rule->maxCount || !checkedSizeToU32(count, boundedCount) ||
        !checkedSizeToU32(bytes, boundedBytes) ||
        !checkedAlign(cursor, rule->payloadAlignment, aligned) ||
        !checkedSizeToU32(aligned, boundedOffset) ||
        bytes > std::numeric_limits<std::size_t>::max() - aligned)
      return false;
    out.sections[out.sectionCount++] = {
        .kind = kind,
        .elementSize = rule->elementSize,
        .count = boundedCount,
        .payloadOffset = boundedOffset,
        .byteSize = boundedBytes,
    };
    if (quota != std::numeric_limits<std::size_t>::max()) out.quotaDeltas[quota] = boundedCount;
    cursor = aligned + bytes;
    return true;
  };
  const auto typed = [&](std::uint16_t kind, std::size_t count, std::size_t element,
                         std::size_t quota) noexcept {
    std::size_t bytes = 0u;
    return checkedSizeMultiply(count, element, bytes) && append(kind, count, bytes, quota);
  };
  const auto constant = [&](std::uint16_t kind, const SparseConstantRangeInput& range) noexcept {
    if (!range.present()) return range.startRegister == 0u && range.registerBytes.empty();
    const auto* rule = sectionRule(kind);
    std::size_t registerBytes = 0u;
    std::size_t bytes = 0u;
    if (!rule || range.registerCount > rule->maxCount ||
        !checkedSizeMultiply(range.registerCount, rule->elementSize, registerBytes) ||
        range.registerBytes.size() != registerBytes ||
        !checkedSizeAdd(sizeof(D9CCommandChunkWireConstantRange), registerBytes, bytes))
      return false;
    return append(kind, range.registerCount, bytes, std::numeric_limits<std::size_t>::max());
  };
  if ((source.renderStateCount != 0u &&
       !typed(D9C_COMMAND_CHUNK_SECTION_RENDER_STATE, source.renderStateCount,
              sizeof(D9CCommandChunkWireRenderState), 0u)) ||
      (source.textureMask != 0u &&
       !typed(D9C_COMMAND_CHUNK_SECTION_TEXTURE, std::popcount(source.textureMask),
              sizeof(D9CCommandChunkWireTextureBinding), 1u)) ||
      (destination.streamMask != 0u &&
       !typed(D9C_COMMAND_CHUNK_SECTION_STREAM, std::popcount(destination.streamMask),
              sizeof(D9CCommandChunkWireStreamBinding), 2u)) ||
      (source.shaderMask != 0u &&
       !typed(D9C_COMMAND_CHUNK_SECTION_SHADER, std::popcount(source.shaderMask),
              sizeof(D9CCommandChunkWireShaderBinding), 3u)) ||
      (source.vertexInput && !typed(D9C_COMMAND_CHUNK_SECTION_VERTEX_INPUT, 1u,
                                    sizeof(D9CCommandChunkWireVertexInput), 4u)) ||
      (destination.indexBuffer && !typed(D9C_COMMAND_CHUNK_SECTION_INDEX_BUFFER, 1u,
                                         sizeof(D9CCommandChunkWireIndexBinding), 5u)) ||
      (source.renderTargetMask != 0u &&
       !typed(D9C_COMMAND_CHUNK_SECTION_RENDER_TARGET, std::popcount(source.renderTargetMask),
              sizeof(D9CCommandChunkWireRenderTargetBinding), 6u)) ||
      (source.depthStencil && !typed(D9C_COMMAND_CHUNK_SECTION_DEPTH_STENCIL, 1u,
                                     sizeof(D9CCommandChunkWireDepthStencilBinding), 7u)) ||
      (source.viewport &&
       !typed(D9C_COMMAND_CHUNK_SECTION_VIEWPORT, 1u, sizeof(D9CViewport), 8u)) ||
      (source.scissor && !typed(D9C_COMMAND_CHUNK_SECTION_SCISSOR, 1u, sizeof(D9CRect), 9u)) ||
      (source.material &&
       !typed(D9C_COMMAND_CHUNK_SECTION_MATERIAL, 1u, sizeof(D9CMaterial), 10u)) ||
      (source.clipPlaneMask != 0u &&
       !typed(D9C_COMMAND_CHUNK_SECTION_CLIP_PLANE, std::popcount(source.clipPlaneMask),
              sizeof(D9CCommandChunkWireClipPlane), 11u)) ||
      (source.textureStageStateCount != 0u &&
       !typed(D9C_COMMAND_CHUNK_SECTION_TEXTURE_STAGE_STATE, source.textureStageStateCount,
              sizeof(D9CDrawPacketTextureStageState), 12u)) ||
      (source.samplerStateCount != 0u &&
       !typed(D9C_COMMAND_CHUNK_SECTION_SAMPLER_STATE, source.samplerStateCount,
              sizeof(D9CDrawPacketSamplerState), 13u)) ||
      (source.transformCount != 0u &&
       !typed(D9C_COMMAND_CHUNK_SECTION_TRANSFORM, source.transformCount,
              sizeof(D9CDrawPacketTransform), 14u)) ||
      (source.lightMask != 0u &&
       !typed(D9C_COMMAND_CHUNK_SECTION_LIGHT, std::popcount(source.lightMask),
              sizeof(D9CCommandChunkWireLight), 15u)) ||
      (source.lightEnableMask != 0u &&
       !typed(D9C_COMMAND_CHUNK_SECTION_LIGHT_ENABLE, std::popcount(source.lightEnableMask),
              sizeof(D9CCommandChunkWireLightEnable), 16u)))
    return false;
  const bool anyInlineConst =
      ((source.vsFloatConstants.registerCount | source.vsFloatConstants.startRegister |
        source.vsFloatConstants.registerBytes.size() | source.vsIntConstants.registerCount |
        source.vsIntConstants.startRegister | source.vsIntConstants.registerBytes.size() |
        source.vsBoolConstants.registerCount | source.vsBoolConstants.startRegister |
        source.vsBoolConstants.registerBytes.size() | source.psFloatConstants.registerCount |
        source.psFloatConstants.startRegister | source.psFloatConstants.registerBytes.size() |
        source.psIntConstants.registerCount | source.psIntConstants.startRegister |
        source.psIntConstants.registerBytes.size() | source.psBoolConstants.registerCount |
        source.psBoolConstants.startRegister | source.psBoolConstants.registerBytes.size()) != 0u);
  if (anyInlineConst &&
      ((source.vsFloatConstants.present()
            ? !constant(D9C_COMMAND_CHUNK_SECTION_VS_CONST_F, source.vsFloatConstants)
            : (source.vsFloatConstants.startRegister != 0u ||
               !source.vsFloatConstants.registerBytes.empty())) ||
       (source.vsIntConstants.present()
            ? !constant(D9C_COMMAND_CHUNK_SECTION_VS_CONST_I, source.vsIntConstants)
            : (source.vsIntConstants.startRegister != 0u ||
               !source.vsIntConstants.registerBytes.empty())) ||
       (source.vsBoolConstants.present()
            ? !constant(D9C_COMMAND_CHUNK_SECTION_VS_CONST_B, source.vsBoolConstants)
            : (source.vsBoolConstants.startRegister != 0u ||
               !source.vsBoolConstants.registerBytes.empty())) ||
       (source.psFloatConstants.present()
            ? !constant(D9C_COMMAND_CHUNK_SECTION_PS_CONST_F, source.psFloatConstants)
            : (source.psFloatConstants.startRegister != 0u ||
               !source.psFloatConstants.registerBytes.empty())) ||
       (source.psIntConstants.present()
            ? !constant(D9C_COMMAND_CHUNK_SECTION_PS_CONST_I, source.psIntConstants)
            : (source.psIntConstants.startRegister != 0u ||
               !source.psIntConstants.registerBytes.empty())) ||
       (source.psBoolConstants.present()
            ? !constant(D9C_COMMAND_CHUNK_SECTION_PS_CONST_B, source.psBoolConstants)
            : (source.psBoolConstants.startRegister != 0u ||
               !source.psBoolConstants.registerBytes.empty())))) {
    return false;
  }
  if ((!source.payloads.upIndex.empty() &&
       !append(D9C_COMMAND_CHUNK_SECTION_UP_INDEX_DATA, source.payloads.upIndex.size(),
               source.payloads.upIndex.size(), std::numeric_limits<std::size_t>::max())) ||
      (!source.payloads.upVertex.empty() &&
       !append(D9C_COMMAND_CHUNK_SECTION_UP_VERTEX_DATA, source.payloads.upVertex.size(),
               source.payloads.upVertex.size(), std::numeric_limits<std::size_t>::max())))
    return false;
  std::size_t tableBytes = 0u;
  std::size_t bias = 0u;
  std::size_t payloadBytes = 0u;
  if (!checkedSizeMultiply(static_cast<std::size_t>(out.sectionCount),
                           sizeof(D9CCommandChunkWireSectionDesc), tableBytes) ||
      !checkedSizeAdd(sizeof(D9CCommandChunkWireDrawHeader), tableBytes, bias) ||
      !checkedSizeAdd(cursor, bias, payloadBytes) ||
      !checkedSizeToU32(payloadBytes, out.payloadBytes))
    return false;
  for (std::size_t i = 0u; i < out.sectionCount; ++i) {
    std::size_t shiftedOffset = 0u;
    if (!checkedSizeAdd(out.sections[i].payloadOffset, bias, shiftedOffset) ||
        !checkedSizeToU32(shiftedOffset, out.sections[i].payloadOffset))
      return false;
  }
  const auto addSemantic = [&](std::size_t bytes) noexcept {
    if (bytes > std::numeric_limits<std::uint32_t>::max() - out.semanticDelta) return false;
    out.semanticDelta += static_cast<std::uint32_t>(bytes);
    return true;
  };
  if (!addSemantic(source.vsFloatConstants.registerBytes.size()) ||
      !addSemantic(source.vsIntConstants.registerBytes.size()) ||
      !addSemantic(source.vsBoolConstants.registerBytes.size()) ||
      !addSemantic(source.psFloatConstants.registerBytes.size()) ||
      !addSemantic(source.psIntConstants.registerBytes.size()) ||
      !addSemantic(source.psBoolConstants.registerBytes.size()) ||
      !addSemantic(source.payloads.upIndex.size()) || !addSemantic(source.payloads.upVertex.size()))
    return false;
  out.valid = true;
  return true;
}

}  // namespace detail

// Producer role facts. They are pure functions of the producer kind, so the
// prepared witness resolves them once instead of re-deriving the same boolean
// chains inside header validation.
constexpr bool isPeSemanticUpProducer(PeSemanticProducerKind producer) noexcept {
  return producer == PeSemanticProducerKind::DrawPrimitiveUp ||
         producer == PeSemanticProducerKind::DrawIndexedPrimitiveUp;
}

// One identity walk over the immutable input.  `onUniqueRetained` is invoked
// exactly once per newly seen retained identity that owns an object, in
// admission order, with the owner-facing pin kind (0 surface, 1 texture,
// 2 buffer, 3 shader, 4 declaration, 5 query).  An observer that returns false
// rejects the whole plan, which is how the owner folds its retention-delta and
// generation-alias proof into this same pass instead of walking the record a
// second time.
// The public oracle keeps the optional unique-count projection by default;
// production preparation passes false so retention deltas remain the only
// owner-facing result for that question.
template <bool ProjectUniquePinCounts = true, PeSemanticRecordInputLike Input,
          typename AdmissionPlanT, typename OnUniqueRetained, typename IdentityWitness>
  requires(
      std::is_nothrow_invocable_r_v<bool, OnUniqueRetained&, const PeWireObjectRef&, std::size_t> ||
      std::is_nothrow_invocable_r_v<bool, OnUniqueRetained&, const PeWireObjectRef&, std::size_t,
                                    std::size_t>)
inline bool planPeSemanticAdmissionWithIdentity(
    const Input& input, AdmissionPlanT& out, OnUniqueRetained&& onUniqueRetained,
    IdentityWitness& identityWitness, PeSemanticEmissionHandleContext* wireWitness = nullptr,
    PeSemanticPreparedSparseLayout* sparseLayoutWitness = nullptr,
    PeSemanticBindingOccurrencePlan* bindingWitness = nullptr) noexcept {
  out = {};
  if (wireWitness != nullptr) wireWitness->resetFrontier();
  identityWitness.reset();
  if (sparseLayoutWitness != nullptr) sparseLayoutWitness->reset();
  if (bindingWitness != nullptr) bindingWitness->reset();
  if (!validPeSemanticInput(input)) return false;
  const auto& staged = stagedPeSemanticInput(input);
  PeSemanticPreparedSparseLayout localSparseLayout;
  auto* const sparseLayout =
      sparseLayoutWitness != nullptr ? sparseLayoutWitness : &localSparseLayout;
  if (!detail::preparePeSemanticSparseLayout(input, *sparseLayout)) return false;
  out.recordType = peSemanticRecordType(input);
  // The caller supplies the sole active-prefix identity authority. Generic
  // wrappers may mirror it into standalone differential witnesses, but this
  // helper never carries a second identity table.
  auto& identities = identityWitness;
  auto&& observe = onUniqueRetained;
  const auto retained = [&](const PeWireObjectRef& ref, std::uint32_t kind, std::size_t pinKind,
                            bool wire, std::size_t* mappingOrdinal = nullptr) noexcept {
    bool newlyRetained = false;
    bool newlyWireVisible = false;
    std::size_t identityOrdinal = 0u;
    if (!identities.add(ref, kind, wire, newlyRetained, newlyWireVisible, &identityOrdinal))
      return false;
    if (newlyWireVisible && wireWitness != nullptr && !wireWitness->appendKnownUnique(ref.identity))
      return false;
    if (newlyRetained) {
      if constexpr (ProjectUniquePinCounts) {
        if (out.uniquePinCounts[pinKind] == std::numeric_limits<std::uint32_t>::max()) return false;
        ++out.uniquePinCounts[pinKind];
      }
      if constexpr (std::is_nothrow_invocable_r_v<bool, decltype(observe)&, const PeWireObjectRef&,
                                                  std::size_t, std::size_t>) {
        if (!observe(ref, pinKind, identityOrdinal)) return false;
      } else {
        if (!observe(ref, pinKind)) return false;
      }
    }
    if (mappingOrdinal != nullptr) *mappingOrdinal = identityOrdinal;
    // Identity insertion and callback publication share first-retain order;
    // the combined witness records wire promotion directly in wireOrdinals.
    return true;
  };
  // Every direct slot is already retained above, so this ordinarily only
  // raises the wire-visible flag. It still routes through `retained` so a
  // future producer that exposes a reference outside the ten direct slots
  // cannot become wire-visible without also being counted and retained.
  const auto direct = [&](const PeWireObjectRef& ref, std::uint32_t kind,
                          std::size_t pinKind) noexcept {
    return retained(ref, kind, pinKind, true);
  };
  if (!retained(staged.surface0, D9C_CHUNK_HANDLE_KIND_SURFACE, 0u, false) ||
      !retained(staged.surface1, D9C_CHUNK_HANDLE_KIND_SURFACE, 0u, false) ||
      !retained(staged.texture0, D9C_CHUNK_HANDLE_KIND_TEXTURE, 1u, false) ||
      !retained(staged.texture1, D9C_CHUNK_HANDLE_KIND_TEXTURE, 1u, false) ||
      !retained(staged.buffer0, D9C_CHUNK_HANDLE_KIND_BUFFER, 2u, false) ||
      !retained(staged.buffer1, D9C_CHUNK_HANDLE_KIND_BUFFER, 2u, false) ||
      !retained(staged.shader0, D9C_CHUNK_HANDLE_KIND_SHADER, 3u, false) ||
      !retained(staged.shader1, D9C_CHUNK_HANDLE_KIND_SHADER, 3u, false) ||
      !retained(staged.declaration, D9C_CHUNK_HANDLE_KIND_VERTEX_DECL, 4u, false) ||
      !retained(staged.query, D9C_CHUNK_HANDLE_KIND_QUERY, 5u, false)) {
    return false;
  }
  bool directValid = true;
  switch (staged.producer) {
    case PeSemanticProducerKind::Present:
    case PeSemanticProducerKind::ColorFill:
      directValid = direct(staged.surface0, D9C_CHUNK_HANDLE_KIND_SURFACE, 0u);
      break;
    case PeSemanticProducerKind::GenerateMipmaps:
      directValid = direct(staged.texture0, D9C_CHUNK_HANDLE_KIND_TEXTURE, 1u);
      break;
    case PeSemanticProducerKind::StretchRect:
    case PeSemanticProducerKind::UpdateSurface:
    case PeSemanticProducerKind::Readback:
      directValid = direct(staged.surface0, D9C_CHUNK_HANDLE_KIND_SURFACE, 0u) &&
                    direct(staged.surface1, D9C_CHUNK_HANDLE_KIND_SURFACE, 0u);
      break;
    case PeSemanticProducerKind::UpdateTexture:
      directValid = direct(staged.texture0, D9C_CHUNK_HANDLE_KIND_TEXTURE, 1u) &&
                    direct(staged.texture1, D9C_CHUNK_HANDLE_KIND_TEXTURE, 1u);
      break;
    case PeSemanticProducerKind::QueryIssue:
      directValid = direct(staged.query, D9C_CHUNK_HANDLE_KIND_QUERY, 5u);
      break;
    case PeSemanticProducerKind::ReszDepthResolve:
      directValid = direct(staged.surface0, D9C_CHUNK_HANDLE_KIND_SURFACE, 0u) &&
                    direct(staged.texture0, D9C_CHUNK_HANDLE_KIND_TEXTURE, 1u);
      break;
    default:
      break;
  }
  if (!directValid) return false;
  const auto sparse = [&](auto rows, std::uint32_t kind, std::size_t pinKind,
                          std::size_t sparseKind) noexcept {
    std::uint32_t count = 0u;
    if (!detail::checkedSizeToU32(rows.size(), count)) return false;
    out.sparseCounts[sparseKind] = count;
    std::size_t occurrence = 0u;
    if (bindingWitness != nullptr) {
      if (sparseKind == 0u || sparseKind > bindingWitness->ranges.size()) return false;
      bindingWitness->ranges[sparseKind - 1u] = {
          .offset = static_cast<std::uint32_t>(bindingWitness->count), .count = count};
    }
    for (const auto& row : rows) {
      std::size_t mappingOrdinal = kPeSemanticNoSlot;
      if (row.wire.valid) {
        if (!retained(row.object, kind, pinKind, true,
                      row.object.object != nullptr ? &mappingOrdinal : nullptr))
          return false;
        if (mappingOrdinal != kPeSemanticNoSlot && mappingOrdinal >= identities.count) return false;
      }
      if (bindingWitness != nullptr) {
        if (bindingWitness->count >= bindingWitness->values.size() ||
            occurrence > std::numeric_limits<std::uint32_t>::max())
          return false;
        bindingWitness->values[bindingWitness->count++] = {
            .mappingOrdinal = mappingOrdinal == kPeSemanticNoSlot
                                  ? kPeSemanticNoSlot
                                  : static_cast<std::uint32_t>(mappingOrdinal),
            .occurrence = static_cast<std::uint32_t>(occurrence),
            .wireValid = static_cast<bool>(row.wire.valid),
            .hasPin = static_cast<bool>(row.wire.valid && row.object.object != nullptr),
        };
      }
      ++occurrence;
    }
    return true;
  };
  const auto& s = peSemanticSparse(input);
  if (!sparse(s.textures, D9C_CHUNK_HANDLE_KIND_TEXTURE, 1u, 1u) ||
      !sparse(s.streams, D9C_CHUNK_HANDLE_KIND_BUFFER, 2u, 2u) ||
      !sparse(s.shaders, D9C_CHUNK_HANDLE_KIND_SHADER, 3u, 3u) ||
      !sparse(s.vertexInputs, D9C_CHUNK_HANDLE_KIND_VERTEX_DECL, 4u, 4u) ||
      !sparse(s.indexBuffers, D9C_CHUNK_HANDLE_KIND_BUFFER, 2u, 5u) ||
      !sparse(s.renderTargets, D9C_CHUNK_HANDLE_KIND_SURFACE, 0u, 6u) ||
      !sparse(s.depthStencils, D9C_CHUNK_HANDLE_KIND_SURFACE, 0u, 7u)) {
    return false;
  }
  const auto storeSparseCount = [&](std::size_t index, std::size_t count) noexcept {
    std::uint32_t bounded = 0u;
    if (!detail::checkedSizeToU32(count, bounded)) return false;
    out.sparseCounts[index] = bounded;
    return true;
  };
  if (!storeSparseCount(0u, s.renderStates.size()) || !storeSparseCount(8u, s.viewports.size()) ||
      !storeSparseCount(9u, s.scissors.size()) || !storeSparseCount(10u, s.materials.size()) ||
      !storeSparseCount(11u, s.clipPlanes.size()) ||
      !storeSparseCount(12u, s.textureStageStates.size()) ||
      !storeSparseCount(13u, s.samplerStates.size()) ||
      !storeSparseCount(14u, s.transforms.size()) || !storeSparseCount(15u, s.lights.size()) ||
      !storeSparseCount(16u, s.lightEnables.size()))
    return false;
  std::uint32_t boundedRectCount = 0u;
  std::uint32_t boundedConstantBytes = 0u;
  if (!detail::checkedSizeToU32(staged.clearRects.size(), boundedRectCount) ||
      !detail::checkedSizeToU32(staged.constantBytes.size(), boundedConstantBytes)) {
    return false;
  }
  std::size_t payloadBytes = 0u;
  payloadBytes = sparseLayout->payloadBytes;
  if (!detail::checkedSizeToU32(payloadBytes, out.payloadBytes)) return false;
  out.rectCount = boundedRectCount;
  std::size_t semanticBytes = boundedConstantBytes;
  const auto addBytes = [&](std::size_t bytes) noexcept {
    if (semanticBytes > std::numeric_limits<std::uint32_t>::max() ||
        bytes > std::numeric_limits<std::uint32_t>::max() - semanticBytes)
      return false;
    semanticBytes += bytes;
    return true;
  };
  if (!addBytes(s.vsFloatConstants.registerBytes.size()) ||
      !addBytes(s.vsIntConstants.registerBytes.size()) ||
      !addBytes(s.vsBoolConstants.registerBytes.size()) ||
      !addBytes(s.psFloatConstants.registerBytes.size()) ||
      !addBytes(s.psIntConstants.registerBytes.size()) ||
      !addBytes(s.psBoolConstants.registerBytes.size()) || !addBytes(s.upIndexData.size()) ||
      !addBytes(s.upVertexData.size()))
    return false;
  if (!detail::checkedSizeToU32(semanticBytes, out.semanticBytes) ||
      !detail::checkedSizeToU32(identities.wireCount, out.handleCount))
    return false;
  out.valid = true;
  return true;
}

template <bool ProjectUniquePinCounts = true, PeSemanticRecordInputLike Input,
          typename AdmissionPlanT, typename OnUniqueRetained>
  requires(
      std::is_nothrow_invocable_r_v<bool, OnUniqueRetained&, const PeWireObjectRef&, std::size_t> ||
      std::is_nothrow_invocable_r_v<bool, OnUniqueRetained&, const PeWireObjectRef&, std::size_t,
                                    std::size_t>)
inline bool planPeSemanticAdmissionWith(
    const Input& input, AdmissionPlanT& out, OnUniqueRetained&& onUniqueRetained,
    PeSemanticEmissionHandleContext* wireWitness = nullptr,
    PeSemanticPreparedSparseLayout* sparseLayoutWitness = nullptr,
    PeSemanticBindingOccurrencePlan* bindingWitness = nullptr,
    PeSemanticPreparedIdentityWitness* identityWitness = nullptr) noexcept {
  if (identityWitness != nullptr) {
    return planPeSemanticAdmissionWithIdentity<ProjectUniquePinCounts>(
        input, out, static_cast<OnUniqueRetained&&>(onUniqueRetained), *identityWitness,
        wireWitness, sparseLayoutWitness, bindingWitness);
  }
  PeSemanticPreparedIdentityWitness localIdentityWitness;
  return planPeSemanticAdmissionWithIdentity<ProjectUniquePinCounts>(
      input, out, static_cast<OnUniqueRetained&&>(onUniqueRetained), localIdentityWitness,
      wireWitness, sparseLayoutWitness, bindingWitness);
}

template <PeSemanticRecordInputLike Input>
inline bool planPeSemanticAdmission(const Input& input, PeSemanticAdmissionPlan& out) noexcept {
  return planPeSemanticAdmissionWith(
      input, out, [](const PeWireObjectRef&, std::size_t) noexcept { return true; });
}

// Why a prepared record exists at all: admission, retention, header
// validation, and emission accounting each used to re-derive the same facts
// from the same immutable input against the same unchanged owner state.  This
// is the single call-local witness that computes them once.  It is produced by
// PeSemanticBatchOwner::prepareAdmission(), consumed by the transactional
// append, and never stored: its pointer fields only qualify the current input
// and it outlives no call or ownership boundary.
//
// It is deliberately not accepted by any mutating entry point.  The owner
// re-prepares internally, so a forged witness cannot admit a record; the
// public form exists so capacity/retention truth tables are testable without
// exposing owner internals.
enum class PeSemanticAdmissionOutcome : std::uint8_t {
  Admissible,
  Unavailable,
  Malformed,
  Capacity,
};

template <std::size_t IdentityCapacity = 80u, typename AdmissionPlanT = PeSemanticAdmissionPlan>
struct PeSemanticPreparedRecordT {
  using AdmissionPlan = AdmissionPlanT;
  using IdentityEntry = typename PeSemanticPreparedIdentityWitnessT<IdentityCapacity>::Entry;
  AdmissionPlan plan;
  PeSemanticPreparedSparseLayout sparseLayout;
  PeSemanticBindingOccurrencePlan bindingOccurrences;
  // Sole private admission-local identity authority: entries retain first
  // identity order while wireOrdinals preserves first wire promotion order.
  PeSemanticPreparedIdentityWitnessT<IdentityCapacity> identityWitness;
  // Owner-qualified retention delta: how many novel typed pins per kind this
  // record adds beyond the pins the destination chunk already holds.
  std::array<std::uint32_t, 6u> retentionDeltas{};

  // Destination/role facts resolved once from the static schema tables.
  const RecordRule* rule = nullptr;
  PeSemanticProducerKind producer = PeSemanticProducerKind::DrawPrimitive;
  bool producerMatchesRecordType = false;
  bool constantProducer = false;
  bool upProducer = false;

  // The destination frontier the plan was proved against.  Append refuses a
  // witness whose destination has moved, so a stale witness fails closed
  // instead of committing an unproven layout.
  std::size_t recordCount = 0u;
  std::size_t emissionHandleCount = 0u;
  std::size_t emissionPayloadBytes = 0u;

  // Reusable exact-emission offsets produced by the capacity proof.
  std::size_t payloadOffset = 0u;
  std::size_t nextEmissionPayloadBytes = 0u;
  std::size_t nextEmissionHandleCount = 0u;
  std::size_t wireBytes = 0u;
  bool admissible = false;

  PeSemanticPreparedRecordT() noexcept {}

  // Reused preparation destinations need their scalar validity/frontier state
  // reset, but the planner owns the full plan reset and the wire context only
  // consumes identities below its active count. Keeping those bounded tails
  // intact avoids a second whole-witness clear without exposing stale state to
  // any admission or emission consumer.
  void resetForAdmission() noexcept {
    sparseLayout.reset();
    resetAdmissionFrontier();
  }

  void resetForCompactAdmission() noexcept {
    sparseLayout.valid = false;
    resetAdmissionFrontier();
  }

private:
  void resetAdmissionFrontier() noexcept {
    plan.valid = false;
    bindingOccurrences.reset();
    identityWitness.reset();
    retentionDeltas.fill(0u);
    rule = nullptr;
    producer = PeSemanticProducerKind::DrawPrimitive;
    producerMatchesRecordType = false;
    constantProducer = false;
    upProducer = false;
    recordCount = 0u;
    emissionHandleCount = 0u;
    emissionPayloadBytes = 0u;
    payloadOffset = 0u;
    nextEmissionPayloadBytes = 0u;
    nextEmissionHandleCount = 0u;
    wireBytes = 0u;
    admissible = false;
  }

public:
  bool valid() const noexcept { return admissible && plan.valid && rule != nullptr; }
  bool admissibleAt(std::size_t records, std::size_t handles,
                    std::size_t payloadBytes) const noexcept {
    return valid() && recordCount == records && emissionHandleCount == handles &&
           emissionPayloadBytes == payloadBytes;
  }
};

using PeSemanticPreparedRecord = PeSemanticPreparedRecordT<80u>;
using PeSemanticProductionPreparedRecord =
    PeSemanticPreparedRecordT<80u, PeSemanticProductionAdmissionPlan>;
using PeSemanticCompactPreparedRecord = PeSemanticPreparedRecordT<kPeSemanticMaxBindingOccurrences>;
using PeSemanticProductionCompactPreparedRecord =
    PeSemanticPreparedRecordT<kPeSemanticMaxBindingOccurrences, PeSemanticCompactAdmissionPlan>;

static_assert(std::is_trivially_copyable_v<PeSemanticPreparedRecord>);
static_assert(std::is_trivially_copyable_v<PeSemanticCompactPreparedRecord>);
static_assert(sizeof(PeSemanticCompactPreparedRecord) < sizeof(PeSemanticPreparedRecord));

// Constant preparation carries only the facts consumed by the common owner
// transaction.  In particular it has no identity, sparse, pin, or locator
// arenas, so the production constant path does not grow the generic witness's
// stack frame or clear its inactive product.
struct PeSemanticPreparedConstantRecord {
  const RecordRule* rule = nullptr;
  PeSemanticProducerKind producer = PeSemanticProducerKind::VsFloatConstant;
  std::uint32_t recordType = 0u;
  std::size_t payloadBytes = 0u;
  std::size_t semanticBytes = 0u;
  std::size_t recordCount = 0u;
  std::size_t emissionHandleCount = 0u;
  std::size_t emissionPayloadBytes = 0u;
  std::size_t payloadOffset = 0u;
  std::size_t nextEmissionPayloadBytes = 0u;
  std::size_t nextEmissionHandleCount = 0u;
  std::size_t wireBytes = 0u;
  bool producerMatchesRecordType = false;
  bool admissible = false;

  bool valid() const noexcept { return admissible && rule != nullptr && payloadBytes != 0u; }
  bool admissibleAt(std::size_t records, std::size_t handles, std::size_t bytes) const noexcept {
    return valid() && recordCount == records && emissionHandleCount == handles &&
           emissionPayloadBytes == bytes;
  }
};

static_assert(std::is_trivially_copyable_v<PeSemanticPreparedConstantRecord>);
static_assert(sizeof(PeSemanticPreparedConstantRecord) <= 112u);

namespace detail {

struct PeSemanticOwnerAdmissionReconstruction {
  std::array<D9CWireObjectIdentity, 80u> identities;
  std::array<const void*, 80u> objects;
  std::size_t count = 0u;
  PeSemanticOwnerAdmissionDistribution distribution{};

  bool observe(const PeWireObjectRef& ref, std::uint32_t kind) noexcept {
    ++distribution.refOccurrences;
    if (!ref.object) return true;
    if (!ref.valid(kind)) return false;
    for (std::size_t i = 0u; i < count; ++i) {
      ++distribution.linearComparisons;
      if (identities[i].kind == ref.identity.kind &&
          identities[i].objectId == ref.identity.objectId) {
        return identities[i].generation == ref.identity.generation && objects[i] == ref.object;
      }
    }
    if (count == identities.size()) return false;
    identities[count] = ref.identity;
    objects[count] = ref.object;
    ++count;
    ++distribution.uniqueIdentities;
    return true;
  }
};

template <typename Input, std::size_t IdentityCapacity, typename AdmissionPlanT>
bool reconstructPeSemanticOwnerAdmission(
    const Input& input, const PeSemanticPreparedRecordT<IdentityCapacity, AdmissionPlanT>& prepared,
    PeSemanticOwnerAdmissionDistribution& out) noexcept {
  out = {};
  if (prepared.identityWitness.count > IdentityCapacity ||
      prepared.identityWitness.count > prepared.identityWitness.entries.size() ||
      prepared.identityWitness.wireCount > prepared.identityWitness.wireOrdinals.size() ||
      prepared.identityWitness.wireCount > prepared.identityWitness.count)
    return false;
  for (std::size_t wire = 0u; wire < prepared.identityWitness.wireCount; ++wire) {
    const auto ordinal = prepared.identityWitness.wireOrdinals[wire];
    if (ordinal >= prepared.identityWitness.count ||
        prepared.identityWitness.entries[ordinal].pin == kPeSemanticNoSlot ||
        prepared.identityWitness.entries[ordinal].wireIndex != wire)
      return false;
  }
  if constexpr (PeSemanticSparsePlanInputLike<Input>) {
    PeSemanticOwnerAdmissionDistribution reconstructed{};
    std::array<bool, IdentityCapacity> seen{};
    const auto& occurrences = prepared.bindingOccurrences;
    static_assert(std::tuple_size_v<decltype(occurrences.ranges)> ==
                  std::tuple_size_v<decltype(reconstructed.bindings)>);
    if (occurrences.count > occurrences.values.size()) return false;
    std::size_t cursor = 0u;
    for (std::size_t family = 0u; family < occurrences.ranges.size(); ++family) {
      const auto& range = occurrences.ranges[family];
      if (range.offset != cursor || range.offset > occurrences.count ||
          range.count > occurrences.count - range.offset)
        return false;
      auto& binding = reconstructed.bindings[family];
      binding.occurrences = range.count;
      for (std::size_t occurrence = 0u; occurrence < range.count; ++occurrence) {
        const auto& locator = occurrences.values[range.offset + occurrence];
        if (locator.occurrence != occurrence || !locator.wireValid) return false;
        if (!locator.hasPin) {
          if (locator.mappingOrdinal != kPeSemanticNoSlot) return false;
          continue;
        }
        if (locator.mappingOrdinal >= prepared.identityWitness.count ||
            locator.mappingOrdinal >= IdentityCapacity)
          return false;
        const auto ordinal = static_cast<std::size_t>(locator.mappingOrdinal);
        const auto& identity = prepared.identityWitness.entries[ordinal];
        if (identity.object == nullptr || identity.pin == kPeSemanticNoSlot ||
            identity.wireIndex == kPeSemanticNoSlot ||
            identity.wireIndex >= prepared.identityWitness.wireCount ||
            prepared.identityWitness.wireOrdinals[identity.wireIndex] != locator.mappingOrdinal)
          return false;
        ++binding.pinned;
        if (!seen[ordinal]) {
          if (ordinal != reconstructed.uniqueIdentities) return false;
          reconstructed.linearComparisons += ordinal;
          seen[ordinal] = true;
          ++reconstructed.uniqueIdentities;
          ++binding.first;
        } else {
          reconstructed.linearComparisons += ordinal + 1u;
          ++binding.duplicates;
        }
      }
      cursor += range.count;
    }
    if (cursor != occurrences.count ||
        reconstructed.uniqueIdentities != prepared.identityWitness.count)
      return false;
    reconstructed.bindingOccurrences = cursor;
    reconstructed.refOccurrences = cursor;
    reconstructed.bindingsMeasured = true;
    out = reconstructed;
    return true;
  } else {
    PeSemanticOwnerAdmissionReconstruction reconstruction;
    const auto& staged = stagedPeSemanticInput(input);
    const auto direct = [&](const PeWireObjectRef& ref, std::uint32_t kind) noexcept {
      return reconstruction.observe(ref, kind);
    };
    if (!direct(staged.surface0, D9C_CHUNK_HANDLE_KIND_SURFACE) ||
        !direct(staged.surface1, D9C_CHUNK_HANDLE_KIND_SURFACE) ||
        !direct(staged.texture0, D9C_CHUNK_HANDLE_KIND_TEXTURE) ||
        !direct(staged.texture1, D9C_CHUNK_HANDLE_KIND_TEXTURE) ||
        !direct(staged.buffer0, D9C_CHUNK_HANDLE_KIND_BUFFER) ||
        !direct(staged.buffer1, D9C_CHUNK_HANDLE_KIND_BUFFER) ||
        !direct(staged.shader0, D9C_CHUNK_HANDLE_KIND_SHADER) ||
        !direct(staged.shader1, D9C_CHUNK_HANDLE_KIND_SHADER) ||
        !direct(staged.declaration, D9C_CHUNK_HANDLE_KIND_VERTEX_DECL) ||
        !direct(staged.query, D9C_CHUNK_HANDLE_KIND_QUERY))
      return false;
    switch (staged.producer) {
      case PeSemanticProducerKind::Present:
      case PeSemanticProducerKind::ColorFill:
        if (!direct(staged.surface0, D9C_CHUNK_HANDLE_KIND_SURFACE)) return false;
        break;
      case PeSemanticProducerKind::GenerateMipmaps:
        if (!direct(staged.texture0, D9C_CHUNK_HANDLE_KIND_TEXTURE)) return false;
        break;
      case PeSemanticProducerKind::StretchRect:
      case PeSemanticProducerKind::UpdateSurface:
      case PeSemanticProducerKind::Readback:
        if (!direct(staged.surface0, D9C_CHUNK_HANDLE_KIND_SURFACE) ||
            !direct(staged.surface1, D9C_CHUNK_HANDLE_KIND_SURFACE))
          return false;
        break;
      case PeSemanticProducerKind::UpdateTexture:
        if (!direct(staged.texture0, D9C_CHUNK_HANDLE_KIND_TEXTURE) ||
            !direct(staged.texture1, D9C_CHUNK_HANDLE_KIND_TEXTURE))
          return false;
        break;
      case PeSemanticProducerKind::QueryIssue:
        if (!direct(staged.query, D9C_CHUNK_HANDLE_KIND_QUERY)) return false;
        break;
      case PeSemanticProducerKind::ReszDepthResolve:
        if (!direct(staged.surface0, D9C_CHUNK_HANDLE_KIND_SURFACE) ||
            !direct(staged.texture0, D9C_CHUNK_HANDLE_KIND_TEXTURE))
          return false;
        break;
      default:
        break;
    }
    const auto& sparse = peSemanticSparse(input);
    const auto rows = [&](auto values, std::uint32_t kind) noexcept {
      for (const auto& row : values) {
        if (row.wire.valid && !direct(row.object, kind)) return false;
      }
      return true;
    };
    if (!rows(sparse.textures, D9C_CHUNK_HANDLE_KIND_TEXTURE) ||
        !rows(sparse.streams, D9C_CHUNK_HANDLE_KIND_BUFFER) ||
        !rows(sparse.shaders, D9C_CHUNK_HANDLE_KIND_SHADER) ||
        !rows(sparse.vertexInputs, D9C_CHUNK_HANDLE_KIND_VERTEX_DECL) ||
        !rows(sparse.indexBuffers, D9C_CHUNK_HANDLE_KIND_BUFFER) ||
        !rows(sparse.renderTargets, D9C_CHUNK_HANDLE_KIND_SURFACE) ||
        !rows(sparse.depthStencils, D9C_CHUNK_HANDLE_KIND_SURFACE))
      return false;
    out.bindingOccurrences = prepared.bindingOccurrences.count;
    out.refOccurrences = reconstruction.distribution.refOccurrences;
    out.uniqueIdentities = reconstruction.distribution.uniqueIdentities;
    out.linearComparisons = reconstruction.distribution.linearComparisons;
    if (reconstruction.count != prepared.identityWitness.count) return false;
    for (std::size_t i = 0u; i < reconstruction.count; ++i) {
      const auto& entry = prepared.identityWitness.entries[i];
      if (!prepared.identityWitness.sameIdentity(reconstruction.identities[i], entry.identity) ||
          reconstruction.objects[i] != entry.object)
        return false;
    }
    return true;
  }
}

inline bool reconstructPeSemanticOwnerAdmission(
    const PeSemanticConstantRecordInput&, const PeSemanticPreparedConstantRecord&,
    PeSemanticOwnerAdmissionDistribution& out) noexcept {
  out = {};
  return true;
}

}  // namespace detail

struct PeSemanticRecordSlot {
  PeSemanticProducerKind producer = PeSemanticProducerKind::DrawPrimitive;
  std::uint32_t recordType = 0u;
  std::uint32_t recordFlags = D9C_COMMAND_CHUNK_RECORD_FLAG_NONE;
  std::uint64_t sourceOrdinal = 0u;
  std::uint64_t recordOrdinal = 0u;

  D9CCommandChunkWireDrawHeader draw{};
  D9CCommandChunkWireSetConst setConst{};
  D9CCommandChunkWireClear clear{};
  D9CCommandChunkWirePresent present{};
  D9CCommandChunkWireStretchRect stretchRect{};
  D9CCommandChunkWireColorFill colorFill{};
  D9CCommandChunkWireUpdateSurface updateSurface{};
  D9CCommandChunkWireQueryIssue queryIssue{};
  std::uint32_t updateFlags = 0u;
  std::uint32_t reszFlags = 0u;
  std::uint32_t mipmapFlags = 0u;

  std::uint32_t surface0 = kPeSemanticNoSlot;
  std::uint32_t surface1 = kPeSemanticNoSlot;
  std::uint32_t texture0 = kPeSemanticNoSlot;
  std::uint32_t texture1 = kPeSemanticNoSlot;
  std::uint32_t buffer0 = kPeSemanticNoSlot;
  std::uint32_t buffer1 = kPeSemanticNoSlot;
  std::uint32_t shader0 = kPeSemanticNoSlot;
  std::uint32_t shader1 = kPeSemanticNoSlot;
  std::uint32_t declaration = kPeSemanticNoSlot;
  std::uint32_t query = kPeSemanticNoSlot;

  PeSemanticArenaRange constantBytes{};
  PeSemanticArenaRange vsFloatConstants{};
  PeSemanticArenaRange vsIntConstants{};
  PeSemanticArenaRange vsBoolConstants{};
  PeSemanticArenaRange psFloatConstants{};
  PeSemanticArenaRange psIntConstants{};
  PeSemanticArenaRange psBoolConstants{};
  PeSemanticArenaRange clearRects{};
  PeSemanticArenaRange upIndexBytes{};
  PeSemanticArenaRange upVertexBytes{};
  D9CCommandChunkWireConstantRange vsFloatConstant{};
  D9CCommandChunkWireConstantRange vsIntConstant{};
  D9CCommandChunkWireConstantRange vsBoolConstant{};
  D9CCommandChunkWireConstantRange psFloatConstant{};
  D9CCommandChunkWireConstantRange psIntConstant{};
  D9CCommandChunkWireConstantRange psBoolConstant{};

  PeSemanticArenaRange renderStates{};
  PeSemanticArenaRange textures{};
  PeSemanticArenaRange streams{};
  PeSemanticArenaRange shaders{};
  PeSemanticArenaRange vertexInputs{};
  PeSemanticArenaRange indexBuffers{};
  PeSemanticArenaRange renderTargets{};
  PeSemanticArenaRange depthStencils{};
  PeSemanticArenaRange viewports{};
  PeSemanticArenaRange scissors{};
  PeSemanticArenaRange materials{};
  PeSemanticArenaRange clipPlanes{};
  PeSemanticArenaRange textureStageStates{};
  PeSemanticArenaRange samplerStates{};
  PeSemanticArenaRange transforms{};
  PeSemanticArenaRange lights{};
  PeSemanticArenaRange lightEnables{};
};

static_assert(std::is_trivially_copyable_v<PeSemanticRecordInput>);
static_assert(std::is_trivially_copyable_v<PeSemanticRecordSlot>);

// Input-qualified call-local staging. Sparse plans and constants are already
// canonicalized by their immutable source views, so retaining the broad
// all-family slot here would recreate the removed committed value product on
// every append stack frame.
struct PeSemanticSparsePlanRecordStaging {};

struct PeSemanticConstantRecordStaging {
  D9CCommandChunkWireSetConst setConst{};
};

static_assert(std::is_trivially_copyable_v<PeSemanticSparsePlanRecordStaging>);
static_assert(std::is_trivially_copyable_v<PeSemanticConstantRecordStaging>);
static_assert(sizeof(PeSemanticSparsePlanRecordStaging) < sizeof(PeSemanticRecordSlot));
static_assert(sizeof(PeSemanticConstantRecordStaging) < sizeof(PeSemanticRecordSlot));

// A committed record is a receipt, not a second semantic value product.  The
// broad slot above is call-local staging used while a record is materialized;
// canonical wire roles are the only committed representation of values.
struct PeSemanticRecordReceipt {
  PeSemanticProducerKind producer = PeSemanticProducerKind::DrawPrimitive;
  std::uint32_t recordType = 0u;
  std::uint32_t recordFlags = D9C_COMMAND_CHUNK_RECORD_FLAG_NONE;
  std::uint64_t sourceOrdinal = 0u;
  std::uint64_t recordOrdinal = 0u;
};

static_assert(std::is_trivially_copyable_v<PeSemanticRecordReceipt>);
static_assert(sizeof(PeSemanticRecordReceipt) <= 40u);

// Emission never allocates. The caller supplies the three fixed-role regions
// for normal segmented transport or one aligned extent for the contiguous
// ExactFixed differential oracle; the owner only writes after a complete
// checked plan has been formed.
struct PeSemanticSegmentedEmission {
  D9CCommandChunkSegmentedTransportV1 transport{};
  std::uint32_t wireBytes = 0u;

  bool valid() const noexcept {
    return transport.header.recordCount != 0u && wireBytes != 0u &&
           transport.recordReserved == 0u && transport.handleReserved == 0u &&
           transport.payloadReserved == 0u && transport.producerIdentity.firstEventOrdinal != 0u &&
           transport.producerIdentity.lastEventOrdinal >=
               transport.producerIdentity.firstEventOrdinal &&
           transport.producerIdentity.firstSourceOrdinal != 0u &&
           transport.producerIdentity.lastSourceOrdinal >=
               transport.producerIdentity.firstSourceOrdinal;
  }
};

struct PeSemanticExactFixedEmission {
  D9CCommandChunkSegmentedTransportV1 transport{};
  std::span<const std::byte> wire{};
  std::uint32_t wireBytes = 0u;

  bool valid() const noexcept {
    return wireBytes != 0u && wire.size() == wireBytes && transport.header.recordCount != 0u &&
           transport.producerIdentity.firstEventOrdinal != 0u &&
           transport.producerIdentity.lastEventOrdinal >=
               transport.producerIdentity.firstEventOrdinal &&
           transport.producerIdentity.firstSourceOrdinal != 0u &&
           transport.producerIdentity.lastSourceOrdinal >=
               transport.producerIdentity.firstSourceOrdinal;
  }
};

// Live owner counters used by recorder cadence/checkpoint bookkeeping.  This
// is a call-local projection, not a receipt or cached wire-layout authority.
// Callers must read it again after mutation or a destination boundary; a
// previously copied count is not evidence about the new owner state.
struct PeSemanticEmissionFrontier {
  std::size_t recordCount = 0u;
  std::size_t handleCount = 0u;
  std::size_t payloadBytes = 0u;
};

static_assert(std::is_trivially_copyable_v<PeSemanticEmissionFrontier>);

struct PeSemanticPinIndexEntry {
  D9CWireObjectIdentity identity{};
  std::uint32_t pin = kPeSemanticNoSlot;
  // Zero is reserved for a logically empty bucket; a nonzero value is the
  // owner index generation in which this bucket is live.
  std::uint32_t generation = 0u;
};

static_assert(sizeof(PeSemanticPinIndexEntry) == 24u);

template <std::size_t N>
using PeSemanticPinIndex = std::array<PeSemanticPinIndexEntry, N>;

}  // namespace dxmt9::d3d9::pe
